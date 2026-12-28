#include "titlerender.hpp"

#include "textraster.hpp"
#include "gradient.hpp"
#include "titles.hpp"

#include <graphics/graphics.h>
#include <graphics/image-file.h>
#include <graphics/matrix4.h>
#include <graphics/vec2.h>
#include <graphics/vec3.h>
#include <graphics/vec4.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <vector>

namespace myobs {
namespace title {

namespace {

const char *kDocEffect = R"(
uniform float4x4 ViewProj;
uniform texture2d image;
uniform texture2d image2;
uniform float2 size;
uniform float radius;
uniform float shape;
uniform float4 fill_c;
uniform float4 stroke_c;
uniform float stroke_w;
uniform float opacity;
uniform float mix_val;
uniform float3 uvx;
uniform float3 uvy;
uniform float4 clip;
uniform float2 texel;
uniform float rad_px;
uniform float2 dir;
uniform float4 color_a;
uniform float2 offset_uv;
uniform float3 uvw;
uniform float3 tex_x;
uniform float3 tex_y;

sampler_state def {
	Filter    = Linear;
	AddressU  = Clamp;
	AddressV  = Clamp;
};

struct VertData {
	float4 pos : POSITION;
	float2 uv  : TEXCOORD0;
};

VertData VSDefault(VertData v_in)
{
	VertData vert_out;
	vert_out.pos = mul(float4(v_in.pos.xyz, 1.0), ViewProj);
	vert_out.uv  = v_in.uv;
	return vert_out;
}

/* rectangle (rounded) or ellipse: fill (colour or gradient ramp) and stroke inside the edge, 1 px soft */
float4 PSShape(VertData v_in) : TARGET
{
	float2 p = v_in.uv * size;
	float2 h = size * 0.5;
	float d;
	if (shape < 0.5) {
		float r = min(radius, min(h.x, h.y));
		float2 q = abs(p - h) - (h - r);
		d = length(max(q, float2(0.0, 0.0))) + min(max(q.x, q.y), 0.0) - r;
	} else {
		float2 e = (p - h) / max(h, float2(0.5, 0.5));
		d = (length(e) - 1.0) * min(h.x, h.y);
	}
	float4 c = grad_mode > -0.5 ? GradientColor(p, v_in.uv, size) : fill_c;
	float all_a = saturate(0.5 - d);
	float fill_a = stroke_w > 0.0 ? saturate(0.5 - (d + stroke_w)) : all_a;
	return c * fill_a + stroke_c * (all_a - fill_a);
}

/* a picture as it is (premultiplied) */
float4 PSCopy(VertData v_in) : TARGET
{
	return image.Sample(def, v_in.uv) * opacity;
}

/* a layer on the canvas: opacity, the part inside `clip` (layer units: crop, typewriter) */
float4 PSComp(VertData v_in) : TARGET
{
	float3 u = float3(v_in.uv, 1.0);
	float lx = dot(uvx, u);
	float ly = dot(uvy, u);
	float m = step(clip.x, lx) * step(lx, clip.z) * step(clip.y, ly) * step(ly, clip.w);
	return image.Sample(def, v_in.uv) * opacity * m;
}

/* a layer in 3D, drawn over the whole canvas: the canvas point goes back through the perspective
 * (uvx, uvy, uvw: rows of the inverse map, canvas uv -> the layer's box) to the layer's box (crop, typewriter
 * there), then to its texture (tex_x, tex_y); outside the texture or behind the viewer nothing */
float4 PSComp3D(VertData v_in) : TARGET
{
	float3 u = float3(v_in.uv, 1.0);
	float w = dot(uvw, u);
	if (w <= 0.00001)
		return float4(0.0, 0.0, 0.0, 0.0);
	float lx = dot(uvx, u) / w;
	float ly = dot(uvy, u) / w;
	float3 b = float3(lx, ly, 1.0);
	float2 t = float2(dot(tex_x, b), dot(tex_y, b));
	float m = step(clip.x, lx) * step(lx, clip.z) * step(clip.y, ly) * step(ly, clip.w);
	m = m * step(0.0, t.x) * step(t.x, 1.0) * step(0.0, t.y) * step(t.y, 1.0);
	return image.Sample(def, t) * opacity * m;
}

/* the title: the new picture over the old one (a new text crossfades), opacity */
float4 PSFinal(VertData v_in) : TARGET
{
	float4 a = image2.Sample(def, v_in.uv);
	float4 b = image.Sample(def, v_in.uv);
	return lerp(a, b, mix_val) * opacity;
}

/* outline: the shape grown by rad_px (max of the alpha around), in color_a behind the picture */
float4 PSOutline(VertData v_in) : TARGET
{
	float4 c = image.Sample(def, v_in.uv);
	float a = c.a;
	for (int i = 0; i < 24; i++) {
		float ang = float(i) * 0.2617994;
		float2 dd = float2(cos(ang), sin(ang)) * texel * rad_px;
		a = max(a, image.Sample(def, v_in.uv + dd).a);
		a = max(a, image.Sample(def, v_in.uv + dd * 0.66).a);
		a = max(a, image.Sample(def, v_in.uv + dd * 0.33).a);
	}
	return c + color_a * a * (1.0 - c.a);
}

/* gaussian blur along dir, radius rad_px (25 taps, spread for big radii) */
float4 PSBlur(VertData v_in) : TARGET
{
	float stp = max(1.0, rad_px / 12.0);
	float sigma = max(0.5, rad_px / 2.0);
	float4 sum = float4(0.0, 0.0, 0.0, 0.0);
	float wsum = 0.0;
	for (int i = -12; i <= 12; i++) {
		float x = float(i) * stp;
		float w = exp(-(x * x) / (2.0 * sigma * sigma));
		sum += image.Sample(def, v_in.uv + dir * texel * x) * w;
		wsum += w;
	}
	return sum / wsum;
}

/* shadow: the shape of image2 (blurred) moved by offset_uv, in color_a, behind the picture */
float4 PSShadow(VertData v_in) : TARGET
{
	float4 c = image.Sample(def, v_in.uv);
	float a = image2.Sample(def, v_in.uv - offset_uv).a;
	return c + color_a * a * (1.0 - c.a);
}

technique Shape { pass { vertex_shader = VSDefault(v_in); pixel_shader = PSShape(v_in); } }
technique Copy { pass { vertex_shader = VSDefault(v_in); pixel_shader = PSCopy(v_in); } }
technique Comp { pass { vertex_shader = VSDefault(v_in); pixel_shader = PSComp(v_in); } }
technique Comp3D { pass { vertex_shader = VSDefault(v_in); pixel_shader = PSComp3D(v_in); } }
technique Final { pass { vertex_shader = VSDefault(v_in); pixel_shader = PSFinal(v_in); } }
technique Outline { pass { vertex_shader = VSDefault(v_in); pixel_shader = PSOutline(v_in); } }
technique Blur { pass { vertex_shader = VSDefault(v_in); pixel_shader = PSBlur(v_in); } }
technique Shadow { pass { vertex_shader = VSDefault(v_in); pixel_shader = PSShadow(v_in); } }
)";

gs_effect_t *g_fx = nullptr;
std::mutex g_fxMutex;

gs_effect_t *Fx()
{
	std::lock_guard<std::mutex> lock(g_fxMutex);
	if (!g_fx) {
		char *err = nullptr;
		/* the shared gradient (gradient.hpp: GradientColor, its uniforms and ramp) + the designer's passes */
		const std::string src = std::string(kGradientShader) + kDocEffect;
		g_fx = gs_effect_create(src.c_str(), "myobs_titledoc.effect", &err);
		if (!g_fx) {
			blog(LOG_ERROR, "[MyOBS] title designer effect: %s", err ? err : "?");
			bfree(err);
		}
	}
	return g_fx;
}

gs_eparam_t *P(gs_effect_t *fx, const char *name)
{
	return gs_effect_get_param_by_name(fx, name);
}

void Premul(uint32_t abgr, float opacity, vec4 &out)
{
	const float a = (float)((abgr >> 24) & 0xFF) / 255.0f * opacity;
	out.x = (float)(abgr & 0xFF) / 255.0f * a;
	out.y = (float)((abgr >> 8) & 0xFF) / 255.0f * a;
	out.z = (float)((abgr >> 16) & 0xFF) / 255.0f * a;
	out.w = a;
}

void SetF(gs_effect_t *fx, const char *n, float v)
{
	gs_effect_set_float(P(fx, n), v);
}
void SetV2(gs_effect_t *fx, const char *n, float x, float y)
{
	vec2 v;
	v.x = x;
	v.y = y;
	gs_effect_set_vec2(P(fx, n), &v);
}
void SetV3(gs_effect_t *fx, const char *n, float x, float y, float z)
{
	vec3 v;
	vec3_set(&v, x, y, z);
	gs_effect_set_vec3(P(fx, n), &v);
}
void SetV4(gs_effect_t *fx, const char *n, float x, float y, float z, float w)
{
	vec4 v;
	vec4_set(&v, x, y, z, w);
	gs_effect_set_vec4(P(fx, n), &v);
}
void SetColor(gs_effect_t *fx, const char *n, uint32_t abgr, float opacity = 1.0f)
{
	vec4 v;
	Premul(abgr, opacity, v);
	gs_effect_set_vec4(P(fx, n), &v);
}

/* every parameter of the effect set (D3D11 draws only with all of them), then the technique's own */
void Defaults(gs_effect_t *fx, gs_texture_t *any)
{
	gs_effect_set_texture(P(fx, "image"), any);
	gs_effect_set_texture(P(fx, "image2"), any);
	gs_effect_set_texture(P(fx, "ramp"), any);
	SetV2(fx, "size", 1, 1);
	SetF(fx, "radius", 0);
	SetF(fx, "shape", 0);
	SetV4(fx, "fill_c", 0, 0, 0, 0);
	SetV4(fx, "stroke_c", 0, 0, 0, 0);
	SetF(fx, "stroke_w", 0);
	SetF(fx, "grad_mode", -1);
	SetV2(fx, "grad_center", 0.5f, 0.5f);
	SetV2(fx, "grad_dir", 1, 0);
	SetF(fx, "grad_len", 1);
	SetF(fx, "grad_angle", 0);
	SetF(fx, "ramp_n", 2);
	/* (the gradient's own parameters: GradientGpu::SetParams for a shape) */
	SetF(fx, "opacity", 1);
	SetF(fx, "mix_val", 1);
	SetV3(fx, "uvx", 1, 0, 0);
	SetV3(fx, "uvy", 0, 1, 0);
	SetV4(fx, "clip", -1e9f, -1e9f, 1e9f, 1e9f);
	SetV2(fx, "texel", 0.001f, 0.001f);
	SetF(fx, "rad_px", 0);
	SetV2(fx, "dir", 1, 0);
	SetV4(fx, "color_a", 0, 0, 0, 0);
	SetV2(fx, "offset_uv", 0, 0);
}

matrix4 ToMatrix(const Affine &m)
{
	matrix4 r;
	vec4_set(&r.x, (float)m.a, (float)m.b, 0.0f, 0.0f);
	vec4_set(&r.y, (float)m.c, (float)m.d, 0.0f, 0.0f);
	vec4_set(&r.z, 0.0f, 0.0f, 1.0f, 0.0f);
	vec4_set(&r.t, (float)m.e, (float)m.f, 0.0f, 1.0f);
	return r;
}

Affine Translate(double x, double y)
{
	Affine m;
	m.e = x;
	m.f = y;
	return m;
}
Affine Scale(double x, double y)
{
	Affine m;
	m.a = x;
	m.d = y;
	return m;
}

bool Replace(std::string &s, const std::string &token, const std::string &with)
{
	bool any = false;
	for (size_t pos = s.find(token); pos != std::string::npos; pos = s.find(token, pos + with.size())) {
		s.replace(pos, token.size(), with);
		any = true;
	}
	return any;
}

struct Image {
	std::string sig;
	gs_image_file_ex_t file = {};
	bool decoded = false, textured = false;
	~Image()
	{
		if (decoded) {
			obs_enter_graphics();
			gs_image_file_ex_free(&file);
			obs_leave_graphics();
		}
	}
};

/* a picture of the document as a file (the image loader reads files): the user's temp folder */
std::string AssetFile(const Asset &a)
{
	const size_t h = std::hash<std::string>{}(a.data);
	std::string ext = ".png";
	const size_t dot = a.name.find_last_of('.');
	if (dot != std::string::npos && a.name.size() - dot <= 6)
		ext = a.name.substr(dot);
	std::error_code ec;
	const std::filesystem::path dir = std::filesystem::temp_directory_path(ec) / "myobs-title-assets";
	if (ec)
		return std::string();
	std::filesystem::create_directories(dir, ec);
	char name[40];
	std::snprintf(name, sizeof(name), "%016llx", (unsigned long long)h);
	const std::filesystem::path file = dir / (std::string(name) + ext);
	if (!std::filesystem::exists(file, ec)) {
		const std::vector<uint8_t> bytes = Base64Decode(a.data);
		std::ofstream f(file, std::ios::binary);
		f.write(reinterpret_cast<const char *>(bytes.data()), (std::streamsize)bytes.size());
		if (!f)
			return std::string();
	}
	const auto u8 = file.u8string();
	return std::string(reinterpret_cast<const char *>(u8.c_str()), u8.size());
}

} // namespace

/* ---------------------------------------------------------------------------------------------- */

struct Engine::Impl {
	obs_source_t *self = nullptr;
	std::mutex m;
	Doc doc;
	std::string docJson;
	std::map<std::string, std::string> fields;
	Player player;
	bool userHidden = false, wasLive = false, previewPlay = false;
	double scrub = -1.0;
	uint64_t frames = 0;
	uint32_t cw = 1920, ch = 1080;
	double s = 1.0, offX = 0.0, offY = 0.0; /* document -> canvas */
	bool visible = false;
	double t = 0.0;
	/* text change on air: the whole title crossfades */
	bool xfPending = false, hasPrev = false;
	float xf = 1.0f;
	uint64_t ticks = 0, renderedTick = (uint64_t)-1;

