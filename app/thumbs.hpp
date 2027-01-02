/* Live thumbnails for the input tiles.
 *
 * After the program frame is rendered (obs_add_main_rendered_callback, engine graphics thread) every
 * input scene is drawn once into a small texture; each tile display only copies its texture. The
 * program frame always comes first, thumbnails use what is left: at more than 30 fps they are
 * refreshed every second frame. Inputs with a transparent picture (a lower third, a logo) are shown
 * over a checkerboard, so an empty-looking tile is told apart from a black picture. */
#pragma once

#include <obs.hpp>
#include <graphics/graphics.h>
#include <graphics/vec4.h>
#include "gputime.hpp"

#include <algorithm>
#include <cmath>
#include <mutex>
#include <vector>

class Thumbs {
public:
	static constexpr uint32_t kW = 384, kH = 216;

	static Thumbs &Get()
	{
		static Thumbs t;
		return t;
	}

	void Start() { obs_add_main_rendered_callback(Rendered, this); }

	void Stop()
	{
		obs_remove_main_rendered_callback(Rendered, this);
		obs_enter_graphics();
		std::lock_guard<std::mutex> lock(mutex_);
		for (Entry &e : entries_)
			if (e.tr)
				gs_texrender_destroy(e.tr);
		for (gs_texrender_t *t : trash_)
			gs_texrender_destroy(t);
		if (checker_)
			gs_texture_destroy(checker_);
		checker_ = nullptr;
		if (checkerSampler_)
			gs_samplerstate_destroy(checkerSampler_);
		checkerSampler_ = nullptr;
		entries_.clear();
		trash_.clear();
		tiles_.clear();
		extra_.clear();
		obs_leave_graphics();
	}

	/* UI thread: the scenes that need thumbnails (the tiles shown). */
	void SetScenes(const std::vector<obs_source_t *> &scenes)
	{
		std::lock_guard<std::mutex> lock(mutex_);
		tiles_ = scenes;
		Apply();
	}

	/* UI thread: more scenes that need thumbnails while something else shows them (the multiview
	 * shows every input, also those of other tabs). */
	void SetExtra(const std::vector<obs_source_t *> &scenes)
	{
		std::lock_guard<std::mutex> lock(mutex_);
		if (scenes == extra_)
			return;
		extra_ = scenes;
		Apply();
	}

	/* Graphics thread, inside a display draw with the canvas ortho set (base width x height). */
	/* false: no thumbnail of this scene (yet) */
	bool Draw(obs_source_t *scene, uint32_t baseW, uint32_t baseH)
	{
		std::lock_guard<std::mutex> lock(mutex_);
		auto it = std::find_if(entries_.begin(), entries_.end(), [scene](const Entry &e) { return e.key == scene; });
		if (it == entries_.end() || !it->ready || !it->tr)
			return false;
		gs_texture_t *tex = gs_texrender_get_texture(it->tr);
		if (!tex)
			return false;
		gs_effect_t *effect = obs_get_base_effect(OBS_EFFECT_DEFAULT);
		gs_eparam_t *image = gs_effect_get_param_by_name(effect, "image");
		gs_blend_state_push();
		gs_enable_blending(true);
		if (it->checker)
			DrawChecker(effect, image, baseW, baseH);
		/* the thumbnail is premultiplied (rendered with ONE / INVSRCALPHA) */
		gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
		const bool previous = gs_framebuffer_srgb_enabled();
		gs_enable_framebuffer_srgb(true);
		gs_effect_set_texture_srgb(image, tex);
		while (gs_effect_loop(effect, "Draw"))
			gs_draw_sprite(tex, 0, baseW, baseH);
		gs_enable_framebuffer_srgb(previous);
		gs_blend_state_pop();
		return true;
	}

	/* UI thread: does the input in this scene have a picture (a microphone has none: no checkerboard) */
	static bool HasVideo(obs_source_t *scene)
	{
		obs_scene_t *sc = scene ? obs_scene_from_source(scene) : nullptr;
		if (!sc)
			return scene && (obs_source_get_output_flags(scene) & OBS_SOURCE_VIDEO);
		bool video = false;
		obs_scene_enum_items(
			sc,
			[](obs_scene_t *, obs_sceneitem_t *item, void *param) {
				obs_source_t *s = obs_sceneitem_get_source(item);
				if (s && (obs_source_get_output_flags(s) & OBS_SOURCE_VIDEO))
					*static_cast<bool *>(param) = true;
				return true;
			},
			&video);
		return video;
	}

private:
	struct Entry {
		OBSWeakSource weak;
		obs_source_t *key;
		gs_texrender_t *tr;
		bool ready;
		bool checker; /* the input has a picture: a checkerboard under its transparent parts */
	};

