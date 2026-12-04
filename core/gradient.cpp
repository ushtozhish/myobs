// MyOBS gradients (gradient.hpp): the CPU maths, the settings and the GPU ramp shared by the titles and
// the «Цвет» input.
#include "gradient.hpp"

#include <graphics/graphics.h>
#include <graphics/vec2.h>

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace myobs {

const char *const kGradientShader = R"(
/* ---- gradient (core/gradient.hpp) ---- */
uniform float grad_mode;   /* < 0 the caller's solid colour; 0 linear, 1 radial, 2 diamond, 3 conic */
uniform float2 grad_center;
uniform float2 grad_dir;
uniform float grad_len;
uniform float grad_angle;
uniform float ramp_n;
uniform texture2d ramp;

sampler_state rampsamp {
	Filter    = Linear;
	AddressU  = Clamp;
	AddressV  = Clamp;
};

float4 GradientColor(float2 p, float2 uv, float2 size)
{
	float2 cp = grad_center * size;
	float t = 0.0;
	if (grad_mode < 0.5) {
		t = 0.5 + dot(p - cp, grad_dir) / grad_len;
	} else if (grad_mode < 2.5) {
		float2 q = (uv - grad_center) * 2.0 / grad_len;
		t = grad_mode < 1.5 ? length(q) : abs(q.x) + abs(q.y);
	} else {
		float ang = atan2(cp.y - p.y, p.x - cp.x) - grad_angle;
		t = frac(ang / 6.2831853);
	}
	t = saturate(t);
	float4 c = ramp.Sample(rampsamp, float2((t * (ramp_n - 1.0) + 0.5) / ramp_n, 0.5));
	/* dithering (interleaved gradient noise, +-0.5 of a code value): no bands in 8 bits */
	float2 fp = floor(p) + float2(0.5, 0.5);
	float n = frac(52.9829189 * frac(dot(fp, float2(0.06711056, 0.00583715)))) - 0.5;
	if (c.a < 0.998)
		c.a = saturate(c.a + n / 255.0);
	c.rgb = clamp(c.rgb + float3(n, n, n) / 255.0, float3(0.0, 0.0, 0.0), float3(c.a, c.a, c.a));
	return c;
}
)";

namespace {

constexpr int kRampN = 1024; /* texels of the gradient ramp */

float Unit(double v, double lo, double hi, double def)
{
	return std::isfinite(v) ? (float)std::clamp(v, lo, hi) : (float)def;
}

void SortStops(std::vector<GradientStop> &stops)
{
	std::stable_sort(stops.begin(), stops.end(), [](const GradientStop &a, const GradientStop &b) { return a.pos < b.pos; });
}

} // namespace

void PremulAbgr(uint32_t abgr, float opacity, float out[4])
{
	const float a = (float)((abgr >> 24) & 0xFF) / 255.0f * opacity;
	out[0] = (float)(abgr & 0xFF) / 255.0f * a;
	out[1] = (float)((abgr >> 8) & 0xFF) / 255.0f * a;
	out[2] = (float)((abgr >> 16) & 0xFF) / 255.0f * a;
	out[3] = a;
}

Gradient ReadGradient(obs_data_t *s)
{
	Gradient g;
	g.type = (GradientType)std::clamp((int)obs_data_get_int(s, "grad_type"), 0, 3);
	const double angle = obs_data_get_double(s, "grad_angle");
	g.angle = std::isfinite(angle) ? (float)std::fmod(std::fmod(angle, 360.0) + 360.0, 360.0) : 0.0f;
	g.cx = Unit(obs_data_get_double(s, "grad_cx"), -1.0, 2.0, 0.5);
	g.cy = Unit(obs_data_get_double(s, "grad_cy"), -1.0, 2.0, 0.5);
	g.scale = Unit(obs_data_get_double(s, "grad_scale"), 0.05, 10.0, 1.0);
	if (!obs_data_has_user_value(s, "grad_scale") && !obs_data_has_default_value(s, "grad_scale"))
		g.scale = 1.0f;
	if (!obs_data_has_user_value(s, "grad_cx") && !obs_data_has_default_value(s, "grad_cx"))
		g.cx = 0.5f;
	if (!obs_data_has_user_value(s, "grad_cy") && !obs_data_has_default_value(s, "grad_cy"))
		g.cy = 0.5f;
	obs_data_array_t *arr = obs_data_get_array(s, "grad_stops");
	if (arr) {
		const size_t n = obs_data_array_count(arr);
		for (size_t i = 0; i < n && (int)g.stops.size() < kMaxGradientStops; i++) {
			obs_data_t *o = obs_data_array_item(arr, i);
			GradientStop st;
			st.pos = Unit(obs_data_get_double(o, "pos"), 0.0, 1.0, 0.0);
			st.color = (uint32_t)obs_data_get_int(o, "color");
			g.stops.push_back(st);
			obs_data_release(o);
		}
		obs_data_array_release(arr);
	}
	if (g.stops.size() < 2)
		g.stops.clear();
	SortStops(g.stops);
	return g;
}