	struct LayerRT {
		/* made by Tick */
		std::array<double, kProps> vals{};
		double res = 1.0, pad = 0.0;
		std::string sig;
		std::string textShown, rasterSig;
		textraster::Result raster;
		uint64_t rasterVersion = 0;
		bool hasRaster = false;
		/* graphics */
		std::string builtSig;
		uint64_t uploadedVersion = 0;
		gs_texture_t *textTex = nullptr;
		GradientGpu grad;
		gs_texrender_t *content = nullptr, *fx[3] = {};
		gs_texrender_t *final = nullptr;
		uint32_t tw = 0, th = 0;
	};
	std::map<std::string, LayerRT> rts;
	std::map<std::string, std::unique_ptr<Image>> images;
	gs_texrender_t *comp = nullptr, *prev = nullptr;

	void FreeGraphics()
	{
		auto kill = [](gs_texrender_t *&r) {
			if (r)
				gs_texrender_destroy(r);
			r = nullptr;
		};
		for (auto &kv : rts) {
			LayerRT &rt = kv.second;
			kill(rt.content);
			for (auto &f : rt.fx)
				kill(f);
			if (rt.textTex)
				gs_texture_destroy(rt.textTex);
			rt.textTex = nullptr;
			rt.grad.Destroy();
			rt.final = nullptr;
		}
		kill(comp);
		kill(prev);
	}

