// MyOBS «Лицо» - see face.hpp.
#include "face.hpp"
#include "aimatte.hpp"

#include <graphics/graphics.h>
#include <graphics/matrix4.h>
#include <graphics/vec2.h>
#include <graphics/vec4.h>
#include <util/bmem.h>
#include <util/platform.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>

namespace myobs {

namespace {

const char *kFaceEffect = R"(
uniform float4x4 ViewProj;
uniform texture2d image;
uniform texture2d ftex;
uniform texture2d btex;
uniform float2 texel;
uniform int radius;
uniform float sigma_s;
uniform float sigma_r;
uniform float sharp;
uniform float smooth_k;
uniform float even_k;
uniform float bright_k;
uniform float opacity;

sampler_state linSampler {
	Filter   = Linear;
	AddressU = Clamp;
	AddressV = Clamp;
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

float3 enc3(float3 v)
{
	return float3(enc1(v.x), enc1(v.y), enc1(v.z));
}

float3 dec3(float3 v)
{
	return float3(dec1(v.x), dec1(v.y), dec1(v.z));
}

float3 unpremul(float4 c)
{
	return (c.a > 0.0) ? (c.rgb / c.a) : float3(0.0, 0.0, 0.0);
}

float3 ycc(float3 c)
{
	float y = dot(c, float3(0.2126, 0.7152, 0.0722));
	return float3(y, (c.b - y) / 1.8556, (c.r - y) / 1.5748);
}

float3 rgb_of(float3 v)
{
	float r = v.x + 1.5748 * v.z;
	float b = v.x + 1.8556 * v.y;
	float g = (v.x - 0.2126 * r - 0.0722 * b) / 0.7152;
	return float3(r, g, b);
}

float4 PSCopy(VertData v_in) : TARGET
{
	return image.Sample(linSampler, v_in.uv);
}

/* the picture for the networks: sRGB code values, opaque */
float4 PSFeed(VertData v_in) : TARGET
{
	float4 c = image.Sample(linSampler, v_in.uv);
	return float4(saturate(enc3(unpremul(c))), 1.0);
}

/* the window: linear picture -> code values of a plain RGBA target */
float4 PSShow(VertData v_in) : TARGET
{
	float4 c = image.Sample(linSampler, v_in.uv);
	return float4(enc3(unpremul(c)) * c.a, c.a);
}

/* the warps (the field's RG: where to sample) and sharper eyes (the field's A) */
float4 PSWarp(VertData v_in) : TARGET
{
	float4 f = ftex.Sample(linSampler, v_in.uv);
	float2 suv = v_in.uv + f.xy;
	float4 c = image.Sample(linSampler, suv);
	if (sharp > 0.0 && f.w > 0.002) {
		float3 g = enc3(unpremul(c));
		float3 n = enc3(unpremul(image.Sample(linSampler, suv + float2(texel.x, 0.0))));
		n += enc3(unpremul(image.Sample(linSampler, suv - float2(texel.x, 0.0))));
		n += enc3(unpremul(image.Sample(linSampler, suv + float2(0.0, texel.y))));
		n += enc3(unpremul(image.Sample(linSampler, suv - float2(0.0, texel.y))));
		g = saturate(g + (g - n * 0.25) * (sharp * f.w * 1.6));
		c = float4(dec3(g) * c.a, c.a);
	}
	return c;
}

/* half size (four taps of the full picture), video gamma */
float4 PSDown(VertData v_in) : TARGET
{
	float2 q = texel * 0.5;
	float4 c = image.Sample(linSampler, v_in.uv + float2(-q.x, -q.y));
	c += image.Sample(linSampler, v_in.uv + float2(q.x, -q.y));
	c += image.Sample(linSampler, v_in.uv + float2(-q.x, q.y));
	c += image.Sample(linSampler, v_in.uv + float2(q.x, q.y));
	c *= 0.25;
	return float4(saturate(enc3(unpremul(c))), 1.0);
}

float3 bil(float2 uv)
{
	float3 c0 = image.Sample(linSampler, uv).rgb;
	float3 sum = c0;
	float wsum = 1.0;
	for (int i = 1; i <= radius; i++) {
		float fi = float(i);
		float ws = exp(-0.5 * fi * fi / (sigma_s * sigma_s));
		float3 a = image.Sample(linSampler, uv + texel * fi).rgb;
		float3 b = image.Sample(linSampler, uv - texel * fi).rgb;
		float3 da = a - c0;
		float3 db = b - c0;
		float wa = ws * exp(-0.5 * dot(da, da) / (sigma_r * sigma_r));
		float wb = ws * exp(-0.5 * dot(db, db) / (sigma_r * sigma_r));
		sum += a * wa + b * wb;
		wsum += wa + wb;
	}
	return sum / wsum;
}

float4 PSBilH(VertData v_in) : TARGET
{
	return float4(bil(v_in.uv), 1.0);
}

/* the second direction; the skin region (the field's B) into alpha */
float4 PSBilV(VertData v_in) : TARGET
{
	return float4(bil(v_in.uv), ftex.Sample(linSampler, v_in.uv).z);
}

float4 PSFinal(VertData v_in) : TARGET
{
	float4 c = image.Sample(linSampler, v_in.uv);
	float3 g = enc3(unpremul(c));
	float4 b4 = btex.Sample(linSampler, v_in.uv);
	float3 b = b4.rgb;
	float3 v = ycc(g);
	float2 d = v.yz - float2(-0.05, 0.09);
	float like = saturate(1.6 * exp(-(d.x * d.x) / (0.09 * 0.09) - (d.y * d.y) / (0.085 * 0.085)));
	float m = b4.a * like;
	float k = smooth_k * m;
	float3 s = g * (1.0 - k) + b * k;
	s += (g - b) * (0.12 * k); /* a little of the skin's own grain stays: no plastic */
	float3 sv = ycc(s);
	float3 bv = ycc(b);
	float e = even_k * m;
	sv.yz = sv.yz * (1.0 - e) + bv.yz * e;
	sv.x = sv.x + bright_k * m * 0.16 * (1.0 - sv.x);
	float3 o = clamp(rgb_of(sv), float3(0.0, 0.0, 0.0), float3(1.0, 1.0, 1.0));
	return float4(dec3(o) * c.a, c.a);
}

/* a mask picture (straight alpha, sRGB) over the face */
float4 PSSprite(VertData v_in) : TARGET
{
	float4 c = image.Sample(linSampler, v_in.uv);
	float a = saturate(c.a * opacity);
	return float4(dec3(c.rgb) * a, a);
}

technique Copy { pass { vertex_shader = VSDefault(v_in); pixel_shader = PSCopy(v_in); } }
technique Feed { pass { vertex_shader = VSDefault(v_in); pixel_shader = PSFeed(v_in); } }
technique Show { pass { vertex_shader = VSDefault(v_in); pixel_shader = PSShow(v_in); } }
technique Warp { pass { vertex_shader = VSDefault(v_in); pixel_shader = PSWarp(v_in); } }
technique Down { pass { vertex_shader = VSDefault(v_in); pixel_shader = PSDown(v_in); } }
technique BilH { pass { vertex_shader = VSDefault(v_in); pixel_shader = PSBilH(v_in); } }
technique BilV { pass { vertex_shader = VSDefault(v_in); pixel_shader = PSBilV(v_in); } }
technique Final { pass { vertex_shader = VSDefault(v_in); pixel_shader = PSFinal(v_in); } }
technique Sprite { pass { vertex_shader = VSDefault(v_in); pixel_shader = PSSprite(v_in); } }
)";

float Sat(float v)
{
	return std::isfinite(v) ? std::clamp(v, 0.0f, 1.0f) : 0.0f;
}

void Sanitize(FaceFx &fx)
{
	fx.smooth = Sat(fx.smooth);
	fx.even = Sat(fx.even);
	fx.bright = Sat(fx.bright);
	fx.eyeSharp = Sat(fx.eyeSharp);
	fx.slim = Sat(fx.slim);
	fx.eyes = Sat(fx.eyes);
	fx.maskOpacity = Sat(fx.maskOpacity);
	fx.maxFaces = std::clamp(fx.maxFaces, 1, kMaxFaces);
	if ((int)fx.mask < 0 || (int)fx.mask >= kFaceMaskKinds)
		fx.mask = FaceMaskKind::None;
}

uint16_t Half(float f)
{
	uint32_t x;
	std::memcpy(&x, &f, 4);
	const uint32_t sign = (x >> 16) & 0x8000;
	int e = (int)((x >> 23) & 0xff) - 127 + 15;
	uint32_t m = x & 0x7fffff;
	if (e <= 0) {
		if (e < -10)
			return (uint16_t)sign;
		m |= 0x800000;
		return (uint16_t)(sign | (m >> (14 - e)));
	}
	if (e >= 31)
		return (uint16_t)(sign | 0x7c00);
	return (uint16_t)(sign | ((uint32_t)e << 10) | (m >> 13));
}

struct MaskTex {
	gs_texture_t *tex = nullptr;
	uint32_t w = 0, h = 0;
	bool failed = false;
};

struct FaceFilter {
	obs_source_t *self = nullptr;
	std::mutex m;
	FaceFx fx;
	std::vector<FaceShape> testFaces; /* input pixels */
	bool testChanged = false;
	/* the result shown (input pixels), read by the window */
	std::vector<FaceShape> faces;
	uint64_t results = 0;
	std::atomic<uint32_t> srcW{0}, srcH{0};
	std::atomic<uint64_t> captureUntil{0};
	std::unique_ptr<FaceTracker> tracker;
	/* graphics thread */
	gs_effect_t *effect = nullptr;
	bool effectFailed = false;
	gs_texrender_t *cap = nullptr, *warp = nullptr, *half = nullptr, *h1 = nullptr, *h2 = nullptr, *out = nullptr, *feed = nullptr;
	gs_stagesurf_t *stage[2] = {nullptr, nullptr};
	uint64_t stageFrame[2] = {0, 0};
	int stageNext = 0;
	uint32_t feedW = 0, feedH = 0;
	gs_texture_t *fieldTex = nullptr;
	uint64_t fieldFrame = 0;
	bool haveFaces = false;
	std::vector<FaceShape> drawFaces; /* input pixels */
	std::vector<uint16_t> halfBuf;
	uint64_t lastFrame = ~0ULL;
	bool outValid = false;
	std::map<std::string, MaskTex> masks;
};

std::mutex g_listM;
std::vector<FaceFilter *> g_list;

gs_eparam_t *P(gs_effect_t *e, const char *name)
{
	return gs_effect_get_param_by_name(e, name);
}

void UnbindTextures()
{
	for (int i = 0; i < GS_MAX_TEXTURES; i++)
		gs_load_texture(nullptr, i);
}

void DrawTech(gs_effect_t *e, const char *tech, gs_texture_t *tex, uint32_t cx, uint32_t cy)
{
	gs_technique_t *t = gs_effect_get_technique(e, tech);
	if (!t || !tex)
		return;
	const size_t passes = gs_technique_begin(t);
	for (size_t i = 0; i < passes; i++) {
		if (gs_technique_begin_pass(t, i)) {
			gs_draw_sprite(tex, 0, cx, cy);
			gs_technique_end_pass(t);
		}
	}
	gs_technique_end(t);
}

/* a full-picture pass into dst (w x h) drawn from a source picture of sw x sh; `set` sets the pass's values
 * (gs_technique_end clears them: every pass sets its own) */
template<class F> void Pass(gs_effect_t *e, const char *tech, gs_texture_t *src, gs_texrender_t *dst, uint32_t w, uint32_t h, F set)
{
	gs_texrender_reset(dst);
	if (!src || !gs_texrender_begin_with_color_space(dst, w, h, GS_CS_SRGB_16F))
		return;
	vec4 clear;
	vec4_zero(&clear);
	gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
	gs_ortho(0.0f, (float)w, 0.0f, (float)h, -100.0f, 100.0f);
	gs_blend_state_push();
	gs_enable_blending(false);
	gs_effect_set_texture(P(e, "image"), src);
	set();
	DrawTech(e, tech, src, w, h);
	gs_blend_state_pop();
	gs_texrender_end(dst);
	UnbindTextures();
}

void Apply(FaceFilter *f, FaceFx fx)
{
	Sanitize(fx);
	std::lock_guard<std::mutex> lock(f->m);
	f->fx = fx;
}

void *Create(obs_data_t *settings, obs_source_t *source)
{
	auto *f = new FaceFilter();
	f->self = source;
	Apply(f, FaceFromData(settings));
	std::lock_guard<std::mutex> lock(g_listM);
	g_list.push_back(f);
	return f;
}

void Destroy(void *data)
{
	auto *f = static_cast<FaceFilter *>(data);
	{
		std::lock_guard<std::mutex> lock(g_listM);
		g_list.erase(std::remove(g_list.begin(), g_list.end(), f), g_list.end());
	}
	obs_enter_graphics();
	for (gs_texrender_t *t : {f->cap, f->warp, f->half, f->h1, f->h2, f->out, f->feed})
		if (t)
			gs_texrender_destroy(t);
	for (gs_stagesurf_t *s : f->stage)
		if (s)
			gs_stagesurface_destroy(s);
	if (f->fieldTex)
		gs_texture_destroy(f->fieldTex);
	for (auto &kv : f->masks)
		if (kv.second.tex)
			gs_texture_destroy(kv.second.tex);
	if (f->effect)
		gs_effect_destroy(f->effect);
	obs_leave_graphics();
	f->tracker.reset();
	delete f;
}

MaskTex &LoadMask(FaceFilter *f, const char *file)
{
	MaskTex &t = f->masks[file];
	if (t.tex || t.failed)
		return t;
	const std::string path = FaceMasksDir() + file;
	gs_color_format fmt = GS_RGBA;
	uint32_t w = 0, h = 0;
	uint8_t *data = gs_create_texture_file_data(path.c_str(), &fmt, &w, &h);
	if (data && w && h) {
		const uint8_t *planes[1] = {data};
		t.tex = gs_texture_create(w, h, fmt, 1, planes, 0);
		t.w = w;
		t.h = h;
	}
	bfree(data);
	if (!t.tex) {
		t.failed = true;
		blog(LOG_WARNING, "[MyOBS Face] mask picture not loaded: %s", path.c_str());
	}
	return t;
}

/* once per engine frame: the picture to the networks (read back a frame later), the newest result to the GPU */
void Track(FaceFilter *f, gs_effect_t *e, const FaceFx &fx, uint32_t cx, uint32_t cy, uint64_t frame)
{
	if (!f->tracker)
		f->tracker = std::make_unique<FaceTracker>();
	const double k = std::min(1.0, 1280.0 / std::max(cx, cy));
	const uint32_t fw = std::max<uint32_t>(32, (uint32_t)std::lround(cx * k / 2.0) * 2), fh = std::max<uint32_t>(32, (uint32_t)std::lround(cy * k / 2.0) * 2);
	{
		std::lock_guard<std::mutex> lock(f->m);
		if (f->testChanged || (!f->testFaces.empty() && (fw != f->feedW || fh != f->feedH))) {
			std::vector<FaceShape> scaled = f->testFaces;
			const float sx = (float)fw / cx, sy = (float)fh / cy;
			for (FaceShape &s : scaled)
				for (FacePoint &p : s.pts) {
					p.x *= sx;
					p.y *= sy;
					p.z *= sx;
				}
			f->tracker->SetTestFaces(scaled);
			f->testChanged = false;
		}
	}
	/* the frame staged a frame ago: to the networks */
	const int ready = (f->stageNext + 1) % 2;
	if (f->stage[ready] && f->stageFrame[ready]) {
		uint8_t *data = nullptr;
		uint32_t ls = 0;
		if (gs_stagesurface_map(f->stage[ready], &data, &ls)) {
			f->tracker->Push(f->stageFrame[ready], f->stageFrame[ready], data, gs_stagesurface_get_width(f->stage[ready]),
					 gs_stagesurface_get_height(f->stage[ready]), ls, fx.maxFaces, FaceWarp{fx.slim, fx.eyes});
			gs_stagesurface_unmap(f->stage[ready]);
		}
		f->stageFrame[ready] = 0;
	}
	if (!f->feed)
		f->feed = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	gs_texrender_reset(f->feed);
	if (gs_texrender_begin(f->feed, fw, fh)) {
		gs_ortho(0.0f, (float)cx, 0.0f, (float)cy, -100.0f, 100.0f);
		gs_blend_state_push();
		gs_enable_blending(false);
		gs_texture_t *src = gs_texrender_get_texture(f->cap);
		gs_effect_set_texture(P(e, "image"), src);
		DrawTech(e, "Feed", src, cx, cy);
		gs_blend_state_pop();
		gs_texrender_end(f->feed);
		UnbindTextures();
		gs_stagesurf_t *&st = f->stage[f->stageNext];
		if (st && (gs_stagesurface_get_width(st) != fw || gs_stagesurface_get_height(st) != fh)) {
			gs_stagesurface_destroy(st);
			st = nullptr;
		}
		if (!st)
			st = gs_stagesurface_create(fw, fh, GS_RGBA);
		if (st) {
			gs_stage_texture(st, gs_texrender_get_texture(f->feed));
			f->stageFrame[f->stageNext] = frame;
			f->stageNext = (f->stageNext + 1) % 2;
		}
	}
	f->feedW = fw;
	f->feedH = fh;
	/* the newest result */
	FaceResult r;
	if (f->tracker->Take(f->fieldFrame, r)) {
		f->fieldFrame = r.frame;
		const float sx = r.frameW ? (float)cx / r.frameW : 1.0f, sy = r.frameH ? (float)cy / r.frameH : 1.0f;
		for (FaceShape &s : r.faces)
			for (FacePoint &p : s.pts) {
				p.x *= sx;
				p.y *= sy;
				p.z *= sx;
			}
		f->drawFaces = r.faces;
		f->haveFaces = !r.faces.empty() && r.field.w && r.field.h;
		if (f->haveFaces) {
			if (f->fieldTex && (gs_texture_get_width(f->fieldTex) != r.field.w || gs_texture_get_height(f->fieldTex) != r.field.h)) {
				gs_texture_destroy(f->fieldTex);
				f->fieldTex = nullptr;
			}
			if (!f->fieldTex)
				f->fieldTex = gs_texture_create(r.field.w, r.field.h, GS_RGBA16F, 1, nullptr, GS_DYNAMIC);
			if (f->fieldTex) {
				f->halfBuf.resize(r.field.px.size());
				for (size_t i = 0; i < r.field.px.size(); i++)
					f->halfBuf[i] = Half(r.field.px[i]);
				gs_texture_set_image(f->fieldTex, reinterpret_cast<const uint8_t *>(f->halfBuf.data()), r.field.w * 8, false);
			}
		}
		std::lock_guard<std::mutex> lock(f->m);
		f->faces = std::move(r.faces);
		f->results++;
	}
}

/* the passes into f->out */
void Process(FaceFilter *f, gs_effect_t *e, const FaceFx &fx, uint32_t cx, uint32_t cy)
{
	gs_texture_t *cap = gs_texrender_get_texture(f->cap);
	for (gs_texrender_t **t : {&f->warp, &f->half, &f->h1, &f->h2, &f->out})
		if (!*t)
			*t = gs_texrender_create(GS_RGBA16F, GS_ZS_NONE);
	const bool faces = f->haveFaces && f->fieldTex && !fx.bypass;
	gs_texture_t *warped = cap;
	gs_texture_t *blurred = nullptr;
	if (faces) {
		Pass(e, "Warp", cap, f->warp, cx, cy, [&]() {
			gs_effect_set_texture(P(e, "ftex"), f->fieldTex);
			vec2 t;
			vec2_set(&t, 1.0f / cx, 1.0f / cy);
			gs_effect_set_vec2(P(e, "texel"), &t);
			gs_effect_set_float(P(e, "sharp"), fx.eyeSharp);
		});
		warped = gs_texrender_get_texture(f->warp);
		if (fx.smooth > 0.0f || fx.even > 0.0f || fx.bright > 0.0f) {
			const uint32_t hw = std::max(2u, cx / 2), hh = std::max(2u, cy / 2);
			float iod = 0.0f;
			for (const FaceShape &s : f->drawFaces)
				iod = std::max(iod, FaceAxesOf(s).iod);
			const int radius = std::clamp((int)std::lround(iod * 0.5f * 0.11f), 2, 10);
			Pass(e, "Down", warped, f->half, hw, hh, [&]() {
				vec2 t;
				vec2_set(&t, 1.0f / cx, 1.0f / cy);
				gs_effect_set_vec2(P(e, "texel"), &t);
			});
			auto bil = [&](const char *tech, gs_texture_t *src, gs_texrender_t *dst, bool horizontal) {
				Pass(e, tech, src, dst, hw, hh, [&]() {
					vec2 t;
					vec2_set(&t, horizontal ? 1.0f / hw : 0.0f, horizontal ? 0.0f : 1.0f / hh);
					gs_effect_set_vec2(P(e, "texel"), &t);
					gs_effect_set_int(P(e, "radius"), radius);
					gs_effect_set_float(P(e, "sigma_s"), radius * 0.55f);
					gs_effect_set_float(P(e, "sigma_r"), 0.075f);
					if (!horizontal)
						gs_effect_set_texture(P(e, "ftex"), f->fieldTex);
				});
			};
			bil("BilH", gs_texrender_get_texture(f->half), f->h1, true);
			bil("BilV", gs_texrender_get_texture(f->h1), f->h2, false);
			blurred = gs_texrender_get_texture(f->h2);
		}
	}
	gs_texrender_reset(f->out);
	if (!gs_texrender_begin_with_color_space(f->out, cx, cy, GS_CS_SRGB_16F))
		return;
	vec4 clear;
	vec4_zero(&clear);
	gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
	gs_ortho(0.0f, (float)cx, 0.0f, (float)cy, -100.0f, 100.0f);
	gs_blend_state_push();
	gs_enable_blending(false);
	gs_effect_set_texture(P(e, "image"), warped);
	if (blurred) {
		gs_effect_set_texture(P(e, "btex"), blurred);
		gs_effect_set_float(P(e, "smooth_k"), fx.smooth);
		gs_effect_set_float(P(e, "even_k"), fx.even);
		gs_effect_set_float(P(e, "bright_k"), fx.bright);
		DrawTech(e, "Final", warped, cx, cy);
	} else {
		DrawTech(e, "Copy", warped, cx, cy);
	}
	UnbindTextures();
	/* the masks */
	if (faces && fx.mask != FaceMaskKind::None && fx.maskOpacity > 0.0f) {
		gs_enable_blending(true);
		gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
		for (const FaceMaskPart &part : FaceMaskParts(fx.mask)) {
			MaskTex &t = LoadMask(f, part.file);
			if (!t.tex)
				continue;
			const float aspect = (float)t.h / t.w;
			for (const FaceShape &s : f->drawFaces) {
				const FaceAxes a = FaceAxesOf(s);
				if (a.iod < 2.0f)
					continue;
				const FaceQuad q = FaceMaskQuad(a, part, aspect);
				matrix4 mtx;
				vec4_set(&mtx.x, q.ax, q.ay, 0.0f, 0.0f);
				vec4_set(&mtx.y, q.bx, q.by, 0.0f, 0.0f);
				vec4_set(&mtx.z, 0.0f, 0.0f, 1.0f, 0.0f);
				vec4_set(&mtx.t, q.x, q.y, 0.0f, 1.0f);
				gs_matrix_push();
				gs_matrix_set(&mtx);
				gs_effect_set_texture(P(e, "image"), t.tex);
				gs_effect_set_float(P(e, "opacity"), fx.maskOpacity);
				DrawTech(e, "Sprite", t.tex, 1, 1);
				gs_matrix_pop();
			}
		}
	}
	gs_blend_state_pop();
	gs_texrender_end(f->out);
	UnbindTextures();
}

void Render(void *data, gs_effect_t *)
{
	auto *f = static_cast<FaceFilter *>(data);
	obs_source_t *target = obs_filter_get_target(f->self);
	const uint32_t cx = target ? obs_source_get_base_width(target) : 0, cy = target ? obs_source_get_base_height(target) : 0;
	if (!cx || !cy) {
		obs_source_skip_video_filter(f->self);
		return;
	}
	f->srcW = cx;
	f->srcH = cy;
	FaceFx fx;
	{
		std::lock_guard<std::mutex> lock(f->m);
		fx = f->fx;
	}
	const bool capture = os_gettime_ns() < f->captureUntil.load();
	if (!f->effect && !f->effectFailed) {
		char *err = nullptr;
		f->effect = gs_effect_create(kFaceEffect, "myobs_face.effect", &err);
		if (!f->effect) {
			f->effectFailed = true;
			blog(LOG_ERROR, "[MyOBS Face] shader: %s", err ? err : "?");
		}
		bfree(err);
	}
	if (!f->effect || (fx.bypass && !capture)) {
		f->outValid = false;
		obs_source_skip_video_filter(f->self);
		return;
	}
	gs_effect_t *e = f->effect;
	const uint64_t frame = obs_get_video_frame_time();
	if (frame != f->lastFrame || !f->outValid) {
		const enum gs_color_space spaces[] = {GS_CS_SRGB, GS_CS_SRGB_16F, GS_CS_709_EXTENDED};
		const enum gs_color_space space = obs_source_get_color_space(target, 3, spaces);
		if (!obs_source_process_filter_begin_with_color_space(f->self, GS_RGBA16F, space == GS_CS_709_EXTENDED ? GS_CS_709_EXTENDED : GS_CS_SRGB_16F,
								      OBS_NO_DIRECT_RENDERING))
			return;
		f->lastFrame = frame;
		if (!f->cap)
			f->cap = gs_texrender_create(GS_RGBA16F, GS_ZS_NONE);
		gs_texrender_reset(f->cap);
		if (gs_texrender_begin_with_color_space(f->cap, cx, cy, GS_CS_SRGB_16F)) {
			vec4 clear;
			vec4_zero(&clear);
			gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
			gs_ortho(0.0f, (float)cx, 0.0f, (float)cy, -100.0f, 100.0f);
			gs_blend_state_push();
			gs_enable_blending(false);
			obs_source_process_filter_tech_end(f->self, e, cx, cy, "Copy");
			gs_blend_state_pop();
			gs_texrender_end(f->cap);
			UnbindTextures();
		}
		const bool srgb = gs_framebuffer_srgb_enabled();
		gs_enable_framebuffer_srgb(false);
		FaceFx shown = fx; /* off on air: still made for the window (it asked within the last 1.5 s) */
		shown.bypass = false;
		Track(f, e, fx, cx, cy, frame);
		Process(f, e, shown, cx, cy);
		gs_enable_framebuffer_srgb(srgb);
		f->outValid = true;
	}
	gs_texture_t *tex = gs_texrender_get_texture(fx.bypass ? f->cap : f->out);
	if (!tex)
		return;
	const bool srgb = gs_framebuffer_srgb_enabled();
	gs_enable_framebuffer_srgb(true); /* linear out, the target encodes */
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	gs_effect_set_texture(P(e, "image"), tex);
	DrawTech(e, "Copy", tex, cx, cy);
	gs_blend_state_pop();
	gs_enable_framebuffer_srgb(srgb);
	UnbindTextures();
}

enum gs_color_space ColorSpace(void *data, size_t, const enum gs_color_space *)
{
	auto *f = static_cast<FaceFilter *>(data);
	const enum gs_color_space spaces[] = {GS_CS_SRGB, GS_CS_SRGB_16F, GS_CS_709_EXTENDED};
	return obs_source_get_color_space(obs_filter_get_target(f->self), 3, spaces);
}

obs_source_t *FindFilter(obs_source_t *input)
{
	struct Find {
		obs_source_t *found;
	} find = {nullptr};
	obs_source_enum_filters(
		input,
		[](obs_source_t *, obs_source_t *filter, void *param) {
			auto *fd = static_cast<Find *>(param);
			if (!fd->found && std::strcmp(obs_source_get_id(filter), kFaceFilterId) == 0)
				fd->found = obs_source_get_ref(filter);
		},
		&find);
	return find.found;
}

FaceFilter *FilterOf(obs_source_t *input)
{
	for (FaceFilter *f : g_list)
		if (obs_filter_get_parent(f->self) == input)
			return f;
	return nullptr;
}

} // namespace

FaceFx FaceFxDefaults()
{
	return FaceFx();
}

bool SameFaceFx(const FaceFx &a, const FaceFx &b)
{
	return a.bypass == b.bypass && a.smooth == b.smooth && a.even == b.even && a.bright == b.bright && a.eyeSharp == b.eyeSharp && a.slim == b.slim &&
	       a.eyes == b.eyes && a.mask == b.mask && a.maskOpacity == b.maskOpacity && a.maxFaces == b.maxFaces;
}

obs_data_t *FaceToData(const FaceFx &fx)
{
	obs_data_t *d = obs_data_create();
	obs_data_set_bool(d, "bypass", fx.bypass);
	obs_data_set_double(d, "smooth", fx.smooth);
	obs_data_set_double(d, "even", fx.even);
	obs_data_set_double(d, "bright", fx.bright);
	obs_data_set_double(d, "eye_sharp", fx.eyeSharp);
	obs_data_set_double(d, "slim", fx.slim);
	obs_data_set_double(d, "eyes", fx.eyes);
	obs_data_set_string(d, "mask", FaceMaskKey(fx.mask));
	obs_data_set_double(d, "mask_opacity", fx.maskOpacity);
	obs_data_set_int(d, "max_faces", fx.maxFaces);
	return d;
}

FaceFx FaceFromData(obs_data_t *d)
{
	FaceFx fx;
	if (!d)
		return fx;
	auto num = [d](const char *k, float def) { return obs_data_has_user_value(d, k) ? (float)obs_data_get_double(d, k) : def; };
	fx.bypass = obs_data_get_bool(d, "bypass");
	fx.smooth = num("smooth", fx.smooth);
	fx.even = num("even", fx.even);
	fx.bright = num("bright", fx.bright);
	fx.eyeSharp = num("eye_sharp", fx.eyeSharp);
	fx.slim = num("slim", fx.slim);
	fx.eyes = num("eyes", fx.eyes);
	const char *mk = obs_data_get_string(d, "mask");
	fx.mask = FaceMaskFromKey(mk ? mk : "");
	fx.maskOpacity = num("mask_opacity", fx.maskOpacity);
	if (obs_data_has_user_value(d, "max_faces"))
		fx.maxFaces = (int)obs_data_get_int(d, "max_faces");
	Sanitize(fx);
	return fx;
}

std::string FaceToJson(const FaceFx &fx)
{
	obs_data_t *d = FaceToData(fx);
	std::string s = obs_data_get_json(d);
	obs_data_release(d);
	return s;
}

FaceFx FaceFromJson(const std::string &json)
{
	obs_data_t *d = obs_data_create_from_json(json.c_str());
	FaceFx fx = FaceFromData(d);
	obs_data_release(d);
	return fx;
}

void RegisterFaceFilter()
{
	static bool done = false;
	if (done)
		return;
	done = true;
	obs_source_info info = {};
	info.id = kFaceFilterId;
	info.type = OBS_SOURCE_TYPE_FILTER;
	info.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_SRGB;
	info.get_name = [](void *) { return "MyOBS Face"; };
	info.create = Create;
	info.destroy = Destroy;
	info.video_render = Render;
	info.video_get_color_space = ColorSpace;
	obs_register_source(&info);
}

void SetInputFace(obs_source_t *input, const FaceFx &fx)
{
	if (!input)
		return;
	FaceFx clean = fx;
	Sanitize(clean);
	obs_data_t *d = FaceToData(clean);
	obs_source_t *f = FindFilter(input);
	if (f) {
		obs_source_update(f, d);
		if (auto *ff = static_cast<FaceFilter *>(obs_obj_get_data(f)))
			Apply(ff, clean);
	} else {
		f = obs_source_create_private(kFaceFilterId, "MyOBS Face", d);
		if (f)
			obs_source_filter_add(input, f);
	}
	if (f) { /* first in the chain: the face, then the key, then the colour (the last index is drawn first) */
		const size_t n = obs_source_filter_count(input);
		const int at = obs_source_filter_get_index(input, f);
		if (n && at >= 0 && (size_t)at != n - 1)
			obs_source_filter_set_index(input, f, n - 1);
	}
	obs_source_release(f);
	obs_data_release(d);
}

FaceFx InputFace(obs_source_t *input)
{
	obs_source_t *f = input ? FindFilter(input) : nullptr;
	if (!f)
		return FaceFx();
	obs_data_t *d = obs_source_get_settings(f);
	FaceFx fx = FaceFromData(d);
	obs_data_release(d);
	obs_source_release(f);
	return fx;
}

bool HasInputFace(obs_source_t *input)
{
	obs_source_t *f = input ? FindFilter(input) : nullptr;
	obs_source_release(f);
	return f != nullptr;
}

void RemoveInputFace(obs_source_t *input)
{
	obs_source_t *f = input ? FindFilter(input) : nullptr;
	if (f)
		obs_source_filter_remove(input, f);
	obs_source_release(f);
}

void DrawFaceView(obs_source_t *input, FaceView view, uint32_t w, uint32_t h, float split)
{
	if (!input || !w || !h)
		return;
	obs_source_t *filter = FindFilter(input);
	auto *f = filter ? static_cast<FaceFilter *>(obs_obj_get_data(filter)) : nullptr;
	if (f)
		f->captureUntil = os_gettime_ns() + 1500000000ULL;
	const uint32_t sw = obs_source_get_width(input), sh = obs_source_get_height(input);
	if (sw && sh) { /* the input as everywhere (the effect runs and keeps what the window shows) */
		gs_ortho(0.0f, (float)sw, 0.0f, (float)sh, -100.0f, 100.0f);
		gs_blend_state_push();
		gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
		obs_source_video_render(input);
		gs_blend_state_pop();
	}
	gs_texture_t *cap = f && f->effect && f->cap ? gs_texrender_get_texture(f->cap) : nullptr;
	gs_texture_t *out = f && f->effect && f->out && f->outValid ? gs_texrender_get_texture(f->out) : nullptr;
	if (cap && out) {
		UnbindTextures();
		vec4 clear;
		vec4_zero(&clear);
		gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
		const uint32_t cw = gs_texture_get_width(cap), ch = gs_texture_get_height(cap);
		gs_ortho(0.0f, (float)cw, 0.0f, (float)ch, -100.0f, 100.0f);
		gs_blend_state_push();
		gs_enable_blending(false);
		const bool srgb = gs_framebuffer_srgb_enabled();
		gs_enable_framebuffer_srgb(false);
		auto draw = [&](gs_texture_t *tex, uint32_t part) {
			gs_technique_t *t = gs_effect_get_technique(f->effect, "Show");
			if (!t || !part)
				return;
			gs_effect_set_texture(P(f->effect, "image"), tex);
			const size_t passes = gs_technique_begin(t);
			for (size_t i = 0; i < passes; i++)
				if (gs_technique_begin_pass(t, i)) {
					gs_draw_sprite_subregion(tex, 0, 0, 0, part, ch);
					gs_technique_end_pass(t);
				}
			gs_technique_end(t);
			UnbindTextures();
		};
		if (view != FaceView::Before)
			draw(out, cw);
		if (view != FaceView::Result)
			draw(cap, view == FaceView::Split ? (uint32_t)std::lround(std::clamp(split, 0.0f, 1.0f) * cw) : cw);
		gs_enable_framebuffer_srgb(srgb);
		gs_blend_state_pop();
	}
	obs_source_release(filter);
}

bool InputFaceStatus(obs_source_t *input, FaceStatus &out)
{
	std::lock_guard<std::mutex> lock(g_listM);
	FaceFilter *f = FilterOf(input);
	if (!f)
		return false;
	if (f->tracker) {
		out = f->tracker->Status();
	} else {
		out = FaceStatus();
		out.model = "MediaPipe BlazeFace + Face Mesh 468";
	}
	return true;
}

bool InputFaces(obs_source_t *input, std::vector<FaceShape> &faces, uint32_t &w, uint32_t &h)
{
	std::lock_guard<std::mutex> lock(g_listM);
	FaceFilter *f = FilterOf(input);
	if (!f)
		return false;
	std::lock_guard<std::mutex> k(f->m);
	faces = f->faces;
	w = f->srcW.load();
	h = f->srcH.load();
	return true;
}

void SetInputTestFaces(obs_source_t *input, const std::vector<FaceShape> &faces)
{
	std::lock_guard<std::mutex> lock(g_listM);
	if (FaceFilter *f = FilterOf(input)) {
		std::lock_guard<std::mutex> k(f->m);
		f->testFaces = faces;
		f->testChanged = true;
	}
}

bool WaitInputFaces(obs_source_t *input, int faces, int ms)
{
	const uint64_t until = os_gettime_ns() + (uint64_t)ms * 1000000ULL;
	while (os_gettime_ns() < until) {
		{
			std::lock_guard<std::mutex> lock(g_listM);
			if (FaceFilter *f = FilterOf(input)) {
				std::lock_guard<std::mutex> k(f->m);
				if (f->results > 0 && (int)f->faces.size() >= faces)
					return true;
			}
		}
		os_sleep_ms(10);
	}
	return false;
}

} // namespace myobs