void WriteGradient(obs_data_t *s, const Gradient &g)
{
	obs_data_set_int(s, "grad_type", (int)g.type);
	obs_data_set_double(s, "grad_angle", g.angle);
	obs_data_set_double(s, "grad_cx", g.cx);
	obs_data_set_double(s, "grad_cy", g.cy);
	obs_data_set_double(s, "grad_scale", g.scale);
	obs_data_array_t *arr = obs_data_array_create();
	std::vector<GradientStop> stops = g.stops;
	SortStops(stops);
	for (const GradientStop &st : stops) {
		obs_data_t *o = obs_data_create();
		obs_data_set_double(o, "pos", std::clamp(st.pos, 0.0f, 1.0f));
		obs_data_set_int(o, "color", st.color);
		obs_data_array_push_back(arr, o);
		obs_data_release(o);
	}
	obs_data_set_array(s, "grad_stops", arr);
	obs_data_array_release(arr);
}

float GradientT(const Gradient &g, float x, float y, float w, float h)
{
	if (w <= 0 || h <= 0)
		return 0.0f;
	const float cx = g.cx * w, cy = g.cy * h;
	const float sc = std::max(0.01f, g.scale);
	const float rad = g.angle * 3.14159265f / 180.0f;
	float t = 0.0f;
	switch (g.type) {
	case GradientType::Linear: {
		const float dx = std::cos(rad), dy = -std::sin(rad);
		const float len = std::max(1.0f, sc * (std::fabs(w * dx) + std::fabs(h * dy)));
		t = 0.5f + ((x - cx) * dx + (y - cy) * dy) / len;
		break;
	}
	case GradientType::Radial:
	case GradientType::Diamond: {
		const float qx = (x / w - g.cx) * 2.0f / sc, qy = (y / h - g.cy) * 2.0f / sc;
		t = g.type == GradientType::Radial ? std::sqrt(qx * qx + qy * qy) : std::fabs(qx) + std::fabs(qy);
		break;
	}
	case GradientType::Conic: {
		const float a = std::atan2(cy - y, x - cx) - rad;
		const float f = a / 6.2831853f;
		t = f - std::floor(f);
		break;
	}
	}
	return std::clamp(t, 0.0f, 1.0f);
}

void GradientRamp(const Gradient &g, int n, float *rgba)
{
	std::vector<GradientStop> stops = g.stops;
	SortStops(stops);
	if (stops.empty())
		stops.push_back({0.0f, 0xFF000000});
	for (int i = 0; i < n; i++) {
		const float t = n > 1 ? (float)i / (float)(n - 1) : 0.0f;
		float c[4];
		if (t <= stops.front().pos) {
			PremulAbgr(stops.front().color, 1.0f, c);
		} else if (t >= stops.back().pos) {
			PremulAbgr(stops.back().color, 1.0f, c);
		} else {
			size_t k = 1;
			while (k < stops.size() - 1 && stops[k].pos < t)
				k++;
			const GradientStop &a = stops[k - 1], &b = stops[k];
			const float span = b.pos - a.pos;
			const float f = span > 1e-6f ? (t - a.pos) / span : 1.0f;
			float ca[4], cb[4];
			PremulAbgr(a.color, 1.0f, ca);
			PremulAbgr(b.color, 1.0f, cb);
			/* premultiplied: a transparent stop fades without a dark or light fringe */
			for (int j = 0; j < 4; j++)
				c[j] = ca[j] + (cb[j] - ca[j]) * f;
		}
		for (int j = 0; j < 4; j++)
			rgba[i * 4 + j] = c[j];
	}
}

void GradientGpu::Update(const Gradient &g)
{
	char sig[64];
	std::string key;
	for (const GradientStop &gs : g.stops) {
		std::snprintf(sig, sizeof(sig), "%.5f:%08x;", gs.pos, gs.color);
		key += sig;
	}
	if (ramp_ && key == sig_)
		return;
	static thread_local std::vector<float> data;
	data.resize(kRampN * 4);
	GradientRamp(g, kRampN, data.data());
	if (ramp_)
		gs_texture_destroy(ramp_);
	const uint8_t *planes[1] = {reinterpret_cast<const uint8_t *>(data.data())};
	ramp_ = gs_texture_create(kRampN, 1, GS_RGBA32F, 1, planes, 0);
	sig_ = key;
}

void GradientGpu::SetParams(gs_effect_t *fx, const Gradient *g, float w, float h) const
{
	static const Gradient solid;
	const float mode = g ? (float)(int)g->type : -1.0f;
	if (!g)
		g = &solid;
	const float rad = g->angle * 3.14159265f / 180.0f;
	vec2 dir, c;
	dir.x = std::cos(rad);
	dir.y = -std::sin(rad);
	c.x = g->cx;
	c.y = g->cy;
	const float sc = std::max(0.01f, g->scale);
	float len = sc;
	if (g->type == GradientType::Linear)
		len = std::max(1.0f, sc * (std::fabs(w * dir.x) + std::fabs(h * dir.y)));
	gs_effect_set_float(gs_effect_get_param_by_name(fx, "grad_mode"), mode);
	gs_effect_set_vec2(gs_effect_get_param_by_name(fx, "grad_dir"), &dir);
	gs_effect_set_vec2(gs_effect_get_param_by_name(fx, "grad_center"), &c);
	gs_effect_set_float(gs_effect_get_param_by_name(fx, "grad_len"), len);
	gs_effect_set_float(gs_effect_get_param_by_name(fx, "grad_angle"), rad);
	gs_effect_set_float(gs_effect_get_param_by_name(fx, "ramp_n"), (float)kRampN);
	gs_effect_set_texture(gs_effect_get_param_by_name(fx, "ramp"), ramp_);
}

void GradientGpu::Destroy()
{
	if (ramp_)
		gs_texture_destroy(ramp_);
	ramp_ = nullptr;
	sig_.clear();
}

} // namespace myobs