	std::string FieldValue(const Layer &l) const
	{
		if (!l.field.empty()) {
			auto it = fields.find(Lower(l.field));
			if (it != fields.end())
				return it->second;
		}
		return l.text;
	}

	void TickLayers(const TickInfo &ti)
	{
		/* values at t, texts laid out (CPU), then the fitted widths */
		std::map<std::string, std::pair<double, double>> sizes;
		for (Layer &l : doc.layers) {
			LayerRT &rt = rts[l.id];
			rt.vals = Values(l, t);
			const double bs = std::max(l.Get(Prop::ScaleX), l.Get(Prop::ScaleY)) / 100.0;
			rt.res = s * std::clamp(bs, 0.25, 4.0);
			if (!IsTextLayer(l.type) || !l.visible)
				continue;
			std::string text = FieldValue(l);
			const bool timer = Replace(text, "{timer}", ti.timer);
			Replace(text, "{clock}", ti.clock);
			textraster::Style st;
			st.font = l.font;
			st.size = l.size * rt.res;
			st.bold = l.bold;
			st.italic = l.italic;
			st.letter = l.letter * rt.res;
			st.line = l.line;
			st.align = l.align;
			st.valign = l.valign;
			st.wrap = l.wrap;
			st.shrink = l.shrink;
			st.caps = l.caps;
			st.color = timer && ti.warn ? ti.warnColor : l.fill;
			const double bw = std::max(1.0, l.Get(Prop::W)) * rt.res, bh = std::max(1.0, l.Get(Prop::H)) * rt.res;
			char sig[600];
			std::snprintf(sig, sizeof(sig), "%s|%.3f|%d%d|%.3f|%.3f|%d%d%d%d%d|%08x|%.2f|%.2f", st.font.c_str(), st.size, (int)st.bold,
				      (int)st.italic, st.letter, st.line, st.align, st.valign, (int)st.wrap, (int)st.shrink, (int)st.caps, st.color,
				      bw, bh);
			const std::string key = std::string(sig) + "|" + text;
			if (key != rt.rasterSig) {
				rt.rasterSig = key;
				rt.hasRaster = !text.empty() && textraster::Rasterize(text, st, bw, bh, rt.raster);
				if (!rt.hasRaster)
					rt.raster = textraster::Result();
				rt.rasterVersion++;
			}
			rt.textShown = text;
		}
		for (Layer &l : doc.layers) {
			LayerRT &rt = rts[l.id];
			/* a timer bar: cropped from the right by the countdown */
			if (l.timerBar && ti.timerLeft >= 0.0) {
				const double crop = 100.0 * (l.timerBar == 1 ? 1.0 - ti.timerLeft : ti.timerLeft);
				double &cr = rt.vals[(int)Prop::CropR];
				cr = std::max(cr, std::clamp(crop, 0.0, 100.0 - rt.vals[(int)Prop::CropL]));
			}
			if (!l.fitIds.empty()) {
				double w = -1.0;
				for (const std::string &id : l.fitIds) {
					auto it = rts.find(id);
					const int li = doc.Find(id);
					if (it == rts.end() || li < 0 || !it->second.hasRaster || !doc.layers[li].visible)
						continue;
					w = std::max(w, (double)it->second.raster.textW / it->second.res);
				}
				if (w >= 0.0) {
					/* the key frames of W (if any) are relative to the layer's own W: scale them */
					const double base = std::max(1.0, l.Get(Prop::W));
					const double fitted = w + 2.0 * l.fitPad + l.fitExtra;
					rt.vals[(int)Prop::W] = rt.vals[(int)Prop::W] * fitted / base;
				}
			}
			sizes[l.id] = {rt.vals[(int)Prop::W], rt.vals[(int)Prop::H]};
			/* the room around the box: overhanging letters and effects (layer units) */
			double pad = 2.0;
			if (l.outline)
				pad += l.outlineW;
			if (l.shadow)
				pad += l.shadowDist + 2.0 * l.shadowBlur;
			pad += 2.0 * std::max(0.0, rt.vals[(int)Prop::Blur]);
			if (IsTextLayer(l.type) && rt.hasRaster)
				pad = std::max(pad, (double)rt.raster.margin / rt.res + 1.0 + (l.outline ? l.outlineW : 0.0));
			rt.pad = std::ceil(pad);
			/* the look: when it changes the layer's texture is made again */
			char sig[512];
			const double W = rt.vals[(int)Prop::W], H = rt.vals[(int)Prop::H];
			std::snprintf(sig, sizeof(sig), "%d|%.2f|%.2f|%.4f|%.1f|%08x|%08x|%.2f|%.2f|%d|%08x|%.2f|%.2f|%.2f|%d|%08x|%.2f|%.2f|%llu|%s|%d",
				      (int)l.type, W, H, rt.res, rt.pad, l.fill, l.stroke, l.strokeW, l.radius, (int)l.shadow, l.shadowColor,
				      l.shadowDist, l.shadowAngle, l.shadowBlur, (int)l.outline, l.outlineColor, l.outlineW,
				      rt.vals[(int)Prop::Blur], (unsigned long long)rt.rasterVersion, l.asset.c_str(), l.fit);
			std::string g;
			if (l.grad.on) {
				char gs[96];
				std::snprintf(gs, sizeof(gs), "|g%d|%.2f|%.3f|%.3f|%.3f", l.grad.type, l.grad.angle, l.grad.cx, l.grad.cy, l.grad.scale);
				g = gs;
				for (const auto &st : l.grad.stops) {
					std::snprintf(gs, sizeof(gs), "|%.4f:%08x", st.first, st.second);
					g += gs;
				}
			}
			if (l.type == LayerType::Image || l.type == LayerType::Logo) {
				auto it = images.find(l.asset);
				g += it != images.end() && it->second->textured ? "|img" : "|noimg";
			}
			rt.sig = std::string(sig) + g;
		}
		/* pictures: decoded on this thread (CPU), the texture on the graphics thread */
		for (const Asset &a : doc.assets) {
			std::unique_ptr<Image> &img = images[a.id];
			const std::string sig = std::to_string(std::hash<std::string>{}(a.data)) + a.name;
			if (img && img->sig == sig)
				continue;
			img = std::make_unique<Image>();
			img->sig = sig;
			const std::string path = AssetFile(a);
			if (!path.empty()) {
				gs_image_file_ex_init(&img->file, path.c_str(), GS_IMAGE_ALPHA_PREMULTIPLY);
				img->decoded = true;
			}
		}
	}

