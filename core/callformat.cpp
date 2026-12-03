#include "callformat.hpp"

#include "calls.hpp"

#include <graphics/matrix4.h>
#include <util/platform.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>

namespace myobs {

namespace {

constexpr double kTolerance = 1.08; // aspect within 8 %: the same format (1280x720 vs 16:9, 1080x1350 vs 4:5...)

bool Canvas(uint32_t *w, uint32_t *h)
{
	obs_video_info ovi = {};
	if (!obs_get_video_info(&ovi) || !ovi.base_width || !ovi.base_height)
		return false;
	*w = ovi.base_width;
	*h = ovi.base_height;
	return true;
}

std::string UrlEncode(const std::string &v)
{
	static const char hex[] = "0123456789ABCDEF";
	std::string out;
	for (unsigned char c : v) {
		if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
			out += (char)c;
		} else {
			out += '%';
			out += hex[c >> 4];
			out += hex[c & 15];
		}
	}
	return out;
}

std::string Number(double v)
{
	char buf[32];
	std::snprintf(buf, sizeof(buf), "%.6f", v);
	std::string s = buf;
	while (!s.empty() && s.back() == '0')
		s.pop_back();
	if (!s.empty() && s.back() == '.')
		s.pop_back();
	return s;
}

std::string NormLang(const std::string &lang)
{
	std::string l;
	for (unsigned char c : lang)
		l += (char)std::tolower(c);
	if (l.rfind("ru", 0) == 0)
		return "ru";
	if (l.rfind("kk", 0) == 0 || l.rfind("kz", 0) == 0)
		return "kk";
	return "en";
}

std::mutex g_langMutex;
std::string g_defaultLang = "en";

/* ---------------- the filter ---------------- */

struct FormatFilter {
	obs_source_t *self = nullptr;
	std::atomic<int> format{(int)GuestFormat::Project};
	std::atomic<int> fit{(int)GuestFit::Fill};
	std::atomic<int> rotation{0};
	std::atomic<uint32_t> lastW{0}, lastH{0}; // the guest picture last drawn (rotated)
	std::atomic<long long> held{0};
	std::atomic<uint64_t> polledNs{0};
	/* graphics thread */
	gs_texrender_t *in = nullptr;
	uint32_t texW = 0, texH = 0;
	uint64_t lastGoodNs = 0;
};

constexpr uint64_t kHoldNs = 1500000000ull; // the last picture stays this long while the guest's has no size

void GuestSize(FormatFilter *f, uint32_t *w, uint32_t *h)
{
	obs_source_t *target = obs_filter_get_target(f->self);
	uint32_t gw = target ? obs_source_get_base_width(target) : 0;
	uint32_t gh = target ? obs_source_get_base_height(target) : 0;
	if (gw && gh && (f->rotation.load() % 180) != 0)
		std::swap(gw, gh);
	if (!gw || !gh) { /* between pictures: the size of the last one (no jump of the input's size) */
		gw = f->lastW.load();
		gh = f->lastH.load();
	}
	*w = gw;
	*h = gh;
}

void OutSize(FormatFilter *f, uint32_t *w, uint32_t *h)
{
	uint32_t cw = 0, ch = 0, gw = 0, gh = 0;
	Canvas(&cw, &ch);
	GuestSize(f, &gw, &gh);
	GuestFrameSize((GuestFormat)f->format.load(), cw, ch, gw, gh, w, h);
}

void FilterUpdate(void *data, obs_data_t *s)
{
	auto *f = static_cast<FormatFilter *>(data);
	f->format = std::clamp((int)obs_data_get_int(s, "format"), 0, kGuestFormatCount - 1);
	f->fit = std::clamp((int)obs_data_get_int(s, "fit"), 0, 1);
}

void *FilterCreate(obs_data_t *s, obs_source_t *self)
{
	auto *f = new FormatFilter();
	f->self = self;
	FilterUpdate(f, s);
	return f;
}

void FilterDestroy(void *data)
{
	auto *f = static_cast<FormatFilter *>(data);
	if (f->in) {
		obs_enter_graphics();
		gs_texrender_destroy(f->in);
		obs_leave_graphics();
	}
	delete f;
}

uint32_t FilterWidth(void *data)
{
	uint32_t w = 0, h = 0;
	OutSize(static_cast<FormatFilter *>(data), &w, &h);
	return w;
}

uint32_t FilterHeight(void *data)
{
	uint32_t w = 0, h = 0;
	OutSize(static_cast<FormatFilter *>(data), &w, &h);
	return h;
}

/* the rotation the guest's page asks for, at most every 200 ms (from the tick and from the render) */
void PollRotation(FormatFilter *f)
{
	const uint64_t now = os_gettime_ns();
	const uint64_t last = f->polledNs.load();
	if (last && now - last < 200000000ull)
		return;
	f->polledNs = now;
	obs_source_t *parent = obs_filter_get_parent(f->self);
	if (!parent)
		return;
	calldata_t cd = {};
	int rotation = 0;
	if (proc_handler_call(obs_source_get_proc_handler(parent), "myobs_call_rotation", &cd))
		rotation = (int)calldata_int(&cd, "rotation");
	calldata_free(&cd);
	f->rotation = rotation == 90 || rotation == 180 || rotation == 270 ? rotation : 0;
}

void FilterTick(void *data, float)
{
	PollRotation(static_cast<FormatFilter *>(data));
}

/* a rectangle of the rotated picture -> the same pixels in the picture as decoded (w x h) */
void ToNative(int rotation, double w, double h, double x0, double y0, double x1, double y1, double *nx, double *ny,
	      double *nw, double *nh)
{
	double ax0, ay0, ax1, ay1;
	switch (rotation) {
	case 90: /* rotated (x', y') = (h - y, x) */
		ax0 = y0;
		ax1 = y1;
		ay0 = h - x1;
		ay1 = h - x0;
		break;
	case 180:
		ax0 = w - x1;
		ax1 = w - x0;
		ay0 = h - y1;
		ay1 = h - y0;
		break;
	case 270: /* rotated (x', y') = (y, w - x) */
		ax0 = w - y1;
		ax1 = w - y0;
		ay0 = x0;
		ay1 = x1;
		break;
	default:
		ax0 = x0;
		ax1 = x1;
		ay0 = y0;
		ay1 = y1;
	}
	*nx = ax0;
	*ny = ay0;
	*nw = ax1 - ax0;
	*nh = ay1 - ay0;
}

void FilterRender(void *data, gs_effect_t *)
{
	auto *f = static_cast<FormatFilter *>(data);
	PollRotation(f);
	obs_source_t *target = obs_filter_get_target(f->self);
	obs_source_t *parent = obs_filter_get_parent(f->self);
	const int rotation = f->rotation.load();
	const auto format = (GuestFormat)f->format.load();
	if (!target || !parent) {
		obs_source_skip_video_filter(f->self);
		return;
	}
	if (format == GuestFormat::Any && rotation == 0) { /* as the guest sends it */
		obs_source_skip_video_filter(f->self);
		return;
	}
	const uint32_t sw = obs_source_get_base_width(target), sh = obs_source_get_base_height(target);
	const uint64_t now = os_gettime_ns();
	if (sw && sh) {
		if (!f->in)
			f->in = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
		gs_texrender_reset(f->in);
		if (gs_texrender_begin(f->in, sw, sh)) {
			vec4 clear;
			vec4_zero(&clear);
			gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
			gs_ortho(0.0f, (float)sw, 0.0f, (float)sh, -100.0f, 100.0f);
			gs_blend_state_push();
			gs_blend_function(GS_BLEND_ONE, GS_BLEND_ZERO);
			const uint32_t flags = obs_source_get_output_flags(target);
			if (target == parent && !(flags & OBS_SOURCE_CUSTOM_DRAW) && !(flags & OBS_SOURCE_ASYNC))
				obs_source_default_render(target);
			else
				obs_source_video_render(target);
			gs_blend_state_pop();
			gs_texrender_end(f->in);
			f->texW = sw;
			f->texH = sh;
			f->lastGoodNs = now;
		}
	} else if (!f->texW || now - f->lastGoodNs > kHoldNs) {
		return; /* no guest picture (for a while): nothing, as without the filter */
	} else {
		f->held++;
	}
	gs_texture_t *tex = f->in ? gs_texrender_get_texture(f->in) : nullptr;
	if (!tex || !f->texW)
		return;
	const double tw = f->texW, th = f->texH;
	const uint32_t rw = rotation % 180 ? f->texH : f->texW, rh = rotation % 180 ? f->texW : f->texH;
	f->lastW = rw;
	f->lastH = rh;
	uint32_t cw = 0, ch = 0, ow = 0, oh = 0;
	Canvas(&cw, &ch);
	GuestFrameSize(format, cw, ch, rw, rh, &ow, &oh);
	if (!ow || !oh)
		return;
	const FitGeometry g = FitFrame(rw, rh, ow, oh, (GuestFit)f->fit.load());
	double nx, ny, nw, nh;
	ToNative(rotation, tw, th, g.sx, g.sy, g.sx + g.sw, g.sy + g.sh, &nx, &ny, &nw, &nh);
	if (nw <= 0.0 || nh <= 0.0)
		return;
	const bool sideways = rotation % 180 != 0;
	const double scaleX = (sideways ? g.dh : g.dw) / nw, scaleY = (sideways ? g.dw : g.dh) / nh;
	gs_effect_t *effect = obs_get_base_effect(OBS_EFFECT_DEFAULT);
	const bool previous = gs_framebuffer_srgb_enabled();
	gs_enable_framebuffer_srgb(true);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	gs_effect_set_texture_srgb(gs_effect_get_param_by_name(effect, "image"), tex);
	gs_matrix_push();
	gs_matrix_translate3f((float)(g.dx + g.dw / 2.0), (float)(g.dy + g.dh / 2.0), 0.0f);
	if (rotation)
		gs_matrix_rotaa4f(0.0f, 0.0f, 1.0f, RAD((float)rotation));
	gs_matrix_scale3f((float)scaleX, (float)scaleY, 1.0f);
	gs_matrix_translate3f((float)(-nw / 2.0), (float)(-nh / 2.0), 0.0f);
	while (gs_effect_loop(effect, "Draw"))
		gs_draw_sprite_subregion(tex, 0, (uint32_t)std::lround(nx), (uint32_t)std::lround(ny),
					 (uint32_t)std::max(1L, std::lround(nw)), (uint32_t)std::max(1L, std::lround(nh)));
	gs_matrix_pop();
	gs_blend_state_pop();
	gs_enable_framebuffer_srgb(previous);
}

obs_source_t *FindFormatFilter(obs_source_t *call)
{
	obs_source_t *found = nullptr;
	obs_source_enum_filters(
		call,
		[](obs_source_t *, obs_source_t *filter, void *param) {
			auto **out = static_cast<obs_source_t **>(param);
			if (!*out && std::strcmp(obs_source_get_id(filter), kCallFormatFilterId) == 0)
				*out = obs_source_get_ref(filter);
		},
		&found);
	return found; /* new reference or nullptr */
}

} // namespace