	/* graphics thread: a checkerboard over the whole canvas (a 2x2 texture repeated, ~14 squares tall) */
	void DrawChecker(gs_effect_t *effect, gs_eparam_t *image, uint32_t baseW, uint32_t baseH)
	{
		if (!checker_) {
			const uint32_t a = 0xFF33302B, b = 0xFF453F3A; /* ABGR in memory order RGBA: dark greys */
			const uint32_t px[4] = {a, b, b, a};
			const uint8_t *data = reinterpret_cast<const uint8_t *>(px);
			checker_ = gs_texture_create(2, 2, GS_RGBA, 1, &data, 0);
			gs_sampler_info si = {};
			si.filter = GS_FILTER_POINT;
			si.address_u = GS_ADDRESS_WRAP;
			si.address_v = GS_ADDRESS_WRAP;
			si.address_w = GS_ADDRESS_WRAP;
			si.max_anisotropy = 1;
			checkerSampler_ = gs_samplerstate_create(&si);
		}
		if (!checker_ || !checkerSampler_)
			return;
		const float cell = std::max(1.0f, (float)std::min(baseW, baseH) / 14.0f); /* canvas units per square */
		gs_blend_function(GS_BLEND_ONE, GS_BLEND_ZERO);
		gs_matrix_push();
		gs_matrix_scale3f(cell, cell, 1.0f);
		gs_effect_set_texture(image, checker_);
		gs_effect_set_next_sampler(image, checkerSampler_);
		while (gs_effect_loop(effect, "Draw"))
			gs_draw_sprite_subregion(checker_, 0, 0, 0, (uint32_t)std::ceil(baseW / cell), (uint32_t)std::ceil(baseH / cell));
		gs_matrix_pop();
	}

	/* under mutex_: entries = tiles + extra (each scene once), existing textures kept */
	void Apply()
	{
		std::vector<obs_source_t *> scenes = tiles_;
		for (obs_source_t *s : extra_)
			if (std::find(scenes.begin(), scenes.end(), s) == scenes.end())
				scenes.push_back(s);
		std::vector<Entry> next;
		for (obs_source_t *s : scenes) {
			auto it = std::find_if(entries_.begin(), entries_.end(), [s](const Entry &e) { return e.key == s; });
			if (it != entries_.end()) {
				next.push_back(*it);
				it->tr = nullptr;
			} else {
				next.push_back({OBSGetWeakRef(s), s, nullptr, false, HasVideo(s)});
			}
		}
		for (Entry &e : entries_)
			if (e.tr)
				trash_.push_back(e.tr);
		entries_ = std::move(next);
	}

	static void Rendered(void *param) { static_cast<Thumbs *>(param)->Render(); }

	void Render()
	{
		std::lock_guard<std::mutex> lock(mutex_);
		for (gs_texrender_t *t : trash_)
			gs_texrender_destroy(t);
		trash_.clear();
		obs_video_info ovi = {};
		if (!obs_get_video_info(&ovi) || !ovi.base_width || !ovi.base_height)
			return;
		frame_++;
		if (ovi.fps_den && ovi.fps_num / ovi.fps_den > 30 && (frame_ & 1))
			return;
		const uint32_t w = ovi.base_width >= ovi.base_height ? kW : kH;
		const uint32_t h = ovi.base_width >= ovi.base_height ? kH : kW;
		meter_.Begin();
		struct EndMeter {
			myobs::gpu::Meter &m;
			~EndMeter() { m.End(); }
		} endMeter{meter_};
		for (Entry &e : entries_) {
			OBSSource s = OBSGetStrongRef(e.weak);
			if (!s)
				continue;
			if (!e.tr)
				e.tr = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
			if (!e.tr)
				continue;
			gs_texrender_reset(e.tr);
			if (gs_texrender_begin(e.tr, w, h)) {
				vec4 clear;
				vec4_zero(&clear);
				gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
				gs_ortho(0.0f, (float)ovi.base_width, 0.0f, (float)ovi.base_height, -100.0f, 100.0f);
				gs_blend_state_push();
				gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
				obs_source_video_render(s);
				gs_blend_state_pop();
				gs_texrender_end(e.tr);
				e.ready = true;
			}
		}
	}

	std::mutex mutex_;
	std::vector<Entry> entries_;
	std::vector<obs_source_t *> tiles_, extra_;
	std::vector<gs_texrender_t *> trash_;
	gs_texture_t *checker_ = nullptr;
	gs_samplerstate_t *checkerSampler_ = nullptr;
	uint64_t frame_ = 0;
	myobs::gpu::Meter meter_{"thumbs"}; /* «Аналитика»: the live pictures of all the tiles */
};