	/* ---- graphics thread ---- */

	gs_texrender_t *Pick(LayerRT &rt, gs_texrender_t *a, gs_texrender_t *b = nullptr)
	{
		for (auto &f : rt.fx) {
			if (!f)
				f = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
			if (f != a && f != b)
				return f;
		}
		return rt.fx[0];
	}

	/* one full-texture pass src -> dst with a technique (no blending: dst = the result) */
	void Pass(gs_effect_t *fx, gs_texrender_t *dst, gs_texture_t *src, uint32_t w, uint32_t h, const char *tech,
		  const std::function<void()> &params)
	{
		gs_texrender_reset(dst);
		if (!gs_texrender_begin(dst, w, h))
			return;
		vec4 clear;
		vec4_zero(&clear);
		gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
		gs_ortho(0.0f, (float)w, 0.0f, (float)h, -100.0f, 100.0f);
		gs_blend_state_push();
		gs_enable_blending(false);
		Defaults(fx, src);
		gs_effect_set_texture(P(fx, "image"), src);
		SetV2(fx, "texel", 1.0f / (float)w, 1.0f / (float)h);
		if (params)
			params();
		while (gs_effect_loop(fx, tech))
			gs_draw_sprite(src, 0, w, h);
		gs_blend_state_pop();
		gs_texrender_end(dst);
	}

	/* blur of src (px) into a texture other than `keep` */
	gs_texrender_t *Blur(gs_effect_t *fx, LayerRT &rt, gs_texrender_t *src, gs_texrender_t *keep, float radius, uint32_t w, uint32_t h)
	{
		gs_texrender_t *a = Pick(rt, src, keep);
		Pass(fx, a, gs_texrender_get_texture(src), w, h, "Blur", [&]() {
			SetF(fx, "rad_px", radius);
			SetV2(fx, "dir", 1, 0);
		});
		gs_texrender_t *b = Pick(rt, a, keep);
		Pass(fx, b, gs_texrender_get_texture(a), w, h, "Blur", [&]() {
			SetF(fx, "rad_px", radius);
			SetV2(fx, "dir", 0, 1);
		});
		return b;
	}

