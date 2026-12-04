// The «Цвет» input (colorsource.hpp).
#include "colorsource.hpp"

#include <graphics/graphics.h>
#include <graphics/vec4.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>

namespace myobs {

namespace {

/* the fill in premultiplied sRGB values (the caller's colour or the gradient, gradient.hpp); into a linear
 * target (scenes, gs_get_linear_srgb) as linear values, the sRGB framebuffer encodes them back */
const char *kColorEffectHead = R"(
uniform float4x4 ViewProj;
uniform float4 color_a;
uniform float2 size;
uniform float to_linear;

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
)";

const char *kColorEffectBody = R"(
float3 SrgbToLinear(float3 c)
{
	float3 lo = c / 12.92;
	float3 hi = pow((max(c, float3(0.0, 0.0, 0.0)) + 0.055) / 1.055, float3(2.4, 2.4, 2.4));
	return lerp(hi, lo, step(c, float3(0.04045, 0.04045, 0.04045)));
}

float4 PSFill(VertData v_in) : TARGET
{
	float4 c = color_a;
	if (grad_mode > -0.5)
		c = GradientColor(v_in.uv * size, v_in.uv, size);
	if (to_linear > 0.5 && c.a > 0.0)
		c.rgb = SrgbToLinear(c.rgb / c.a) * c.a;
	return c;
}

technique Fill
{
	pass
	{
		vertex_shader = VSDefault(v_in);
		pixel_shader  = PSFill(v_in);
	}
}
)";

gs_effect_t *g_effect = nullptr;
std::mutex g_effectMutex;

gs_effect_t *Effect()
{
	std::lock_guard<std::mutex> lock(g_effectMutex);
	if (!g_effect) {
		char *err = nullptr;
		const std::string text = std::string(kColorEffectHead) + kGradientShader + kColorEffectBody;
		g_effect = gs_effect_create(text.c_str(), "myobs_color.effect", &err);
		if (!g_effect) {
			blog(LOG_ERROR, "[MyOBS] colour effect: %s", err ? err : "?");
			bfree(err);
		}
	}
	return g_effect;
}

struct ColorData {
	obs_source_t *self = nullptr;
	std::mutex m;
	ColorFill fill;
	GradientGpu gpu; // graphics thread
};

void ProjectSize(uint32_t &w, uint32_t &h)
{
	obs_video_info ovi = {};
	if (obs_get_video_info(&ovi) && ovi.base_width && ovi.base_height) {
		w = ovi.base_width;
		h = ovi.base_height;
	} else {
		w = 1920;
		h = 1080;
	}
}

uint32_t Darker(uint32_t abgr, float k)
{
	const uint32_t r = (uint32_t)std::lround((abgr & 0xFF) * k), g = (uint32_t)std::lround(((abgr >> 8) & 0xFF) * k),
		       b = (uint32_t)std::lround(((abgr >> 16) & 0xFF) * k);
	return (abgr & 0xFF000000u) | (b << 16) | (g << 8) | r;
}

void Defaults(obs_data_t *s)
{
	obs_data_set_default_string(s, "mode", "solid");
	obs_data_set_default_int(s, "color", 0xFF000000);
	obs_data_set_default_int(s, "grad_type", 0);
	obs_data_set_default_double(s, "grad_angle", 270.0);
	obs_data_set_default_double(s, "grad_cx", 0.5);
	obs_data_set_default_double(s, "grad_cy", 0.5);
	obs_data_set_default_double(s, "grad_scale", 1.0);
}

void Update(void *data, obs_data_t *s)
{
	auto *d = static_cast<ColorData *>(data);
	ColorFill f = ReadColorFill(s);
	std::lock_guard<std::mutex> lock(d->m);
	d->fill = std::move(f);
}

void *Create(obs_data_t *settings, obs_source_t *source)
{
	auto *d = new ColorData();
	d->self = source;
	Update(d, settings);
	return d;
}

void Destroy(void *data)
{
	auto *d = static_cast<ColorData *>(data);
	obs_enter_graphics();
	d->gpu.Destroy();
	obs_leave_graphics();
	delete d;
}

uint32_t Width(void *)
{
	uint32_t w, h;
	ProjectSize(w, h);
	return w;
}

uint32_t Height(void *)
{
	uint32_t w, h;
	ProjectSize(w, h);
	return h;
}

void Render(void *data, gs_effect_t *)
{
	auto *d = static_cast<ColorData *>(data);
	gs_effect_t *fx = Effect();
	if (!fx)
		return;
	uint32_t w, h;
	ProjectSize(w, h);
	ColorFill f;
	{
		std::lock_guard<std::mutex> lock(d->m);
		f = d->fill;
	}
	/* the ramp also for a solid colour: D3D11 draws only with every shader parameter set */
	d->gpu.Update(f.gradient);
	if (!d->gpu.Ready())
		return;
	float c[4];
	PremulAbgr(f.color, 1.0f, c);
	vec4 a;
	vec4_set(&a, c[0], c[1], c[2], c[3]);
	vec2 size;
	size.x = (float)w;
	size.y = (float)h;
	const bool linear = gs_get_linear_srgb();
	gs_effect_set_vec4(gs_effect_get_param_by_name(fx, "color_a"), &a);
	gs_effect_set_vec2(gs_effect_get_param_by_name(fx, "size"), &size);
	gs_effect_set_float(gs_effect_get_param_by_name(fx, "to_linear"), linear ? 1.0f : 0.0f);
	d->gpu.SetParams(fx, f.mode == ColorMode::Gradient ? &f.gradient : nullptr, (float)w, (float)h);
	const bool previous = gs_framebuffer_srgb_enabled();
	gs_enable_framebuffer_srgb(linear);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA); /* premultiplied */
	while (gs_effect_loop(fx, "Fill"))
		gs_draw_sprite(nullptr, 0, w, h);
	gs_blend_state_pop();
	gs_enable_framebuffer_srgb(previous);
}