double GuestAspect(GuestFormat format, uint32_t canvasW, uint32_t canvasH)
{
	switch (format) {
	case GuestFormat::Project:
		return canvasW && canvasH ? (double)canvasW / canvasH : 0.0;
	case GuestFormat::Wide:
		return 16.0 / 9.0;
	case GuestFormat::Tall:
		return 9.0 / 16.0;
	case GuestFormat::Classic:
		return 4.0 / 3.0;
	case GuestFormat::Square:
		return 1.0;
	case GuestFormat::Any:
		break;
	}
	return 0.0;
}

void GuestFrameSize(GuestFormat format, uint32_t canvasW, uint32_t canvasH, uint32_t guestW, uint32_t guestH,
		    uint32_t *w, uint32_t *h)
{
	*w = 0;
	*h = 0;
	const double a = GuestAspect(format, canvasW, canvasH);
	if (a <= 0.0 || !canvasW || !canvasH) {
		*w = guestW;
		*h = guestH;
		return;
	}
	if (format == GuestFormat::Project) {
		*w = canvasW;
		*h = canvasH;
		return;
	}
	double fw = canvasW, fh = canvasH;
	if (a >= fw / fh)
		fh = fw / a;
	else
		fw = fh * a;
	*w = std::max<uint32_t>(2, (uint32_t)std::lround(fw / 2.0) * 2);
	*h = std::max<uint32_t>(2, (uint32_t)std::lround(fh / 2.0) * 2);
}

