#include "titles.hpp"
#include "titledoc.hpp"
#include "titlerender.hpp"

#include <graphics/graphics.h>
#include <graphics/vec4.h>
#include <util/platform.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <map>
#include <memory>
#include <mutex>

namespace myobs {
namespace {

const char *kTitleEffectHead = R"(
uniform float4x4 ViewProj;
uniform texture2d image;
uniform texture2d image2;
uniform float4 color_a;
uniform float2 size;
uniform float radius;
uniform float opacity;
uniform float mix_val;
uniform float wipe;
uniform float wipe_soft;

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

)";

/* after the gradient's uniforms and GradientColor (gradient.hpp) */
const char *kTitleEffectBody = R"(
/* a box with rounded corners (signed distance, 1 px soft edge); colours premultiplied */
float4 PSBox(VertData v_in) : TARGET
{
	float2 p = v_in.uv * size;
	float2 h = size * 0.5;
	float r = min(radius, min(h.x, h.y));
	float2 q = abs(p - h) - (h - r);
	float d = length(max(q, float2(0.0, 0.0))) + min(max(q.x, q.y), 0.0) - r;
	float a = saturate(0.5 - d);
	float4 c = color_a;
	if (grad_mode > -0.5)
		c = GradientColor(p, v_in.uv, size); /* gradient.hpp */
	return c * a;
}

/* the shape of a premultiplied picture in one colour (shadow) */
float4 PSTint(VertData v_in) : TARGET
{
	return color_a * image.Sample(def, v_in.uv).a;
}

/* the title: the new picture over the old one (text change), opacity, wipe edge */
float4 PSFinal(VertData v_in) : TARGET
{
	float4 a = image2.Sample(def, v_in.uv);
	float4 b = image.Sample(def, v_in.uv);
	float4 c = lerp(a, b, mix_val);
	float m = saturate((wipe - v_in.uv.x) / max(wipe_soft, 0.0001));
	return c * opacity * m;
}

technique Box
{
	pass
	{
		vertex_shader = VSDefault(v_in);
		pixel_shader  = PSBox(v_in);
	}
}

technique Tint
{
	pass
	{
		vertex_shader = VSDefault(v_in);
		pixel_shader  = PSTint(v_in);
	}
}

technique Final
{
	pass
	{
		vertex_shader = VSDefault(v_in);
		pixel_shader  = PSFinal(v_in);
	}
}
)";

enum Anim { AnimNone = 0, AnimFade = 1, AnimSlide = 2, AnimWipe = 3 };

struct Style {
	std::string font = "Segoe UI";
	int titleSize = 54, subSize = 34;
	bool titleBold = true, subBold = false;
	uint32_t titleColor = 0xFFFFFFFF, subColor = 0xFFD8D8D8;
	int align = 0;    // 0 left, 1 centre, 2 right
	int position = 0; // 0 bottom left, 1 bottom centre, 2 bottom right, 3 centre, 4 top left, 5 top centre, 6 top right
	int offsetX = 0, offsetY = 0;
	int safe = 5; // % of the canvas
	bool box = true, boxGradient = false, fullWidth = false;
	uint32_t boxColor = 0xFF201A16, boxColor2 = 0xFF402020;
	TitleGradient grad;
	int boxRadius = 6, boxPadding = 22, boxWidth = 0;
	bool accent = true;
	uint32_t accentColor = 0xFF2B31E0;
	bool outline = false;
	int outlineSize = 3;
	uint32_t outlineColor = 0xFF000000;
	bool shadow = false;
	uint32_t shadowColor = 0xA0000000;
	int shadowDist = 4;
	int animIn = AnimSlide, animOut = AnimSlide, animMs = 500;
	int textFadeMs = 300;
	/* timer */
	int timerMode = 0;
	double timerDuration = 300.0;
	std::string timerTarget = "19:00";
	int timerTz = 99; // 99 = the computer's time, else UTC offset in hours
	int timerFormat = 0;
	std::string prefix, suffix;
	int warnSec = 10;
	uint32_t warnColor = 0xFF3C3CFF;
	int timerEnd = 0;
	bool autostart = false;
	int clockFormat = 0; // 0 HH:MM:SS, 1 HH:MM
};

struct Timer {
	TimerMode mode = TimerMode::Countdown;
	double duration = 300.0;
	bool running = false;
	double elapsed = 0.0;
	uint64_t lastNs = 0, startNs = 0;
	double offset = 0.0;          // to a time: ± seconds added
	double last = std::nan("");   // remaining after the previous tick (events)
	double shown = 0.0;           // remaining as of the last tick
	bool hasLast = false;
};

struct Title {
	obs_source_t *self = nullptr;
	obs_source_t *text[2] = {};
	std::string textSig[2];
	std::mutex m;
	Style st;
	std::string raw[2]; // title, subtitle as written
	std::string shownRaw[2];
	Timer timer;
	/* animation (engine thread) */
	float p = 1.0f;
	bool wasActive = false;
	bool userHidden = false;
	bool timerHidden = false;
	bool goingIn = true;
	/* crossfade of a text change */
	float xf = 1.0f;
	bool xfPending = false, hasPrev = false;
	/* layout (canvas px) */
	float boxX = 0, boxY = 0, boxW = 0, boxH = 0, accentW = 0;
	float textX[2] = {}, textY[2] = {};
	bool lineOn[2] = {};
	uint32_t cw = 1920, ch = 1080;
	/* graphics */
	gs_texrender_t *comp = nullptr, *prev = nullptr, *layer = nullptr;
	GradientGpu grad; /* the box gradient's ramp (gradient.hpp) */
	uint64_t ticks = 0, renderedTick = (uint64_t)-1;
	/* a title with a Title Designer document (setting "doc_json"): drawn by the engine of titlerender */
	std::unique_ptr<title::Engine> eng;
	bool docTimer = false, docClock = false; /* its texts hold {timer} / {clock} */
	/* events of a legacy title: in finished / out finished (title::Player::Event) */
	int events = 0;
	float lastP = 1.0f;
};

gs_effect_t *g_effect = nullptr;
std::mutex g_effectMutex;

gs_effect_t *Effect()
{
	std::lock_guard<std::mutex> lock(g_effectMutex);
	if (!g_effect) {
		char *err = nullptr;
		const std::string text = std::string(kTitleEffectHead) + kGradientShader + kTitleEffectBody;
		g_effect = gs_effect_create(text.c_str(), "myobs_title.effect", &err);
		if (!g_effect) {
			blog(LOG_ERROR, "[MyOBS] title effect: %s", err ? err : "?");
			bfree(err);
		}
	}
	return g_effect;
}

Title *Of(obs_source_t *s)
{
	if (!s || std::strcmp(obs_source_get_unversioned_id(s), kTitleSourceId) != 0)
		return nullptr;
	return static_cast<Title *>(obs_obj_get_data(s));
}

void Canvas(uint32_t &w, uint32_t &h)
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