	/* outline, shadow, blur of `src` (sizes px); returns the texture with the result */
	gs_texrender_t *Effects(gs_effect_t *fx, LayerRT &rt, const Layer &l, gs_texrender_t *src, double res, uint32_t w, uint32_t h)
	{
		if (l.outline && l.outlineW > 0.0) {
			gs_texrender_t *dst = Pick(rt, src);
			Pass(fx, dst, gs_texrender_get_texture(src), w, h, "Outline", [&]() {
				SetF(fx, "rad_px", (float)(l.outlineW * res));
				SetColor(fx, "color_a", l.outlineColor);
			});
			src = dst;
		}
		if (l.shadow) {
			gs_texrender_t *mask = src;
			if (l.shadowBlur > 0.0)
				mask = Blur(fx, rt, src, src, (float)(l.shadowBlur * res), w, h);
			gs_texrender_t *dst = Pick(rt, src, mask);
			const double a = l.shadowAngle * 3.14159265358979 / 180.0;
			const float dx = (float)(std::cos(a) * l.shadowDist * res), dy = (float)(std::sin(a) * l.shadowDist * res);
			gs_texture_t *mt = gs_texrender_get_texture(mask);
			Pass(fx, dst, gs_texrender_get_texture(src), w, h, "Shadow", [&]() {
				gs_effect_set_texture(P(fx, "image2"), mt);
				SetV2(fx, "offset_uv", dx / (float)w, dy / (float)h);
				SetColor(fx, "color_a", l.shadowColor);
			});
			src = dst;
		}
		const double blur = rt.vals[(int)Prop::Blur];
		if (blur > 0.05)
			src = Blur(fx, rt, src, nullptr, (float)(blur * res), w, h);
		return src;
	}

	/* the layer's gradient (or its fill as a one-colour ramp: every shader parameter must be set) */
	static myobs::Gradient ToGradient(const Layer &l)
	{
		myobs::Gradient g;
		g.type = (GradientType)std::clamp(l.grad.type, 0, 3);
		g.angle = (float)l.grad.angle;
		g.cx = (float)l.grad.cx;
		g.cy = (float)l.grad.cy;
		g.scale = (float)l.grad.scale;
		if (l.grad.on)
			for (const auto &st : l.grad.stops)
				g.stops.push_back({(float)st.first, st.second});
		if (g.stops.size() < 2)
			g.stops = {{0.0f, l.fill}, {1.0f, l.fill}};
		return g;
	}

	/* the layer's look into its texture (box + pad, at rt.res px per unit), effects applied */
	void Build(gs_effect_t *fx, const Layer &l, LayerRT &rt)
	{
		const double W = std::max(0.0, rt.vals[(int)Prop::W]), H = std::max(0.0, rt.vals[(int)Prop::H]);
		double res = rt.res;
		double tw = std::ceil((W + 2 * rt.pad) * res), th = std::ceil((H + 2 * rt.pad) * res);
		if (tw > 4096 || th > 4096) { /* a huge layer: fewer pixels */
			const double k = 4096.0 / std::max(tw, th);
			res *= k;
			tw = std::ceil((W + 2 * rt.pad) * res);
			th = std::ceil((H + 2 * rt.pad) * res);
		}
		rt.tw = (uint32_t)std::max(1.0, tw);
		rt.th = (uint32_t)std::max(1.0, th);
		if (!rt.content)
			rt.content = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
		gs_texrender_reset(rt.content);
		if (!gs_texrender_begin(rt.content, rt.tw, rt.th))
			return;
		vec4 clear;
		vec4_zero(&clear);
		gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
		gs_ortho(0.0f, (float)rt.tw, 0.0f, (float)rt.th, -100.0f, 100.0f);
		gs_blend_state_push();
		gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
		const float ox = (float)(rt.pad * res), oy = (float)(rt.pad * res);
		if (IsShapeLayer(l.type)) {
			const myobs::Gradient g = ToGradient(l);
			rt.grad.Update(g);
			Defaults(fx, gs_texrender_get_texture(rt.content));
			SetV2(fx, "size", (float)(W * res), (float)(H * res));
			SetF(fx, "radius", l.type == LayerType::Rect ? (float)(l.radius * res) : 0.0f);
			SetF(fx, "shape", l.type == LayerType::Ellipse ? 1.0f : 0.0f);
			SetColor(fx, "fill_c", l.fill);
			SetColor(fx, "stroke_c", l.stroke);
			SetF(fx, "stroke_w", (float)(l.strokeW * res));
			rt.grad.SetParams(fx, l.grad.on ? &g : nullptr, (float)(W * res), (float)(H * res));
			if (!rt.grad.Ready()) {
				gs_blend_state_pop();
				gs_texrender_end(rt.content);
				return;
			}
			gs_matrix_push();
			gs_matrix_translate3f(ox, oy, 0.0f);
			if (W * res >= 0.5 && H * res >= 0.5)
				while (gs_effect_loop(fx, "Shape"))
					gs_draw_sprite(nullptr, 0, (uint32_t)std::lround(W * res), (uint32_t)std::lround(H * res));
			gs_matrix_pop();
		} else if (IsTextLayer(l.type)) {
			if (rt.hasRaster && rt.uploadedVersion != rt.rasterVersion) {
				if (rt.textTex)
					gs_texture_destroy(rt.textTex);
				const uint8_t *planes[1] = {rt.raster.bgra.data()};
				rt.textTex = gs_texture_create((uint32_t)rt.raster.w, (uint32_t)rt.raster.h, GS_BGRA, 1, planes, 0);
				rt.uploadedVersion = rt.rasterVersion;
			}
			if (rt.hasRaster && rt.textTex) {
				/* the raster was made at rt.res; drawn at res (smaller only for huge layers) */
				const float k = (float)(res / rt.res);
				Defaults(fx, rt.textTex);
				gs_matrix_push();
				gs_matrix_translate3f(ox - rt.raster.margin * k, oy - rt.raster.margin * k, 0.0f);
				gs_matrix_scale3f(k, k, 1.0f);
				while (gs_effect_loop(fx, "Copy"))
					gs_draw_sprite(rt.textTex, 0, (uint32_t)rt.raster.w, (uint32_t)rt.raster.h);
				gs_matrix_pop();
			}
		} else if (l.type == LayerType::Image || l.type == LayerType::Logo) {
			auto it = images.find(l.asset);
			Image *img = it != images.end() ? it->second.get() : nullptr;
			if (img && img->decoded && !img->textured) {
				gs_image_file_ex_init_texture(&img->file);
				img->textured = true;
			}
			gs_texture_t *tex = img && img->textured ? img->file.texture : nullptr;
			if (tex && img->file.cx && img->file.cy && W > 0 && H > 0) {
				const double iw = img->file.cx, ih = img->file.cy;
				double dw = W * res, dh = H * res, dx = ox, dy = oy;
				uint32_t sx = 0, sy = 0, scx = (uint32_t)iw, scy = (uint32_t)ih;
				if (l.fit == 1) { /* inside the box, centred */
					const double k = std::min(dw / iw, dh / ih);
					dx += (dw - iw * k) / 2;
					dy += (dh - ih * k) / 2;
					dw = iw * k;
					dh = ih * k;
				} else if (l.fit == 2) { /* fills the box, the rest cut off */
					const double k = std::max(dw / iw, dh / ih);
					scx = (uint32_t)std::max(1.0, std::round(dw / k));
					scy = (uint32_t)std::max(1.0, std::round(dh / k));
					sx = (uint32_t)((iw - scx) / 2);
					sy = (uint32_t)((ih - scy) / 2);
				}
				Defaults(fx, tex);
				gs_matrix_push();
				gs_matrix_translate3f((float)dx, (float)dy, 0.0f);
				gs_matrix_scale3f((float)(dw / scx), (float)(dh / scy), 1.0f);
				while (gs_effect_loop(fx, "Copy"))
					gs_draw_sprite_subregion(tex, 0, sx, sy, scx, scy);
				gs_matrix_pop();
			}
		}
		gs_blend_state_pop();
		gs_texrender_end(rt.content);
		rt.final = Effects(fx, rt, l, rt.content, res, rt.tw, rt.th);
		rt.builtSig = rt.sig;
	}