FitGeometry FitFrame(uint32_t srcW, uint32_t srcH, uint32_t dstW, uint32_t dstH, GuestFit fit)
{
	FitGeometry g;
	if (!srcW || !srcH || !dstW || !dstH)
		return g;
	const double sa = (double)srcW / srcH, da = (double)dstW / dstH;
	if (fit == GuestFit::Fill) {
		g.dw = dstW;
		g.dh = dstH;
		if (sa > da) { /* wider: cut the sides */
			g.sh = srcH;
			g.sw = srcH * da;
			g.sx = (srcW - g.sw) / 2.0;
		} else { /* taller: cut top and bottom */
			g.sw = srcW;
			g.sh = srcW / da;
			g.sy = (srcH - g.sh) / 2.0;
		}
	} else {
		g.sw = srcW;
		g.sh = srcH;
		if (sa > da) {
			g.dw = dstW;
			g.dh = dstW / sa;
			g.dy = (dstH - g.dh) / 2.0;
		} else {
			g.dh = dstH;
			g.dw = dstH * sa;
			g.dx = (dstW - g.dw) / 2.0;
		}
	}
	return g;
}

std::vector<uint8_t> FitPictureCpu(const uint8_t *src, uint32_t srcW, uint32_t srcH, uint32_t stride, int rotation,
				   uint32_t dstW, uint32_t dstH, GuestFit fit)
{
	std::vector<uint8_t> out((size_t)dstW * dstH * 4, 0);
	if (!src || !srcW || !srcH)
		return out;
	const uint32_t rw = rotation % 180 ? srcH : srcW, rh = rotation % 180 ? srcW : srcH;
	const FitGeometry g = FitFrame(rw, rh, dstW, dstH, fit);
	for (uint32_t y = 0; y < dstH; y++)
		for (uint32_t x = 0; x < dstW; x++) {
			const double px = x + 0.5, py = y + 0.5;
			if (px < g.dx || py < g.dy || px >= g.dx + g.dw || py >= g.dy + g.dh)
				continue;
			/* point in the rotated picture */
			const double rx = g.sx + (px - g.dx) / g.dw * g.sw, ry = g.sy + (py - g.dy) / g.dh * g.sh;
			double nx = rx, ny = ry; /* back to the decoded picture (clockwise turn undone) */
			if (rotation == 90) {
				nx = ry;
				ny = srcH - rx;
			} else if (rotation == 180) {
				nx = srcW - rx;
				ny = srcH - ry;
			} else if (rotation == 270) {
				nx = srcW - ry;
				ny = rx;
			}
			const uint32_t ix = (uint32_t)std::clamp((long)std::floor(nx), 0L, (long)srcW - 1);
			const uint32_t iy = (uint32_t)std::clamp((long)std::floor(ny), 0L, (long)srcH - 1);
			std::memcpy(&out[((size_t)y * dstW + x) * 4], src + (size_t)iy * stride + (size_t)ix * 4, 4);
		}
	return out;
}

