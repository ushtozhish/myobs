// Layers of inputs: the layer source («myobs_layer») and the Switcher's layer methods (layers.hpp).
#include "layers.hpp"
#include "blank.hpp"
#include "switcher.hpp"

#include <graphics/graphics.h>
#include <graphics/vec4.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <functional>
#include <mutex>
#include <set>

namespace myobs {

/* ---------------- the layer source ---------------- */

namespace {

const char *kLayerEffect = R"(
uniform float4x4 ViewProj;
uniform texture2d image;
uniform float opacity;

sampler_state imgSampler {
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

float4 PSOpacity(VertData v_in) : TARGET
{
	return image.Sample(imgSampler, v_in.uv) * opacity;
}

technique Draw
{
	pass
	{
		vertex_shader = VSDefault(v_in);
		pixel_shader  = PSOpacity(v_in);
	}
}
)";

/* The layers never enter the graphics context when they are made or dropped: Switcher::SetLayer and
 * ClearLayerLocked run with the switcher's mutex held, and the graphics thread takes that mutex while it
 * draws - entering the graphics there deadlocked the program (main thread in obs_enter_graphics under the
 * mutex, graphics thread waiting for the mutex; seen as a demo that never ended). So the effect is made at
 * the first draw (on the graphics thread) and the GPU objects of a dropped layer are freed by a task of
 * the graphics thread. */
struct GpuLeftovers {
	gs_texrender_t *tr = nullptr;
	gs_effect_t *effect = nullptr;
};

void FreeOnGraphicsThread(gs_texrender_t *tr, gs_effect_t *effect)
{
	if (!tr && !effect)
		return;
	auto *g = new GpuLeftovers{tr, effect};
	obs_queue_task(
		OBS_TASK_GRAPHICS,
		[](void *p) {
			auto *g = static_cast<GpuLeftovers *>(p);
			if (g->tr)
				gs_texrender_destroy(g->tr);
			if (g->effect)
				gs_effect_destroy(g->effect);
			delete g;
		},
		g, false);
}

gs_effect_t *MakeLayerEffect(const char *name) /* graphics thread */
{
	char *err = nullptr;
	gs_effect_t *e = gs_effect_create(kLayerEffect, name, &err);
	if (!e)
		blog(LOG_ERROR, "[MyOBS Layers] shader: %s", err ? err : "?");
	bfree(err);
	return e;
}

struct LayerData {
	obs_source_t *self = nullptr;
	obs_source_t *content = nullptr; // referenced
	std::mutex m;
	float opacity = 1.0f;
	float level = 1.0f;  // visibility now (fades) 0..1
	float target = 1.0f; // 0 or 1
	float speed = 0.0f;  // per second; 0 = jump
	gs_texrender_t *tr = nullptr;
	gs_effect_t *effect = nullptr; /* made at the first draw */
	bool effectTried = false;
};

void *LayerCreate(obs_data_t *settings, obs_source_t *source)
{
	auto *d = new LayerData();
	d->self = source;
	/* the content comes as a pointer in the settings (private sources only, created by CreateLayerSource) */
	auto *content = reinterpret_cast<obs_source_t *>((uintptr_t)obs_data_get_int(settings, "content"));
	d->content = content ? obs_source_get_ref(content) : nullptr;
	return d;
}

void LayerDestroy(void *data)
{
	auto *d = static_cast<LayerData *>(data);
	FreeOnGraphicsThread(d->tr, d->effect);
	obs_source_release(d->content);
	delete d;
}

uint32_t LayerWidth(void *data)
{
	auto *d = static_cast<LayerData *>(data);
	return d->content ? obs_source_get_width(d->content) : 0;
}

uint32_t LayerHeight(void *data)
{
	auto *d = static_cast<LayerData *>(data);
	return d->content ? obs_source_get_height(d->content) : 0;
}

void LayerTick(void *data, float seconds)
{
	auto *d = static_cast<LayerData *>(data);
	std::lock_guard<std::mutex> lock(d->m);
	if (d->level == d->target)
		return;
	if (d->speed <= 0.0f) {
		d->level = d->target;
		return;
	}
	const float step = d->speed * seconds;
	d->level = d->level < d->target ? std::min(d->target, d->level + step) : std::max(d->target, d->level - step);
}

void LayerRender(void *data, gs_effect_t *)
{
	auto *d = static_cast<LayerData *>(data);
	float alpha;
	{
		std::lock_guard<std::mutex> lock(d->m);
		alpha = d->opacity * d->level;
	}
	if (!d->content || alpha <= 0.002f)
		return;
	if (!d->effectTried) {
		d->effectTried = true;
		d->effect = MakeLayerEffect("myobs_layer.effect");
	}
	if (alpha >= 0.998f || !d->effect) {
		obs_source_video_render(d->content);
		return;
	}
	const uint32_t w = obs_source_get_width(d->content), h = obs_source_get_height(d->content);
	if (!w || !h)
		return;
	if (!d->tr)
		d->tr = gs_texrender_create(GS_RGBA16F, GS_ZS_NONE);
	gs_texrender_reset(d->tr);
	if (gs_texrender_begin_with_color_space(d->tr, w, h, GS_CS_SRGB_16F)) {
		vec4 clear;
		vec4_zero(&clear);
		gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
		gs_ortho(0.0f, (float)w, 0.0f, (float)h, -100.0f, 100.0f);
		gs_blend_state_push();
		gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
		obs_source_video_render(d->content);
		gs_blend_state_pop();
		gs_texrender_end(d->tr);
	}
	gs_texture_t *tex = gs_texrender_get_texture(d->tr);
	if (!tex)
		return;
	const bool previous = gs_framebuffer_srgb_enabled();
	gs_enable_framebuffer_srgb(true);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	gs_effect_set_texture_srgb(gs_effect_get_param_by_name(d->effect, "image"), tex);
	gs_effect_set_float(gs_effect_get_param_by_name(d->effect, "opacity"), alpha);
	while (gs_effect_loop(d->effect, "Draw"))
		gs_draw_sprite(tex, 0, w, h);
	gs_blend_state_pop();
	gs_enable_framebuffer_srgb(previous);
}

void LayerEnum(void *data, obs_source_enum_proc_t cb, void *param)
{
	auto *d = static_cast<LayerData *>(data);
	if (d->content)
		cb(d->self, d->content, param);
}

enum gs_color_space LayerSpace(void *data, size_t, const enum gs_color_space *)
{
	auto *d = static_cast<LayerData *>(data);
	if (!d->content)
		return GS_CS_SRGB;
	const enum gs_color_space spaces[] = {GS_CS_SRGB, GS_CS_SRGB_16F, GS_CS_709_EXTENDED};
	return obs_source_get_color_space(d->content, 3, spaces);
}

} // namespace

/* ---------------- the base picture's opacity: a filter ---------------- */

namespace {
struct BaseOpacity {
	obs_source_t *self = nullptr;
	std::atomic<float> opacity{1.0f};
	gs_effect_t *effect = nullptr; /* made at the first draw */
	bool effectTried = false;
};
} // namespace

void RegisterBaseOpacityFilter()
{
	static bool done = false;
	if (done)
		return;
	done = true;
	obs_source_info info = {};
	info.id = kBaseOpacityFilterId;
	info.type = OBS_SOURCE_TYPE_FILTER;
	info.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_SRGB | OBS_SOURCE_CAP_DISABLED;
	info.get_name = [](void *) { return "MyOBS base opacity"; };
	info.create = [](obs_data_t *, obs_source_t *source) -> void * {
		auto *d = new BaseOpacity();
		d->self = source;
		return d; /* the effect at the first draw (see GpuLeftovers) */
	};
	info.destroy = [](void *data) {
		auto *d = static_cast<BaseOpacity *>(data);
		FreeOnGraphicsThread(nullptr, d->effect);
		delete d;
	};
	info.video_render = [](void *data, gs_effect_t *) {
		auto *d = static_cast<BaseOpacity *>(data);
		const float a = d->opacity.load();
		if (a < 0.999f && !d->effectTried) {
			d->effectTried = true;
			d->effect = MakeLayerEffect("myobs_base_opacity.effect");
		}
		if (a >= 0.999f || !d->effect) {
			obs_source_skip_video_filter(d->self);
			return;
		}
		if (!obs_source_process_filter_begin(d->self, GS_RGBA, OBS_ALLOW_DIRECT_RENDERING))
			return;
		gs_effect_set_float(gs_effect_get_param_by_name(d->effect, "opacity"), std::max(0.0f, a));
		gs_blend_state_push();
		gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
		obs_source_process_filter_end(d->self, d->effect, 0, 0);
		gs_blend_state_pop();
	};
	obs_register_source(&info);
}

obs_source_t *CreateBaseOpacityFilter()
{
	RegisterBaseOpacityFilter();
	return obs_source_create_private(kBaseOpacityFilterId, "MyOBS base opacity", nullptr);
}

void BaseOpacitySet(obs_source_t *filter, float opacity)
{
	if (auto *d = filter ? static_cast<BaseOpacity *>(obs_obj_get_data(filter)) : nullptr)
		d->opacity = std::clamp(opacity, 0.0f, 1.0f);
}

void RegisterLayerSource()
{
	static bool done = false;
	if (done)
		return;
	done = true;
	obs_source_info info = {};
	info.id = kLayerSourceId;
	info.type = OBS_SOURCE_TYPE_INPUT;
	info.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW | OBS_SOURCE_SRGB | OBS_SOURCE_CAP_DISABLED;
	info.get_name = [](void *) { return "MyOBS layer"; };
	info.create = LayerCreate;
	info.destroy = LayerDestroy;
	info.get_width = LayerWidth;
	info.get_height = LayerHeight;
	info.video_tick = LayerTick;
	info.video_render = LayerRender;
	info.enum_active_sources = LayerEnum;
	info.enum_all_sources = LayerEnum;
	info.video_get_color_space = LayerSpace;
	obs_register_source(&info);
}

obs_source_t *CreateLayerSource(obs_source_t *content)
{
	if (!content)
		return nullptr;
	obs_data_t *s = obs_data_create();
	obs_data_set_int(s, "content", (long long)(uintptr_t)content);
	obs_source_t *src = obs_source_create_private(kLayerSourceId, "MyOBS layer", s);
	obs_data_release(s);
	return src;
}

void LayerSourceSet(obs_source_t *layer, float opacity, bool visible, uint32_t fadeMs, bool animate)
{
	auto *d = layer ? static_cast<LayerData *>(obs_obj_get_data(layer)) : nullptr;
	if (!d)
		return;
	std::lock_guard<std::mutex> lock(d->m);
	d->opacity = std::clamp(opacity, 0.0f, 1.0f);
	d->target = visible ? 1.0f : 0.0f;
	d->speed = animate && fadeMs > 0 ? 1000.0f / (float)fadeMs : 0.0f;
	if (!animate || fadeMs == 0)
		d->level = d->target;
}

float LayerSourceAlpha(obs_source_t *layer)
{
	auto *d = layer ? static_cast<LayerData *>(obs_obj_get_data(layer)) : nullptr;
	if (!d)
		return 0.0f;
	std::lock_guard<std::mutex> lock(d->m);
	return d->opacity * d->level;
}

/* ---------------- Switcher: layers ---------------- */

/* does input `a` show `b` through its layers (any depth)? mutex held */
bool Switcher::ContainsLocked(obs_source_t *a, obs_source_t *b, int depth) const
{
	if (depth > 32 || !a || !b)
		return depth > 32;
	const int ai = IndexOf(a);
	if (ai < 0 || ai >= (int)layers_.size())
		return false;
	for (const LayerSlot &s : layers_[ai]) {
		if (!s.spec.input)
			continue;
		if (s.spec.input == b || ContainsLocked(s.spec.input, b, depth + 1))
			return true;
	}
	return false;
}

bool Switcher::CanBeLayer(int host, int layerInput) const
{
	std::lock_guard<std::mutex> lock(mutex_);
	if (host < 0 || layerInput < 0 || host >= (int)sources_.size() || layerInput >= (int)sources_.size())
		return false;
	return host != layerInput && !ContainsLocked(sources_[layerInput], sources_[host], 0);
}

void Switcher::ClearLayerLocked(int index, int slot)
{
	LayerSlot &s = layers_[index][slot];
	if (s.item)
		obs_sceneitem_remove(s.item);
	obs_source_release(s.src);
	s = LayerSlot();
}

/* where an input's layers lie: its scene (canvas = the project), or a blank's own scene (its canvas) */
static obs_scene_t *LayerScene(obs_scene_t *inputScene, obs_source_t *input, float &W, float &H)
{
	if (obs_scene_t *inner = BlankScene(input)) {
		uint32_t w = 0, h = 0;
		BlankCanvas(input, w, h);
		W = (float)w;
		H = (float)h;
		return inner;
	}
	obs_video_info ovi = {};
	obs_get_video_info(&ovi);
	W = (float)ovi.base_width;
	H = (float)ovi.base_height;
	return inputScene;
}

obs_sceneitem_t *BaseItem(obs_scene_t *scene, obs_source_t *source); /* switcher.cpp */

/* bottom to top: slots 1..level, the input itself, the other slots (a blank's own scene has only the layers) */
void Switcher::ReorderLayersLocked(int index)
{
	const bool blank = IsBlank(sources_[index]);
	const int level = blank || index >= (int)base_.size() ? 0 : std::clamp(base_[index].spec.level, 0, kMaxLayers);
	obs_sceneitem_t *own = blank ? nullptr : BaseItem(scenes_[index], sources_[index]);
	int pos = 0;
	for (int k = 0; k <= kMaxLayers; k++) {
		if (k == level && own)
			obs_sceneitem_set_order_position(own, pos++);
		if (k < kMaxLayers && layers_[index][k].item) {
			obs_sceneitem_set_order_position(layers_[index][k].item, pos++);
			/* its slot, for the «3D студия» (studio.hpp: background, screens, presenter by slot) */
			obs_data_t *ps = obs_sceneitem_get_private_settings(layers_[index][k].item);
			obs_data_set_int(ps, "myobs_slot", k);
			obs_data_release(ps);
		}
	}
}

void Switcher::ApplyLayerLocked(int index, int slot, bool animate)
{
	LayerSlot &s = layers_[index][slot];
	if (!s.item || !s.src)
		return;
	float W = 0.0f, H = 0.0f;
	LayerScene(scenes_[index], sources_[index], W, H);
	const LayerSpec &p = s.spec;
	obs_sceneitem_crop crop = {std::max(0, p.cropL), std::max(0, p.cropT), std::max(0, p.cropR), std::max(0, p.cropB)};
	obs_sceneitem_set_crop(s.item, &crop);
	obs_transform_info t = {};
	obs_sceneitem_get_info2(s.item, &t);
	t.alignment = OBS_ALIGN_CENTER;
	t.bounds_type = OBS_BOUNDS_NONE;
	t.pos.x = p.x < 0 ? W / 2.0f : p.x;
	t.pos.y = p.y < 0 ? H / 2.0f : p.y;
	t.scale.x = p.scaleX;
	t.scale.y = p.scaleY;
	t.rot = p.rotation;
	t.crop_to_bounds = false;
	obs_sceneitem_set_info2(s.item, &t);
	LayerSourceSet(s.src, p.opacity, p.visible, p.transition == LayerSpec::Transition::Fade ? p.ms : 0, animate);
}

/* every input's sound followers: the inputs of its visible layers with sound (layers of layers too) */
void Switcher::UpdateSoundFollowersLocked(uint32_t rampMs)
{
	std::function<void(int, std::vector<obs_source_t *> &, int)> collect = [&](int i, std::vector<obs_source_t *> &out, int depth) {
		if (depth > 32 || i < 0 || i >= (int)layers_.size())
			return;
		for (const LayerSlot &s : layers_[i])
			if (s.spec.input && s.spec.visible && s.spec.sound &&
			    std::find(out.begin(), out.end(), s.spec.input) == out.end()) {
				out.push_back(s.spec.input);
				collect(IndexOf(s.spec.input), out, depth + 1);
			}
	};
	for (int i = 0; i < (int)sources_.size(); i++) {
		std::vector<obs_source_t *> f;
		collect(i, f, 0);
		bus_->SetSoundFollowers(sources_[i], f, rampMs);
	}
}

bool Switcher::SetLayer(int index, int slot, const LayerSpec &spec)
{
	std::lock_guard<std::mutex> lock(mutex_);
	if (index < 0 || index >= (int)layers_.size() || slot < 0 || slot >= kMaxLayers)
		return false;
	LayerSlot &s = layers_[index][slot];
	if (!spec.input) {
		ClearLayerLocked(index, slot);
		UpdateSoundFollowersLocked(10);
		return true;
	}
	const int li = IndexOf(spec.input);
	if (li < 0 || li == index || ContainsLocked(spec.input, sources_[index], 0))
		return false; /* not an input, itself, or it contains this input: recursion */
	const bool visibleChanged = s.src && s.spec.visible != spec.visible;
	if (s.spec.input != spec.input || !s.src) {
		/* the slot's own colour stays with the slot when another input comes into it */
		const bool keepGrade = s.src && HasInputGrade(s.src);
		const Grade grade = keepGrade ? InputGrade(s.src) : Grade();
		ClearLayerLocked(index, slot);
		obs_source_t *src = CreateLayerSource(obs_scene_get_source(scenes_[li]));
		if (src && keepGrade)
			SetInputGrade(src, grade);
		float W = 0.0f, H = 0.0f;
		obs_sceneitem_t *item = src ? obs_scene_add(LayerScene(scenes_[index], sources_[index], W, H), src) : nullptr;
		if (!item) {
			obs_source_release(src);
			return false;
		}
		s.src = src;
		s.item = item;
		s.spec = spec;
		ReorderLayersLocked(index);
		ApplyLayerLocked(index, slot, false);
	} else {
		s.spec = spec;
		ApplyLayerLocked(index, slot, visibleChanged);
	}
	UpdateSoundFollowersLocked(visibleChanged && spec.transition == LayerSpec::Transition::Fade ? spec.ms : 10);
	return true;
}

bool Switcher::SetLayerGrade(int index, int slot, const Grade &g)
{
	obs_source_t *src = LayerGradeHolderRef(index, slot);
	if (!src)
		return false;
	SetInputGrade(src, g); /* the filter on the layer's own source: only this use (outside the switcher's lock) */
	obs_source_release(src);
	return true;
}

Grade Switcher::LayerGrade(int index, int slot) const
{
	obs_source_t *src = LayerGradeHolderRef(index, slot);
	const Grade g = src ? InputGrade(src) : Grade();
	obs_source_release(src);
	return g;
}

bool Switcher::HasLayerGrade(int index, int slot) const
{
	obs_source_t *src = LayerGradeHolderRef(index, slot);
	bool has = false;
	if (src && HasInputGrade(src)) {
		Grade g = InputGrade(src);
		g.bypass = false; /* bypassed («before») still counts: the grade is kept */
		has = !g.IsIdentity();
	}
	obs_source_release(src);
	return has;
}

bool Switcher::LayerGraded(int index, int slot) const
{
	obs_source_t *src = LayerGradeHolderRef(index, slot);
	const bool on = src && GradeActive(src);
	obs_source_release(src);
	return on;
}

obs_source_t *Switcher::LayerGradeHolderRef(int index, int slot) const
{
	std::lock_guard<std::mutex> lock(mutex_);
	if (index < 0 || index >= (int)layers_.size() || slot < 0 || slot >= kMaxLayers)
		return nullptr;
	return layers_[index][slot].src ? obs_source_get_ref(layers_[index][slot].src) : nullptr;
}

LayerSpec Switcher::Layer(int index, int slot) const
{
	std::lock_guard<std::mutex> lock(mutex_);
	if (index < 0 || index >= (int)layers_.size() || slot < 0 || slot >= kMaxLayers)
		return LayerSpec();
	return layers_[index][slot].spec;
}

int Switcher::LayerCount(int index) const
{
	std::lock_guard<std::mutex> lock(mutex_);
	int n = 0;
	if (index >= 0 && index < (int)layers_.size())
		for (const LayerSlot &s : layers_[index])
			n += s.spec.input ? 1 : 0;
	return n;
}

void Switcher::ClearLayer(int index, int slot)
{
	SetLayer(index, slot, LayerSpec());
}

bool Switcher::LayerVisibleLocked(int index, int slot, int op)
{
	if (index < 0 || index >= (int)layers_.size() || slot < 0 || slot >= kMaxLayers)
		return false;
	LayerSlot &s = layers_[index][slot];
	if (!s.spec.input || !s.src)
		return false;
	const bool on = op == 2 ? !s.spec.visible : op == 1;
	if (on == s.spec.visible)
		return true;
	s.spec.visible = on;
	ApplyLayerLocked(index, slot, true);
	UpdateSoundFollowersLocked(s.spec.transition == LayerSpec::Transition::Fade ? s.spec.ms : 10);
	return true;
}

bool Switcher::SetLayerVisible(int index, int slot, bool on)
{
	std::lock_guard<std::mutex> lock(mutex_);
	return LayerVisibleLocked(index, slot, on ? 1 : 0);
}

bool Switcher::ToggleLayer(int index, int slot)
{
	std::lock_guard<std::mutex> lock(mutex_);
	return LayerVisibleLocked(index, slot, 2);
}

float Switcher::LayerAlpha(int index, int slot) const
{
	std::lock_guard<std::mutex> lock(mutex_);
	if (index < 0 || index >= (int)layers_.size() || slot < 0 || slot >= kMaxLayers)
		return 0.0f;
	return LayerSourceAlpha(layers_[index][slot].src);
}

bool Switcher::MoveLayer(int index, int from, int to)
{
	std::lock_guard<std::mutex> lock(mutex_);
	if (index < 0 || index >= (int)layers_.size() || from < 0 || from >= kMaxLayers || to < 0 || to >= kMaxLayers)
		return false;
	std::swap(layers_[index][from], layers_[index][to]);
	ReorderLayersLocked(index);
	return true;
}

/* an input goes: its own layers and every layer showing it (mutex held, before it is erased) */
void Switcher::DropLayersOfLocked(int index)
{
	if (index < 0 || index >= (int)layers_.size())
		return;
	obs_source_t *gone = sources_[index];
	for (int slot = 0; slot < kMaxLayers; slot++)
		ClearLayerLocked(index, slot);
	for (int i = 0; i < (int)layers_.size(); i++)
		for (int slot = 0; slot < kMaxLayers; slot++)
			if (layers_[i][slot].spec.input == gone)
				ClearLayerLocked(i, slot);
	UpdateSoundFollowersLocked(10); /* the gone input's own list is empty now */
}

} // namespace myobs