	/* typewriter: the parts of the text shown (layer units), `reveal` 0..100 */
	std::vector<std::array<float, 4>> RevealRects(const Layer &l, const LayerRT &rt, double reveal)
	{
		std::vector<std::array<float, 4>> out;
		const auto &ch = rt.raster.chars;
		const size_t n = ch.size();
		if (reveal >= 99.999 || !rt.hasRaster || n == 0) {
			out.push_back({-1e9f, -1e9f, 1e9f, 1e9f});
			return out;
		}
		size_t shown = 0;
		if (l.revealWords) {
			size_t words = 0;
			for (size_t i = 0; i < n; i++)
				if (!ch[i].space && (i == 0 || ch[i - 1].space))
					words++;
			const size_t want = (size_t)std::floor(reveal / 100.0 * (double)words + 1e-6);
			size_t w = 0;
			for (size_t i = 0; i < n; i++) {
				if (!ch[i].space && (i == 0 || ch[i - 1].space))
					w++;
				if (w > want)
					break;
				shown = i + 1;
			}
		} else {
			shown = (size_t)std::floor(reveal / 100.0 * (double)n + 1e-6);
		}
		if (shown == 0)
			return out; /* nothing */
		/* lines: by the top of the characters */
		const float m = (float)rt.raster.margin, k = (float)rt.res;
		auto local = [&](float px) { return (px - m) / k; };
		float lastTop = ch[shown - 1].t, right = -1e9f;
		for (size_t i = 0; i < shown; i++)
			if (std::fabs(ch[i].t - lastTop) < 0.5f)
				right = std::max(right, ch[i].r);
		/* everything above the last line shown, then that line up to its last character */
		out.push_back({-1e9f, -1e9f, 1e9f, local(lastTop)});
		float nextTop = 1e9f;
		for (size_t i = shown; i < n; i++)
			if (ch[i].t > lastTop + 0.5f) {
				nextTop = local(ch[i].t);
				break;
			}
		out.push_back({-1e9f, local(lastTop), local(right) + 1.0f, nextTop});
		return out;
	}

	/* layers of `parent` onto the current target; M = parent units -> target px */
	void DrawLayers(gs_effect_t *fx, const std::string &parent, const Affine &M, int depth)
	{
		if (depth > 16)
			return;
		for (const Layer &l : doc.layers) {
			if (l.parent != parent || !l.visible)
				continue;
			LayerRT &rt = rts[l.id];
			const double op = std::clamp(rt.vals[(int)Prop::Opacity], 0.0, 100.0) / 100.0;
			if (op <= 0.001)
				continue;
			const Affine LM = M * LocalMatrix(rt.vals);
			const bool in3d = Has3D(rt.vals);
			Homography HM;
			if (in3d)
				HM = LocalHomography(rt.vals, M, offX + s * doc.w / 2.0, offY + s * doc.h / 2.0, doc.persp * s);
			const double W = rt.vals[(int)Prop::W], H = rt.vals[(int)Prop::H];
			const double cl = rt.vals[(int)Prop::CropL], ct = rt.vals[(int)Prop::CropT], cr = rt.vals[(int)Prop::CropR],
				     cb = rt.vals[(int)Prop::CropB];
			if (cl + cr >= 100.0 || ct + cb >= 100.0)
				continue;
			const float clip[4] = {cl > 0 ? (float)(W * cl / 100.0) : -1e9f, ct > 0 ? (float)(H * ct / 100.0) : -1e9f,
					       cr > 0 ? (float)(W * (1.0 - cr / 100.0)) : 1e9f, cb > 0 ? (float)(H * (1.0 - cb / 100.0)) : 1e9f};
			if (l.type == LayerType::Group) {
				DrawGroup(fx, l, rt, LM, op, clip, depth, in3d ? &HM : nullptr);
				continue;
			}
			if (W <= 0.0 || H <= 0.0)
				continue;
			if (rt.builtSig != rt.sig || !rt.final)
				Build(fx, l, rt);
			gs_texture_t *tex = rt.final ? gs_texrender_get_texture(rt.final) : nullptr;
			if (!tex)
				continue;
			const double pd = rt.pad;
			std::vector<std::array<float, 4>> rects = {{-1e9f, -1e9f, 1e9f, 1e9f}};
			if (IsTextLayer(l.type))
				rects = RevealRects(l, rt, rt.vals[(int)Prop::Reveal]);
			if (in3d) {
				const float tx[3] = {(float)(1.0 / (W + 2 * pd)), 0.0f, (float)(pd / (W + 2 * pd))};
				const float ty[3] = {0.0f, (float)(1.0 / (H + 2 * pd)), (float)(pd / (H + 2 * pd))};
				for (const auto &r : rects) {
					const float c4[4] = {std::max(clip[0], r[0]), std::max(clip[1], r[1]), std::min(clip[2], r[2]), std::min(clip[3], r[3])};
					Draw3D(fx, tex, HM, tx, ty, c4, op);
				}
				continue;
			}
			const Affine toTex = LM * Translate(-pd, -pd) * Scale((W + 2 * pd) / rt.tw, (H + 2 * pd) / rt.th);
			const matrix4 mm = ToMatrix(toTex);
			for (const auto &r : rects) {
				Defaults(fx, tex);
				SetF(fx, "opacity", (float)op);
				SetV3(fx, "uvx", (float)(W + 2 * pd), 0.0f, (float)-pd);
				SetV3(fx, "uvy", 0.0f, (float)(H + 2 * pd), (float)-pd);
				SetV4(fx, "clip", std::max(clip[0], r[0]), std::max(clip[1], r[1]), std::min(clip[2], r[2]), std::min(clip[3], r[3]));
				gs_matrix_push();
				gs_matrix_mul(&mm);
				while (gs_effect_loop(fx, "Comp"))
					gs_draw_sprite(tex, 0, rt.tw, rt.th);
				gs_matrix_pop();
			}
		}
	}