GuestMismatch FormatMismatch(uint32_t guestW, uint32_t guestH, int rotation, double aspect)
{
	if (!guestW || !guestH || aspect <= 0.0)
		return GuestMismatch::None;
	if (rotation % 180)
		std::swap(guestW, guestH);
	const double g = (double)guestW / guestH;
	if (std::max(g, aspect) / std::min(g, aspect) <= kTolerance)
		return GuestMismatch::None;
	if (aspect > 1.05 && g < 0.95)
		return GuestMismatch::HoldsPortrait;
	if (aspect < 0.95 && g > 1.05)
		return GuestMismatch::HoldsLandscape;
	return GuestMismatch::OtherShape;
}

std::string GuestHint(GuestFormat format, uint32_t canvasW, uint32_t canvasH, const std::string &lang)
{
	const double a = GuestAspect(format, canvasW, canvasH);
	if (a <= 0.0 || std::fabs(a - 1.0) < 0.05)
		return {};
	const bool landscape = a > 1.0;
	const std::string l = NormLang(lang);
	if (l == "ru")
		return landscape ? "Держите телефон горизонтально" : "Держите телефон вертикально";
	if (l == "kk")
		return landscape ? "Телефонды көлденең ұстаңыз" : "Телефонды тік ұстаңыз";
	return landscape ? "Please hold your phone horizontally (landscape)" : "Please hold your phone vertically (portrait)";
}

