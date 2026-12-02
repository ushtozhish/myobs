#include "colorgrade.hpp"

#include <graphics/graphics.h>
#include <util/platform.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <mutex>
#include <sstream>

namespace myobs {

namespace {
constexpr float kLumaR = 0.2126f, kLumaG = 0.7152f, kLumaB = 0.0722f;
constexpr float kPi = 3.14159265358979323846f;

bool CurveIdentity(const std::vector<CurvePoint> &pts)
{
	if (pts.size() < 2)
		return true;
	for (const CurvePoint &p : pts)
		if (std::fabs(p.x - p.y) > 1e-5f)
			return false;
	return true;
}
} // namespace

bool Grade::IsIdentity() const
{
	if (bypass)
		return true;
	auto wheel0 = [](const GradeWheel &w, float rest) { return w.x == 0.0f && w.y == 0.0f && w.master == rest; };
	if (!wheel0(lift, 0.0f) || !wheel0(gamma, 0.0f) || !wheel0(gain, 1.0f) || !wheel0(offset, 0.0f))
		return false;
	if (contrast != 1.0f || saturation != 1.0f || hue != 0.0f || temperature != 0.0f || tint != 0.0f || exposure != 0.0f)
		return false;
	for (const auto &c : curves)
		if (!CurveIdentity(c))
			return false;
	return lutPath.empty() || lutAmount <= 0.0f;
}

/* ---- .cube ---- */

bool ParseCube(const std::string &text, CubeLut &lut, std::string *error)
{
	lut = CubeLut();
	std::istringstream in(text);
	std::string line;
	int size1 = 0, size3 = 0;
	auto fail = [error](const std::string &e) {
		if (error)
			*error = e;
		return false;
	};
	while (std::getline(in, line)) {
		if (!line.empty() && line.back() == '\r')
			line.pop_back();
		const size_t first = line.find_first_not_of(" \t");
		if (first == std::string::npos || line[first] == '#')
			continue;
		std::istringstream ls(line.substr(first));
		std::string key;
		ls >> key;
		if (key == "TITLE") {
			const size_t q1 = line.find('"'), q2 = line.rfind('"');
			if (q1 != std::string::npos && q2 > q1)
				lut.title = line.substr(q1 + 1, q2 - q1 - 1);
		} else if (key == "LUT_1D_SIZE") {
			ls >> size1;
		} else if (key == "LUT_3D_SIZE") {
			ls >> size3;
		} else if (key == "DOMAIN_MIN") {
			ls >> lut.domainMin[0] >> lut.domainMin[1] >> lut.domainMin[2];
		} else if (key == "DOMAIN_MAX") {
			ls >> lut.domainMax[0] >> lut.domainMax[1] >> lut.domainMax[2];
		} else if (key == "LUT_1D_INPUT_RANGE" || key == "LUT_3D_INPUT_RANGE") {
			float a = 0, b = 1;
			ls >> a >> b;
			for (int c = 0; c < 3; c++) {
				lut.domainMin[c] = a;
				lut.domainMax[c] = b;
			}
		} else if ((key[0] >= '0' && key[0] <= '9') || key[0] == '-' || key[0] == '+' || key[0] == '.') {
			float v[3];
			std::istringstream vs(line.substr(first));
			if (!(vs >> v[0] >> v[1] >> v[2]))
				return fail("bad data line: " + line);
			lut.data.insert(lut.data.end(), v, v + 3);
		} else {
			/* unknown keywords are skipped (other tools add their own) */
		}
	}
	if (size3 > 0) {
		lut.is3d = true;
		lut.size = size3;
	} else {
		lut.size = size1;
	}
	if (lut.size < 2 || lut.size > 256)
		return fail("no LUT_1D_SIZE / LUT_3D_SIZE (2..256)");
	const size_t want = (size_t)(lut.is3d ? lut.size * lut.size * lut.size : lut.size) * 3;
	if (lut.data.size() != want)
		return fail("expected " + std::to_string(want / 3) + " entries, found " + std::to_string(lut.data.size() / 3));
	for (int c = 0; c < 3; c++)
		if (!(lut.domainMax[c] > lut.domainMin[c]))
			return fail("DOMAIN_MAX must be above DOMAIN_MIN");
	return true;
}

bool LoadCube(const std::string &path, CubeLut &lut, std::string *error)
{
	char *text = os_quick_read_utf8_file(path.c_str());
	if (!text) {
		if (error)
			*error = "cannot read " + path;
		return false;
	}
	const bool ok = ParseCube(text, lut, error);
	bfree(text);
	return ok;
}

/* ---- maths ---- */

float SrgbEncode(float v)
{
	const float a = std::fabs(v);
	const float e = a <= 0.0031308f ? 12.92f * a : 1.055f * std::pow(a, 1.0f / 2.4f) - 0.055f;
	return v < 0.0f ? -e : e;
}

float SrgbDecode(float v)
{
	const float a = std::fabs(v);
	const float d = a <= 0.04045f ? a / 12.92f : std::pow((a + 0.055f) / 1.055f, 2.4f);
	return v < 0.0f ? -d : d;
}

void WheelRgb(float x, float y, float rgb[3])
{
	/* Rec.709 YCbCr -> RGB with Y = 0: Cb = x, Cr = y (the vectorscope's axes) */
	rgb[0] = 1.5748f * y;
	rgb[1] = -0.1873f * x - 0.4681f * y;
	rgb[2] = 1.8556f * x;
}

GradeParams MakeParams(const Grade &g, const CubeLut *lut)
{
	GradeParams p = {};
	/* white balance: ±100 = ±half a stop on R and B (temperature) or G (tint), luma kept */
	const float t = std::clamp(g.temperature, -100.0f, 100.0f) / 100.0f;
	const float n = std::clamp(g.tint, -100.0f, 100.0f) / 100.0f;
	float wb[3] = {std::exp2(0.5f * t), std::exp2(-0.5f * n), std::exp2(-0.5f * t)};
	const float norm = kLumaR * wb[0] + kLumaG * wb[1] + kLumaB * wb[2];
	const float exposure = std::exp2(std::clamp(g.exposure, -10.0f, 10.0f));
	float lw[3], gw[3], kw[3], ow[3];
	WheelRgb(g.lift.x, g.lift.y, lw);
	WheelRgb(g.gamma.x, g.gamma.y, gw);
	WheelRgb(g.gain.x, g.gain.y, kw);
	WheelRgb(g.offset.x, g.offset.y, ow);
	for (int c = 0; c < 3; c++) {
		p.wb[c] = wb[c] / norm * exposure;
		p.offset[c] = g.offset.master + 0.25f * ow[c];
		p.lift[c] = g.lift.master + 0.25f * lw[c];
		p.gain[c] = std::max(0.0f, g.gain.master * (1.0f + 0.5f * kw[c]));
		p.gammaExp[c] = std::exp2(-(g.gamma.master + 0.5f * gw[c]));
	}
	p.contrast = g.contrast;
	p.pivot = g.pivot;
	p.sat = std::max(0.0f, g.saturation);
	/* rotation around the grey axis k = (1,1,1)/sqrt(3): Rodrigues */
	const float a = g.hue * kPi / 180.0f, c = std::cos(a), s = std::sin(a), k = 1.0f / std::sqrt(3.0f);
	const float oc = (1.0f - c) / 3.0f, ks = k * s;
	const float m[9] = {c + oc, oc - ks, oc + ks, oc + ks, c + oc, oc - ks, oc - ks, oc + ks, c + oc};
	std::memcpy(p.hue, m, sizeof(m));
	p.lutKind = lut && lut->Valid() && !g.lutPath.empty() && g.lutAmount > 0.0f ? (lut->is3d ? 2 : 1) : 0;
	p.lutAmount = std::clamp(g.lutAmount, 0.0f, 1.0f);
	p.curves = false;
	for (const auto &cv : g.curves)
		p.curves = p.curves || !CurveIdentity(cv);
	return p;
}

float CurveValue(const std::vector<CurvePoint> &in, float x)
{
	if (in.size() < 2)
		return x;
	std::vector<CurvePoint> pts = in;
	std::sort(pts.begin(), pts.end(), [](const CurvePoint &a, const CurvePoint &b) { return a.x < b.x; });
	const size_t n = pts.size();
	if (x <= pts[0].x)
		return pts[0].y;
	if (x >= pts[n - 1].x)
		return pts[n - 1].y;
	/* monotone cubic (Fritsch-Carlson): no overshoot between the points */
	std::vector<float> d(n - 1), m(n);
	for (size_t i = 0; i + 1 < n; i++) {
		const float dx = std::max(1e-6f, pts[i + 1].x - pts[i].x);
		d[i] = (pts[i + 1].y - pts[i].y) / dx;
	}
	m[0] = d[0];
	m[n - 1] = d[n - 2];
	for (size_t i = 1; i + 1 < n; i++)
		m[i] = d[i - 1] * d[i] <= 0.0f ? 0.0f : (d[i - 1] + d[i]) / 2.0f;
	for (size_t i = 0; i + 1 < n; i++) {
		if (d[i] == 0.0f) {
			m[i] = m[i + 1] = 0.0f;
			continue;
		}
		const float a = m[i] / d[i], b = m[i + 1] / d[i], h = a * a + b * b;
		if (h > 9.0f) {
			const float t = 3.0f / std::sqrt(h);
			m[i] = t * a * d[i];
			m[i + 1] = t * b * d[i];
		}
	}
	size_t i = 0;
	while (i + 2 < n && x > pts[i + 1].x)
		i++;
	const float h = std::max(1e-6f, pts[i + 1].x - pts[i].x), t = (x - pts[i].x) / h;
	const float t2 = t * t, t3 = t2 * t;
	return (2 * t3 - 3 * t2 + 1) * pts[i].y + (t3 - 2 * t2 + t) * h * m[i] + (-2 * t3 + 3 * t2) * pts[i + 1].y +
	       (t3 - t2) * h * m[i + 1];
}

std::vector<float> BakeCurves(const Grade &g)
{
	bool any = false;
	for (const auto &c : g.curves)
		any = any || !CurveIdentity(c);
	if (!any)
		return {};
	std::vector<float> t((size_t)kCurveSize * 3);
	for (int i = 0; i < kCurveSize; i++) {
		const float x = (float)i / (kCurveSize - 1);
		const float m = CurveValue(g.curves[0], x);
		for (int c = 0; c < 3; c++)
			t[(size_t)i * 3 + c] = CurveValue(g.curves[1 + c], std::clamp(m, 0.0f, 1.0f));
	}
	return t;
}

namespace {
/* linear interpolation in a table of n entries over 0..1 (as the shader does it with point samples) */
inline void TableIndex(float v, int n, int &i0, float &f)
{
	const float p = std::clamp(v, 0.0f, 1.0f) * (float)(n - 1);
	i0 = std::min((int)std::floor(p), n - 2);
	f = p - (float)i0;
}
} // namespace

void LutLookup(const CubeLut &lut, const float in[3], float out[3])
{
	const int n = lut.size;
	float u[3];
	for (int c = 0; c < 3; c++)
		u[c] = (in[c] - lut.domainMin[c]) / (lut.domainMax[c] - lut.domainMin[c]);
	if (!lut.is3d) {
		for (int c = 0; c < 3; c++) {
			int i0;
			float f;
			TableIndex(u[c], n, i0, f);
			out[c] = lut.data[(size_t)i0 * 3 + c] * (1 - f) + lut.data[(size_t)(i0 + 1) * 3 + c] * f;
		}
		return;
	}
	int i[3];
	float f[3];
	for (int c = 0; c < 3; c++)
		TableIndex(u[c], n, i[c], f[c]);
	auto at = [&](int r, int g, int b, int c) { return lut.data[(((size_t)b * n + g) * n + r) * 3 + c]; };
	for (int c = 0; c < 3; c++) {
		const float c00 = at(i[0], i[1], i[2], c) * (1 - f[0]) + at(i[0] + 1, i[1], i[2], c) * f[0];
		const float c10 = at(i[0], i[1] + 1, i[2], c) * (1 - f[0]) + at(i[0] + 1, i[1] + 1, i[2], c) * f[0];
		const float c01 = at(i[0], i[1], i[2] + 1, c) * (1 - f[0]) + at(i[0] + 1, i[1], i[2] + 1, c) * f[0];
		const float c11 = at(i[0], i[1] + 1, i[2] + 1, c) * (1 - f[0]) + at(i[0] + 1, i[1] + 1, i[2] + 1, c) * f[0];
		const float c0 = c00 * (1 - f[1]) + c10 * f[1];
		const float c1 = c01 * (1 - f[1]) + c11 * f[1];
		out[c] = c0 * (1 - f[2]) + c1 * f[2];
	}
}

void ApplyGrade(const GradeParams &p, const CubeLut *lut, const std::vector<float> &curveTable, float rgb[3])
{
	float v[3];
	for (int c = 0; c < 3; c++)
		v[c] = SrgbEncode(rgb[c] * p.wb[c]);
	for (int c = 0; c < 3; c++) {
		float x = v[c] + p.offset[c];
		x = p.gain[c] * (x + p.lift[c] * (1.0f - x));
		x = x > 0.0f ? std::pow(x, p.gammaExp[c]) : x;
		v[c] = (x - p.pivot) * p.contrast + p.pivot;
	}
	float h[3];
	for (int r = 0; r < 3; r++)
		h[r] = p.hue[r * 3] * v[0] + p.hue[r * 3 + 1] * v[1] + p.hue[r * 3 + 2] * v[2];
	const float l = kLumaR * h[0] + kLumaG * h[1] + kLumaB * h[2];
	for (int c = 0; c < 3; c++)
		v[c] = l + (h[c] - l) * p.sat;
	if (p.curves && curveTable.size() == (size_t)kCurveSize * 3)
		for (int c = 0; c < 3; c++) {
			int i0;
			float f;
			TableIndex(v[c], kCurveSize, i0, f);
			v[c] = curveTable[(size_t)i0 * 3 + c] * (1 - f) + curveTable[(size_t)(i0 + 1) * 3 + c] * f;
		}
	if (p.lutKind && lut && lut->Valid()) {
		float o[3];
		LutLookup(*lut, v, o);
		for (int c = 0; c < 3; c++)
			v[c] = v[c] + (o[c] - v[c]) * p.lutAmount;
	}
	for (int c = 0; c < 3; c++)
		rgb[c] = SrgbDecode(v[c]);
}

/* ---- settings ---- */

obs_data_t *GradeToData(const Grade &g)
{
	obs_data_t *d = obs_data_create();
	auto wheel = [d](const char *n, const GradeWheel &w) {
		obs_data_set_double(d, (std::string(n) + "_x").c_str(), w.x);
		obs_data_set_double(d, (std::string(n) + "_y").c_str(), w.y);
		obs_data_set_double(d, (std::string(n) + "_m").c_str(), w.master);
	};
	wheel("lift", g.lift);
	wheel("gamma", g.gamma);
	wheel("gain", g.gain);
	wheel("offset", g.offset);
	obs_data_set_double(d, "contrast", g.contrast);
	obs_data_set_double(d, "pivot", g.pivot);
	obs_data_set_double(d, "saturation", g.saturation);
	obs_data_set_double(d, "hue", g.hue);
	obs_data_set_double(d, "temperature", g.temperature);
	obs_data_set_double(d, "tint", g.tint);
	obs_data_set_double(d, "exposure", g.exposure);
	for (int c = 0; c < 4; c++) {
		obs_data_array_t *arr = obs_data_array_create();
		for (const CurvePoint &p : g.curves[c]) {
			obs_data_t *o = obs_data_create();
			obs_data_set_double(o, "x", p.x);
			obs_data_set_double(o, "y", p.y);
			obs_data_array_push_back(arr, o);
			obs_data_release(o);
		}
		obs_data_set_array(d, ("curve" + std::to_string(c)).c_str(), arr);
		obs_data_array_release(arr);
	}
	obs_data_set_string(d, "lut", g.lutPath.c_str());
	obs_data_set_double(d, "lut_amount", g.lutAmount);
	obs_data_set_bool(d, "bypass", g.bypass);
	return d;
}

Grade GradeFromData(obs_data_t *d)
{
	Grade g;
	if (!d)
		return g;
	auto num = [d](const char *n, float def) {
		return obs_data_has_user_value(d, n) ? (float)obs_data_get_double(d, n) : def;
	};
	auto wheel = [&num](const char *n, GradeWheel &w, float rest) {
		w.x = std::clamp(num((std::string(n) + "_x").c_str(), 0.0f), -1.0f, 1.0f);
		w.y = std::clamp(num((std::string(n) + "_y").c_str(), 0.0f), -1.0f, 1.0f);
		w.master = num((std::string(n) + "_m").c_str(), rest);
	};
	wheel("lift", g.lift, 0.0f);
	wheel("gamma", g.gamma, 0.0f);
	wheel("gain", g.gain, 1.0f);
	wheel("offset", g.offset, 0.0f);
	g.contrast = num("contrast", 1.0f);
	g.pivot = num("pivot", 0.435f);
	g.saturation = num("saturation", 1.0f);
	g.hue = num("hue", 0.0f);
	g.temperature = num("temperature", 0.0f);
	g.tint = num("tint", 0.0f);
	g.exposure = num("exposure", 0.0f);
	for (int c = 0; c < 4; c++) {
		obs_data_array_t *arr = obs_data_get_array(d, ("curve" + std::to_string(c)).c_str());
		const size_t n = arr ? obs_data_array_count(arr) : 0;
		for (size_t i = 0; i < n; i++) {
			obs_data_t *o = obs_data_array_item(arr, i);
			g.curves[c].push_back({std::clamp((float)obs_data_get_double(o, "x"), 0.0f, 1.0f),
					       std::clamp((float)obs_data_get_double(o, "y"), 0.0f, 1.0f)});
			obs_data_release(o);
		}
		obs_data_array_release(arr);
		std::sort(g.curves[c].begin(), g.curves[c].end(), [](const CurvePoint &a, const CurvePoint &b) { return a.x < b.x; });
	}
	g.lutPath = obs_data_get_string(d, "lut");
	g.lutAmount = num("lut_amount", 1.0f);
	g.bypass = obs_data_get_bool(d, "bypass");
	return g;
}

std::string GradeToJson(const Grade &g)
{
	obs_data_t *d = GradeToData(g);
	std::string s = obs_data_get_json(d);
	obs_data_release(d);
	return s;
}

Grade GradeFromJson(const std::string &json)
{
	obs_data_t *d = obs_data_create_from_json(json.c_str());
	Grade g = GradeFromData(d);
	obs_data_release(d);
	return g;
}

/* ---- the filter ---- */

namespace {

const char *kEffect = R"(
uniform float4x4 ViewProj;
uniform texture2d image;
uniform texture2d curve_tex;
uniform texture2d lut1d;
uniform texture3d lut3d;
uniform float3 wb;
uniform float3 offs;
uniform float3 lift;
uniform float3 gain;
uniform float3 gexp;
uniform float contrast;
uniform float pivot;
uniform float sat;
uniform float3 hue0;
uniform float3 hue1;
uniform float3 hue2;
uniform float use_curves;
uniform float lut_kind;
uniform float lut_size;
uniform float lut_amount;
uniform float3 dom_min;
uniform float3 dom_scale;

sampler_state imgSampler {
	Filter   = Linear;
	AddressU = Clamp;
	AddressV = Clamp;
};

sampler_state ptSampler {
	Filter   = Point;
	AddressU = Clamp;
	AddressV = Clamp;
	AddressW = Clamp;
};

struct VertData {
	float4 pos : POSITION;
	float2 uv  : TEXCOORD0;
};

VertData VSDefault(VertData v_in)
{
	VertData vert_out;
	vert_out.pos = mul(float4(v_in.pos.xyz, 1.0), ViewProj);
	vert_out.uv = v_in.uv;
	return vert_out;
}

float enc1(float u)
{
	float a = abs(u);
	float e = (a <= 0.0031308) ? (12.92 * a) : (1.055 * pow(a, 1.0 / 2.4) - 0.055);
	return (u < 0.0) ? -e : e;
}

float dec1(float u)
{
	float a = abs(u);
	float d = (a <= 0.04045) ? (a / 12.92) : pow((a + 0.055) / 1.055, 2.4);
	return (u < 0.0) ? -d : d;
}

float gam1(float v, float e)
{
	return (v > 0.0) ? pow(v, e) : v;
}

float4 tab(float v)
{
	float p = saturate(v) * 1023.0;
	float i0 = min(floor(p), 1022.0);
	float f = p - i0;
	float4 a = curve_tex.Sample(ptSampler, float2((i0 + 0.5) / 1024.0, 0.5));
	float4 b = curve_tex.Sample(ptSampler, float2((i0 + 1.5) / 1024.0, 0.5));
	return lerp(a, b, f);
}

float4 lut1(float v)
{
	float n = lut_size;
	float p = saturate(v) * (n - 1.0);
	float i0 = min(floor(p), n - 2.0);
	float f = p - i0;
	float4 a = lut1d.Sample(ptSampler, float2((i0 + 0.5) / n, 0.5));
	float4 b = lut1d.Sample(ptSampler, float2((i0 + 1.5) / n, 0.5));
	return lerp(a, b, f);
}

float3 lut3(float3 c)
{
	float n = lut_size;
	float3 p = saturate(c) * (n - 1.0);
	float3 i0 = min(floor(p), float3(n - 2.0, n - 2.0, n - 2.0));
	float3 f = p - i0;
	float3 b = (i0 + 0.5) / n;
	float d = 1.0 / n;
	float3 c000 = lut3d.Sample(ptSampler, b).rgb;
	float3 c100 = lut3d.Sample(ptSampler, b + float3(d, 0.0, 0.0)).rgb;
	float3 c010 = lut3d.Sample(ptSampler, b + float3(0.0, d, 0.0)).rgb;
	float3 c110 = lut3d.Sample(ptSampler, b + float3(d, d, 0.0)).rgb;
	float3 c001 = lut3d.Sample(ptSampler, b + float3(0.0, 0.0, d)).rgb;
	float3 c101 = lut3d.Sample(ptSampler, b + float3(d, 0.0, d)).rgb;
	float3 c011 = lut3d.Sample(ptSampler, b + float3(0.0, d, d)).rgb;
	float3 c111 = lut3d.Sample(ptSampler, b + float3(d, d, d)).rgb;
	float3 c00 = lerp(c000, c100, f.x);
	float3 c10 = lerp(c010, c110, f.x);
	float3 c01 = lerp(c001, c101, f.x);
	float3 c11 = lerp(c011, c111, f.x);
	return lerp(lerp(c00, c10, f.y), lerp(c01, c11, f.y), f.z);
}

float4 PSGrade(VertData v_in) : TARGET
{
	float4 c = image.Sample(imgSampler, v_in.uv);
	float a = c.a;
	float3 v = (a > 0.0) ? (c.rgb / a) : float3(0.0, 0.0, 0.0);
	v = v * wb;
	v = float3(enc1(v.x), enc1(v.y), enc1(v.z));
	v = v + offs;
	v = gain * (v + lift * (1.0 - v));
	v = float3(gam1(v.x, gexp.x), gam1(v.y, gexp.y), gam1(v.z, gexp.z));
	v = (v - pivot) * contrast + pivot;
	v = float3(dot(hue0, v), dot(hue1, v), dot(hue2, v));
	float l = dot(v, float3(0.2126, 0.7152, 0.0722));
	v = l + (v - l) * sat;
	if (use_curves > 0.5)
		v = float3(tab(v.x).x, tab(v.y).y, tab(v.z).z);
	if (lut_kind > 0.5) {
		float3 u = (v - dom_min) * dom_scale;
		float3 o;
		if (lut_kind > 1.5)
			o = lut3(u);
		else
			o = float3(lut1(u.x).x, lut1(u.y).y, lut1(u.z).z);
		v = lerp(v, o, lut_amount);
	}
	v = float3(dec1(v.x), dec1(v.y), dec1(v.z));
	return float4(v * a, a);
}

technique Draw
{
	pass
	{
		vertex_shader = VSDefault(v_in);
		pixel_shader  = PSGrade(v_in);
	}
}
)";

struct GradeFilter {
	obs_source_t *self = nullptr;
	std::mutex m;
	Grade grade;
	GradeParams params = {};
	std::vector<float> curves;
	std::shared_ptr<CubeLut> lut;
	std::string lutFile; // loaded from
	std::string lutError;
	bool dirty = true; // textures to rebuild (graphics thread)
	gs_effect_t *effect = nullptr;
	gs_texture_t *curveTex = nullptr, *lut1 = nullptr, *lut3 = nullptr;
};

void DestroyTextures(GradeFilter *f)
{
	if (f->curveTex)
		gs_texture_destroy(f->curveTex);
	if (f->lut1)
		gs_texture_destroy(f->lut1);
	if (f->lut3)
		gs_voltexture_destroy(f->lut3);
	f->curveTex = f->lut1 = f->lut3 = nullptr;
}

/* graphics thread, f->m held */
void BuildTextures(GradeFilter *f)
{
	DestroyTextures(f);
	if (!f->curves.empty()) {
		std::vector<float> rgba((size_t)kCurveSize * 4);
		for (int i = 0; i < kCurveSize; i++) {
			for (int c = 0; c < 3; c++)
				rgba[(size_t)i * 4 + c] = f->curves[(size_t)i * 3 + c];
			rgba[(size_t)i * 4 + 3] = 1.0f;
		}
		const uint8_t *data = reinterpret_cast<const uint8_t *>(rgba.data());
		f->curveTex = gs_texture_create(kCurveSize, 1, GS_RGBA32F, 1, &data, 0);
	}
	if (f->lut && f->lut->Valid()) {
		const CubeLut &l = *f->lut;
		const size_t n = l.is3d ? (size_t)l.size * l.size * l.size : (size_t)l.size;
		std::vector<float> rgba(n * 4);
		for (size_t i = 0; i < n; i++) {
			for (int c = 0; c < 3; c++)
				rgba[i * 4 + c] = l.data[i * 3 + c];
			rgba[i * 4 + 3] = 1.0f;
		}
		const uint8_t *data = reinterpret_cast<const uint8_t *>(rgba.data());
		if (l.is3d)
			f->lut3 = gs_voltexture_create((uint32_t)l.size, (uint32_t)l.size, (uint32_t)l.size, GS_RGBA32F, 1, &data, 0);
		else
			f->lut1 = gs_texture_create((uint32_t)l.size, 1, GS_RGBA32F, 1, &data, 0);
	}
	f->dirty = false;
}

void Update(void *data, obs_data_t *settings)
{
	auto *f = static_cast<GradeFilter *>(data);
	Grade g = GradeFromData(settings);
	std::shared_ptr<CubeLut> lut;
	std::string err;
	{
		std::lock_guard<std::mutex> lock(f->m);
		if (g.lutPath == f->lutFile)
			lut = f->lut;
		err = f->lutError;
	}
	if (g.lutPath.empty()) {
		lut.reset();
		err.clear();
	} else if (!lut && (err.empty() || g.lutPath != f->lutFile)) {
		auto l = std::make_shared<CubeLut>();
		err.clear();
		if (LoadCube(g.lutPath, *l, &err))
			lut = l;
		else
			blog(LOG_WARNING, "[MyOBS Color] LUT %s: %s", g.lutPath.c_str(), err.c_str());
	}
	std::lock_guard<std::mutex> lock(f->m);
	f->lutFile = g.lutPath;
	f->lutError = err;
	f->lut = lut;
	f->grade = g;
	f->params = MakeParams(g, lut.get());
	f->curves = BakeCurves(g);
	f->dirty = true;
}

void *Create(obs_data_t *settings, obs_source_t *source)
{
	auto *f = new GradeFilter();
	f->self = source;
	obs_enter_graphics();
	char *err = nullptr;
	f->effect = gs_effect_create(kEffect, "myobs_color_grade.effect", &err);
	if (!f->effect)
		blog(LOG_ERROR, "[MyOBS Color] shader: %s", err ? err : "?");
	bfree(err);
	obs_leave_graphics();
	Update(f, settings);
	return f;
}

void Destroy(void *data)
{
	auto *f = static_cast<GradeFilter *>(data);
	obs_enter_graphics();
	DestroyTextures(f);
	if (f->effect)
		gs_effect_destroy(f->effect);
	obs_leave_graphics();
	delete f;
}

void SetVec3(gs_effect_t *e, const char *name, const float *v)
{
	vec3 x;
	vec3_set(&x, v[0], v[1], v[2]);
	gs_effect_set_vec3(gs_effect_get_param_by_name(e, name), &x);
}

void Render(void *data, gs_effect_t *)
{
	auto *f = static_cast<GradeFilter *>(data);
	std::lock_guard<std::mutex> lock(f->m);
	if (!f->effect || f->grade.IsIdentity()) {
		obs_source_skip_video_filter(f->self);
		return;
	}
	if (f->dirty)
		BuildTextures(f);
	const enum gs_color_space spaces[] = {GS_CS_SRGB, GS_CS_SRGB_16F, GS_CS_709_EXTENDED};
	const enum gs_color_space space = obs_source_get_color_space(obs_filter_get_target(f->self), 3, spaces);
	/* 16-bit float in between: the input is not rounded to 8 bits before the grade */
	if (!obs_source_process_filter_begin_with_color_space(f->self, GS_RGBA16F,
							      space == GS_CS_709_EXTENDED ? GS_CS_709_EXTENDED : GS_CS_SRGB_16F,
							      OBS_NO_DIRECT_RENDERING))
		return;
	gs_effect_t *e = f->effect;
	const GradeParams &p = f->params;
	SetVec3(e, "wb", p.wb);
	SetVec3(e, "offs", p.offset);
	SetVec3(e, "lift", p.lift);
	SetVec3(e, "gain", p.gain);
	SetVec3(e, "gexp", p.gammaExp);
	gs_effect_set_float(gs_effect_get_param_by_name(e, "contrast"), p.contrast);
	gs_effect_set_float(gs_effect_get_param_by_name(e, "pivot"), p.pivot);
	gs_effect_set_float(gs_effect_get_param_by_name(e, "sat"), p.sat);
	SetVec3(e, "hue0", p.hue);
	SetVec3(e, "hue1", p.hue + 3);
	SetVec3(e, "hue2", p.hue + 6);
	const bool curves = p.curves && f->curveTex;
	gs_effect_set_float(gs_effect_get_param_by_name(e, "use_curves"), curves ? 1.0f : 0.0f);
	gs_effect_set_texture(gs_effect_get_param_by_name(e, "curve_tex"), f->curveTex);
	int kind = p.lutKind;
	if ((kind == 2 && !f->lut3) || (kind == 1 && !f->lut1))
		kind = 0;
	gs_effect_set_float(gs_effect_get_param_by_name(e, "lut_kind"), (float)kind);
	gs_effect_set_texture(gs_effect_get_param_by_name(e, "lut1d"), f->lut1);
	gs_effect_set_texture(gs_effect_get_param_by_name(e, "lut3d"), f->lut3);
	gs_effect_set_float(gs_effect_get_param_by_name(e, "lut_amount"), p.lutAmount);
	float dmin[3] = {0, 0, 0}, dscale[3] = {1, 1, 1};
	if (f->lut)
		for (int c = 0; c < 3; c++) {
			dmin[c] = f->lut->domainMin[c];
			dscale[c] = 1.0f / (f->lut->domainMax[c] - f->lut->domainMin[c]);
		}
	gs_effect_set_float(gs_effect_get_param_by_name(e, "lut_size"), f->lut ? (float)f->lut->size : 2.0f);
	SetVec3(e, "dom_min", dmin);
	SetVec3(e, "dom_scale", dscale);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	obs_source_process_filter_end(f->self, e, 0, 0);
	gs_blend_state_pop();
}

enum gs_color_space ColorSpace(void *data, size_t, const enum gs_color_space *)
{
	auto *f = static_cast<GradeFilter *>(data);
	const enum gs_color_space spaces[] = {GS_CS_SRGB, GS_CS_SRGB_16F, GS_CS_709_EXTENDED};
	return obs_source_get_color_space(obs_filter_get_target(f->self), 3, spaces);
}

obs_source_t *FindFilter(obs_source_t *input)
{
	obs_source_t *found = nullptr;
	obs_source_enum_filters(
		input,
		[](obs_source_t *, obs_source_t *filter, void *param) {
			auto **out = static_cast<obs_source_t **>(param);
			if (!*out && std::strcmp(obs_source_get_id(filter), kGradeFilterId) == 0)
				*out = obs_source_get_ref(filter);
		},
		&found);
	return found; /* new reference or nullptr */
}

} // namespace