	/* a texture through a perspective map over the whole canvas (PSComp3D) */
	void Draw3D(gs_effect_t *fx, gs_texture_t *tex, const Homography &H, const float tx[3], const float ty[3], const float clip[4], double op)
	{
		const Homography inv = H.Inverse();
		const double *m = inv.m;
		Defaults(fx, tex);
		SetF(fx, "opacity", (float)op);
		SetV3(fx, "uvx", (float)(m[0] * cw), (float)(m[1] * ch), (float)m[2]);
		SetV3(fx, "uvy", (float)(m[3] * cw), (float)(m[4] * ch), (float)m[5]);
		SetV3(fx, "uvw", (float)(m[6] * cw), (float)(m[7] * ch), (float)m[8]);
		SetV3(fx, "tex_x", tx[0], tx[1], tx[2]);
		SetV3(fx, "tex_y", ty[0], ty[1], ty[2]);
		SetV4(fx, "clip", clip[0], clip[1], clip[2], clip[3]);
		while (gs_effect_loop(fx, "Comp3D"))
			gs_draw_sprite(tex, 0, cw, ch);
	}

	void DrawGroup(gs_effect_t *fx, const Layer &g, LayerRT &rt, const Affine &LM, double op, const float clip[4], int depth,
		       const Homography *H3 = nullptr)
	{
		if (!rt.content)
			rt.content = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
		gs_texrender_reset(rt.content);
		if (!gs_texrender_begin(rt.content, cw, ch))
			return;
		vec4 clear;
		vec4_zero(&clear);
		gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
		gs_ortho(0.0f, (float)cw, 0.0f, (float)ch, -100.0f, 100.0f);
		gs_blend_state_push();
		gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
		DrawLayers(fx, g.id, LM, depth + 1);
		gs_blend_state_pop();
		gs_texrender_end(rt.content);
		gs_texrender_t *out = Effects(fx, rt, g, rt.content, s, cw, ch);
		gs_texture_t *tex = gs_texrender_get_texture(out);
		if (!tex)
			return;
		if (H3) { /* 3D: the canvas point -> the group's box (perspective) -> where its layers were drawn flat */
			const float tx[3] = {(float)(LM.a / cw), (float)(LM.c / cw), (float)(LM.e / cw)};
			const float ty[3] = {(float)(LM.b / ch), (float)(LM.d / ch), (float)(LM.f / ch)};
			Draw3D(fx, tex, *H3, tx, ty, clip, op);
			return;
		}
		/* canvas px -> the group's units: crop in its box */
		const Affine inv = LM.Inverse();
		Defaults(fx, tex);
		SetF(fx, "opacity", (float)op);
		SetV3(fx, "uvx", (float)(inv.a * cw), (float)(inv.c * ch), (float)inv.e);
		SetV3(fx, "uvy", (float)(inv.b * cw), (float)(inv.d * ch), (float)inv.f);
		SetV4(fx, "clip", clip[0], clip[1], clip[2], clip[3]);
		while (gs_effect_loop(fx, "Comp"))
			gs_draw_sprite(tex, 0, cw, ch);
	}

