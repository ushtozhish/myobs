#include "program.hpp"
#include "stinger.hpp"

#include <graphics/graphics.h>
#include <graphics/vec4.h>

#include <algorithm>
#include <cmath>

namespace myobs {
namespace {

const char *kFadeEffect = R"(
uniform float4x4 ViewProj;
uniform texture2d tex_a;
uniform texture2d tex_b;
uniform float fade_val;

sampler_state textureSampler {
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

float4 PSFade(VertData v_in) : TARGET
{
	float4 a = tex_a.Sample(textureSampler, v_in.uv);
	float4 b = tex_b.Sample(textureSampler, v_in.uv);
	return lerp(a, b, fade_val);
}

/* Merge: A pushes in (zoom up to 1.12) and drifts left, B settles from a zoom 1.12 drifting in from
 * the right; the blend follows an eased curve, bright parts of B come through first and dark parts
 * of A hold longest (vMix-like merge of the elements). t = 0 is exactly A, t = 1 exactly B. */
float4 PSMerge(VertData v_in) : TARGET
{
	float t = saturate(fade_val);
	float p = t * t * (3.0 - 2.0 * t);
	float2 c = float2(0.5, 0.5);
	float sa = 1.0 + 0.12 * p;
	float sb = 1.12 - 0.12 * p;
	float2 uva = (v_in.uv - c) / sa + c + float2(0.025 * p, 0.0);
	float2 uvb = (v_in.uv - c) / sb + c - float2(0.025 * (1.0 - p), 0.0);
	float4 a = tex_a.Sample(textureSampler, uva);
	float4 b = tex_b.Sample(textureSampler, uvb);
	float la = dot(a.rgb, float3(0.2126, 0.7152, 0.0722));
	float lb = dot(b.rgb, float3(0.2126, 0.7152, 0.0722));
	float w = saturate(p + (lb - la) * 0.6 * sin(3.14159265 * p));
	return lerp(a, b, w);
}

float4 PSOpacity(VertData v_in) : TARGET
{
	return tex_a.Sample(textureSampler, v_in.uv) * fade_val;
}

technique Fade
{
	pass
	{
		vertex_shader = VSDefault(v_in);
		pixel_shader  = PSFade(v_in);
	}
}

technique Merge
{
	pass
	{
		vertex_shader = VSDefault(v_in);
		pixel_shader  = PSMerge(v_in);
	}
}

technique Opacity
{
	pass
	{
		vertex_shader = VSDefault(v_in);
		pixel_shader  = PSOpacity(v_in);
	}
}
)";

uint32_t BaseWidth(void *)
{
	obs_video_info ovi = {};
	return obs_get_video_info(&ovi) ? ovi.base_width : 0;
}

uint32_t BaseHeight(void *)
{
	obs_video_info ovi = {};
	return obs_get_video_info(&ovi) ? ovi.base_height : 0;
}

void Register()
{
	static bool done = false;
	if (done)
		return;
	done = true;
	{ /* the program without overlays */
		obs_source_info info = {};
		info.id = "myobs_program_clean";
		info.type = OBS_SOURCE_TYPE_INPUT;
		info.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW | OBS_SOURCE_CAP_DISABLED;
		info.get_name = [](void *) { return "MyOBS program (no overlays)"; };
		info.create = [](obs_data_t *settings, obs_source_t *) -> void * {
			return reinterpret_cast<void *>((uintptr_t)obs_data_get_int(settings, "mix"));
		};
		info.destroy = [](void *) {};
		info.get_width = BaseWidth;
		info.get_height = BaseHeight;
		info.video_render = [](void *data, gs_effect_t *) {
			if (data)
				static_cast<ProgramMix *>(data)->RenderBase();
		};
		obs_register_source(&info);
	}
	obs_source_info info = {};
	info.id = "myobs_program";
	info.type = OBS_SOURCE_TYPE_INPUT;
	info.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW | OBS_SOURCE_CAP_DISABLED;
	info.get_name = [](void *) { return "MyOBS program"; };
	info.create = [](obs_data_t *settings, obs_source_t *) -> void * {
		return reinterpret_cast<void *>((uintptr_t)obs_data_get_int(settings, "mix"));
	};
	info.destroy = [](void *) {};
	info.get_width = BaseWidth;
	info.get_height = BaseHeight;
	info.video_render = [](void *data, gs_effect_t *) {
		if (data)
			static_cast<ProgramMix *>(data)->Render();
	};
	obs_register_source(&info);
}

bool RenderInto(gs_texrender_t *tr, obs_source_t *scene, uint32_t w, uint32_t h)
{
	gs_texrender_reset(tr);
	if (!gs_texrender_begin(tr, w, h))
		return false;
	vec4 clear;
	vec4_zero(&clear);
	gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
	gs_ortho(0.0f, (float)w, 0.0f, (float)h, -100.0f, 100.0f);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	obs_source_video_render(scene);
	gs_blend_state_pop();
	gs_texrender_end(tr);
	return true;
}

} // namespace

ProgramMix::ProgramMix()
{
	Register();
	obs_data_t *s = obs_data_create();
	obs_data_set_int(s, "mix", (long long)(uintptr_t)this);
	self_ = obs_source_create_private("myobs_program", "MyOBS program", s);
	clean_ = obs_source_create_private("myobs_program_clean", "MyOBS program (no overlays)", s);
	obs_data_release(s);
	if (self_)
		obs_set_output_source(0, self_);
}

ProgramMix::~ProgramMix()
{
	if (self_)
		obs_set_output_source(0, nullptr); /* the video thread no longer renders it after this */
	obs_enter_graphics();
	if (texA_)
		gs_texrender_destroy(texA_);
	if (texB_)
		gs_texrender_destroy(texB_);
	if (texO_)
		gs_texrender_destroy(texO_);
	if (stingerTex_)
		gs_texture_destroy(stingerTex_);
	if (effect_)
		gs_effect_destroy(effect_);
	obs_leave_graphics();
	Deactivate(a_);
	Deactivate(b_);
	obs_source_release(a_);
	obs_source_release(b_);
	for (Overlay &o : ov_) {
		Deactivate(o.scene);
		obs_source_release(o.scene);
		o.scene = nullptr;
	}
	obs_source_release(clean_);
	obs_source_release(self_);
}

void ProgramMix::Activate(obs_source_t *scene)
{
	if (scene && self_)
		obs_source_add_active_child(self_, scene);
}

void ProgramMix::Deactivate(obs_source_t *scene)
{
	if (scene && self_)
		obs_source_remove_active_child(self_, scene);
}

void ProgramMix::SetA(obs_source_t *scene)
{
	if (scene == a_)
		return;
	obs_source_t *old = a_;
	a_ = obs_source_get_ref(scene);
	Activate(a_); /* new one first: an input in both keeps running */
	Deactivate(old);
	obs_source_release(old);
}

void ProgramMix::Cut(obs_source_t *scene)
{
	if (b_) { /* cut during a fade (not used by the switcher, which queues it) */
		Deactivate(b_);
		obs_source_release(b_);
		b_ = nullptr;
	}
	SetA(scene);
}

void ProgramMix::StartFade(obs_source_t *scene, uint32_t frames, MixTransition kind)
{
	kind_ = kind;
	if (!a_ || scene == a_ || frames == 0) {
		Cut(scene);
		return;
	}
	if (b_) {
		Deactivate(b_);
		obs_source_release(b_);
	}
	b_ = obs_source_get_ref(scene);
	Activate(b_);
	t_ = 0.0f;
	step_ = 1.0f / (float)frames;
}

bool ProgramMix::Advance()
{
	if (!b_)
		return false;
	t_ += step_;
	if (t_ < 1.0f - 1e-4f)
		return false;
	/* fade done: B becomes A (B is already active; drop the old A) */
	obs_source_t *old = a_;
	a_ = b_;
	b_ = nullptr;
	Deactivate(old);
	obs_source_release(old);
	t_ = 0.0f;
	return true;
}

void ProgramMix::StartManual(obs_source_t *scene, MixTransition kind)
{
	kind_ = kind;
	if (!a_ || scene == a_)
		return;
	if (b_) {
		Deactivate(b_);
		obs_source_release(b_);
	}
	b_ = obs_source_get_ref(scene);
	Activate(b_);
	t_ = 0.0f;
	step_ = 0.0f;
}

void ProgramMix::SetLevel(float t)
{
	if (b_)
		t_ = t < 0.0f ? 0.0f : t > 1.0f ? 1.0f : t;
}

void ProgramMix::FinishFade()
{
	if (!b_)
		return;
	obs_source_t *old = a_;
	a_ = b_;
	b_ = nullptr;
	if (old) {
		Deactivate(old);
		obs_source_release(old);
	}
	t_ = 0.0f;
	step_ = 0.0f;
}

void ProgramMix::CancelFade()
{
	if (!b_)
		return;
	Deactivate(b_);
	obs_source_release(b_);
	b_ = nullptr;
	t_ = 0.0f;
	step_ = 0.0f;
}

void ProgramMix::SetRemaining(uint32_t frames)
{
	if (b_)
		step_ = frames ? (1.0f - t_) / (float)frames : 1.0f;
}

/* ---- stinger ---- */

void ProgramMix::SetStinger(std::shared_ptr<const StingerClip> clip, int index)
{
	stinger_ = std::move(clip);
	stingerIndex_ = stinger_ ? std::clamp(index, 0, (int)stinger_->frames.size() - 1) : -1;
}

void ProgramMix::ClearStinger()
{
	stinger_.reset();
	stingerIndex_ = -1;
	texClip_ = nullptr; /* a later clip may get the same address: upload again */
	texIndex_ = -1;
}

/* the stinger frame of this tick over the picture: one upload per new frame, premultiplied alpha,
 * values as they are (no sRGB conversion: the frame's own colours), fitted to the canvas */
void ProgramMix::RenderStinger(uint32_t w, uint32_t h)
{
	if (!stinger_ || stingerIndex_ < 0 || !EnsureGraphics())
		return;
	const StingerClip &c = *stinger_;
	if (!stingerTex_ || texClip_ != &c || gs_texture_get_width(stingerTex_) != c.width ||
	    gs_texture_get_height(stingerTex_) != c.height) {
		if (stingerTex_)
			gs_texture_destroy(stingerTex_);
		stingerTex_ = gs_texture_create(c.width, c.height, GS_RGBA, 1, nullptr, GS_DYNAMIC);
		texClip_ = &c;
		texIndex_ = -1;
	}
	if (!stingerTex_)
		return;
	if (texIndex_ != stingerIndex_) {
		gs_texture_set_image(stingerTex_, c.frames[(size_t)stingerIndex_].data(), c.width * 4, false);
		texIndex_ = stingerIndex_;
	}
	const double scale = std::min((double)w / c.width, (double)h / c.height);
	const float dw = (float)(c.width * scale), dh = (float)(c.height * scale);
	const bool previous = gs_framebuffer_srgb_enabled();
	gs_enable_framebuffer_srgb(false);
	gs_effect_set_texture(gs_effect_get_param_by_name(effect_, "tex_a"), stingerTex_);
	gs_effect_set_float(gs_effect_get_param_by_name(effect_, "fade_val"), 1.0f);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	gs_matrix_push();
	gs_matrix_translate3f(((float)w - dw) * 0.5f, ((float)h - dh) * 0.5f, 0.0f);
	while (gs_effect_loop(effect_, "Opacity"))
		gs_draw_sprite(stingerTex_, 0, (uint32_t)std::lround(dw), (uint32_t)std::lround(dh));
	gs_matrix_pop();
	gs_blend_state_pop();
	gs_enable_framebuffer_srgb(previous);
}

/* ---- overlays ---- */

void ProgramMix::OverlayIn(int ch, obs_source_t *scene, OverlayTransition tr, uint32_t frames)
{
	if (ch < 0 || ch >= kOverlayChannels || !scene)
		return;
	Overlay &o = ov_[ch];
	if (scene != o.scene) {
		obs_source_t *old = o.scene;
		o.scene = obs_source_get_ref(scene);
		Activate(o.scene); /* new one first: an input in both keeps running */
		Deactivate(old);
		obs_source_release(old);
	}
	o.tr = tr;
	if (tr == OverlayTransition::Cut || frames <= 1) {
		o.t = 1.0f;
		o.dir = 0;
		return;
	}
	o.step = 1.0f / (float)frames;
	o.dir = 1;
	/* this frame already shows the first step: the overlay starts on the frame it was asked for */
	o.t = std::min(1.0f, o.t + o.step);
	if (o.t >= 1.0f - 1e-4f) {
		o.t = 1.0f;
		o.dir = 0;
	}
}

void ProgramMix::OverlayOut(int ch, OverlayTransition tr, uint32_t frames)
{
	if (ch < 0 || ch >= kOverlayChannels)
		return;
	Overlay &o = ov_[ch];
	if (!o.scene)
		return;
	o.tr = tr;
	if (tr == OverlayTransition::Cut || frames <= 1)
		o.t = 0.0f;
	else {
		o.step = 1.0f / (float)frames;
		o.t = std::max(0.0f, o.t - o.step);
	}
	o.dir = -1;
	if (o.t <= 1e-4f) { /* gone on this frame */
		Deactivate(o.scene);
		obs_source_release(o.scene);
		o.scene = nullptr;
		o.t = 0.0f;
		o.dir = 0;
	}
}

uint32_t ProgramMix::AdvanceOverlays()
{
	uint32_t gone = 0;
	for (int ch = 0; ch < kOverlayChannels; ch++) {
		Overlay &o = ov_[ch];
		if (!o.scene || o.dir == 0)
			continue;
		o.t += o.step * (float)o.dir;
		if (o.dir > 0 && o.t >= 1.0f - 1e-4f) {
			o.t = 1.0f;
			o.dir = 0;
		} else if (o.dir < 0 && o.t <= 1e-4f) {
			Deactivate(o.scene);
			obs_source_release(o.scene);
			o.scene = nullptr;
			o.t = 0.0f;
			o.dir = 0;
			gone |= 1u << ch;
		}
	}
	return gone;
}

bool ProgramMix::OverlayDrawn(int ch) const
{
	return ch >= 0 && ch < kOverlayChannels && ov_[ch].scene && ov_[ch].t > 0.0f;
}

float ProgramMix::OverlayLevel(int ch) const
{
	return ch >= 0 && ch < kOverlayChannels && ov_[ch].scene ? ov_[ch].t : 0.0f;
}

obs_source_t *ProgramMix::OverlayScene(int ch) const
{
	return ch >= 0 && ch < kOverlayChannels ? ov_[ch].scene : nullptr;
}

/* ---- drawing ---- */

bool ProgramMix::EnsureGraphics()
{
	if (!texA_)
		texA_ = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	if (!texB_)
		texB_ = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	if (!texO_)
		texO_ = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	if (!effect_) {
		char *err = nullptr;
		effect_ = gs_effect_create(kFadeEffect, "myobs_fade.effect", &err);
		if (err) {
			blog(LOG_ERROR, "[MyOBS] fade effect: %s", err);
			bfree(err);
		}
	}
	return texA_ && texB_ && texO_ && effect_;
}

void ProgramMix::Render()
{
	RenderBase();
	bool any = false;
	for (const Overlay &o : ov_)
		any = any || (o.scene && o.t > 0.0f);
	if (!any)
		return;
	obs_video_info ovi = {};
	if (obs_get_video_info(&ovi))
		RenderOverlays(ovi.base_width, ovi.base_height);
}

void ProgramMix::RenderOverlays(uint32_t w, uint32_t h)
{
	for (const Overlay &o : ov_) {
		if (!o.scene || o.t <= 0.0f)
			continue;
		if (o.t >= 1.0f || o.tr == OverlayTransition::Cut) {
			obs_source_video_render(o.scene);
			continue;
		}
		if (!EnsureGraphics() || !RenderInto(texO_, o.scene, w, h))
			continue;
		gs_texture_t *tex = gs_texrender_get_texture(texO_);
		if (!tex)
			continue;
		const bool previous = gs_framebuffer_srgb_enabled();
		gs_enable_framebuffer_srgb(true);
		gs_effect_set_texture_srgb(gs_effect_get_param_by_name(effect_, "tex_a"), tex);
		const bool fade = o.tr == OverlayTransition::Fade;
		gs_effect_set_float(gs_effect_get_param_by_name(effect_, "fade_val"), fade ? o.t : 1.0f);
		gs_blend_state_push();
		gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
		gs_matrix_push();
		if (!fade) /* slide: comes in from the left edge, goes out the same way */
			gs_matrix_translate3f(-(1.0f - o.t) * (float)w, 0.0f, 0.0f);
		while (gs_effect_loop(effect_, "Opacity"))
			gs_draw_sprite(tex, 0, w, h);
		gs_matrix_pop();
		gs_blend_state_pop();
		gs_enable_framebuffer_srgb(previous);
	}
}

void ProgramMix::RenderBase()
{
	obs_video_info ovi = {};
	if (!b_) {
		if (a_)
			obs_source_video_render(a_);
		if (stinger_ && obs_get_video_info(&ovi))
			RenderStinger(ovi.base_width, ovi.base_height);
		return;
	}
	if (!obs_get_video_info(&ovi))
		return;
	const uint32_t w = ovi.base_width, h = ovi.base_height;
	if (!EnsureGraphics()) {
		obs_source_video_render(t_ < 0.5f ? (a_ ? a_ : b_) : b_);
		return;
	}
	if (a_)
		RenderInto(texA_, a_, w, h);
	RenderInto(texB_, b_, w, h);
	gs_texture_t *ta = a_ ? gs_texrender_get_texture(texA_) : nullptr;
	gs_texture_t *tb = gs_texrender_get_texture(texB_);
	if (!tb)
		return;
	if (!ta)
		ta = tb;
	const bool previous = gs_framebuffer_srgb_enabled();
	gs_enable_framebuffer_srgb(true);
	gs_effect_set_texture_srgb(gs_effect_get_param_by_name(effect_, "tex_a"), ta);
	gs_effect_set_texture_srgb(gs_effect_get_param_by_name(effect_, "tex_b"), tb);
	gs_effect_set_float(gs_effect_get_param_by_name(effect_, "fade_val"), t_);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	while (gs_effect_loop(effect_, kind_ == MixTransition::Merge ? "Merge" : "Fade"))
		gs_draw_sprite(ta, 0, w, h);
	gs_blend_state_pop();
	gs_enable_framebuffer_srgb(previous);
}

} // namespace myobs