std::string GuestFormatLinkParams(GuestFormat format, uint32_t canvasW, uint32_t canvasH, const std::string &lang)
{
	const double a = GuestAspect(format, canvasW, canvasH);
	if (a <= 0.0)
		return {};
	std::string p = "&aspectratio=" + Number(a);
	if (a > 1.05)
		p += "&forcelandscape";
	else if (a < 0.95)
		p += "&forceportrait";
	const std::string hint = GuestHint(format, canvasW, canvasH, lang);
	if (!hint.empty())
		p += "&welcome=" + UrlEncode(hint);
	if (NormLang(lang) == "ru") /* VDO.Ninja's own page in Russian (translations/ru.json); it has no Kazakh */
		p += "&ln=ru";
	return p;
}

const char *GuestFormatName(GuestFormat format)
{
	static const char *names[kGuestFormatCount] = {"project", "16:9", "9:16", "4:3", "1:1", "any"};
	return names[std::clamp((int)format, 0, kGuestFormatCount - 1)];
}

int GuestFormatFromText(const std::string &text)
{
	std::string t;
	for (unsigned char c : text)
		if (!std::isspace(c))
			t += (char)std::tolower(c);
	for (char &c : t)
		if (c == 'x' || c == '/')
			c = ':';
	if (t == "0" || t == "project" || t == "auto")
		return 0;
	if (t == "1" || t == "16:9" || t == "landscape" || t == "wide")
		return 1;
	if (t == "2" || t == "9:16" || t == "portrait" || t == "vertical" || t == "tall")
		return 2;
	if (t == "3" || t == "4:3")
		return 3;
	if (t == "4" || t == "1:1" || t == "square")
		return 4;
	if (t == "5" || t == "any" || t == "free")
		return 5;
	return -1;
}

GuestFormat CallGuestFormat(obs_source_t *call)
{
	if (!call)
		return GuestFormat::Project;
	obs_data_t *s = obs_source_get_settings(call);
	const int v = (int)obs_data_get_int(s, "myobs_guest_format");
	obs_data_release(s);
	return (GuestFormat)std::clamp(v, 0, kGuestFormatCount - 1);
}

GuestFit CallGuestFit(obs_source_t *call)
{
	if (!call)
		return GuestFit::Fill;
	obs_data_t *s = obs_source_get_settings(call);
	const int v = (int)obs_data_get_int(s, "myobs_guest_fit");
	obs_data_release(s);
	return v == 1 ? GuestFit::Fit : GuestFit::Fill;
}

std::string CallGuestLanguage(obs_source_t *call)
{
	if (!call)
		return {};
	obs_data_t *s = obs_source_get_settings(call);
	std::string v = obs_data_get_string(s, "myobs_guest_lang");
	obs_data_release(s);
	return v;
}