	void Compose(gs_effect_t *fx)
	{
		if (!comp)
			comp = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
		gs_texrender_reset(comp);
		if (!gs_texrender_begin(comp, cw, ch))
			return;
		vec4 clear;
		vec4_zero(&clear);
		gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
		gs_ortho(0.0f, (float)cw, 0.0f, (float)ch, -100.0f, 100.0f);
		gs_blend_state_push();
		gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
		Affine base;
		base.a = base.d = s;
		base.e = offX;
		base.f = offY;
		DrawLayers(fx, "", base, 0);
		gs_blend_state_pop();
		gs_texrender_end(comp);
	}
};

/* ---------------------------------------------------------------------------------------------- */

Engine::Engine(obs_source_t *self) : d_(std::make_unique<Impl>())
{
	d_->self = self;
}

Engine::~Engine()
{
	obs_enter_graphics();
	d_->FreeGraphics();
	d_->images.clear();
	obs_leave_graphics();
}

void Engine::SetDoc(const std::string &json)
{
	std::lock_guard<std::mutex> lock(d_->m);
	if (json == d_->docJson)
		return;
	Doc doc;
	if (!FromJson(json, doc))
		return;
	d_->docJson = json;
	d_->doc = std::move(doc);
	/* layers gone: their graphics stay until the source goes (few, small) */
}

void Engine::SetFields(const std::map<std::string, std::string> &values)
{
	std::lock_guard<std::mutex> lock(d_->m);
	if (values == d_->fields)
		return;
	if (d_->visible && d_->wasLive && d_->doc.textFadeMs > 0 && d_->renderedTick != (uint64_t)-1)
		d_->xfPending = true;
	d_->fields = values;
}

void Engine::Tick(const TickInfo &ti)
{
	Impl &d = *d_;
	std::lock_guard<std::mutex> lock(d.m);
	d.ticks++;
	d.cw = std::max<uint32_t>(1, ti.cw);
	d.ch = std::max<uint32_t>(1, ti.ch);
	const double dw = std::max(16, d.doc.w), dh = std::max(16, d.doc.h);
	d.s = std::min(d.cw / dw, d.ch / dh);
	d.offX = (d.cw - dw * d.s) / 2.0;
	d.offY = (d.ch - dh * d.s) / 2.0;

	/* frames since the last tick on the engine's clock (a late tick counts the frames it stands for) */
	const double interval = (double)obs_get_frame_interval_ns() / 1e9;
	double dt = ti.seconds;
	uint64_t n = 1;
	if (interval > 0.0) {
		n = (uint64_t)std::max(1.0, std::round(ti.seconds / interval));
		dt = (double)n * interval;
	}

	const bool live = ti.active || d.previewPlay;
	if (live && !d.wasLive) {
		d.userHidden = false;
		d.player.Start(d.doc);
		d.frames = 0;
	} else if (!live && d.wasLive) {
		d.player.Stop();
		d.userHidden = false;
	} else if (live) {
		d.frames += n; /* the frames this tick stands for */
		d.player.Advance(d.doc, dt);
	}
	d.wasLive = live;
	if (d.scrub >= 0.0) {
		d.t = d.scrub;
		d.visible = true;
	} else if (live) {
		d.t = d.player.t;
		d.visible = d.player.Visible();
	} else {
		/* off air (tile, Preview, multiview): the title as it stands after its In */
		d.t = d.doc.inEnd;
		d.visible = !d.userHidden;
	}
	if (d.hasPrev) {
		d.xf += (float)(dt * 1000.0 / std::max(1, d.doc.textFadeMs));
		if (d.xf >= 1.0f) {
			d.xf = 1.0f;
			d.hasPrev = false;
		}
	}
	d.TickLayers(ti);
}

void Engine::Render()
{
	Impl &d = *d_;
	std::lock_guard<std::mutex> lock(d.m);
	if (!d.visible)
		return;
	gs_effect_t *fx = Fx();
	if (!fx)
		return;
	const bool srgb = gs_framebuffer_srgb_enabled();
	gs_enable_framebuffer_srgb(false);
	if (d.renderedTick != d.ticks) { /* once per frame, however many views draw it */
		if (d.xfPending) {
			if (!d.prev)
				d.prev = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
			std::swap(d.comp, d.prev); /* prev = the picture with the old text */
			d.xfPending = false;
			d.hasPrev = d.prev != nullptr;
			d.xf = 0.0f;
		}
		d.Compose(fx);
		d.renderedTick = d.ticks;
	}
	gs_texture_t *cur = d.comp ? gs_texrender_get_texture(d.comp) : nullptr;
	if (cur) {
		gs_texture_t *old = d.hasPrev && d.prev ? gs_texrender_get_texture(d.prev) : nullptr;
		Defaults(fx, cur);
		gs_effect_set_texture(P(fx, "image2"), old ? old : cur);
		SetF(fx, "mix_val", old ? std::clamp(d.xf, 0.0f, 1.0f) : 1.0f);
		SetF(fx, "opacity", 1.0f);
		gs_blend_state_push();
		gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
		while (gs_effect_loop(fx, "Final"))
			gs_draw_sprite(cur, 0, d.cw, d.ch);
		gs_blend_state_pop();
	}
	gs_enable_framebuffer_srgb(srgb);
}

void Engine::Show(bool in)
{
	std::lock_guard<std::mutex> lock(d_->m);
	d_->userHidden = !in;
	if (!d_->wasLive)
		return;
	if (in) {
		if (d_->player.phase == Player::Phase::Hidden || d_->player.phase == Player::Phase::Out) {
			d_->player.Start(d_->doc);
			d_->frames = 0;
		}
	} else {
		d_->player.Leave(d_->doc);
	}
}

bool Engine::Shown()
{
	std::lock_guard<std::mutex> lock(d_->m);
	return !d_->userHidden;
}

uint32_t Engine::OutMs()
{
	std::lock_guard<std::mutex> lock(d_->m);
	if (!d_->wasLive || !d_->player.Visible())
		return 0;
	return (uint32_t)std::lround(d_->player.OutLeft(d_->doc) * 1000.0);
}

bool Engine::WaitOut()
{
	std::lock_guard<std::mutex> lock(d_->m);
	return d_->doc.waitOut;
}

int Engine::TakeEvents()
{
	std::lock_guard<std::mutex> lock(d_->m);
	return d_->player.TakeEvents();
}

void Engine::Scrub(double t)
{
	std::lock_guard<std::mutex> lock(d_->m);
	d_->scrub = t;
}

void Engine::PreviewPlay(bool on)
{
	std::lock_guard<std::mutex> lock(d_->m);
	d_->previewPlay = on;
	if (on)
		d_->scrub = -1.0;
}

bool Engine::PreviewPlaying()
{
	std::lock_guard<std::mutex> lock(d_->m);
	return d_->previewPlay;
}

Engine::State Engine::GetState()
{
	std::lock_guard<std::mutex> lock(d_->m);
	State s;
	s.t = d_->t;
	s.phase = (int)d_->player.phase;
	s.frames = d_->frames;
	s.visible = d_->visible;
	return s;
}

std::map<std::string, std::pair<double, double>> Engine::Sizes()
{
	std::lock_guard<std::mutex> lock(d_->m);
	std::map<std::string, std::pair<double, double>> out;
	for (const auto &kv : d_->rts)
		out[kv.first] = {kv.second.vals[(int)Prop::W], kv.second.vals[(int)Prop::H]};
	return out;
}

Doc Engine::GetDoc()
{
	std::lock_guard<std::mutex> lock(d_->m);
	return d_->doc;
}

} // namespace title
} // namespace myobs