obs_properties_t *Properties(void *)
{
	/* the program has its own window for this input (app/colorinput_ui.hpp); these are for any other host */
	obs_properties_t *props = obs_properties_create();
	obs_property_t *mode = obs_properties_add_list(props, "mode", "Fill", OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(mode, "Solid", "solid");
	obs_property_list_add_string(mode, "Gradient", "gradient");
	obs_properties_add_color_alpha(props, "color", "Colour and opacity");
	return props;
}

} // namespace

void RegisterColorSource()
{
	static bool done = false;
	if (done)
		return;
	done = true;
	obs_source_info info = {};
	info.id = kColorSourceId;
	info.type = OBS_SOURCE_TYPE_INPUT;
	info.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW | OBS_SOURCE_SRGB;
	info.icon_type = OBS_ICON_TYPE_COLOR;
	info.get_name = [](void *) { return "MyOBS colour"; };
	info.create = Create;
	info.destroy = Destroy;
	info.update = Update;
	info.get_defaults = Defaults;
	info.get_properties = Properties;
	info.get_width = Width;
	info.get_height = Height;
	info.video_render = Render;
	obs_register_source(&info);
}

bool IsColorSource(obs_source_t *source)
{
	const char *id = source ? obs_source_get_id(source) : nullptr;
	return id && std::strcmp(id, kColorSourceId) == 0;
}

Gradient DefaultColorGradient(uint32_t color)
{
	Gradient g;
	g.type = GradientType::Linear;
	g.angle = 270.0f; /* top to bottom */
	g.stops = {{0.0f, color}, {1.0f, Darker(color, 0.35f)}};
	if ((color & 0x00FFFFFFu) == 0) /* black: black to a dark grey-blue, so it is seen at all */
		g.stops = {{0.0f, 0xFF4A3A2Au}, {1.0f, color}};
	return g;
}

ColorFill ReadColorFill(obs_data_t *s)
{
	ColorFill f;
	f.mode = std::strcmp(obs_data_get_string(s, "mode"), "gradient") == 0 ? ColorMode::Gradient : ColorMode::Solid;
	f.color = obs_data_has_user_value(s, "color") || obs_data_has_default_value(s, "color") ? (uint32_t)obs_data_get_int(s, "color")
														  : 0xFF000000u;
	f.gradient = ReadGradient(s);
	if (f.gradient.stops.size() < 2) {
		const Gradient def = DefaultColorGradient(f.color);
		f.gradient.stops = def.stops;
		if (!obs_data_has_user_value(s, "grad_angle"))
			f.gradient.angle = def.angle;
	}
	return f;
}

void WriteColorFill(obs_data_t *s, const ColorFill &f)
{
	obs_data_set_string(s, "mode", f.mode == ColorMode::Gradient ? "gradient" : "solid");
	obs_data_set_int(s, "color", f.color);
	WriteGradient(s, f.gradient);
	/* the size follows the project (no fixed width / height of the older colour input) */
	obs_data_erase(s, "width");
	obs_data_erase(s, "height");
}

const std::vector<ColorPreset> &ColorPresets()
{
	static const std::vector<ColorPreset> p = {
		{"top_down", "Top to bottom"},
		{"vignette", "Vignette"},
		{"diagonal", "Diagonal"},
	};
	return p;
}

Gradient ApplyColorPreset(const Gradient &from, const std::string &id)
{
	const uint32_t first = from.stops.empty() ? 0xFF000000u : from.stops.front().color;
	const uint32_t last = from.stops.size() < 2 ? Darker(first, 0.35f) : from.stops.back().color;
	Gradient g;
	g.cx = g.cy = 0.5f;
	g.scale = 1.0f;
	if (id == "vignette") {
		/* the colour in the middle, darkening to the corners (radius to the corners: sqrt 2) */
		g.type = GradientType::Radial;
		g.scale = 1.42f;
		g.stops = {{0.0f, first}, {0.45f, first}, {1.0f, last}};
	} else if (id == "diagonal") {
		g.type = GradientType::Linear;
		g.angle = 315.0f; /* top left to bottom right */
		g.stops = {{0.0f, first}, {1.0f, last}};
	} else { /* top_down */
		g.type = GradientType::Linear;
		g.angle = 270.0f;
		g.stops = {{0.0f, first}, {1.0f, last}};
	}
	return g;
}

void ColorFillAt(const ColorFill &f, float x, float y, float w, float h, float out[4])
{
	if (f.mode == ColorMode::Solid) {
		PremulAbgr(f.color, 1.0f, out);
		return;
	}
	constexpr int n = 1024;
	static thread_local std::vector<float> ramp;
	static thread_local std::string sig;
	std::string key;
	for (const GradientStop &s : f.gradient.stops)
		key += std::to_string(s.pos) + ":" + std::to_string(s.color) + ";";
	if (key != sig || ramp.empty()) {
		ramp.resize(n * 4);
		GradientRamp(f.gradient, n, ramp.data());
		sig = key;
	}
	const float t = GradientT(f.gradient, x, y, w, h);
	/* linear between two texels, as the GPU samples the ramp */
	const float pos = t * (n - 1);
	const int k = std::clamp((int)std::floor(pos), 0, n - 1), k2 = std::min(k + 1, n - 1);
	const float fr = pos - (float)k;
	for (int j = 0; j < 4; j++)
		out[j] = ramp[k * 4 + j] + (ramp[k2 * 4 + j] - ramp[k * 4 + j]) * fr;
}

} // namespace myobs
