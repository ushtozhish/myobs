// The «Пустой» input (blank.hpp).
#include "blank.hpp"

#include <graphics/graphics.h>
#include <graphics/vec4.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <string>

namespace myobs {

namespace {

struct BlankData {
	obs_source_t *self = nullptr;
	obs_scene_t *scene = nullptr; // the layers (canvas px)
	std::atomic<uint32_t> w{0}, h{0}; // 0 = the project's size
	std::atomic<uint32_t> color{0};   // 0xAABBGGRR; alpha 0 = transparent
	gs_texrender_t *tr = nullptr;
};

void CanvasOf(obs_data_t *s, uint32_t &w, uint32_t &h)
{
	const std::string c = obs_data_get_string(s, "canvas");
	w = h = 0;
	if (c == "custom") {
		w = (uint32_t)std::clamp<long long>(obs_data_get_int(s, "width"), 16, 8192);
		h = (uint32_t)std::clamp<long long>(obs_data_get_int(s, "height"), 16, 8192);
	} else if (c != "project" && !c.empty()) {
		unsigned a = 0, b = 0;
		if (std::sscanf(c.c_str(), "%ux%u", &a, &b) == 2 && a >= 16 && b >= 16 && a <= 8192 && b <= 8192) {
			w = a;
			h = b;
		}
	}
}

void Size(const BlankData *d, uint32_t &w, uint32_t &h)
{
	w = d->w.load();
	h = d->h.load();
	if (!w || !h) {
		obs_video_info ovi = {};
		if (obs_get_video_info(&ovi)) {
			w = ovi.base_width;
			h = ovi.base_height;
		}
	}
}

const char *BlankName(void *) { return "Blank"; }

void BlankDefaults(obs_data_t *s)
{
	obs_data_set_default_string(s, "canvas", "project");
	obs_data_set_default_int(s, "width", 1920);
	obs_data_set_default_int(s, "height", 1080);
	obs_data_set_default_string(s, "background", "transparent");
	obs_data_set_default_int(s, "color", 0xFF000000);
}

void BlankUpdate(void *data, obs_data_t *s)
{
	auto *d = static_cast<BlankData *>(data);
	uint32_t w = 0, h = 0;
	CanvasOf(s, w, h);
	d->w = w;
	d->h = h;
	const bool colour = std::strcmp(obs_data_get_string(s, "background"), "color") == 0;
	d->color = colour ? (uint32_t)obs_data_get_int(s, "color") : 0u;
}

void *BlankCreate(obs_data_t *settings, obs_source_t *source)
{
	auto *d = new BlankData();
	d->self = source;
	d->scene = obs_scene_create_private("myobs_blank_layers");
	BlankUpdate(d, settings);
	return d;
}

void BlankDestroy(void *data)
{
	auto *d = static_cast<BlankData *>(data);
	obs_enter_graphics();
	if (d->tr)
		gs_texrender_destroy(d->tr);
	obs_leave_graphics();
	obs_scene_release(d->scene);
	delete d;
}

uint32_t BlankWidth(void *data)
{
	uint32_t w, h;
	Size(static_cast<BlankData *>(data), w, h);
	return w;
}

uint32_t BlankHeight(void *data)
{
	uint32_t w, h;
	Size(static_cast<BlankData *>(data), w, h);
	return h;
}

/* the background, then the layers, into a texture of the canvas's size (premultiplied, linear): nothing
 * outside the canvas; then the texture into the frame */
void BlankRender(void *data, gs_effect_t *)
{
	auto *d = static_cast<BlankData *>(data);
	uint32_t w, h;
	Size(d, w, h);
	if (!w || !h)
		return;
	if (!d->tr)
		d->tr = gs_texrender_create(GS_RGBA16F, GS_ZS_NONE);
	gs_texrender_reset(d->tr);
	if (gs_texrender_begin_with_color_space(d->tr, w, h, GS_CS_SRGB_16F)) {
		vec4 clear;
		vec4_from_rgba_srgb(&clear, d->color.load());
		clear.x *= clear.w; /* premultiplied */
		clear.y *= clear.w;
		clear.z *= clear.w;
		gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
		gs_ortho(0.0f, (float)w, 0.0f, (float)h, -100.0f, 100.0f);
		gs_blend_state_push();
		gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
		obs_source_video_render(obs_scene_get_source(d->scene));
		gs_blend_state_pop();
		gs_texrender_end(d->tr);
	}
	gs_texture_t *tex = gs_texrender_get_texture(d->tr);
	if (!tex)
		return;
	gs_effect_t *effect = obs_get_base_effect(OBS_EFFECT_DEFAULT);
	const bool previous = gs_framebuffer_srgb_enabled();
	gs_enable_framebuffer_srgb(true);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	gs_effect_set_texture_srgb(gs_effect_get_param_by_name(effect, "image"), tex);
	while (gs_effect_loop(effect, "Draw"))
		gs_draw_sprite(tex, 0, w, h);
	gs_blend_state_pop();
	gs_enable_framebuffer_srgb(previous);
}

/* the layers are shown while the blank is: libobs walks into its scene (active / showing, ticks) */
void BlankEnum(void *data, obs_source_enum_proc_t cb, void *param)
{
	auto *d = static_cast<BlankData *>(data);
	if (d->scene)
		cb(d->self, obs_scene_get_source(d->scene), param);
}

enum gs_color_space BlankSpace(void *, size_t, const enum gs_color_space *)
{
	return GS_CS_SRGB;
}

bool CanvasChanged(obs_properties_t *props, obs_property_t *, obs_data_t *s)
{
	const bool custom = std::strcmp(obs_data_get_string(s, "canvas"), "custom") == 0;
	obs_property_set_visible(obs_properties_get(props, "width"), custom);
	obs_property_set_visible(obs_properties_get(props, "height"), custom);
	return true;
}

bool BackgroundChanged(obs_properties_t *props, obs_property_t *, obs_data_t *s)
{
	obs_property_set_visible(obs_properties_get(props, "color"), std::strcmp(obs_data_get_string(s, "background"), "color") == 0);
	return true;
}

obs_properties_t *BlankProperties(void *)
{
	obs_properties_t *props = obs_properties_create();
	obs_property_t *canvas = obs_properties_add_list(props, "canvas", "Canvas size", OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(canvas, "As the project", "project");
	obs_property_list_add_string(canvas, "1920 × 1080", "1920x1080");
	obs_property_list_add_string(canvas, "1080 × 1920", "1080x1920");
	obs_property_list_add_string(canvas, "1080 × 1080", "1080x1080");
	obs_property_list_add_string(canvas, "3840 × 2160", "3840x2160");
	obs_property_list_add_string(canvas, "Custom", "custom");
	obs_property_set_long_description(canvas, "The size of the input's own canvas: its layers lie and end inside it; on air the canvas is fitted into the project's frame");
	obs_property_set_modified_callback(canvas, CanvasChanged);
	obs_properties_add_int(props, "width", "Width, px", 16, 8192, 2);
	obs_properties_add_int(props, "height", "Height, px", 16, 8192, 2);
	obs_property_t *bg = obs_properties_add_list(props, "background", "Background", OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(bg, "Transparent", "transparent");
	obs_property_list_add_string(bg, "Colour", "color");
	obs_property_set_modified_callback(bg, BackgroundChanged);
	obs_properties_add_color_alpha(props, "color", "Background colour and opacity");
	return props;
}

BlankData *DataOf(obs_source_t *source)
{
	return IsBlank(source) ? static_cast<BlankData *>(obs_obj_get_data(source)) : nullptr;
}

} // namespace

void RegisterBlankSource()
{
	static bool done = false;
	if (done)
		return;
	done = true;
	obs_source_info info = {};
	info.id = kBlankSourceId;
	info.type = OBS_SOURCE_TYPE_INPUT;
	info.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW | OBS_SOURCE_SRGB;
	info.get_name = BlankName;
	info.create = BlankCreate;
	info.destroy = BlankDestroy;
	info.update = BlankUpdate;
	info.get_defaults = BlankDefaults;
	info.get_properties = BlankProperties;
	info.get_width = BlankWidth;
	info.get_height = BlankHeight;
	info.video_render = BlankRender;
	info.enum_active_sources = BlankEnum;
	info.enum_all_sources = BlankEnum;
	info.video_get_color_space = BlankSpace;
	obs_register_source(&info);
}

bool IsBlank(obs_source_t *source)
{
	const char *id = source ? obs_source_get_id(source) : nullptr;
	return id && std::strcmp(id, kBlankSourceId) == 0;
}

obs_scene_t *BlankScene(obs_source_t *source)
{
	BlankData *d = DataOf(source);
	return d ? d->scene : nullptr;
}

void BlankCanvas(obs_source_t *source, uint32_t &w, uint32_t &h)
{
	w = h = 0;
	if (BlankData *d = DataOf(source))
		Size(d, w, h);
}

} // namespace myobs