/* 0xAABBGGRR -> premultiplied float colour (sRGB values) */
void Premul(uint32_t abgr, float opacity, vec4 &out)
{
	float c[4];
	PremulAbgr(abgr, opacity, c); /* gradient.hpp */
	vec4_set(&out, c[0], c[1], c[2], c[3]);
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

/* seconds of the day -> unix time of its next (or just passed) occurrence */
double TargetEpoch(double secOfDay, int tz, double nowEpoch)
{
	double target;
	if (tz == 99) {
		const time_t now = (time_t)nowEpoch;
		tm lt = {};
#ifdef _WIN32
		localtime_s(&lt, &now);
#else
		localtime_r(&now, &lt);
#endif
		lt.tm_hour = (int)(secOfDay / 3600);
		lt.tm_min = (int)std::fmod(secOfDay / 60, 60);
		lt.tm_sec = (int)std::fmod(secOfDay, 60);
		lt.tm_isdst = -1;
		target = (double)mktime(&lt) + (secOfDay - std::floor(secOfDay));
	} else {
		const double off = tz * 3600.0;
		const double zoneNow = nowEpoch + off;
		target = std::floor(zoneNow / 86400.0) * 86400.0 + secOfDay - off;
	}
	/* more than 12 h ago: the next day's (a show at 19:00 seen in the morning is today's) */
	if (target < nowEpoch - 12 * 3600.0)
		target += 86400.0;
	else if (target > nowEpoch + 36 * 3600.0)
		target -= 86400.0;
	return target;
}

double NowEpoch()
{
	using namespace std::chrono;
	return duration_cast<microseconds>(system_clock::now().time_since_epoch()).count() / 1e6;
}

/* the wall-clock time (epoch seconds) of an engine frame: the frame clock (os_gettime_ns) and the
 * system clock read at the same moment give their offset */
double FrameEpoch(uint64_t frameNs)
{
	const uint64_t os = os_gettime_ns();
	const double wall = NowEpoch();
	return wall - ((double)os - (double)frameNs) / 1e9;
}

/* remaining seconds (count up: counted); mutex held. «To a time of day» counts to the wall-clock time
 * `atEpoch` (default: now; the engine tick gives its frame's time - the trigger fires on the first
 * frame at or after the time, not on whichever tick reads the clock after it) */
double Remaining(const Title &t, double atEpoch = 0.0)
{
	const Timer &tm = t.timer;
	switch (tm.mode) {
	case TimerMode::Countdown:
		return tm.duration - tm.elapsed;
	case TimerMode::ToTime: {
		const double sec = ParseTimerTime(t.st.timerTarget);
		if (sec < 0)
			return 0.0;
		const double now = atEpoch > 0.0 ? atEpoch : NowEpoch();
		return TargetEpoch(sec, t.st.timerTz, now) - now + tm.offset;
	}
	case TimerMode::CountUp:
		return tm.elapsed;
	}
	return 0.0;
}

bool HasToken(const Title &t, const char *token)
{
	if (t.eng)
		return std::strcmp(token, "{timer}") == 0 ? t.docTimer : t.docClock;
	return t.raw[0].find(token) != std::string::npos || t.raw[1].find(token) != std::string::npos;
}

std::string TimerText(const Title &t, double remaining, bool &warn)
{
	const bool countdown = t.timer.mode != TimerMode::CountUp;
	warn = false;
	std::string v;
	if (countdown && remaining <= 0.0) {
		if ((TimerEnd)t.st.timerEnd == TimerEnd::Overtime && remaining < 0.0) {
			v = "+" + FormatTimer(-remaining, t.st.timerFormat, false);
			warn = true;
		} else {
			v = FormatTimer(0.0, t.st.timerFormat, true);
		}
	} else {
		v = FormatTimer(remaining, t.st.timerFormat, countdown);
		warn = countdown && t.st.warnSec > 0 && remaining <= t.st.warnSec;
	}
	return t.st.prefix + v + t.st.suffix;
}

std::string ClockText(int format)
{
	const time_t now = time(nullptr);
	tm lt = {};
#ifdef _WIN32
	localtime_s(&lt, &now);
#else
	localtime_r(&now, &lt);
#endif
	char buf[32];
	if (format == 1)
		std::snprintf(buf, sizeof(buf), "%02d:%02d", lt.tm_hour, lt.tm_min);
	else
		std::snprintf(buf, sizeof(buf), "%02d:%02d:%02d", lt.tm_hour, lt.tm_min, lt.tm_sec);
	return buf;
}

const char *g_textId = nullptr;

void ChooseTextModule()
{
	if (g_textId)
		return;
	if (obs_source_get_display_name("text_gdiplus_v3"))
		g_textId = "text_gdiplus_v3";
	else if (obs_source_get_display_name("text_ft2_source_v2"))
		g_textId = "text_ft2_source_v2";
	else
		g_textId = "";
}

/* the child text source of a line to the text and style (only when something changed) */
void UpdateLine(Title &t, int line, const std::string &text, uint32_t color, float scale)
{
	if (!g_textId || !*g_textId)
		return;
	const Style &st = t.st;
	const int size = std::max(6, (int)std::lround((line == 0 ? st.titleSize : st.subSize) * scale));
	const bool bold = line == 0 ? st.titleBold : st.subBold;
	const int outline = st.outline ? std::max(1, (int)std::lround(st.outlineSize * scale)) : 0;
	char sig[512];
	std::snprintf(sig, sizeof(sig), "%s|%d|%d|%08x|%d|%08x|%d", st.font.c_str(), size, (int)bold, color, outline,
		      st.outlineColor, st.align);
	const std::string key = std::string(sig) + "|" + text;
	if (t.text[line] && t.textSig[line] == key)
		return;
	t.textSig[line] = key;
	obs_data_t *s = obs_data_create();
	obs_data_t *font = obs_data_create();
	obs_data_set_string(font, "face", st.font.c_str());
	obs_data_set_string(font, "style", bold ? "Bold" : "Regular");
	obs_data_set_int(font, "size", size);
	obs_data_set_int(font, "flags", bold ? 1 : 0); /* OBS_FONT_BOLD */
	obs_data_set_obj(s, "font", font);
	obs_data_release(font);
	obs_data_set_string(s, "text", text.c_str());
	const char *align = st.align == 1 ? "center" : st.align == 2 ? "right" : "left";
	if (std::strcmp(g_textId, "text_gdiplus_v3") == 0) {
		obs_data_set_int(s, "color", color & 0xFFFFFF);
		obs_data_set_int(s, "opacity", (int)std::lround(((color >> 24) & 0xFF) * 100.0 / 255.0));
		obs_data_set_string(s, "align", align);
		obs_data_set_string(s, "valign", "top");
		obs_data_set_bool(s, "antialiasing", true);
		obs_data_set_bool(s, "outline", outline > 0);
		obs_data_set_int(s, "outline_size", outline);
		obs_data_set_int(s, "outline_color", st.outlineColor & 0xFFFFFF);
		obs_data_set_int(s, "outline_opacity", (int)std::lround(((st.outlineColor >> 24) & 0xFF) * 100.0 / 255.0));
	} else {
		obs_data_set_int(s, "color1", color);
		obs_data_set_int(s, "color2", color);
		obs_data_set_bool(s, "outline", outline > 0);
		obs_data_set_bool(s, "drop_shadow", false);
	}
	if (!t.text[line]) {
		t.text[line] = obs_source_create_private(g_textId, line == 0 ? "title text" : "subtitle text", s);
	} else {
		obs_source_update(t.text[line], s);
	}
	obs_data_release(s);
}

/* box and text positions from the text sizes; mutex held */
void Layout(Title &t, float scale)
{
	const Style &st = t.st;
	const float cw = (float)t.cw, ch = (float)t.ch;
	float w[2] = {}, h[2] = {};
	for (int i = 0; i < 2; i++) {
		t.lineOn[i] = t.text[i] && !t.shownRaw[i].empty();
		if (t.lineOn[i]) {
			w[i] = (float)obs_source_get_width(t.text[i]);
			h[i] = (float)obs_source_get_height(t.text[i]);
		}
	}
	const float pad = st.box ? st.boxPadding * scale : 0.0f;
	const float gap = t.lineOn[0] && t.lineOn[1] ? st.titleSize * scale * 0.08f : 0.0f;
	const float contentW = std::max(w[0], w[1]);
	const float contentH = h[0] + h[1] + gap;
	t.accentW = st.box && st.accent ? std::max(3.0f, 8.0f * scale) : 0.0f;
	const float marginX = cw * st.safe / 100.0f, marginY = ch * st.safe / 100.0f;
	float boxW = st.boxWidth > 0 ? std::max(st.boxWidth * scale, contentW + 2 * pad + t.accentW)
				     : contentW + 2 * pad + t.accentW;
	const float boxH = contentH + 2 * pad;
	if (st.fullWidth)
		boxW = cw;
	float x, y;
	const int col = st.position == 3 ? 1 : st.position % 3 == 0 ? 0 : st.position % 3 == 1 ? 1 : 2;
	const int row = st.position <= 2 ? 2 : st.position == 3 ? 1 : 0; /* 0 top, 1 middle, 2 bottom */
	x = col == 0 ? marginX : col == 1 ? (cw - boxW) / 2 : cw - marginX - boxW;
	y = row == 0 ? marginY : row == 1 ? (ch - boxH) / 2 : ch - marginY - boxH;
	if (st.fullWidth)
		x = 0;
	x += st.offsetX * scale;
	y += st.offsetY * scale;
	t.boxX = std::round(x);
	t.boxY = std::round(y);
	t.boxW = std::round(boxW);
	t.boxH = std::round(boxH);
	const float innerL = t.boxX + t.accentW + pad, innerR = t.boxX + t.boxW - pad;
	float ty = t.boxY + pad;
	for (int i = 0; i < 2; i++) {
		if (!t.lineOn[i])
			continue;
		const float lx = st.align == 0 ? innerL : st.align == 1 ? innerL + (innerR - innerL - w[i]) / 2 : innerR - w[i];
		t.textX[i] = std::round(lx);
		t.textY[i] = std::round(ty);
		ty += h[i] + gap;
	}
}

void ReadStyle(Style &st, obs_data_t *s)
{
	st.font = obs_data_get_string(s, "font_face");
	st.titleSize = (int)obs_data_get_int(s, "title_size");
	st.subSize = (int)obs_data_get_int(s, "sub_size");
	st.titleBold = obs_data_get_bool(s, "title_bold");
	st.subBold = obs_data_get_bool(s, "sub_bold");
	st.titleColor = (uint32_t)obs_data_get_int(s, "title_color");
	st.subColor = (uint32_t)obs_data_get_int(s, "sub_color");
	st.align = (int)obs_data_get_int(s, "align");
	st.position = std::clamp((int)obs_data_get_int(s, "position"), 0, 6);
	st.offsetX = (int)obs_data_get_int(s, "offset_x");
	st.offsetY = (int)obs_data_get_int(s, "offset_y");
	st.safe = std::clamp((int)obs_data_get_int(s, "safe"), 0, 25);
	st.box = obs_data_get_bool(s, "box");
	st.boxGradient = obs_data_get_bool(s, "box_gradient");
	st.fullWidth = obs_data_get_bool(s, "full_width");
	st.boxColor = (uint32_t)obs_data_get_int(s, "box_color");
	st.boxColor2 = (uint32_t)obs_data_get_int(s, "box_color2");
	st.grad = ReadTitleGradient(s);
	st.boxRadius = (int)obs_data_get_int(s, "box_radius");
	st.boxPadding = (int)obs_data_get_int(s, "box_padding");
	st.boxWidth = (int)obs_data_get_int(s, "box_width");
	st.accent = obs_data_get_bool(s, "accent");
	st.accentColor = (uint32_t)obs_data_get_int(s, "accent_color");
	st.outline = obs_data_get_bool(s, "outline");
	st.outlineSize = (int)obs_data_get_int(s, "outline_size");
	st.outlineColor = (uint32_t)obs_data_get_int(s, "outline_color");
	st.shadow = obs_data_get_bool(s, "shadow");
	st.shadowColor = (uint32_t)obs_data_get_int(s, "shadow_color");
	st.shadowDist = (int)obs_data_get_int(s, "shadow_dist");
	st.animIn = std::clamp((int)obs_data_get_int(s, "anim_in"), 0, 3);
	st.animOut = std::clamp((int)obs_data_get_int(s, "anim_out"), 0, 3);
	st.animMs = std::clamp((int)obs_data_get_int(s, "anim_ms"), 40, 10000);
	st.textFadeMs = std::clamp((int)obs_data_get_int(s, "text_fade_ms"), 0, 5000);
	st.timerMode = std::clamp((int)obs_data_get_int(s, "timer_mode"), 0, 2);
	st.timerDuration = std::max(0.0, obs_data_get_double(s, "timer_duration"));
	st.timerTarget = obs_data_get_string(s, "timer_target");
	st.timerTz = (int)obs_data_get_int(s, "timer_tz");
	st.timerFormat = std::clamp((int)obs_data_get_int(s, "timer_format"), 0, 4);
	st.prefix = obs_data_get_string(s, "timer_prefix");
	st.suffix = obs_data_get_string(s, "timer_suffix");
	st.warnSec = (int)obs_data_get_int(s, "warn_sec");
	st.warnColor = (uint32_t)obs_data_get_int(s, "warn_color");
	st.timerEnd = std::clamp((int)obs_data_get_int(s, "timer_end"), 0, 2);
	st.autostart = obs_data_get_bool(s, "autostart");
	st.clockFormat = (int)obs_data_get_int(s, "clock_format");
}

void Defaults(obs_data_t *s)
{
	obs_data_set_default_string(s, "template", "lower_modern");
	obs_data_set_default_string(s, "title", "Name Surname");
	obs_data_set_default_string(s, "subtitle", "Position");
	obs_data_set_default_string(s, "font_face", "Segoe UI");
	obs_data_set_default_int(s, "title_size", 54);
	obs_data_set_default_int(s, "sub_size", 34);
	obs_data_set_default_bool(s, "title_bold", true);
	obs_data_set_default_bool(s, "sub_bold", false);
	obs_data_set_default_int(s, "title_color", 0xFFFFFFFF);
	obs_data_set_default_int(s, "sub_color", 0xFFD8D8D8);
	obs_data_set_default_int(s, "align", 0);
	obs_data_set_default_int(s, "position", 0);
	obs_data_set_default_int(s, "safe", 5);
	obs_data_set_default_bool(s, "box", true);
	obs_data_set_default_int(s, "box_color", 0xFF201A16);
	obs_data_set_default_int(s, "box_color2", 0xFF402020);
	obs_data_set_default_int(s, "grad_type", 0);
	obs_data_set_default_double(s, "grad_angle", 0.0);
	obs_data_set_default_double(s, "grad_cx", 0.5);
	obs_data_set_default_double(s, "grad_cy", 0.5);
	obs_data_set_default_double(s, "grad_scale", 1.0);
	obs_data_set_default_int(s, "box_radius", 6);
	obs_data_set_default_int(s, "box_padding", 22);
	obs_data_set_default_bool(s, "accent", true);
	obs_data_set_default_int(s, "accent_color", 0xFF2B31E0);
	obs_data_set_default_int(s, "outline_size", 3);
	obs_data_set_default_int(s, "outline_color", 0xFF000000);
	obs_data_set_default_int(s, "shadow_color", 0xA0000000);
	obs_data_set_default_int(s, "shadow_dist", 4);
	obs_data_set_default_int(s, "anim_in", AnimSlide);
	obs_data_set_default_int(s, "anim_out", AnimSlide);
	obs_data_set_default_int(s, "anim_ms", 500);
	obs_data_set_default_int(s, "text_fade_ms", 300);
	obs_data_set_default_int(s, "timer_mode", 0);
	obs_data_set_default_double(s, "timer_duration", 300.0);
	obs_data_set_default_string(s, "timer_target", "19:00");
	obs_data_set_default_int(s, "timer_tz", 99);
	obs_data_set_default_int(s, "timer_format", 0);
	obs_data_set_default_int(s, "warn_sec", 10);
	obs_data_set_default_int(s, "warn_color", 0xFF3C3CFF);
	obs_data_set_default_int(s, "timer_end", 0);
	obs_data_set_default_int(s, "clock_format", 0);
}

void Update(Title &t, obs_data_t *s)
{
	std::lock_guard<std::mutex> lock(t.m);
	const std::string old[2] = {t.raw[0], t.raw[1]};
	const TimerMode oldMode = t.timer.mode;
	const double oldDuration = t.st.timerDuration;
	ReadStyle(t.st, s);
	t.raw[0] = obs_data_get_string(s, "title");
	t.raw[1] = obs_data_get_string(s, "subtitle");
	if ((old[0] != t.raw[0] || old[1] != t.raw[1]) && t.st.textFadeMs > 0 && t.wasActive)
		t.xfPending = true;
	const std::string json = obs_data_get_string(s, "doc_json");
	if (!json.empty()) {
		if (!t.eng)
			t.eng = std::make_unique<title::Engine>(t.self);
		t.eng->SetDoc(json);
		const title::Doc doc = t.eng->GetDoc();
		t.docTimer = t.docClock = false;
		for (const title::Layer &l : doc.layers) {
			t.docTimer = t.docTimer || l.timerBar != 0; /* a timer bar needs the timer even without its text */
			if (title::IsTextLayer(l.type)) {
				t.docTimer = t.docTimer || l.text.find("{timer}") != std::string::npos;
				t.docClock = t.docClock || l.text.find("{clock}") != std::string::npos;
			}
		}
		std::map<std::string, std::string> fields;
		obs_data_t *f = obs_data_get_obj(s, "fields");
		if (f) {
			for (obs_data_item_t *it = obs_data_first(f); it; obs_data_item_next(&it))
				if (obs_data_item_gettype(it) == OBS_DATA_STRING)
					fields[title::Lower(obs_data_item_get_name(it))] = obs_data_item_get_string(it);
			obs_data_release(f);
		}
		t.eng->SetFields(fields);
	}
	t.timer.mode = (TimerMode)t.st.timerMode;
	if (t.timer.mode != oldMode || t.st.timerDuration != oldDuration) {
		/* a new duration or mode: the timer starts again from it (stopped) */
		t.timer.duration = t.st.timerDuration;
		t.timer.running = t.timer.mode == TimerMode::ToTime;
		t.timer.elapsed = 0.0;
		t.timer.lastNs = 0;
		t.timer.offset = 0.0;
		t.timer.hasLast = false;
		t.timer.shown = t.timer.mode == TimerMode::Countdown ? t.timer.duration : 0.0;
	}
}

void Tick(Title &t, float seconds)
{
	std::lock_guard<std::mutex> lock(t.m);
	t.ticks++;
	Canvas(t.cw, t.ch);
	const float scale = (float)std::min(t.cw, t.ch) / 1080.0f;
	const bool active = obs_source_active(t.self);
	if (active && !t.wasActive) {
		t.userHidden = false;
		t.p = t.st.animIn == AnimNone ? 1.0f : 0.0f;
		t.goingIn = true;
		if (t.st.autostart && t.timer.mode != TimerMode::ToTime && !t.timer.running && t.timer.elapsed == 0.0)
			t.timer.running = true, t.timer.lastNs = 0;
	}
	if (!active && t.wasActive) {
		t.userHidden = false;
		if (!t.eng && t.lastP > 0.0f)
			t.events |= title::Player::Gone; /* taken off air while shown */
	}
	t.wasActive = active;
	if (t.eng) {
		title::Engine::TickInfo ti;
		ti.seconds = seconds;
		ti.active = active;
		ti.cw = t.cw;
		ti.ch = t.ch;
		if (t.docTimer) {
			bool warn = false;
			ti.timer = TimerText(t, t.timer.shown, warn);
			ti.warn = warn;
			ti.warnColor = t.st.warnColor;
			if (t.timer.mode == TimerMode::Countdown && t.timer.duration > 0.0)
				ti.timerLeft = std::clamp(t.timer.shown / t.timer.duration, 0.0, 1.0);
		}
		if (t.docClock)
			ti.clock = ClockText(t.st.clockFormat);
		t.eng->Tick(ti);
		return;
	}

	/* texts with {timer} / {clock} */
	const bool timerShown = HasToken(t, "{timer}");
	bool warn = false;
	std::string timerText;
	if (timerShown) {
		const double rem = t.timer.shown; /* as of this tick (the switcher advanced it just before) */
		timerText = TimerText(t, rem, warn);
		t.timerHidden = t.timer.mode != TimerMode::CountUp && (TimerEnd)t.st.timerEnd == TimerEnd::Hide && rem <= 0.0;
	} else {
		t.timerHidden = false;
	}
	const bool clock = HasToken(t, "{clock}");
	const std::string clockText = clock ? ClockText(t.st.clockFormat) : std::string();
	for (int i = 0; i < 2; i++) {
		std::string s = t.raw[i];
		bool hasTimer = false;
		if (timerShown)
			hasTimer = Replace(s, "{timer}", timerText);
		if (clock)
			Replace(s, "{clock}", clockText);
		t.shownRaw[i] = s;
		const uint32_t color = hasTimer && warn ? t.st.warnColor : i == 0 ? t.st.titleColor : t.st.subColor;
		if (!s.empty() || t.text[i])
			UpdateLine(t, i, s.empty() ? std::string(" ") : s, color, scale);
	}
	Layout(t, scale);

	/* in / out */
	const float target = t.userHidden || t.timerHidden ? 0.0f : 1.0f;
	if (!active) {
		t.p = target;
	} else if (t.p != target) {
		t.goingIn = target > t.p;
		const int kind = t.goingIn ? t.st.animIn : t.st.animOut;
		if (kind == AnimNone) {
			t.p = target;
		} else {
			const float step = seconds * 1000.0f / (float)std::max(40, t.st.animMs);
			t.p = t.goingIn ? std::min(target, t.p + step) : std::max(target, t.p - step);
		}
	}
	if (active) {
		if (t.lastP < 1.0f && t.p >= 1.0f)
			t.events |= title::Player::Appeared;
		if (t.lastP > 0.0f && t.p <= 0.0f)
			t.events |= title::Player::Gone;
	}
	t.lastP = active ? t.p : 0.0f;
	if (t.hasPrev) {
		t.xf += seconds * 1000.0f / (float)std::max(1, t.st.textFadeMs);
		if (t.xf >= 1.0f) {
			t.xf = 1.0f;
			t.hasPrev = false;
		}
	}
}

/* everything of the title (at full visibility) into t.comp; graphics thread, mutex held.
 * With a shadow the texts go first into t.layer: its shape in the shadow colour, then the texts. */
void Compose(Title &t)
{
	gs_effect_t *fx = Effect();
	if (!fx)
		return;
	const uint32_t cw = t.cw, ch = t.ch;
	const Style &st = t.st;
	const float scale = (float)std::min(cw, ch) / 1080.0f;
	vec4 clear;
	vec4_zero(&clear);
	auto drawText = [&]() {
		for (int i = 0; i < 2; i++) {
			if (!t.lineOn[i])
				continue;
			gs_matrix_push();
			gs_matrix_translate3f(t.textX[i], t.textY[i], 0.0f);
			obs_source_video_render(t.text[i]);
			gs_matrix_pop();
		}
	};
	const bool shadow = st.shadow && st.shadowDist > 0 && t.layer;
	if (shadow) {
		gs_texrender_reset(t.layer);
		if (gs_texrender_begin(t.layer, cw, ch)) {
			gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
			gs_ortho(0.0f, (float)cw, 0.0f, (float)ch, -100.0f, 100.0f);
			gs_blend_state_push();
			gs_blend_function_separate(GS_BLEND_SRCALPHA, GS_BLEND_INVSRCALPHA, GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
			drawText();
			gs_blend_state_pop();
			gs_texrender_end(t.layer);
		}
	}
	gs_texrender_reset(t.comp);
	if (!gs_texrender_begin(t.comp, cw, ch))
		return;
	gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
	gs_ortho(0.0f, (float)cw, 0.0f, (float)ch, -100.0f, 100.0f);
	const bool srgb = gs_framebuffer_srgb_enabled();
	gs_enable_framebuffer_srgb(false);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	/* the gradient's ramp (only when its stops change) */
	if (st.box) /* also for a solid box: D3D11 draws only with every shader parameter set */
		t.grad.Update(st.grad);
	auto box = [&](float x, float y, float w, float h, uint32_t c1, const TitleGradient *g, float radius) {
		if (w <= 0 || h <= 0)
			return;
		vec4 a;
		Premul(c1, 1.0f, a);
		vec2 size;
		size.x = w;
		size.y = h;
		gs_effect_set_vec4(gs_effect_get_param_by_name(fx, "color_a"), &a);
		gs_effect_set_vec2(gs_effect_get_param_by_name(fx, "size"), &size);
		gs_effect_set_float(gs_effect_get_param_by_name(fx, "radius"), radius);
		if (!t.grad.Ready())
			return;
		t.grad.SetParams(fx, g, w, h); /* every parameter set; no gradient = grad_mode -1, the solid colour */
		gs_matrix_push();
		gs_matrix_translate3f(x, y, 0.0f);
		while (gs_effect_loop(fx, "Box"))
			gs_draw_sprite(nullptr, 0, (uint32_t)std::lround(w), (uint32_t)std::lround(h));
		gs_matrix_pop();
	};
	if (st.box) {
		const float r = st.fullWidth ? 0.0f : st.boxRadius * scale;
		box(t.boxX, t.boxY, t.boxW, t.boxH, st.boxColor, st.boxGradient ? &st.grad : nullptr, r);
		if (st.accent && t.accentW > 0)
			box(t.boxX, t.boxY, t.accentW, t.boxH, st.accentColor, nullptr, std::min(r, t.accentW / 2));
	}
	gs_texture_t *layer = shadow ? gs_texrender_get_texture(t.layer) : nullptr;
	if (layer) {
		vec4 c;
		Premul(st.shadowColor, 1.0f, c);
		gs_effect_set_vec4(gs_effect_get_param_by_name(fx, "color_a"), &c);
		gs_effect_set_texture(gs_effect_get_param_by_name(fx, "image"), layer);
		const float d = std::max(1.0f, st.shadowDist * scale);
		gs_matrix_push();
		gs_matrix_translate3f(d, d, 0.0f);
		while (gs_effect_loop(fx, "Tint"))
			gs_draw_sprite(layer, 0, cw, ch);
		gs_matrix_pop();
		gs_effect_set_texture(gs_effect_get_param_by_name(fx, "image"), layer);
		gs_effect_set_texture(gs_effect_get_param_by_name(fx, "image2"), layer);
		gs_effect_set_float(gs_effect_get_param_by_name(fx, "mix_val"), 1.0f);
		gs_effect_set_float(gs_effect_get_param_by_name(fx, "opacity"), 1.0f);
		gs_effect_set_float(gs_effect_get_param_by_name(fx, "wipe"), 10.0f);
		gs_effect_set_float(gs_effect_get_param_by_name(fx, "wipe_soft"), 0.001f);
		while (gs_effect_loop(fx, "Final"))
			gs_draw_sprite(layer, 0, cw, ch);
	} else {
		/* the text modules draw straight colour with alpha: premultiplied into the composition */
		gs_enable_framebuffer_srgb(srgb);
		gs_blend_function_separate(GS_BLEND_SRCALPHA, GS_BLEND_INVSRCALPHA, GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
		drawText();
	}
	gs_blend_state_pop();
	gs_enable_framebuffer_srgb(srgb);
	gs_texrender_end(t.comp);
}

float Ease(float p)
{
	p = std::clamp(p, 0.0f, 1.0f);
	return 1.0f - (1.0f - p) * (1.0f - p) * (1.0f - p);
}

void Render(Title &t)
{
	std::lock_guard<std::mutex> lock(t.m);
	if (t.eng) {
		t.eng->Render();
		return;
	}
	if (t.p <= 0.0f)
		return;
	gs_effect_t *fx = Effect();
	if (!fx)
		return;
	if (!t.comp)
		t.comp = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	if (!t.prev)
		t.prev = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	if (!t.layer)
		t.layer = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	if (!t.comp || !t.prev)
		return;
	if (t.renderedTick != t.ticks) { /* once per frame, however many views draw it */
		if (t.xfPending) {
			std::swap(t.comp, t.prev); /* prev = the picture with the old text */
			t.xfPending = false;
			t.hasPrev = true;
			t.xf = 0.0f;
		}
		Compose(t);
		t.renderedTick = t.ticks;
	}
	gs_texture_t *cur = gs_texrender_get_texture(t.comp);
	if (!cur)
		return;
	gs_texture_t *old = t.hasPrev ? gs_texrender_get_texture(t.prev) : nullptr;
	const int kind = t.p >= 1.0f ? AnimNone : t.goingIn ? t.st.animIn : t.st.animOut;
	const float e = Ease(t.p);
	float opacity = 1.0f, wipe = 10.0f, dx = 0.0f, dy = 0.0f;
	const float cw = (float)t.cw, ch = (float)t.ch;
	if (kind == AnimFade) {
		opacity = t.p;
	} else if (kind == AnimWipe) {
		const float soft = std::max(8.0f, t.boxW * 0.08f);
		wipe = (t.boxX + e * (t.boxW + soft)) / cw;
		gs_effect_set_float(gs_effect_get_param_by_name(fx, "wipe_soft"), soft / cw);
	} else if (kind == AnimSlide) {
		const int pos = t.st.position;
		if (t.st.fullWidth || pos == 1 || pos == 3)
			dy = (1.0f - e) * (ch - t.boxY + 4.0f);
		else if (pos == 5)
			dy = -(1.0f - e) * (t.boxY + t.boxH + 4.0f);
		else if (pos == 2 || pos == 6)
			dx = (1.0f - e) * (cw - t.boxX + 4.0f);
		else
			dx = -(1.0f - e) * (t.boxX + t.boxW + 4.0f);
	}
	if (kind != AnimWipe)
		gs_effect_set_float(gs_effect_get_param_by_name(fx, "wipe_soft"), 0.001f);
	const float mix = old ? std::clamp(t.xf, 0.0f, 1.0f) : 1.0f;
	gs_effect_set_texture(gs_effect_get_param_by_name(fx, "image"), cur);
	gs_effect_set_texture(gs_effect_get_param_by_name(fx, "image2"), old ? old : cur);
	gs_effect_set_float(gs_effect_get_param_by_name(fx, "mix_val"), mix);
	gs_effect_set_float(gs_effect_get_param_by_name(fx, "opacity"), opacity);
	gs_effect_set_float(gs_effect_get_param_by_name(fx, "wipe"), wipe);
	const bool srgb = gs_framebuffer_srgb_enabled();
	gs_enable_framebuffer_srgb(false);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	gs_matrix_push();
	gs_matrix_translate3f(std::round(dx), std::round(dy), 0.0f);
	while (gs_effect_loop(fx, "Final"))
		gs_draw_sprite(cur, 0, t.cw, t.ch);
	gs_matrix_pop();
	gs_blend_state_pop();
	gs_enable_framebuffer_srgb(srgb);
}

void Destroy(Title *t)
{
	t->eng.reset();
	for (obs_source_t *&s : t->text)
		if (s) {
			obs_source_release(s);
			s = nullptr;
		}
	obs_enter_graphics();
	if (t->comp)
		gs_texrender_destroy(t->comp);
	if (t->prev)
		gs_texrender_destroy(t->prev);
	if (t->layer)
		gs_texrender_destroy(t->layer);
	t->grad.Destroy();
	obs_leave_graphics();
	delete t;
}

/* the timer's own tick (mutex held): returns remaining before / after */
void Advance(Title &t, uint64_t frameNs, double &prev, double &now)
{
	Timer &tm = t.timer;
	if (tm.running && tm.mode != TimerMode::ToTime) {
		if (tm.lastNs == 0) {
			tm.lastNs = frameNs; /* the first counted tick after a start */
			if (tm.startNs == 0 || tm.elapsed == 0.0)
				tm.startNs = frameNs;
		} else if (frameNs > tm.lastNs) {
			tm.elapsed += (double)(frameNs - tm.lastNs) / 1e9;
			tm.lastNs = frameNs;
		}
	}
	double rem = tm.mode == TimerMode::ToTime ? (tm.running ? Remaining(t, FrameEpoch(frameNs)) : tm.shown) : Remaining(t);
	/* a countdown that ends without overtime stops at zero */
	if (tm.mode == TimerMode::Countdown && rem <= 0.0 && (TimerEnd)t.st.timerEnd != TimerEnd::Overtime && tm.running) {
		tm.running = false;
		tm.lastNs = 0;
		rem = std::min(rem, 0.0);
	}
	prev = tm.hasLast ? tm.last : rem;
	now = rem;
	tm.last = rem;
	tm.hasLast = true;
	tm.shown = rem;
}

} // namespace

TitleGradient ReadTitleGradient(obs_data_t *s)
{
	TitleGradient g = ReadGradient(s);
	if (g.stops.size() < 2) {
		/* made before the gradient editor: the box colour to the second colour, left to right */
		g.stops.clear();
		g.stops.push_back({0.0f, (uint32_t)obs_data_get_int(s, "box_color")});
		g.stops.push_back({1.0f, (uint32_t)obs_data_get_int(s, "box_color2")});
	}
	return g;
}

void WriteTitleGradient(obs_data_t *s, const TitleGradient &g)
{
	WriteGradient(s, g);
	/* the first and last stop also as the box colours (older versions, templates' look) */
	std::vector<GradientStop> stops = g.stops;
	std::stable_sort(stops.begin(), stops.end(), [](const GradientStop &a, const GradientStop &b) { return a.pos < b.pos; });
	if (!stops.empty()) {
		obs_data_set_int(s, "box_color", stops.front().color);
		obs_data_set_int(s, "box_color2", stops.back().color);
	}
}

bool TitleBoxRect(obs_source_t *s, float &x, float &y, float &w, float &h)
{
	Title *t = Of(s);
	if (!t)
		return false;
	std::lock_guard<std::mutex> lock(t->m);
	x = t->boxX;
	y = t->boxY;
	w = t->boxW;
	h = t->boxH;
	return true;
}

TitleDragResult TitleDragMove(const TitleDragStart &st, float dx, float dy, float snap, bool lock)
{
	if (lock) {
		if (std::fabs(dx) >= std::fabs(dy))
			dy = 0.0f;
		else
			dx = 0.0f;
	}
	const float cw = (float)st.cw, ch = (float)st.ch;
	float x = st.boxX + dx, y = st.boxY + dy;
	TitleDragResult r;
	/* snapping: the box's left / centre / right edge to the canvas edges, the safe areas, the centre */
	auto snapAxis = [snap](float pos, float size, float full, float &guide) {
		if (snap <= 0.0f)
			return pos;
		const float lines[] = {0.0f, full * 0.05f, full * 0.10f, full * 0.5f, full * 0.90f, full * 0.95f, full};
		float best = snap + 1.0f, out = pos;
		for (float l : lines) {
			const float cand[3] = {l, l - size / 2, l - size}; /* left, centre, right edge on the line */
			for (int k = 0; k < 3; k++) {
				const float d = std::fabs(pos - cand[k]);
				if (d <= snap && d < best) {
					best = d;
					out = cand[k];
					guide = l;
				}
			}
		}
		return out;
	};
	if (dx != 0.0f || !lock)
		x = snapAxis(x, st.boxW, cw, r.snapX);
	if (dy != 0.0f || !lock)
		y = snapAxis(y, st.boxH, ch, r.snapY);
	const float scale = (float)std::min(st.cw, st.ch) / 1080.0f;
	r.offsetX = st.offsetX + (int)std::lround((x - st.boxX) / scale);
	r.offsetY = st.offsetY + (int)std::lround((y - st.boxY) / scale);
	r.boxX = st.boxX + (r.offsetX - st.offsetX) * scale;
	r.boxY = st.boxY + (r.offsetY - st.offsetY) * scale;
	return r;
}

const char *TitleTextModule()
{
	ChooseTextModule();
	return g_textId ? g_textId : "";
}

void RegisterTitleSource()
{
	static bool done = false;
	if (done)
		return;
	done = true;
	ChooseTextModule();
	if (!*g_textId)
		blog(LOG_WARNING, "[MyOBS] titles: no text module (obs-text / text-freetype2) - titles show only their box");
	obs_source_info info = {};
	info.id = kTitleSourceId;
	info.type = OBS_SOURCE_TYPE_INPUT;
	info.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW;
	info.icon_type = OBS_ICON_TYPE_TEXT;
	info.get_name = [](void *) { return "MyOBS title"; };
	info.create = [](obs_data_t *settings, obs_source_t *source) -> void * {
		auto *t = new Title();
		t->self = source;
		Update(*t, settings);
		t->timer.duration = t->st.timerDuration;
		t->timer.mode = (TimerMode)t->st.timerMode;
		t->timer.running = t->timer.mode == TimerMode::ToTime;
		t->timer.shown = t->timer.mode == TimerMode::Countdown ? t->timer.duration : 0.0;
		return t;
	};
	info.destroy = [](void *data) { Destroy(static_cast<Title *>(data)); };
	info.get_defaults = Defaults;
	info.update = [](void *data, obs_data_t *settings) { Update(*static_cast<Title *>(data), settings); };
	info.get_width = [](void *data) -> uint32_t { return static_cast<Title *>(data)->cw; };
	info.get_height = [](void *data) -> uint32_t { return static_cast<Title *>(data)->ch; };
	info.video_tick = [](void *data, float seconds) { Tick(*static_cast<Title *>(data), seconds); };
	info.video_render = [](void *data, gs_effect_t *) { Render(*static_cast<Title *>(data)); };
	info.enum_active_sources = [](void *data, obs_source_enum_proc_t cb, void *param) {
		auto *t = static_cast<Title *>(data);
		for (obs_source_t *s : t->text)
			if (s)
				cb(t->self, s, param);
	};
	obs_register_source(&info);
}

bool IsTitle(obs_source_t *s)
{
	return Of(s) != nullptr;
}

bool TitleHasTimer(obs_source_t *s)
{
	Title *t = Of(s);
	if (!t)
		return false;
	std::lock_guard<std::mutex> lock(t->m);
	return HasToken(*t, "{timer}");
}

double ParseTimerTime(const std::string &text)
{
	double parts[3] = {};
	int n = 0;
	std::string cur;
	bool any = false;
	auto flush = [&]() -> bool {
		if (cur.empty() || n >= 3)
			return false;
		char *end = nullptr;
		const double v = std::strtod(cur.c_str(), &end);
		if (!end || *end)
			return false;
		parts[n++] = v;
		cur.clear();
		return true;
	};
	for (char c : text) {
		if (c == ' ' || c == '\t')
			continue;
		if (c == ':') {
			if (!flush())
				return -1.0;
			continue;
		}
		if ((c < '0' || c > '9') && c != '.' && c != ',')
			return -1.0;
		cur.push_back(c == ',' ? '.' : c);
		any = true;
	}
	if (!any || !flush())
		return -1.0;
	if (n == 1)
		return parts[0];
	if (n == 2)
		return parts[0] * 60.0 + parts[1];
	return parts[0] * 3600.0 + parts[1] * 60.0 + parts[2];
}

std::string FormatTimer(double seconds, int format, bool countdown)
{
	seconds = std::max(0.0, seconds);
	char buf[48];
	if (format == 4) { /* tenths */
		const long long tenths = countdown ? (long long)std::ceil(seconds * 10.0 - 1e-6) : (long long)std::floor(seconds * 10.0 + 1e-6);
		const long long s = tenths / 10;
		std::snprintf(buf, sizeof(buf), "%02lld:%02lld.%lld", s / 60, s % 60, tenths % 10);
		return buf;
	}
	/* a countdown shows the second it is in (0:01 until zero), a stopwatch the seconds counted */
	const long long s = countdown ? (long long)std::ceil(seconds - 1e-6) : (long long)std::floor(seconds + 1e-6);
	const long long h = s / 3600, m = (s / 60) % 60, sec = s % 60;
	switch (format) {
	case 1:
		std::snprintf(buf, sizeof(buf), "%02lld:%02lld", s / 60, sec);
		break;
	case 2:
		std::snprintf(buf, sizeof(buf), "%02lld:%02lld:%02lld", h, m, sec);
		break;
	case 3:
		std::snprintf(buf, sizeof(buf), "%lld", s);
		break;
	default:
		if (h > 0)
			std::snprintf(buf, sizeof(buf), "%lld:%02lld:%02lld", h, m, sec);
		else
			std::snprintf(buf, sizeof(buf), "%02lld:%02lld", m, sec);
	}
	return buf;
}

bool TitleTimerControl(obs_source_t *s, TimerOp op, double value)
{
	Title *t = Of(s);
	if (!t)
		return false;
	std::lock_guard<std::mutex> lock(t->m);
	Timer &tm = t->timer;
	if (op == TimerOp::Toggle)
		op = tm.running ? TimerOp::Pause : TimerOp::Start;
	auto settle = [&]() { /* a jump made by hand fires nothing */
		const double rem = tm.mode == TimerMode::ToTime ? Remaining(*t) : (tm.mode == TimerMode::Countdown ? tm.duration - tm.elapsed : tm.elapsed);
		tm.last = rem;
		tm.hasLast = true;
		tm.shown = rem;
	};
	switch (op) {
	case TimerOp::Start:
		if (!tm.running) {
			if (tm.mode == TimerMode::Countdown && tm.elapsed >= tm.duration && (TimerEnd)t->st.timerEnd != TimerEnd::Overtime) {
				tm.elapsed = 0.0; /* started again after it ended */
				settle();
			}
			tm.running = true;
			tm.lastNs = 0;
			if (tm.elapsed == 0.0)
				tm.startNs = 0;
		}
		break;
	case TimerOp::Pause:
		if (tm.mode == TimerMode::ToTime && tm.running)
			tm.shown = Remaining(*t);
		tm.running = false;
		tm.lastNs = 0;
		break;
	case TimerOp::Toggle:
		break;
	case TimerOp::Reset:
		tm.elapsed = 0.0;
		tm.offset = 0.0;
		tm.lastNs = 0;
		tm.startNs = 0;
		tm.running = tm.mode == TimerMode::ToTime;
		settle();
		break;
	case TimerOp::Set:
		if (value < 0)
			return false;
		if (tm.mode == TimerMode::ToTime) {
			char buf[16];
			std::snprintf(buf, sizeof(buf), "%02d:%02d:%02d", (int)(value / 3600) % 24, (int)(value / 60) % 60, (int)value % 60);
			t->st.timerTarget = buf;
			tm.offset = 0.0;
		} else {
			tm.duration = value;
			t->st.timerDuration = value;
			tm.elapsed = 0.0;
			tm.lastNs = 0;
			tm.startNs = 0;
		}
		settle();
		break;
	case TimerOp::Add:
		if (tm.mode == TimerMode::ToTime)
			tm.offset += value;
		else if (tm.mode == TimerMode::Countdown)
			tm.elapsed -= value; /* more time: may be more than the duration */
		else
			tm.elapsed = std::max(0.0, tm.elapsed + value);
		tm.shown = Remaining(*t);
		break;
	}
	return true;
}

bool TitleTimerGet(obs_source_t *s, TimerInfo &out)
{
	Title *t = Of(s);
	if (!t)
		return false;
	std::lock_guard<std::mutex> lock(t->m);
	const Timer &tm = t->timer;
	out.hasTimer = HasToken(*t, "{timer}");
	out.mode = tm.mode;
	out.running = tm.running;
	out.remaining = tm.shown;
	out.elapsed = tm.elapsed;
	out.duration = tm.duration;
	out.finished = tm.mode != TimerMode::CountUp && tm.shown <= 0.0;
	out.startNs = tm.startNs;
	bool warn = false;
	out.text = TimerText(*t, tm.shown, warn);
	return true;
}

bool TitleTimerAdvance(obs_source_t *s, uint64_t frameNs, double &prev, double &now)
{
	Title *t = Of(s);
	if (!t)
		return false;
	std::lock_guard<std::mutex> lock(t->m);
	Advance(*t, frameNs, prev, now);
	if (t->timer.mode == TimerMode::CountUp) {
		prev = now;
		return false;
	}
	return true;
}

void TitleShow(obs_source_t *s, bool in)
{
	Title *t = Of(s);
	if (!t)
		return;
	std::lock_guard<std::mutex> lock(t->m);
	if (t->eng) {
		t->eng->Show(in);
		return;
	}
	t->userHidden = !in;
}

bool TitleShown(obs_source_t *s)
{
	Title *t = Of(s);
	if (!t)
		return false;
	std::lock_guard<std::mutex> lock(t->m);
	if (t->eng)
		return t->eng->Shown();
	return !t->userHidden;
}

uint32_t TitleOutMs(obs_source_t *s)
{
	Title *t = Of(s);
	if (!t)
		return 0;
	std::lock_guard<std::mutex> lock(t->m);
	if (t->eng)
		return t->eng->OutMs();
	return t->st.animOut == AnimNone || t->p <= 0.0f ? 0 : (uint32_t)t->st.animMs;
}

bool TitleSetText(obs_source_t *s, const std::string &title, const std::string *subtitle)
{
	if (!Of(s))
		return false;
	if (TitleIsDoc(s)) { /* a designer title: its first two fields */
		const std::vector<std::string> fields = TitleDocument(s).Fields();
		bool ok = !fields.empty() && TitleSetField(s, fields[0], title);
		if (subtitle && fields.size() >= 2)
			ok = TitleSetField(s, fields[1], *subtitle) && ok;
		return ok;
	}
	obs_data_t *d = obs_source_get_settings(s);
	obs_data_set_string(d, "title", title.c_str());
	if (subtitle)
		obs_data_set_string(d, "subtitle", subtitle->c_str());
	obs_source_update(s, d);
	obs_data_release(d);
	return true;
}

const std::vector<TitleTemplate> &TitleTemplates()
{
	static const std::vector<TitleTemplate> list = {
		{"lower_modern", "Lower third — dark, accent bar"},
		{"lower_light", "Lower third — light"},
		{"lower_gradient", "Name plate — gradient"},
		{"lower_text", "Lower third — text only (outline, shadow)"},
		{"caption", "Full-screen caption"},
		{"live", "«LIVE» bug"},
		{"clock", "Clock"},
		{"countdown", "Countdown timer"},
	};
	return list;
}

void ApplyTitleTemplate(obs_data_t *s, const std::string &id)
{
	auto set = [s](const char *k, long long v) { obs_data_set_int(s, k, v); };
	auto flag = [s](const char *k, bool v) { obs_data_set_bool(s, k, v); };
	bool known = false;
	for (const TitleTemplate &t : TitleTemplates())
		known = known || id == t.id;
	if (!known)
		return;
	obs_data_set_string(s, "template", id.c_str());
	/* common base: dark box, slide, bottom left, Segoe UI */
	obs_data_set_string(s, "font_face", "Segoe UI");
	set("title_size", 54);
	set("sub_size", 34);
	flag("title_bold", true);
	flag("sub_bold", false);
	set("title_color", 0xFFFFFFFF);
	set("sub_color", 0xFFD8D8D8);
	set("align", 0);
	set("position", 0);
	set("offset_x", 0);
	set("offset_y", 0);
	set("safe", 5);
	flag("box", true);
	flag("box_gradient", false);
	flag("full_width", false);
	set("box_color", 0xFF201A16);
	set("box_color2", 0xFF402020);
	set("box_radius", 6);
	set("box_padding", 22);
	set("box_width", 0);
	/* the gradient: left to right from box_color to box_color2 (the editor makes more stops) */
	set("grad_type", 0);
	obs_data_set_double(s, "grad_angle", 0.0);
	obs_data_set_double(s, "grad_cx", 0.5);
	obs_data_set_double(s, "grad_cy", 0.5);
	obs_data_set_double(s, "grad_scale", 1.0);
	obs_data_erase(s, "grad_stops");
	flag("accent", true);
	set("accent_color", 0xFF2B31E0);
	flag("outline", false);
	flag("shadow", false);
	set("anim_in", AnimSlide);
	set("anim_out", AnimSlide);
	set("anim_ms", 500);
	if (id == "lower_light") {
		set("box_color", 0xFFFFFFFF);
		set("title_color", 0xFF201A16);
		set("sub_color", 0xFF5A524C);
		set("accent_color", 0xFFE0902B);
		set("box_radius", 2);
		set("anim_in", AnimWipe);
		set("anim_out", AnimWipe);
	} else if (id == "lower_gradient") {
		flag("box_gradient", true);
		set("box_color", 0xFFB0461E); /* blue */
		set("box_color2", 0xFFA02C7A); /* violet */
		flag("accent", false);
		set("box_radius", 18);
		set("sub_color", 0xFFF0E6E6);
		set("anim_in", AnimFade);
		set("anim_out", AnimFade);
	} else if (id == "lower_text") {
		flag("box", false);
		flag("accent", false);
		flag("outline", true);
		set("outline_size", 3);
		flag("shadow", true);
		set("shadow_dist", 4);
		set("anim_in", AnimFade);
		set("anim_out", AnimFade);
	} else if (id == "caption") {
		set("position", 3);
		set("align", 1);
		flag("full_width", true);
		flag("accent", false);
		set("box_color", 0xFF000000);
		set("title_size", 72);
		set("sub_size", 40);
		set("box_padding", 36);
		set("anim_in", AnimFade);
		set("anim_out", AnimFade);
	} else if (id == "live") {
		set("position", 6);
		set("align", 1);
		set("box_color", 0xFF2B31E0); /* red */
		flag("accent", false);
		set("title_size", 34);
		set("box_padding", 12);
		set("box_radius", 8);
		set("anim_in", AnimFade);
		set("anim_out", AnimFade);
	} else if (id == "clock") {
		set("position", 6);
		set("align", 1);
		set("box_color", 0xFF201A16);
		set("accent_color", 0xFF2B31E0);
		set("title_size", 40);
		set("box_padding", 14);
		set("anim_in", AnimFade);
		set("anim_out", AnimFade);
	} else if (id == "countdown") {
		set("position", 3);
		set("align", 1);
		set("box_color", 0xFF201A16);
		flag("accent", false);
		set("title_size", 150);
		set("sub_size", 40);
		set("box_padding", 30);
		set("box_radius", 24);
		set("anim_in", AnimFade);
		set("anim_out", AnimFade);
	}
}

/* ---- Title Designer documents ---- */

bool TitleIsDoc(obs_source_t *s)
{
	Title *t = Of(s);
	if (!t)
		return false;
	std::lock_guard<std::mutex> lock(t->m);
	return t->eng != nullptr;
}

title::Doc TitleDocument(obs_source_t *s)
{
	title::Doc d;
	if (!Of(s))
		return d;
	obs_data_t *st = obs_source_get_settings(s);
	const std::string json = obs_data_get_string(st, "doc_json");
	if (json.empty() || !title::FromJson(json, d)) {
		uint32_t cw = 1920, ch = 1080;
		Canvas(cw, ch);
		d = title::FromLegacy(st, cw, ch);
	}
	/* the values on air in the field layers */
	obs_data_t *f = obs_data_get_obj(st, "fields");
	if (f) {
		for (title::Layer &l : d.layers)
			if (!l.field.empty() && obs_data_has_user_value(f, l.field.c_str()))
				l.text = obs_data_get_string(f, l.field.c_str());
		obs_data_release(f);
	}
	obs_data_release(st);
	return d;
}

void TitleWriteDocument(obs_data_t *settings, const title::Doc &d)
{
	obs_data_set_string(settings, "doc_json", title::ToJson(d).c_str());
	obs_data_set_string(settings, "template", d.tpl.c_str());
	obs_data_t *f = obs_data_create();
	for (const title::Layer &l : d.layers)
		if (title::IsTextLayer(l.type) && !l.field.empty() && !obs_data_has_user_value(f, l.field.c_str()))
			obs_data_set_string(f, l.field.c_str(), l.text.c_str());
	obs_data_set_obj(settings, "fields", f);
	obs_data_release(f);
}

void TitleSetDocument(obs_source_t *s, const title::Doc &d)
{
	if (!Of(s))
		return;
	obs_data_t *st = obs_source_get_settings(s);
	TitleWriteDocument(st, d);
	obs_source_update(s, st);
	obs_data_release(st);
}

std::vector<TitleFieldValue> TitleFields(obs_source_t *s)
{
	std::vector<TitleFieldValue> out;
	if (!TitleIsDoc(s))
		return out;
	const title::Doc d = TitleDocument(s);
	for (const std::string &f : d.Fields())
		for (const title::Layer &l : d.layers)
			if (l.field == f) {
				out.push_back({f, l.text});
				break;
			}
	return out;
}

namespace {

/* the field's name in the document: by name (case not minded) or number from 1; "" = none */
std::string ResolveField(const title::Doc &d, const std::string &field)
{
	const std::vector<std::string> fields = d.Fields();
	char *end = nullptr;
	const long n = std::strtol(field.c_str(), &end, 10);
	if (!field.empty() && end && !*end && n >= 1 && n <= (long)fields.size())
		return fields[(size_t)n - 1];
	const std::string want = title::Lower(field);
	for (const std::string &f : fields)
		if (title::Lower(f) == want)
			return f;
	return std::string();
}

void SetFieldValues(obs_source_t *s, const std::map<std::string, std::string> &values, int row)
{
	obs_data_t *st = obs_source_get_settings(s);
	obs_data_t *f = obs_data_get_obj(st, "fields");
	if (!f)
		f = obs_data_create();
	for (const auto &kv : values)
		obs_data_set_string(f, kv.first.c_str(), kv.second.c_str());
	obs_data_set_obj(st, "fields", f);
	obs_data_release(f);
	if (row >= -1)
		obs_data_set_int(st, "data_row", row);
	obs_source_update(s, st);
	obs_data_release(st);
}

} // namespace

bool TitleSetField(obs_source_t *s, const std::string &field, const std::string &text)
{
	if (!TitleIsDoc(s))
		return false;
	const std::string name = ResolveField(TitleDocument(s), field);
	if (name.empty())
		return false;
	SetFieldValues(s, {{name, text}}, -2);
	return true;
}

int TitleCurrentRow(obs_source_t *s)
{
	if (!Of(s))
		return -1;
	obs_data_t *st = obs_source_get_settings(s);
	const int r = obs_data_has_user_value(st, "data_row") ? (int)obs_data_get_int(st, "data_row") : -1;
	obs_data_release(st);
	return r;
}

bool TitleSelectRow(obs_source_t *s, const std::string &opIn)
{
	if (!TitleIsDoc(s))
		return false;
	const title::Doc d = TitleDocument(s);
	const int n = (int)d.data.rows.size();
	if (n == 0)
		return false;
	const std::string op = title::Lower(opIn);
	const int cur = TitleCurrentRow(s);
	int row = cur;
	if (op == "next" || op.empty())
		row = cur < 0 ? 0 : (cur + 1) % n;
	else if (op == "prev" || op == "previous")
		row = cur < 0 ? n - 1 : (cur - 1 + n) % n;
	else if (op == "first")
		row = 0;
	else if (op == "last")
		row = n - 1;
	else {
		char *end = nullptr;
		const long v = std::strtol(op.c_str(), &end, 10);
		if (!end || *end || v < 1 || v > n)
			return false;
		row = (int)v - 1;
	}
	const std::map<std::string, std::string> rv = title::RowValues(d.data, row);
	std::map<std::string, std::string> values;
	for (const std::string &f : d.Fields()) {
		auto it = rv.find(title::Lower(f));
		if (it != rv.end())
			values[f] = it->second;
	}
	SetFieldValues(s, values, row);
	return true;
}

int TitleTakeEvents(obs_source_t *s)
{
	Title *t = Of(s);
	if (!t)
		return 0;
	std::lock_guard<std::mutex> lock(t->m);
	if (t->eng)
		return t->eng->TakeEvents();
	const int e = t->events;
	t->events = 0;
	return e;
}

bool TitleWaitsOut(obs_source_t *s)
{
	Title *t = Of(s);
	if (!t)
		return false;
	std::lock_guard<std::mutex> lock(t->m);
	return t->eng ? t->eng->WaitOut() : false;
}

void TitleScrub(obs_source_t *s, double time)
{
	Title *t = Of(s);
	if (!t)
		return;
	std::lock_guard<std::mutex> lock(t->m);
	if (t->eng)
		t->eng->Scrub(time);
}

void TitlePreviewPlay(obs_source_t *s, bool on)
{
	Title *t = Of(s);
	if (!t)
		return;
	std::lock_guard<std::mutex> lock(t->m);
	if (t->eng)
		t->eng->PreviewPlay(on);
}

bool TitlePlayStateGet(obs_source_t *s, TitlePlayState &out)
{
	Title *t = Of(s);
	if (!t)
		return false;
	std::lock_guard<std::mutex> lock(t->m);
	if (!t->eng)
		return false;
	const title::Engine::State st = t->eng->GetState();
	out.t = st.t;
	out.phase = st.phase;
	out.frames = st.frames;
	out.visible = st.visible;
	return true;
}

std::map<std::string, std::pair<double, double>> TitleLayerSizes(obs_source_t *s)
{
	Title *t = Of(s);
	if (!t)
		return {};
	std::lock_guard<std::mutex> lock(t->m);
	return t->eng ? t->eng->Sizes() : std::map<std::string, std::pair<double, double>>();
}

} // namespace myobs