void SetCallGuestFormat(obs_source_t *call, GuestFormat format, GuestFit fit)
{
	if (!call)
		return;
	obs_data_t *s = obs_data_create();
	obs_data_set_int(s, "myobs_guest_format", (int)format);
	obs_data_set_int(s, "myobs_guest_fit", (int)fit);
	obs_source_update(call, s);
	obs_data_release(s);
	ApplyGuestFormat(call);
	blog(LOG_INFO, "[MyOBS call] %s: guest format %s, %s", Calls::StreamId(call).c_str(), GuestFormatName(format),
	     fit == GuestFit::Fit ? "fit" : "fill");
}

void SetCallGuestLanguage(obs_source_t *call, const std::string &lang)
{
	if (!call)
		return;
	obs_data_t *s = obs_data_create();
	obs_data_set_string(s, "myobs_guest_lang", lang.c_str());
	obs_source_update(call, s);
	obs_data_release(s);
}

void ApplyGuestFormat(obs_source_t *call)
{
	if (!call)
		return;
	RegisterCallFormatFilter();
	obs_data_t *fs = obs_data_create();
	obs_data_set_int(fs, "format", (int)CallGuestFormat(call));
	obs_data_set_int(fs, "fit", (int)CallGuestFit(call));
	if (obs_source_t *f = FindFormatFilter(call)) {
		obs_source_update(f, fs); /* the same filter: no new source */
		if (auto *d = static_cast<FormatFilter *>(obs_obj_get_data(f))) /* at once (libobs defers video updates to the tick) */
			FilterUpdate(d, fs);
		obs_source_release(f);
	} else if (obs_source_t *nf = obs_source_create_private(kCallFormatFilterId, "MyOBS guest format", fs)) {
		obs_source_filter_add(call, nf);
		obs_source_release(nf);
	}
	obs_data_release(fs);
}

void SetDefaultGuestLanguage(const std::string &lang)
{
	std::lock_guard<std::mutex> lock(g_langMutex);
	g_defaultLang = NormLang(lang);
}

std::string DefaultGuestLanguage()
{
	std::lock_guard<std::mutex> lock(g_langMutex);
	return g_defaultLang;
}

int CallGuestRotation(obs_source_t *call)
{
	if (!call)
		return 0;
	calldata_t cd = {};
	int rotation = 0;
	if (proc_handler_call(obs_source_get_proc_handler(call), "myobs_call_rotation", &cd))
		rotation = (int)calldata_int(&cd, "rotation");
	calldata_free(&cd);
	return rotation;
}

GuestMismatch CallFormatMismatch(obs_source_t *call)
{
	const CallStatus st = Calls::Status(call);
	if (!st.guest || st.videoFrames == 0)
		return GuestMismatch::None;
	uint32_t cw = 0, ch = 0;
	Canvas(&cw, &ch);
	return FormatMismatch((uint32_t)st.width, (uint32_t)st.height, CallGuestRotation(call),
			      GuestAspect(CallGuestFormat(call), cw, ch));
}

void RegisterCallFormatFilter()
{
	static std::once_flag once;
	std::call_once(once, []() {
		obs_source_info info = {};
		info.id = kCallFormatFilterId;
		info.type = OBS_SOURCE_TYPE_FILTER;
		info.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_SRGB;
		info.get_name = [](void *) { return "MyOBS guest format"; };
		info.create = FilterCreate;
		info.destroy = FilterDestroy;
		info.update = FilterUpdate;
		info.get_width = FilterWidth;
		info.get_height = FilterHeight;
		info.video_tick = FilterTick;
		info.video_render = FilterRender;
		obs_register_source(&info);
	});
}

long long CallFormatHeldFrames(obs_source_t *call)
{
	long long n = 0;
	if (obs_source_t *f = FindFormatFilter(call)) {
		if (auto *d = static_cast<FormatFilter *>(obs_obj_get_data(f)))
			n = d->held.load();
		obs_source_release(f);
	}
	return n;
}

} // namespace myobs
