// The «3D студия» renderer (studio.hpp).
//
// Each element (background, screen, bezel, reflection, presenter) is a flat rectangle in the world, drawn as
// one pass over the canvas: every pixel's ray from the camera is cut with the element's plane (an exact
// perspective map, no clipping problems when the camera turns), outside the rectangle nothing is drawn and the
// edge is anti-aliased from the map's own footprint. Elements go back to front.
#include "studio.hpp"

#include "layers.hpp"
#include "gputime.hpp"

#include <graphics/graphics.h>
#include <graphics/matrix4.h>
#include <graphics/vec2.h>
#include <graphics/vec3.h>
#include <graphics/vec4.h>
#include <util/platform.h>

#include <algorithm>
#include <array>
#include <deque>
#include <atomic>
#include <cmath>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <vector>

namespace myobs {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kTanHalf = 0.45; /* tan(fov / 2): 4.5 units of height at 10 units away */
constexpr double kCamZ = 10.0;
constexpr double kDeskZ = 0.02; /* a photo set's desk: just in front of its picture (z = 0) */

struct Elem {
	double x, y, z, w, rot; /* centre, width (height = w * 9 / 16), turn about y in degrees (+ faces right) */
	double h = 0.0;         /* a screen of its own shape (a photo set's): its height; 0 = the canvas' shape */
};

struct Template {
	const char *id, *name;
	int screens;
	Elem s[kStudioMaxScreens];
	double px, pz, pscale; /* the presenter: x, z, size (1 = a full frame at z = 0) */
	double pdy = 0.0;      /* the presenter moved up / down by the operator */
	int photo = -1;        /* a photo set (PhotoSets()): a flat picture at z = 0, its screens, its desk */
};

const Template kTemplates[] = {
	{"one", "One screen", 1, {{3.0, 0.8, -1.5, 8.6, -14}}, -4.0, 0.6, 0.92},
	{"two", "Two screens", 2, {{-4.4, 0.9, -1.6, 6.8, 16}, {4.4, 0.9, -1.6, 6.8, -16}}, 0.0, 0.8, 0.9},
	{"three", "Three screens", 3, {{0.0, 1.5, -2.8, 6.8, 0}, {-5.8, 0.9, -1.4, 4.8, 30}, {5.8, 0.9, -1.4, 4.8, -30}}, 0.0, 1.0, 0.9},
	{"four", "Video wall 2 × 2", 4,
	 {{-3.1, 2.0, -2.6, 6.0, 6}, {3.1, 2.0, -2.6, 6.0, -6}, {-3.1, -1.5, -2.6, 6.0, 6}, {3.1, -1.5, -2.6, 6.0, -6}}, 0.0, 1.2, 0.9},
	{"news", "News desk: big screen", 1, {{0.0, 1.6, -3.5, 11.0, 0}}, 0.0, 1.0, 0.95},
	/* a call between two speakers: two big screens side by side, no presenter needed */
	{"split", "Split screen: two speakers", 2, {{-4.05, 0.5, -0.8, 7.8, 0}, {4.05, 0.5, -0.8, 7.8, 0}}, 0.0, 1.0, 0.9},
};
constexpr int kBuiltinTemplates = (int)(sizeof(kTemplates) / sizeof(kTemplates[0]));

/* ---- photo sets: a studio picture (background), its desk as a transparent picture in front of the presenter,
 * and the screens painted in it (black rectangles) - the folders of bin/64bit/studio-sets (shipped) and
 * %LOCALAPPDATA%/MyOBS/studio-sets (the operator's own), each with a layout.json:
 *   {"name": "Beige news studio", "width": 3840, "height": 2160, "background": "background.jpg",
 *    "desk": "desk.png", "deskRect": {"x": .., "y": .., "w": .., "h": ..}, "deskTopY": 1295,
 *    "screens": [{"x": 615, "y": 641, "w": 1070, "h": 606}, ...],
 *    "presenter": {"scale": 0.5}}                   (pixels of the picture, top-left origin)
 * The picture is the plane z = 0 seen by the wide shot (exactly the frame for a picture of the canvas' shape),
 * so the 3D camera's flights become zooms into it; the presenter stands just in front, the desk in front of
 * him. A screen with no input shows the picture itself (its own black screen or wall). */
struct PhotoSet {
	std::string id, name, dir, background, desk;
	double imgW = 3840, imgH = 2160;
	double deskX = 0, deskY = 0, deskW = 0, deskH = 0, deskTop = 0;
	double pscale = 0.5;
	std::vector<std::array<double, 4>> screens; /* x, y, w, h */
};

/* the templates: the built-in ones, then the photo sets; both only grow (a deque: what was handed out stays put),
 * read by the graphics thread and the interface under g_tm */
std::mutex g_tm;
std::deque<PhotoSet> g_sets;
std::deque<Template> g_all;
bool g_loaded = false;

std::string ExeDir()
{
	char *exe = os_get_executable_path_ptr("");
	std::string d = exe ? exe : "";
	bfree(exe);
	if (!d.empty() && d.back() != '/' && d.back() != '\\')
		d += '/';
	return d;
}

/* the sets of one folder (each subfolder with a layout.json) */
void LoadSets(const std::string &root, std::vector<PhotoSet> &out)
{
	os_dir_t *dir = os_opendir(root.c_str());
	if (!dir)
		return;
	std::vector<std::string> names;
	while (os_dirent *e = os_readdir(dir))
		if (e->directory && e->d_name[0] != '.')
			names.push_back(e->d_name);
	os_closedir(dir);
	std::sort(names.begin(), names.end());
	for (const std::string &n : names) {
		const std::string d = root + n + "/";
		obs_data_t *j = obs_data_create_from_json_file((d + "layout.json").c_str());
		if (!j)
			continue;
		PhotoSet p;
		p.id = "set-" + n;
		for (char &ch : p.id)
			if (!std::isalnum((unsigned char)ch) && ch != '-' && ch != '_')
				ch = '_';
		p.name = obs_data_get_string(j, "name");
		if (p.name.empty())
			p.name = n;
		p.dir = d;
		p.background = obs_data_get_string(j, "background");
		p.desk = obs_data_get_string(j, "desk");
		p.imgW = obs_data_has_user_value(j, "width") ? obs_data_get_double(j, "width") : 3840.0;
		p.imgH = obs_data_has_user_value(j, "height") ? obs_data_get_double(j, "height") : 2160.0;
		if (obs_data_t *dr = obs_data_get_obj(j, "deskRect")) {
			p.deskX = obs_data_get_double(dr, "x");
			p.deskY = obs_data_get_double(dr, "y");
			p.deskW = obs_data_get_double(dr, "w");
			p.deskH = obs_data_get_double(dr, "h");
			obs_data_release(dr);
		}
		p.deskTop = obs_data_has_user_value(j, "deskTopY") ? obs_data_get_double(j, "deskTopY") : p.deskY;
		if (obs_data_t *pr = obs_data_get_obj(j, "presenter")) {
			if (obs_data_has_user_value(pr, "scale"))
				p.pscale = std::clamp(obs_data_get_double(pr, "scale"), 0.1, 2.0);
			obs_data_release(pr);
		}
		p.imgW = std::max(16.0, p.imgW);
		p.imgH = std::max(16.0, p.imgH);
		/* the screens: kept on the template (Elem) below; read here into a side list */
		obs_data_array_t *sc = obs_data_get_array(j, "screens");
		const size_t nsc = sc ? std::min<size_t>(obs_data_array_count(sc), kStudioMaxScreens) : 0;
		p.screens.clear();
		for (size_t i = 0; i < nsc; i++) {
			obs_data_t *x = obs_data_array_item(sc, i);
			p.screens.push_back({obs_data_get_double(x, "x"), obs_data_get_double(x, "y"), obs_data_get_double(x, "w"), obs_data_get_double(x, "h")});
			obs_data_release(x);
		}
		obs_data_array_release(sc);
		obs_data_release(j);
		if (p.background.empty())
			continue;
		out.push_back(std::move(p));
	}
}

/* a picture's pixel rectangle on the plane z = 0 (world units; the picture 9 high) */
Elem PhotoElem(const PhotoSet &p, double x, double y, double w, double h, double z)
{
	const double k = 9.0 / p.imgH, W = p.imgW * k;
	Elem e{(x + w / 2.0) * k - W / 2.0, 4.5 - (y + h / 2.0) * k, z, w * k, 0.0};
	e.h = h * k;
	return e;
}

/* the template of a photo set */
Template PhotoTemplate(const PhotoSet &p, int index)
{
	Template t{};
	t.id = p.id.c_str();
	t.name = p.name.c_str();
	t.photo = index;
	t.screens = 0;
	for (const auto &r : p.screens)
		t.s[t.screens++] = PhotoElem(p, r[0], r[1], r[2], r[3], 0.001);
	if (t.screens == 0) { /* no screen in the picture: one over the shoulder, shown once an input is on it */
		const double w = p.imgW * 0.30, h = w * 9.0 / 16.0;
		t.s[t.screens++] = PhotoElem(p, p.imgW * 0.66, p.imgH * 0.12, w, h, 0.001);
	}
	for (int k = 0; k < t.screens; k++) /* a screen of nearly the canvas' shape: it takes the canvas' shape */
		if (std::fabs(t.s[k].w / t.s[k].h - 16.0 / 9.0) < 0.03)
			t.s[k].h = 0.0;
	/* the presenter: his frame pscale of the picture high, his waist (80 % down his frame) at the desk's top */
	const double k9 = 9.0 / p.imgH;
	t.px = 0.0;
	t.pz = 0.002;
	t.pscale = p.pscale;
	const double ph = 9.0 * t.pscale;
	const double deskTopW = 4.5 - p.deskTop * k9;
	const double centre = deskTopW + 0.8 * ph - ph / 2.0;
	t.pdy = centre - (-(kCamZ - t.pz) * kTanHalf + ph / 2.0);
	return t;
}

/* the folders read again: sets not known yet are added (under g_tm) */
int ScanSets()
{
	std::vector<PhotoSet> found;
	std::string shipped = ExeDir() + "studio-sets/";
	if (const char *e = std::getenv("MYOBS_STUDIO_SETS"); e && *e)
		shipped = std::string(e) + "/";
	LoadSets(shipped, found);
	const std::string own = StudioUserSetsDir();
	if (!own.empty())
		LoadSets(own, found);
	int added = 0;
	for (PhotoSet &p : found) {
		bool known = false;
		for (const PhotoSet &q : g_sets)
			known = known || q.id == p.id;
		if (known)
			continue;
		g_sets.push_back(std::move(p));
		g_all.push_back(PhotoTemplate(g_sets.back(), (int)g_sets.size() - 1));
		added++;
	}
	return added;
}

void EnsureTemplates()
{
	if (g_loaded)
		return;
	g_loaded = true;
	g_all.assign(kTemplates, kTemplates + kBuiltinTemplates);
	ScanSets();
	blog(LOG_INFO, "[MyOBS studio] %d photo sets", (int)g_sets.size());
}

int TemplateCount()
{
	std::lock_guard<std::mutex> lock(g_tm);
	EnsureTemplates();
	return (int)g_all.size();
}
Template TemplateAt(int t)
{
	std::lock_guard<std::mutex> lock(g_tm);
	EnsureTemplates();
	return g_all[(size_t)std::clamp(t, 0, (int)g_all.size() - 1)];
}
bool PhotoAt(int i, PhotoSet &out)
{
	std::lock_guard<std::mutex> lock(g_tm);
	if (i < 0 || i >= (int)g_sets.size())
		return false;
	out = g_sets[(size_t)i];
	return true;
}

const char *kLookNames[kStudioLooks] = {"Blue studio", "Dark studio", "Warm studio", "Neon", "News", "Breaking news", "Sports arena", "Stadium", "Talk show", "Business", "Night city", "Weather"};

struct V3 {
	double x = 0, y = 0, z = 0;
};
V3 operator+(V3 a, V3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
V3 operator-(V3 a, V3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
V3 operator*(V3 a, double k) { return {a.x * k, a.y * k, a.z * k}; }
double Dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

struct Cam {
	double x = 0, y = 0, z = kCamZ, yaw = 0; /* yaw in degrees: the camera faces a screen turned by the same */
};

double Aspect(uint32_t w, uint32_t h) { return h ? (double)w / h : 16.0 / 9.0; }

/* a screen's height: its own (a photo set's screen) or the canvas' shape */
double ElemH(const Elem &e, double asp) { return e.h > 0.0 ? e.h : e.w / asp; }

/* a rectangle in the world: top-left corner, its u axis (width) and v axis (height, downwards), normal */
struct Plane {
	V3 c0, a, b, n;
	double w = 0, h = 0;
};

Plane PlaneOf(double x, double y, double z, double w, double h, double rotDeg)
{
	const double r = rotDeg * kPi / 180.0;
	Plane p;
	p.a = {std::cos(r), 0.0, -std::sin(r)};
	p.b = {0.0, -1.0, 0.0};
	p.n = {std::sin(r), 0.0, std::cos(r)};
	p.w = w;
	p.h = h;
	p.c0 = V3{x, y, z} - p.a * (w / 2.0) - p.b * (h / 2.0);
	return p;
}

/* the camera's axes */
void Axes(const Cam &c, V3 &right, V3 &up, V3 &fwd)
{
	const double r = c.yaw * kPi / 180.0;
	right = {std::cos(r), 0.0, -std::sin(r)};
	up = {0.0, 1.0, 0.0};
	fwd = {-std::sin(r), 0.0, -std::cos(r)};
}

bool Project(const Cam &c, V3 p, uint32_t w, uint32_t h, double &px, double &py)
{
	V3 r, u, f;
	Axes(c, r, u, f);
	const V3 v = p - V3{c.x, c.y, c.z};
	const double zc = Dot(v, f);
	if (zc <= 1e-3)
		return false;
	const double F = (h / 2.0) / kTanHalf;
	px = w / 2.0 + Dot(v, r) / zc * F;
	py = h / 2.0 - Dot(v, u) / zc * F;
	return true;
}

/* the presenter's centre height: his feet (the bottom of his frame) at the bottom of the wide shot */
double PresenterYOf(const Template &t)
{
	return -(kCamZ - t.pz) * kTanHalf + 9.0 * t.pscale / 2.0 + t.pdy;
}

/* the camera for an angle */
Cam CamFor(const Template &t, int angle, uint32_t w, uint32_t h)
{
	Cam c;
	const double asp = Aspect(w, h);
	if (angle >= 1 && angle <= t.screens) {
		const Elem &e = t.s[angle - 1];
		/* the screen has the canvas' shape: at the end of the flight it fills the frame exactly, pixel for
		 * pixel (then the source itself is drawn: as if switched to it) */
		const double eh = ElemH(e, asp);
		/* a screen of its own shape: all of it in the frame */
		const double needH = e.h > 0.0 ? std::max(eh, e.w / asp) : eh;
		const double d = (needH / 2.0) / kTanHalf;
		const double r = e.rot * kPi / 180.0;
		c.x = e.x + std::sin(r) * d;
		c.y = e.y;
		c.z = e.z + std::cos(r) * d;
		c.yaw = e.rot;
	} else if (angle == t.screens + 1) {
		const double ph = 9.0 * t.pscale;
		const double py = PresenterYOf(t);
		const double needH = ph * 0.55;
		c.x = t.px;
		c.y = py + ph * 0.2;
		c.z = t.pz + (needH / 2.0) / kTanHalf;
		c.yaw = 0.0;
	}
	return c;
}

} // namespace

/* the operator's correction of an angle's end point, in the camera's own axes: right, up, forward (closer),
 * and a turn */
Cam WithOffset(Cam c, const StudioCamOffset &o)
{
	const double r = c.yaw * kPi / 180.0;
	const V3 right{std::cos(r), 0.0, -std::sin(r)}, fwd{-std::sin(r), 0.0, -std::cos(r)};
	c.x += right.x * o.dx + fwd.x * o.dz;
	c.y += o.dy;
	c.z += right.z * o.dx + fwd.z * o.dz;
	c.yaw += o.yaw;
	return c;
}

bool IsZero(const StudioCamOffset &o) { return o.dx == 0 && o.dy == 0 && o.dz == 0 && o.yaw == 0; }
bool IsZero(const StudioObjOffset &o) { return o.dx == 0 && o.dy == 0 && o.dz == 0 && o.scale == 1.0 && o.rot == 0; }

/* the set as the operator moved it: screens and the presenter shifted, scaled, turned */
void ApplyObjects(Template &t, const StudioExtras &x)
{
	for (int i = 0; i < t.screens && i < kStudioMaxScreens; i++) {
		const StudioObjOffset &o = x.obj[i];
		t.s[i].x += o.dx;
		t.s[i].y += o.dy;
		t.s[i].z += o.dz;
		t.s[i].w *= o.scale;
		t.s[i].h *= o.scale;
		t.s[i].rot += o.rot;
	}
	const StudioObjOffset &p = x.obj[kStudioMaxScreens];
	t.px += p.dx;
	t.pz += p.dz;
	t.pdy += p.dy;
	t.pscale *= p.scale;
}

/* ---------------- the effect ---------------- */

namespace {

const char *kEffect = R"(
uniform float4x4 ViewProj;
uniform texture2d image;
uniform float3 ru;
uniform float3 rv;
uniform float3 rw;
uniform float sgn;
uniform float opacity;
uniform float4 color;
uniform float rscale;
uniform float rstrength;
uniform float rfade;
uniform float style;
uniform float4 bgadj; /* the background: brightness, saturation, hue turn (radians), - */
uniform float4 uvrect; /* the part of the picture a screen shows: offset, size (a screen of its own shape crops) */
uniform float2 canvas;

sampler_state def {
	Filter   = Linear;
	AddressU = Clamp;
	AddressV = Clamp;
};

struct VertIn {
	float4 pos : POSITION;
	float2 uv  : TEXCOORD0;
};

struct VertOut {
	float4 pos : POSITION;
	float2 pix : TEXCOORD0;
};

VertOut VSMain(VertIn v)
{
	VertOut o;
	o.pos = mul(float4(v.pos.xyz, 1.0), ViewProj);
	o.pix = v.uv * canvas; /* the sprite is a unit square scaled by the world matrix: its uv is the place */
	return o;
}

float3 MapAt(float2 p)
{
	float3 q = float3(p, 1.0);
	return float3(dot(ru, q), dot(rv, q), dot(rw, q));
}

float2 UVAt(float2 p)
{
	float3 m = MapAt(p);
	return m.xy / m.z;
}

float Cover(float2 p, float2 uv)
{
	float3 m = MapAt(p);
	float front = (m.z * sgn > 0.0) ? 1.0 : 0.0;
	float2 ux = UVAt(p + float2(1.0, 0.0));
	float2 uy = UVAt(p + float2(0.0, 1.0));
	float du = max(abs(ux.x - uv.x), abs(uy.x - uv.x)) + 0.000001;
	float dv = max(abs(ux.y - uv.y), abs(uy.y - uv.y)) + 0.000001;
	float e = min(min(uv.x, 1.0 - uv.x) / du, min(uv.y, 1.0 - uv.y) / dv);
	return saturate(e + 0.5) * front;
}

float4 PSQuad(VertOut v) : TARGET
{
	float2 uv = UVAt(v.pix);
	float c = Cover(v.pix, uv);
	return image.Sample(def, uvrect.xy + saturate(uv) * uvrect.zw) * (opacity * c);
}

float4 PSSolid(VertOut v) : TARGET
{
	float2 uv = UVAt(v.pix);
	return color * Cover(v.pix, uv);
}

float4 PSReflect(VertOut v) : TARGET
{
	float2 uv = UVAt(v.pix);
	float c = Cover(v.pix, uv);
	float k = rstrength * pow(saturate(1.0 - uv.y), rfade);
	float2 t = float2(saturate(uv.x), saturate(1.0 - uv.y * rscale));
	return image.Sample(def, t) * (k * c * opacity);
}

float3 Lin(float3 c)
{
	return pow(saturate(c), float3(2.2, 2.2, 2.2));
}

/* the background's own adjustment (sRGB-ish values): hue turned around the grey axis, saturation, brightness */
float3 Adj(float3 c)
{
	float y = dot(c, float3(0.299, 0.587, 0.114));
	float i = dot(c, float3(0.596, -0.274, -0.322));
	float q = dot(c, float3(0.211, -0.523, 0.312));
	float cs = cos(bgadj.z);
	float sn = sin(bgadj.z);
	float i2 = (i * cs - q * sn) * bgadj.y;
	float q2 = (i * sn + q * cs) * bgadj.y;
	float3 o = float3(y + 0.956 * i2 + 0.621 * q2, y - 0.272 * i2 - 0.647 * q2, y - 1.106 * i2 + 1.703 * q2);
	return max(o * bgadj.x, float3(0.0, 0.0, 0.0));
}

/* a photo set's picture (8-bit sRGB, straight alpha: the background or the desk) with the background's adjustment */
float4 PSPhoto(VertOut v) : TARGET
{
	float2 uv = UVAt(v.pix);
	float c = Cover(v.pix, uv);
	float4 t = image.Sample(def, saturate(uv));
	return float4(Lin(Adj(t.rgb)) * t.a, t.a) * (opacity * c);
}

float4 PSBackImg(VertOut v) : TARGET
{
	float2 uv = UVAt(v.pix);
	float c = Cover(v.pix, uv);
	float4 t = image.Sample(def, saturate(uv));
	float3 rgb = t.rgb / max(t.a, 0.0001);
	return float4(Adj(rgb) * t.a, t.a) * (opacity * c);
}

/* ---- the richer built-in sets (style 4 and up): news, sports, talk show, business, city, weather ----
 * uv: x 0..1 left to right, y 0..1 top to bottom; the wall meets the floor at y = HZ */
float Hash(float2 p)
{
	return frac(sin(dot(p, float2(127.1, 311.7))) * 43758.5453);
}

/* a soft rectangle: 1 inside [a, b], a soft edge of e */
float Box(float2 p, float2 a, float2 b, float e)
{
	float2 lo = smoothstep(a - e, a + e, p);
	float2 hi = 1.0 - smoothstep(b - e, b + e, p);
	return lo.x * lo.y * hi.x * hi.y;
}

/* the floor: dark glossy with the wall's light mirrored and a pool of light in the middle */
float3 Floor(float2 uv, float3 base, float3 glow, float3 wallCol)
{
	float t = (uv.y - 0.64) / 0.36;
	float dx = uv.x - 0.5;
	float3 col = lerp(base * 1.6, base * 0.5, t);
	col += wallCol * 0.22 * pow(saturate(1.0 - t), 3.0);                       /* the wall mirrored */
	col += glow * exp(-(dx * dx * 6.0 + (t - 0.30) * (t - 0.30) * 10.0)) * 0.35; /* the pool of light */
	return col;
}

/* a video wall of panels: a grid of tiles with thin seams, each a little different */
float3 VideoWall(float2 p, float2 cells, float3 a, float3 b)
{
	float2 q = p * cells;
	float2 id = floor(q);
	float2 f = frac(q);
	float seam = smoothstep(0.0, 0.04, f.x) * smoothstep(1.0, 0.96, f.x) * smoothstep(0.0, 0.05, f.y) * smoothstep(1.0, 0.95, f.y);
	float h = Hash(id);
	float3 col = lerp(a, b, saturate(p.y * 0.8 + h * 0.5));
	col *= 0.75 + 0.5 * h;
	return col * (0.25 + 0.75 * seam);
}

float3 LookNews(float2 uv, float breaking)
{
	float3 deep = lerp(float3(0.01, 0.03, 0.10), float3(0.10, 0.01, 0.02), breaking);
	float3 accent = lerp(float3(0.95, 0.15, 0.20), float3(1.00, 0.75, 0.20), breaking);
	float3 mainc = lerp(float3(0.10, 0.35, 0.90), float3(0.85, 0.08, 0.10), breaking);
	float hz = 0.64;
	if (uv.y >= hz)
		return Floor(uv, deep, mainc, mainc * 0.5);
	float3 col = lerp(deep, deep * 2.0, uv.y / hz);
	/* the big video wall in the middle: a globe of meridians and parallels on the panels */
	float2 wp = (uv - float2(0.22, 0.10)) / float2(0.56, 0.44);
	float inWall = Box(uv, float2(0.22, 0.10), float2(0.78, 0.54), 0.004);
	float3 wall = VideoWall(wp, float2(6.0, 3.0), mainc * 0.35, mainc * 0.9);
	float2 g = (wp - 0.5) * float2(1.8, 1.0);
	float r = length(g);
	float globe = smoothstep(0.42, 0.40, r);
	float lat = abs(frac(g.y * 7.0) - 0.5);
	float sl = clamp(g.x / max(sqrt(saturate(0.168 - g.y * g.y)), 0.02), -1.0, 1.0);
	float lon = abs(frac(asin(sl) * 1.9099 + 0.5) - 0.5); /* a meridian every 30° */
	float lines = globe * (smoothstep(0.06, 0.0, lat) + smoothstep(0.06, 0.0, lon)) * 0.6;
	wall += mainc * globe * 0.35 + float3(0.8, 0.9, 1.0) * lines;
	col = lerp(col, wall, inWall);
	/* side columns of light and the ribbon under the wall */
	float cols = Box(uv, float2(0.08, 0.05), float2(0.12, 0.62), 0.006) + Box(uv, float2(0.88, 0.05), float2(0.92, 0.62), 0.006);
	col += mainc * cols * 0.9;
	float ribbon = Box(uv, float2(0.0, 0.575), float2(1.0, 0.600), 0.003);
	col = lerp(col, accent, ribbon);
	col += accent * exp(-abs(uv.y - 0.5875) * 60.0) * 0.25;
	/* ceiling lights */
	float lights = smoothstep(0.02, 0.0, abs(uv.y - 0.03)) * step(0.5, frac(uv.x * 14.0));
	col += float3(1.0, 1.0, 1.0) * lights * 0.6;
	col += mainc * exp(-abs(uv.y - hz) * 90.0) * 0.5;
	return col;
}

float3 LookSports(float2 uv, float pitch)
{
	float3 deep = float3(0.01, 0.015, 0.03);
	float3 team = lerp(float3(1.00, 0.45, 0.05), float3(0.15, 0.85, 0.35), pitch);
	float hz = 0.64;
	if (uv.y >= hz) {
		if (pitch > 0.5) { /* the stadium's grass with mown stripes and the lines */
			float t = (uv.y - hz) / (1.0 - hz);
			float z = 1.0 / (t + 0.12);
			float dx = (uv.x - 0.5) * z;
			float stripe = step(0.5, frac(z * 1.3));
			float3 grass = lerp(float3(0.04, 0.16, 0.05), float3(0.06, 0.23, 0.07), stripe);
			float ln = smoothstep(0.02, 0.0, abs(t - 0.62)) * (1.0 - smoothstep(3.2, 3.25, abs(dx))) + smoothstep(0.03, 0.0, abs(abs(dx) - 3.2));
			float circle = smoothstep(0.05, 0.0, abs(length(float2(dx * 0.35, (t - 0.62) * 4.0)) - 0.55));
			grass += float3(0.55, 0.58, 0.55) * saturate(ln + circle);
			grass += float3(0.9, 0.95, 1.0) * exp(-((uv.x - 0.5) * (uv.x - 0.5) * 3.0)) * 0.08;
			return grass * (0.55 + 0.35 * t);
		}
		/* a polished court: boards and the centre circle */
		float t = (uv.y - hz) / (1.0 - hz);
		float z = 1.0 / (t + 0.1);
		float boards = 0.85 + 0.15 * step(0.5, frac((uv.x - 0.5) * z * 2.0));
		float3 wood = float3(0.42, 0.24, 0.10) * boards;
		float2 cp = float2((uv.x - 0.5) * z * 0.6, (t - 0.55) * 2.2);
		float circle = smoothstep(0.03, 0.0, abs(length(cp) - 0.35));
		wood = lerp(wood, team, circle * 0.8);
		wood += float3(1.0, 0.9, 0.8) * exp(-((uv.x - 0.5) * (uv.x - 0.5) * 5.0)) * 0.15 * t;
		return wood * (0.35 + 0.8 * t);
	}
	float y = uv.y / hz;
	float3 col = deep;
	/* the stands: rows of seats with the crowd as specks */
	float stands = smoothstep(0.25, 0.75, y);
	float rows = 0.5 + 0.5 * sin(uv.y * 260.0);
	float crowd = Hash(floor(uv * float2(320.0, 120.0)));
	col += float3(0.08, 0.08, 0.10) * stands * rows + float3(0.25, 0.22, 0.20) * stands * step(0.82, crowd) * 0.6;
	/* the floodlights: bright lamps on top and their beams */
	for (int i = 0; i < 4; i++) {
		float lx = 0.14 + 0.24 * i;
		float lamp = Box(uv, float2(lx - 0.045, 0.03), float2(lx + 0.045, 0.07), 0.004);
		col += float3(1.0, 1.0, 0.95) * lamp * 1.5;
		float beam = exp(-abs(uv.x - lx - (uv.y - 0.05) * (0.5 - lx) * 0.8) * 18.0) * saturate(1.0 - y) * 0.25;
		col += float3(0.9, 0.95, 1.0) * beam;
	}
	/* the LED ribbon round the arena with the team's colour */
	float ribbon = Box(uv, float2(0.0, 0.53), float2(1.0, 0.61), 0.003);
	float dash = 0.6 + 0.4 * step(0.5, frac(uv.x * 9.0));
	col = lerp(col, team * dash, ribbon);
	col += team * exp(-abs(uv.y - 0.57) * 30.0) * 0.25;
	return col;
}

float3 LookTalk(float2 uv)
{
	float hz = 0.64;
	float3 warm = float3(1.0, 0.62, 0.32);
	if (uv.y >= hz)
		return Floor(uv, float3(0.06, 0.035, 0.025), warm, float3(0.35, 0.20, 0.10));
	float y = uv.y / hz;
	/* wooden slats */
	float slat = frac(uv.x * 40.0);
	float3 wood = lerp(float3(0.20, 0.10, 0.05), float3(0.32, 0.18, 0.09), Hash(float2(floor(uv.x * 40.0), 1.0)));
	wood *= 0.55 + 0.45 * smoothstep(0.0, 0.15, slat) * smoothstep(1.0, 0.85, slat);
	float3 col = wood * (0.5 + 0.6 * y);
	/* a window of city bokeh in the middle */
	float win = Box(uv, float2(0.30, 0.12), float2(0.70, 0.50), 0.004);
	float3 bok = float3(0.04, 0.03, 0.06);
	for (int i = 0; i < 14; i++) {
		float2 c = float2(0.32 + 0.36 * Hash(float2(i, 3.0)), 0.14 + 0.34 * Hash(float2(i, 7.0)));
		float r = 0.015 + 0.03 * Hash(float2(i, 11.0));
		float3 tint = lerp(warm, float3(0.5, 0.7, 1.0), Hash(float2(i, 13.0)));
		bok += tint * smoothstep(r, r * 0.6, length((uv - c) * float2(1.78, 1.0))) * 0.5;
	}
	col = lerp(col, bok, win);
	col += warm * smoothstep(0.012, 0.0, abs(uv.y - 0.11)) * Box(uv, float2(0.3, 0.0), float2(0.7, 1.0), 0.004) * 0.8; /* the cove light */
	col += warm * exp(-abs(uv.y - hz) * 80.0) * 0.35;
	return col;
}

float3 LookBusiness(float2 uv)
{
	float hz = 0.64;
	float3 cyan = float3(0.15, 0.85, 1.0);
	if (uv.y >= hz) {
		float3 f = Floor(uv, float3(0.02, 0.05, 0.07), cyan, cyan * 0.3);
		float t = (uv.y - hz) / (1.0 - hz);
		float z = 1.0 / (t + 0.08);
		float grid = smoothstep(0.96, 1.0, frac((uv.x - 0.5) * z * 2.0)) + smoothstep(0.95, 1.0, frac(z * 0.8));
		return f + cyan * saturate(grid) * 0.18 * t;
	}
	float y = uv.y / hz;
	float3 col = lerp(float3(0.01, 0.03, 0.05), float3(0.03, 0.10, 0.14), y);
	/* a hexagon pattern */
	float2 p = uv * float2(30.0, 17.0);
	float2 r = float2(1.0, 1.732);
	float2 a = fmod(p, r) - r * 0.5;
	float2 b = fmod(p - r * 0.5, r) - r * 0.5;
	float2 gv = dot(a, a) < dot(b, b) ? a : b;
	float hx = max(abs(gv.x), dot(abs(gv), normalize(float2(1.0, 1.732))));
	float edge = smoothstep(0.46, 0.5, hx);
	col += cyan * edge * 0.18 * (0.4 + 0.6 * Hash(floor(p)));
	/* the chart panels */
	float pan = Box(uv, float2(0.06, 0.15), float2(0.30, 0.50), 0.004) + Box(uv, float2(0.70, 0.15), float2(0.94, 0.50), 0.004);
	float bars = step(frac(uv.x * 40.0), 0.6) * step(1.0 - Hash(float2(floor(uv.x * 40.0), 2.0)) * 0.3 - 0.15, 1.0 - (uv.y - 0.15) / 0.35);
	col = lerp(col, float3(0.02, 0.06, 0.09) + cyan * bars * 0.45, pan * 0.9);
	col += cyan * exp(-abs(uv.y - hz) * 100.0) * 0.6;
	return col;
}

float3 LookCity(float2 uv)
{
	float hz = 0.64;
	float3 sky = lerp(float3(0.06, 0.05, 0.20), float3(0.75, 0.30, 0.45), pow(saturate(uv.y / hz), 1.6));
	if (uv.y >= hz)
		return Floor(uv, float3(0.02, 0.02, 0.05), float3(0.6, 0.4, 1.0), float3(0.3, 0.2, 0.4));
	float3 col = sky;
	/* the skyline: buildings of random heights, lit windows */
	/* two rows of buildings: far ones hazy, near ones with lit windows */
	float fx = floor(uv.x * 60.0);
	float ftop = hz - (0.10 + 0.22 * Hash(float2(fx, 9.0)));
	if (uv.y > ftop)
		col = lerp(col, float3(0.10, 0.07, 0.20), 0.8);
	float bx = floor(uv.x * 24.0);
	float h = 0.12 + 0.30 * Hash(float2(bx, 5.0));
	float top = hz - h;
	if (uv.y > top) {
		float2 w = frac(float2(uv.x * 24.0 * 5.0, uv.y * 55.0));
		float lit = step(0.5, Hash(floor(float2(uv.x * 120.0, uv.y * 55.0))));
		float win = step(0.25, w.x) * step(w.x, 0.75) * step(0.25, w.y) * step(w.y, 0.7);
		float3 warm = lerp(float3(1.0, 0.78, 0.40), float3(0.6, 0.8, 1.0), Hash(float2(bx, 17.0)));
		col = float3(0.025, 0.025, 0.05) + warm * win * lit * 0.9;
	}
	/* the studio's glass frame in front */
	float frame = smoothstep(0.492, 0.498, abs(frac(uv.x * 5.0) - 0.5)) + smoothstep(0.006, 0.0, abs(uv.y - 0.06));
	col = lerp(col, float3(0.02, 0.02, 0.03), saturate(frame));
	col += float3(0.7, 0.4, 1.0) * exp(-abs(uv.y - hz) * 80.0) * 0.4;
	return col;
}

float3 LookWeather(float2 uv)
{
	float hz = 0.64;
	if (uv.y >= hz)
		return Floor(uv, float3(0.22, 0.27, 0.34), float3(0.8, 0.9, 1.0), float3(0.4, 0.55, 0.75));
	float y = uv.y / hz;
	float3 col = lerp(float3(0.22, 0.48, 0.85), float3(0.62, 0.80, 0.96), y);
	/* soft clouds */
	float cl = 0.0;
	for (int i = 0; i < 6; i++) {
		float2 c = float2(Hash(float2(i, 21.0)), 0.10 + 0.30 * Hash(float2(i, 23.0)));
		cl += exp(-dot((uv - c) * float2(3.0, 9.0), (uv - c) * float2(3.0, 9.0)));
	}
	col = lerp(col, float3(1.0, 1.0, 1.0), saturate(cl) * 0.75);
	/* a light desk wall with a sun-yellow line and slim vertical seams */
	float pan = Box(uv, float2(0.0, 0.50), float2(1.0, 0.64), 0.003);
	float seams = 0.85 + 0.15 * smoothstep(0.0, 0.01, abs(frac(uv.x * 8.0) - 0.5) - 0.49);
	col = lerp(col, float3(0.80, 0.86, 0.93) * seams, pan * 0.9);
	col += float3(1.0, 0.80, 0.20) * smoothstep(0.005, 0.0, abs(uv.y - 0.50)) * 0.8;
	return col;
}

float3 LookMore(float2 uv, float st)
{
	if (st < 4.5)
		return LookNews(uv, 0.0);
	if (st < 5.5)
		return LookNews(uv, 1.0);
	if (st < 6.5)
		return LookSports(uv, 0.0);
	if (st < 7.5)
		return LookSports(uv, 1.0);
	if (st < 8.5)
		return LookTalk(uv);
	if (st < 9.5)
		return LookBusiness(uv);
	if (st < 10.5)
		return LookCity(uv);
	return LookWeather(uv);
}

float4 PSBack(VertOut v) : TARGET
{
	float2 uv = UVAt(v.pix);
	float c = Cover(v.pix, uv);
	if (style > 3.5) /* the richer sets */
		return float4(Lin(Adj(LookMore(uv, style))) * c, c);
	float3 top = float3(0.02, 0.04, 0.10);
	float3 wall = float3(0.07, 0.17, 0.38);
	float3 floorc = float3(0.02, 0.05, 0.12);
	float3 glow = float3(0.30, 0.60, 1.00);
	if (style > 0.5 && style < 1.5) {
		top = float3(0.03, 0.03, 0.035);
		wall = float3(0.13, 0.13, 0.15);
		floorc = float3(0.04, 0.04, 0.045);
		glow = float3(0.75, 0.78, 0.85);
	} else if (style > 1.5 && style < 2.5) {
		top = float3(0.07, 0.03, 0.02);
		wall = float3(0.36, 0.17, 0.08);
		floorc = float3(0.10, 0.05, 0.03);
		glow = float3(1.00, 0.62, 0.30);
	} else if (style > 2.5) {
		top = float3(0.03, 0.01, 0.06);
		wall = float3(0.16, 0.04, 0.26);
		floorc = float3(0.03, 0.01, 0.06);
		glow = float3(0.95, 0.25, 1.00);
	}
	float hz = 0.64;
	float3 col;
	if (uv.y < hz) {
		float t = uv.y / hz;
		col = lerp(top, wall, t * t);
		float beams = pow(abs(sin(uv.x * 3.14159 * 7.0)), 30.0) * (1.0 - t);
		col += glow * beams * 0.12;
	} else {
		float t = (uv.y - hz) / (1.0 - hz);
		col = lerp(wall * 0.45, floorc, t);
		float dx = uv.x - 0.5;
		float dz = t - 0.35;
		col += glow * exp(-(dx * dx * 8.0 + dz * dz * 14.0)) * 0.30;
		if (style > 2.5) {
			float z = 1.0 / (t + 0.08);
			float gx = frac(dx * z * 3.0);
			float gz = frac(z * 1.2);
			float lx = max(smoothstep(0.94, 1.0, gx), 1.0 - smoothstep(0.0, 0.06, gx));
			float lz = smoothstep(0.92, 1.0, gz);
			col += glow * max(lx, lz) * 0.45 * t;
		}
	}
	col += glow * exp(-abs(uv.y - hz) * 120.0) * 0.45;
	return float4(Lin(Adj(col)) * c, c);
}

technique Quad
{
	pass
	{
		vertex_shader = VSMain(v);
		pixel_shader  = PSQuad(v);
	}
}

technique Solid
{
	pass
	{
		vertex_shader = VSMain(v);
		pixel_shader  = PSSolid(v);
	}
}

technique Reflect
{
	pass
	{
		vertex_shader = VSMain(v);
		pixel_shader  = PSReflect(v);
	}
}

technique Photo
{
	pass
	{
		vertex_shader = VSMain(v);
		pixel_shader  = PSPhoto(v);
	}
}

technique BackImg
{
	pass
	{
		vertex_shader = VSMain(v);
		pixel_shader  = PSBackImg(v);
	}
}

technique Back
{
	pass
	{
		vertex_shader = VSMain(v);
		pixel_shader  = PSBack(v);
	}
}
)";

/* the map of canvas pixels to (u, v) of a plane, as three rows over (px, py, 1) and the front side's sign */
struct PixMap {
	V3 ru, rv, rw;
	double sgn = 1.0;
	bool front = false;
};

PixMap MapOf(const Cam &c, const Plane &p, uint32_t w, uint32_t h)
{
	PixMap m;
	V3 r, u, f;
	Axes(c, r, u, f);
	const double F = (h / 2.0) / kTanHalf, cx = w / 2.0, cy = h / 2.0;
	const V3 P{c.x, c.y, c.z};
	const V3 Q = p.c0 - P;
	const double nq = Dot(p.n, Q);
	m.front = nq < -1e-6; /* the camera on the side the plane faces */
	m.sgn = nq < 0 ? -1.0 : 1.0;
	const V3 U = (p.a * nq - p.n * Dot(Q, p.a)) * (1.0 / p.w);
	const V3 Vv = (p.b * nq - p.n * Dot(Q, p.b)) * (1.0 / p.h);
	/* D = M (px, py, 1): columns r / F, -up / F, f - r cx / F + up cy / F;  row = M^T X */
	auto row = [&](V3 X) {
		const double xr = Dot(r, X) / F, xu = Dot(u, X) / F;
		return V3{xr, -xu, Dot(f, X) - xr * cx + xu * cy};
	};
	m.ru = row(U);
	m.rv = row(Vv);
	m.rw = row(p.n);
	return m;
}

void SetV3(gs_effect_t *e, const char *name, V3 v)
{
	vec3 x;
	vec3_set(&x, (float)v.x, (float)v.y, (float)v.z);
	gs_effect_set_vec3(gs_effect_get_param_by_name(e, name), &x);
}

void SetF(gs_effect_t *e, const char *name, double v)
{
	gs_effect_set_float(gs_effect_get_param_by_name(e, name), (float)v);
}

} // namespace

struct StudioState {
	std::mutex m;
	int tmpl = 1, look = 0;
	bool reflect = true;
	bool flat = false;
	bool seenFlat = false;
	StudioExtras extras;       /* the operator's corrections (under m) */
	uint64_t extrasSeq = 0, seenExtras = 0;
	/* what was drawn last (the editor's gizmos): the camera, the set, the canvas */
	std::mutex lastM;
	Cam lastCam;
	Template lastT{};
	uint32_t lastW = 0, lastH = 0;
	bool lastDeskOk = false; /* a photo set's desk was drawn: where (world units) */
	double lastDesk[4] = {}; /* x, y, w, h */
	double lastDeskZ = 0.0;
	std::atomic<int> target{0};
	std::atomic<uint32_t> ms{0};
	std::atomic<uint64_t> seq{0};
	uint64_t seenSeq = 0;
	int seenTmpl = -1;
	uint32_t seenW = 0, seenH = 0;
	Cam from, to;
	uint64_t t0 = 0, dur = 0;
	double pull = 0.0;
	std::atomic<bool> moving{false};
	gs_effect_t *fx = nullptr;
	bool fxFailed = false;
	gs_texrender_t *tex[kMaxLayers] = {};
	/* the photo set's pictures (graphics thread) */
	int photoLoaded = -1;
	gs_texture_t *photoBg = nullptr, *photoDesk = nullptr;
	gpu::Meter meter{"studio:"}; /* «Аналитика»: what it costs the video card */
};

/* ---------------- templates ---------------- */

int StudioTemplateCount() { return TemplateCount(); }

const char *StudioTemplateId(int t) { return t >= 0 && t < TemplateCount() ? TemplateAt(t).id : ""; }

const char *StudioTemplateName(int t) { return t >= 0 && t < TemplateCount() ? TemplateAt(t).name : ""; }

int StudioTemplateIndex(const std::string &id)
{
	for (int t = 0; t < TemplateCount(); t++)
		if (id == TemplateAt(t).id)
			return t;
	return -1;
}

bool StudioIsPhotoSet(int t) { return t >= 0 && t < TemplateCount() && TemplateAt(t).photo >= 0; }

std::string StudioUserSetsDir()
{
#ifdef _WIN32
	if (const char *la = std::getenv("LOCALAPPDATA"); la && *la)
		return std::string(la) + "/MyOBS/studio-sets/";
#endif
	if (const char *e = std::getenv("MYOBS_USER_STUDIO_SETS"); e && *e)
		return std::string(e) + "/";
	return std::string();
}

int StudioReloadSets()
{
	std::lock_guard<std::mutex> lock(g_tm);
	EnsureTemplates();
	return ScanSets();
}

int StudioScreens(int t) { return t >= 0 && t < TemplateCount() ? TemplateAt(t).screens : 0; }

int StudioAngleCount(int t) { return t >= 0 && t < TemplateCount() ? TemplateAt(t).screens + 2 : 0; }

std::string StudioAngleName(int t, int angle)
{
	if (angle == 0)
		return "Wide";
	if (angle >= 1 && angle <= StudioScreens(t))
		return "Screen " + std::to_string(angle);
	if (angle == StudioScreens(t) + 1)
		return "Presenter";
	return "";
}

const char *StudioLookName(int look) { return look >= 0 && look < kStudioLooks ? kLookNames[look] : ""; }

std::string StudioSlotRole(int t, int slot)
{
	if (slot == kStudioBgSlot)
		return "Background";
	if (slot >= kStudioScreenSlot && slot < kStudioScreenSlot + kStudioMaxScreens)
		return slot - kStudioScreenSlot < StudioScreens(t) ? "Screen " + std::to_string(slot - kStudioScreenSlot + 1) : "";
	if (slot == kStudioPresenterSlot)
		return "Presenter";
	if (slot == kStudioDeskSlot)
		return "Desk";
	if (slot >= kStudioOverlaySlot && slot < kMaxLayers)
		return "Graphics";
	return "";
}

int StudioSlotObject(int t, int slot)
{
	if (slot >= kStudioScreenSlot && slot < kStudioScreenSlot + kStudioMaxScreens)
		return slot - kStudioScreenSlot < StudioScreens(t) ? slot - kStudioScreenSlot : -1;
	if (slot == kStudioPresenterSlot)
		return kStudioMaxScreens;
	if (slot == kStudioDeskSlot)
		return kStudioDeskObj;
	return -1;
}

uint32_t StudioSpeedMs(StudioSpeed s)
{
	switch (s) {
	case StudioSpeed::Cut:
		return 0;
	case StudioSpeed::Fast:
		return 600;
	case StudioSpeed::Slow:
		return 2600;
	default:
		return 1300;
	}
}

bool StudioSpeedFromName(const std::string &n, StudioSpeed &out)
{
	if (n == "cut" || n == "c")
		out = StudioSpeed::Cut;
	else if (n == "fast" || n == "f")
		out = StudioSpeed::Fast;
	else if (n == "medium" || n == "m")
		out = StudioSpeed::Medium;
	else if (n == "slow" || n == "s")
		out = StudioSpeed::Slow;
	else
		return false;
	return true;
}

int StudioAngleFromText(int t, const std::string &raw, int current)
{
	const int n = StudioAngleCount(t);
	if (n <= 0)
		return -1;
	std::string x;
	for (char ch : raw)
		x += (char)std::tolower((unsigned char)ch);
	if (x == "wide" || x == "w" || x == "0" || x == "all")
		return 0;
	if (x == "presenter" || x == "p" || x == "host")
		return n - 1;
	if (x == "next")
		return (std::max(0, current) + 1) % n;
	if (x == "prev")
		return (std::max(0, current) + n - 1) % n;
	if (x.rfind("screen", 0) == 0)
		x = x.substr(6);
	char *end = nullptr;
	const long v = std::strtol(x.c_str(), &end, 10);
	if (!x.empty() && end && !*end && v >= 0 && v < n)
		return (int)v;
	return -1;
}

bool StudioProject(int tmpl, int angle, double x, double y, double z, uint32_t w, uint32_t h, double &px, double &py)
{
	if (tmpl < 0 || tmpl >= TemplateCount())
		return false;
	return Project(CamFor(TemplateAt(tmpl), angle, w, h), V3{x, y, z}, w, h, px, py);
}

bool StudioScreenCentre(int tmpl, int screen, double &x, double &y, double &z)
{
	if (tmpl < 0 || tmpl >= TemplateCount() || screen < 1 || screen > TemplateAt(tmpl).screens)
		return false;
	const Elem &e = TemplateAt(tmpl).s[screen - 1];
	x = e.x;
	y = e.y;
	z = e.z;
	return true;
}

/* ---------------- state ---------------- */

StudioState *StudioCreate() { return new StudioState(); }

void StudioDestroy(StudioState *s)
{
	if (!s)
		return;
	if (s->fx)
		gs_effect_destroy(s->fx);
	for (gs_texrender_t *t : s->tex)
		if (t)
			gs_texrender_destroy(t);
	if (s->photoBg)
		gs_texture_destroy(s->photoBg);
	if (s->photoDesk)
		gs_texture_destroy(s->photoDesk);
	delete s;
}

void StudioSetLook(StudioState *s, int tmpl, int look, bool reflections, bool flat)
{
	if (!s)
		return;
	std::lock_guard<std::mutex> lock(s->m);
	s->tmpl = std::clamp(tmpl, 0, TemplateCount() - 1);
	s->look = std::clamp(look, 0, kStudioLooks - 1);
	s->reflect = reflections;
	s->flat = flat;
	if (s->target.load() >= StudioAngleCount(s->tmpl))
		s->target = 0;
}

void StudioSetExtras(StudioState *s, const StudioExtras &x)
{
	if (!s)
		return;
	std::lock_guard<std::mutex> lock(s->m);
	s->extras = x;
	s->extras.reflStrength = std::clamp(x.reflStrength, 0.0, 1.0);
	s->extras.reflLength = std::clamp(x.reflLength, 0.05, 1.0);
	s->extras.reflGap = std::clamp(x.reflGap, -2.0, 4.0);
	s->extras.reflFade = std::clamp(x.reflFade, 0.3, 6.0);
	s->extrasSeq++;
}

bool StudioLastView(StudioState *s, StudioView &v)
{
	if (!s)
		return false;
	std::lock_guard<std::mutex> lock(s->lastM);
	if (!s->lastW || !s->lastH)
		return false;
	v.w = s->lastW;
	v.h = s->lastH;
	v.objects.clear();
	const double asp = Aspect(s->lastW, s->lastH);
	for (int i = 0; i < s->lastT.screens; i++) {
		const Elem &e = s->lastT.s[i];
		v.objects.push_back({i, e.x, e.y, e.z, e.w, ElemH(e, asp), e.rot});
	}
	v.objects.push_back({kStudioMaxScreens, s->lastT.px, PresenterYOf(s->lastT), s->lastT.pz, 9.0 * asp * s->lastT.pscale,
			     9.0 * s->lastT.pscale, 0.0});
	if (s->lastDeskOk)
		v.objects.push_back({kStudioDeskObj, s->lastDesk[0], s->lastDesk[1], s->lastDeskZ, s->lastDesk[2], s->lastDesk[3], 0.0});
	v.cam[0] = s->lastCam.x;
	v.cam[1] = s->lastCam.y;
	v.cam[2] = s->lastCam.z;
	v.cam[3] = s->lastCam.yaw;
	return true;
}

bool StudioViewProject(const StudioView &v, double x, double y, double z, double &px, double &py)
{
	Cam c;
	c.x = v.cam[0];
	c.y = v.cam[1];
	c.z = v.cam[2];
	c.yaw = v.cam[3];
	return Project(c, V3{x, y, z}, v.w, v.h, px, py);
}

void StudioSetAngle(StudioState *s, int angle, uint32_t ms)
{
	if (!s)
		return;
	int tmpl;
	{
		std::lock_guard<std::mutex> lock(s->m);
		tmpl = s->tmpl;
	}
	if (angle < 0 || angle >= StudioAngleCount(tmpl))
		return;
	s->ms = ms;
	s->target = angle;
	s->seq++;
}

int StudioTargetAngle(const StudioState *s) { return s ? s->target.load() : 0; }

bool StudioMoving(const StudioState *s) { return s && s->moving.load(); }

/* ---------------- render ---------------- */

namespace {

double Ease(double t)
{
	t = std::clamp(t, 0.0, 1.0);
	return t < 0.5 ? 4.0 * t * t * t : 1.0 - std::pow(-2.0 * t + 2.0, 3.0) / 2.0;
}

Cam CamNow(StudioState *s, uint64_t now)
{
	if (!s->dur || now >= s->t0 + s->dur) {
		s->moving = false;
		return s->to;
	}
	const double k = Ease((double)(now - s->t0) / (double)s->dur);
	Cam c;
	c.x = s->from.x + (s->to.x - s->from.x) * k;
	c.y = s->from.y + (s->to.y - s->from.y) * k;
	c.z = s->from.z + (s->to.z - s->from.z) * k + std::sin(kPi * k) * s->pull;
	c.yaw = s->from.yaw + (s->to.yaw - s->from.yaw) * k;
	s->moving = true;
	return c;
}

struct Item {
	int slot = -1;
	obs_sceneitem_t *item = nullptr; /* referenced */
	obs_source_t *src = nullptr;
};

/* a layer's picture into its texture, at the size it is seen (no shimmer when small, less work) */
gs_texture_t *LayerTexture(StudioState *s, const Item &it, uint32_t tw, uint32_t th)
{
	const uint32_t sw = obs_source_get_width(it.src), sh = obs_source_get_height(it.src);
	if (!sw || !sh || !tw || !th)
		return nullptr;
	gs_texrender_t *&tr = s->tex[it.slot];
	if (!tr)
		tr = gs_texrender_create(GS_RGBA16F, GS_ZS_NONE);
	gs_texrender_reset(tr);
	if (!gs_texrender_begin_with_color_space(tr, tw, th, GS_CS_SRGB_16F))
		return nullptr;
	vec4 clear;
	vec4_zero(&clear);
	gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
	gs_ortho(0.0f, (float)sw, 0.0f, (float)sh, -100.0f, 100.0f);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	obs_source_video_render(it.src);
	gs_blend_state_pop();
	gs_texrender_end(tr);
	return gs_texrender_get_texture(tr);
}

/* how wide a plane is on the canvas (the canvas width when it is partly behind the camera) */
double SeenWidth(const Cam &c, const Plane &p, uint32_t w, uint32_t h)
{
	double minx = 1e18, maxx = -1e18;
	const V3 corners[4] = {p.c0, p.c0 + p.a * p.w, p.c0 + p.b * p.h, p.c0 + p.a * p.w + p.b * p.h};
	for (const V3 &q : corners) {
		double px, py;
		if (!Project(c, q, w, h, px, py))
			return w;
		minx = std::min(minx, px);
		maxx = std::max(maxx, px);
	}
	return maxx - minx;
}

/* the background's adjustment of this frame (graphics thread): every draw sets it again, as the technique's
 * end resets every parameter of the effect */
vec4 g_bgadj; /* set by StudioRender before any draw */

void Draw(gs_effect_t *fx, const char *tech, const PixMap &m, uint32_t w, uint32_t h, const vec4 *uvRect = nullptr)
{
	vec4 full;
	vec4_set(&full, 0.0f, 0.0f, 1.0f, 1.0f);
	gs_effect_set_vec4(gs_effect_get_param_by_name(fx, "uvrect"), uvRect ? uvRect : &full);
	gs_effect_set_vec4(gs_effect_get_param_by_name(fx, "bgadj"), &g_bgadj);
	SetV3(fx, "ru", m.ru);
	SetV3(fx, "rv", m.rv);
	SetV3(fx, "rw", m.rw);
	SetF(fx, "sgn", m.sgn);
	vec2 cv;
	vec2_set(&cv, (float)w, (float)h);
	gs_effect_set_vec2(gs_effect_get_param_by_name(fx, "canvas"), &cv);
	while (gs_effect_loop(fx, tech))
		gs_draw_sprite(nullptr, 0, w, h);
}

} // namespace

void StudioSetName(StudioState *s, const std::string &inputName)
{
	if (s)
		s->meter.SetName("studio:" + inputName);
}

static void StudioRenderInner(StudioState *s, obs_scene_t *layers, gs_texrender_t *target, uint32_t w, uint32_t h);

void StudioRender(StudioState *s, obs_scene_t *layers, gs_texrender_t *target, uint32_t w, uint32_t h)
{
	if (!s || !target || !w || !h)
		return;
	s->meter.Begin();
	StudioRenderInner(s, layers, target, w, h);
	s->meter.End();
}

static void StudioRenderInner(StudioState *s, obs_scene_t *layers, gs_texrender_t *target, uint32_t w, uint32_t h)
{
	if (!s->fx && !s->fxFailed) {
		char *err = nullptr;
		s->fx = gs_effect_create(kEffect, "myobs-studio", &err);
		if (!s->fx) {
			s->fxFailed = true;
			blog(LOG_ERROR, "[MyOBS studio] effect: %s", err ? err : "?");
		}
		bfree(err);
	}
	int tmplIndex, look;
	bool reflect, flat;
	StudioExtras ex;
	uint64_t exSeq;
	{
		std::lock_guard<std::mutex> lock(s->m);
		tmplIndex = s->tmpl;
		look = s->look;
		reflect = s->reflect;
		flat = s->flat;
		ex = s->extras;
		exSeq = s->extrasSeq;
	}
	Template t = TemplateAt(tmplIndex);
	PhotoSet photoSet;
	const PhotoSet *photo = t.photo >= 0 && PhotoAt(t.photo, photoSet) ? &photoSet : nullptr;
	if ((photo ? t.photo : -1) != s->photoLoaded) { /* another photo set: its pictures (once, a moment) */
		if (s->photoBg)
			gs_texture_destroy(s->photoBg);
		if (s->photoDesk)
			gs_texture_destroy(s->photoDesk);
		s->photoBg = s->photoDesk = nullptr;
		s->photoLoaded = photo ? t.photo : -1;
		if (photo) {
			s->photoBg = gs_texture_create_from_file((photo->dir + photo->background).c_str());
			if (!photo->desk.empty())
				s->photoDesk = gs_texture_create_from_file((photo->dir + photo->desk).c_str());
			if (!s->photoBg)
				blog(LOG_WARNING, "[MyOBS studio] photo set %s: no picture %s", photo->id.c_str(), photo->background.c_str());
		}
	}
	if (flat) /* straight screens: facing the camera */
		for (Elem &e : t.s)
			e.rot = 0.0;
	ApplyObjects(t, ex);
	auto camFor = [&](int angle) {
		const int a = std::clamp(angle, 0, kStudioMaxAngles - 1);
		return WithOffset(CamFor(t, angle, w, h), ex.cam[a]);
	};
	if (exSeq != s->seenExtras) { /* corrected while standing: the camera goes straight to the new point */
		s->seenExtras = exSeq;
		if (!s->moving.load())
			s->seenTmpl = -1;
	}
	if (s->seenFlat != flat) { /* the screens turned: the camera jumps to its angle's new place */
		s->seenFlat = flat;
		s->seenTmpl = -1;
	}
	const uint64_t now = os_gettime_ns();
	/* the camera: a new angle starts a flight from where the camera is now; a new template or size jumps */
	if (s->seenTmpl != tmplIndex || s->seenW != w || s->seenH != h) {
		s->seenTmpl = tmplIndex;
		s->seenW = w;
		s->seenH = h;
		s->to = camFor(s->target.load());
		s->dur = 0;
		s->seenSeq = s->seq.load();
	}
	if (s->seq.load() != s->seenSeq) {
		s->seenSeq = s->seq.load();
		const Cam cur = CamNow(s, now);
		s->from = cur;
		s->to = camFor(s->target.load());
		s->t0 = now;
		s->dur = (uint64_t)s->ms.load() * 1000000ULL;
		/* between two screens: a short pull back, as a real camera would */
		const double dx = std::fabs(s->to.x - s->from.x);
		s->pull = (s->from.z < kCamZ - 0.5 && s->to.z < kCamZ - 0.5) ? std::min(4.0, dx * 0.35) : 0.0;
	}
	const Cam cam = CamNow(s, now);
	{
		std::lock_guard<std::mutex> lock(s->lastM);
		s->lastCam = cam;
		s->lastT = t;
		s->lastW = w;
		s->lastH = h;
	}

	/* the layers by slot */
	std::vector<Item> items;
	if (layers)
		obs_scene_enum_items(
			layers,
			[](obs_scene_t *, obs_sceneitem_t *it, void *p) {
				obs_data_t *ps = obs_sceneitem_get_private_settings(it);
				const int slot = ps && obs_data_has_user_value(ps, "myobs_slot") ? (int)obs_data_get_int(ps, "myobs_slot") : -1;
				obs_data_release(ps);
				if (slot >= 0 && slot < kMaxLayers) {
					obs_sceneitem_addref(it);
					static_cast<std::vector<Item> *>(p)->push_back({slot, it, obs_sceneitem_get_source(it)});
				}
				return true;
			},
			&items);
	auto find = [&](int slot) -> const Item * {
		for (const Item &i : items)
			if (i.slot == slot && i.src && LayerSourceAlpha(i.src) > 0.002f)
				return &i;
		return nullptr;
	};

	const double asp = Aspect(w, h);
	const double sh = 9.0; /* the presenter's and the background's frames keep the canvas' shape */
	const double sw = 9.0 * asp;

	/* textures first (each its own target), then the set */
	struct Pending {
		double depth;
		int kind; /* 0 screen, 1 presenter */
		int index;
	};
	gs_texture_t *texOf[kMaxLayers] = {};
	const Item *bg = find(kStudioBgSlot);
	if (bg)
		texOf[kStudioBgSlot] = LayerTexture(s, *bg, w, h);
	std::vector<Plane> screens(t.screens);
	for (int i = 0; i < t.screens; i++) {
		const Elem &e = t.s[i];
		screens[i] = PlaneOf(e.x, e.y, e.z, e.w, ElemH(e, asp), e.rot);
		if (const Item *it = find(kStudioScreenSlot + i)) {
			const double seen = std::clamp(SeenWidth(cam, screens[i], w, h), 64.0, (double)w);
			const uint32_t tw = (uint32_t)std::ceil(seen);
			const uint32_t th = std::max<uint32_t>(16, (uint32_t)std::ceil(seen * obs_source_get_height(it->src) /
										  std::max<uint32_t>(1, obs_source_get_width(it->src))));
			texOf[kStudioScreenSlot + i] = LayerTexture(s, *it, tw, th);
		}
	}
	const Item *pres = find(kStudioPresenterSlot);
	const Plane presPlane = PlaneOf(t.px, PresenterYOf(t), t.pz, sw * t.pscale, sh * t.pscale, 0.0);
	if (pres)
		texOf[kStudioPresenterSlot] = LayerTexture(s, *pres, w, h);
	/* the desk (layer 7): an input of the operator's, else a photo set's own desk; where it stands: the photo
	 * set's desk rectangle, else in front of the presenter at his waist; moved / sized / turned by obj[desk] */
	const Item *deskItem = find(kStudioDeskSlot);
	const bool ownDesk = !deskItem && photo && s->photoDesk && photo->deskW > 0 && photo->deskH > 0;
	double desk[4] = {}, deskZ = kDeskZ;
	bool deskOk = false;
	if (deskItem || ownDesk) {
		const StudioObjOffset &o = ex.obj[kStudioDeskObj];
		if (photo && photo->deskW > 0 && photo->deskH > 0) {
			const Elem de = PhotoElem(*photo, photo->deskX, photo->deskY, photo->deskW, photo->deskH, kDeskZ);
			desk[0] = de.x;
			desk[1] = de.y;
			desk[2] = de.w;
			desk[3] = de.h;
		} else {
			deskZ = t.pz + 0.3;
			desk[2] = sw * 0.55;
			desk[3] = desk[2] * 0.3;
			desk[0] = t.px;
			desk[1] = PresenterYOf(t) - sh * t.pscale * 0.5 + desk[3] * 0.5;
		}
		if (deskItem) { /* its own picture's shape, the same width */
			const uint32_t iw = obs_source_get_width(deskItem->src), ih = obs_source_get_height(deskItem->src);
			if (iw && ih) {
				const double hh = desk[2] * ih / iw, bottom = desk[1] - desk[3] / 2.0;
				desk[3] = hh;
				desk[1] = bottom + hh / 2.0;
			}
		}
		desk[0] += o.dx;
		desk[1] += o.dy;
		desk[2] *= o.scale;
		desk[3] *= o.scale;
		deskZ += o.dz;
		deskOk = ex.deskOn;
		if (deskItem && deskOk) {
			const Plane dp = PlaneOf(desk[0], desk[1], deskZ, desk[2], desk[3], o.rot);
			const double seen = std::clamp(SeenWidth(cam, dp, w, h), 64.0, (double)w);
			const uint32_t iw = std::max<uint32_t>(1, obs_source_get_width(deskItem->src));
			const uint32_t tw = (uint32_t)std::ceil(seen);
			const uint32_t th = std::max<uint32_t>(16, (uint32_t)std::ceil(seen * obs_source_get_height(deskItem->src) / iw));
			texOf[kStudioDeskSlot] = LayerTexture(s, *deskItem, tw, th);
		}
	}

	if (!gs_texrender_begin_with_color_space(target, w, h, GS_CS_SRGB_16F)) {
		for (Item &i : items)
			obs_sceneitem_release(i.item);
		return;
	}
	vec4 clear;
	vec4_set(&clear, 0.004f, 0.006f, 0.012f, 1.0f);
	gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
	gs_ortho(0.0f, (float)w, 0.0f, (float)h, -100.0f, 100.0f);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	gs_effect_t *fx = s->fx;
	/* arrived at a screen: its source itself, pixel for pixel - as if switched to it (the flight ended
	 * exactly on this picture, so the change is seamless) */
	const int at = s->target.load();
	/* (only when the operator did not move that angle's end point: then the camera ends where he put it) */
	const bool exact = at >= 1 && at <= t.screens && IsZero(ex.cam[at]) && t.s[at - 1].h <= 0.0;
	const Item *full = !s->moving.load() && exact ? find(kStudioScreenSlot + at - 1) : nullptr;
	if (full) {
		const uint32_t fw = obs_source_get_width(full->src), fh = obs_source_get_height(full->src);
		if (fw && fh) {
			gs_matrix_push();
			gs_ortho(0.0f, (float)fw, 0.0f, (float)fh, -100.0f, 100.0f);
			obs_source_video_render(full->src);
			gs_matrix_pop();
			gs_ortho(0.0f, (float)w, 0.0f, (float)h, -100.0f, 100.0f);
		} else {
			full = nullptr;
		}
	}
	if (fx && !full) {
		/* the background: far behind, a little larger than the wide shot */
		const double bz = -6.0, scale = (kCamZ - bz) / kCamZ * 1.12 * ex.bgZoom;
		const Plane back = PlaneOf(ex.bgX * sw * scale, ex.bgY * sh * scale, bz, sw * scale, sh * scale, 0.0);
		vec4_set(&g_bgadj, (float)ex.bgBright, (float)ex.bgSat, (float)(ex.bgHue * 3.14159265358979 / 180.0), 0.0f);
		if (photo) { /* the photo set's picture is the plane z = 0: exactly the wide shot */
			const Plane pb = PlaneOf(0.0, 0.0, 0.0, 9.0 * photo->imgW / photo->imgH, 9.0, 0.0);
			const PixMap pm = MapOf(cam, pb, w, h);
			SetF(fx, "opacity", 1.0);
			if (pm.front && texOf[kStudioBgSlot]) {
				gs_effect_set_texture(gs_effect_get_param_by_name(fx, "image"), texOf[kStudioBgSlot]);
				Draw(fx, "BackImg", pm, w, h);
			} else if (pm.front && s->photoBg) {
				gs_effect_set_texture(gs_effect_get_param_by_name(fx, "image"), s->photoBg);
				Draw(fx, "Photo", pm, w, h);
			}
		}
		const PixMap bm = MapOf(cam, back, w, h);
		if (bm.front && !photo) {
			SetF(fx, "opacity", 1.0);
			if (texOf[kStudioBgSlot]) {
				gs_effect_set_texture(gs_effect_get_param_by_name(fx, "image"), texOf[kStudioBgSlot]);
				Draw(fx, "BackImg", bm, w, h);
			} else {
				SetF(fx, "style", look);
				Draw(fx, "Back", bm, w, h);
			}
		}
		/* the screens and the presenter, back to front */
		V3 r, u, f;
		Axes(cam, r, u, f);
		const V3 P{cam.x, cam.y, cam.z};
		std::vector<Pending> order;
		for (int i = 0; i < t.screens; i++)
			order.push_back({Dot(V3{t.s[i].x, t.s[i].y, t.s[i].z} - P, f), 0, i});
		if (pres)
			order.push_back({Dot(V3{t.px, PresenterYOf(t), t.pz} - P, f), 1, 0});
		std::sort(order.begin(), order.end(), [](const Pending &a, const Pending &b) { return a.depth > b.depth; });
		/* the floor for the reflections: just under the lowest screens */
		double lowest = 1e9;
		for (int i = 0; i < t.screens; i++)
			lowest = std::min(lowest, t.s[i].y - t.s[i].w / asp / 2.0);
		const double floorY = lowest - 0.18;
		for (const Pending &o : order) {
			if (o.kind == 1) {
				const PixMap pm = MapOf(cam, presPlane, w, h);
				if (pm.front && texOf[kStudioPresenterSlot]) {
					SetF(fx, "opacity", 1.0);
					gs_effect_set_texture(gs_effect_get_param_by_name(fx, "image"), texOf[kStudioPresenterSlot]);
					Draw(fx, "Quad", pm, w, h);
				}
				continue;
			}
			const Elem &e = t.s[o.index];
			const Plane &p = screens[o.index];
			const Item *it = find(kStudioScreenSlot + o.index);
			gs_texture_t *tex = texOf[kStudioScreenSlot + o.index];
			const double alpha = it ? LayerSourceAlpha(it->src) : 0.0;
			const double eh = ElemH(e, asp), bottom = e.y - eh / 2.0;
			if (photo) { /* a screen painted in the picture: the input over it (cropped to its shape), else the picture */
				const PixMap sm = MapOf(cam, p, w, h);
				if (sm.front && tex && it) {
					const double sa = (double)obs_source_get_width(it->src) / std::max<uint32_t>(1, obs_source_get_height(it->src));
					const double ea = e.w / eh;
					vec4 r4;
					if (sa > ea)
						vec4_set(&r4, (float)((1.0 - ea / sa) / 2.0), 0.0f, (float)(ea / sa), 1.0f);
					else
						vec4_set(&r4, 0.0f, (float)((1.0 - sa / ea) / 2.0), 1.0f, (float)(sa / ea));
					SetF(fx, "opacity", 1.0);
					gs_effect_set_texture(gs_effect_get_param_by_name(fx, "image"), tex);
					Draw(fx, "Quad", sm, w, h, &r4);
				}
				continue;
			}
			/* the reflection: the screen mirrored in the floor (only the screens standing on it) */
			if (reflect && tex && bottom - floorY < 0.6 && ex.reflStrength > 0.0) {
				const double gap = std::max(0.0, 2.0 * (bottom - floorY) + ex.reflGap);
				const double rh = eh * ex.reflLength;
				const Plane rp = PlaneOf(e.x, bottom - gap - rh / 2.0, e.z, e.w, rh, e.rot);
				const PixMap rm = MapOf(cam, rp, w, h);
				if (rm.front) {
					SetF(fx, "opacity", 1.0);
					SetF(fx, "rscale", ex.reflLength);
					SetF(fx, "rstrength", ex.reflStrength);
					SetF(fx, "rfade", ex.reflFade);
					gs_effect_set_texture(gs_effect_get_param_by_name(fx, "image"), tex);
					Draw(fx, "Reflect", rm, w, h);
				}
			}
			/* the bezel (and the dark glass of an empty screen) */
			const double bz = e.w * 0.014;
			const Plane frame = PlaneOf(e.x, e.y, e.z, e.w + 2.0 * bz, eh + 2.0 * bz, e.rot);
			const PixMap fm = MapOf(cam, frame, w, h);
			if (fm.front) {
				vec4 c;
				const float k = it ? (float)alpha : 1.0f;
				vec4_set(&c, 0.006f * k, 0.006f * k, 0.008f * k, k);
				gs_effect_set_vec4(gs_effect_get_param_by_name(fx, "color"), &c);
				Draw(fx, "Solid", fm, w, h);
			}
			const PixMap sm = MapOf(cam, p, w, h);
			if (sm.front) {
				if (tex) {
					SetF(fx, "opacity", 1.0);
					gs_effect_set_texture(gs_effect_get_param_by_name(fx, "image"), tex);
					Draw(fx, "Quad", sm, w, h);
				} else if (!it) {
					vec4 c;
					vec4_set(&c, 0.012f, 0.014f, 0.02f, 1.0f);
					gs_effect_set_vec4(gs_effect_get_param_by_name(fx, "color"), &c);
					Draw(fx, "Solid", sm, w, h);
				}
			}
		}
	}
	/* the desk: in front of the presenter (and of everything in the set) */
	if (fx && !full && deskOk) {
		const StudioObjOffset &o = ex.obj[kStudioDeskObj];
		const PixMap dm = MapOf(cam, PlaneOf(desk[0], desk[1], deskZ, desk[2], desk[3], o.rot), w, h);
		if (dm.front) {
			vec4_set(&g_bgadj, (float)ex.deskBright, 1.0f, 0.0f, 0.0f);
			SetF(fx, "opacity", 1.0);
			if (deskItem && texOf[kStudioDeskSlot]) {
				gs_effect_set_texture(gs_effect_get_param_by_name(fx, "image"), texOf[kStudioDeskSlot]);
				Draw(fx, "BackImg", dm, w, h);
			} else if (ownDesk) {
				gs_effect_set_texture(gs_effect_get_param_by_name(fx, "image"), s->photoDesk);
				Draw(fx, "Photo", dm, w, h);
			}
		}
	}
	{
		std::lock_guard<std::mutex> lock(s->lastM);
		s->lastDeskOk = deskOk;
		std::copy(desk, desk + 4, s->lastDesk);
		s->lastDeskZ = deskZ;
	}
	/* the flat graphics: as ordinary layers (their move / scale / turn), over the set */
	for (int slot = kStudioOverlaySlot; slot < kMaxLayers; slot++) {
		const Item *it = find(slot);
		if (!it)
			continue;
		matrix4 m;
		obs_sceneitem_get_draw_transform(it->item, &m);
		gs_matrix_push();
		gs_matrix_mul(&m);
		obs_source_video_render(it->src);
		gs_matrix_pop();
	}
	gs_blend_state_pop();
	gs_texrender_end(target);
	for (Item &i : items)
		obs_sceneitem_release(i.item);
}

} // namespace myobs