void RegisterGradeFilter()
{
	static bool done = false;
	if (done)
		return;
	done = true;
	obs_source_info info = {};
	info.id = kGradeFilterId;
	info.type = OBS_SOURCE_TYPE_FILTER;
	info.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_SRGB;
	info.get_name = [](void *) { return "MyOBS Color"; };
	info.create = Create;
	info.destroy = Destroy;
	info.update = Update;
	info.video_render = Render;
	info.video_get_color_space = ColorSpace;
	obs_register_source(&info);
}

void SetInputGrade(obs_source_t *input, const Grade &g)
{
	if (!input)
		return;
	obs_data_t *d = GradeToData(g);
	obs_source_t *f = FindFilter(input);
	if (f) {
		obs_source_update(f, d);
	} else if (!g.IsIdentity() || !g.lutPath.empty()) {
		f = obs_source_create_private(kGradeFilterId, "MyOBS Color", d);
		if (f)
			obs_source_filter_add(input, f);
	}
	obs_source_release(f);
	obs_data_release(d);
}

Grade InputGrade(obs_source_t *input)
{
	obs_source_t *f = input ? FindFilter(input) : nullptr;
	if (!f)
		return Grade();
	obs_data_t *d = obs_source_get_settings(f);
	Grade g = GradeFromData(d);
	obs_data_release(d);
	obs_source_release(f);
	return g;
}

bool HasInputGrade(obs_source_t *input)
{
	obs_source_t *f = input ? FindFilter(input) : nullptr;
	obs_source_release(f);
	return f != nullptr;
}

void SetInputGradeBypass(obs_source_t *input, bool bypass)
{
	Grade g = InputGrade(input);
	g.bypass = bypass;
	SetInputGrade(input, g);
}

std::string InputGradeLutError(obs_source_t *input)
{
	obs_source_t *f = input ? FindFilter(input) : nullptr;
	if (!f)
		return "";
	auto *gf = static_cast<GradeFilter *>(obs_obj_get_data(f));
	std::string err;
	if (gf) {
		std::lock_guard<std::mutex> lock(gf->m);
		err = gf->lutError;
	}
	obs_source_release(f);
	return err;
}

} // namespace myobs
