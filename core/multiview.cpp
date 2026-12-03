#include "multiview.hpp"

#include "interact.hpp"
#include "switcher.hpp"

#include <graphics/graphics.h>
#include <graphics/matrix4.h>
#include <graphics/vec4.h>
#include <util/platform.h>

#include <algorithm>

namespace myobs {

struct Multiview::Link {
	std::mutex m;
	Multiview *mv = nullptr;
};

namespace {

void Register()
{
	static bool done = false;
	if (done)
		return;
	done = true;
	obs_source_info info = {};
	info.id = "myobs_multiview";
	info.type = OBS_SOURCE_TYPE_INPUT;
	info.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW | OBS_SOURCE_CAP_DISABLED;
	info.get_name = [](void *) { return "MyOBS multiview"; };
	info.create = [](obs_data_t *settings, obs_source_t *) -> void * {
		return reinterpret_cast<void *>((uintptr_t)obs_data_get_int(settings, "link"));
	};
	info.destroy = [](void *data) { delete static_cast<Multiview::Link *>(data); };
	info.get_width = [](void *) -> uint32_t {
		obs_video_info ovi = {};
		return obs_get_video_info(&ovi) ? ovi.base_width : 0;
	};
	info.get_height = [](void *) -> uint32_t {
		obs_video_info ovi = {};
		return obs_get_video_info(&ovi) ? ovi.base_height : 0;
	};
	info.video_render = [](void *data, gs_effect_t *) {
		auto *link = static_cast<Multiview::Link *>(data);
		if (!link)
			return;
		std::lock_guard<std::mutex> lock(link->m);
		if (link->mv)
			link->mv->Render();
	};
	obs_register_source(&info);
}

void Box(int x, int y, int w, int h, uint32_t rgb)
{
	if (w <= 0 || h <= 0)
		return;
	gs_effect_t *solid = obs_get_base_effect(OBS_EFFECT_SOLID);
	gs_eparam_t *color = gs_effect_get_param_by_name(solid, "color");
	vec4 c;
	vec4_set(&c, ((rgb >> 16) & 0xFF) / 255.0f, ((rgb >> 8) & 0xFF) / 255.0f, (rgb & 0xFF) / 255.0f, 1.0f);
	gs_effect_set_vec4(color, &c);
	gs_matrix_push();
	gs_matrix_translate3f((float)x, (float)y, 0.0f);
	while (gs_effect_loop(solid, "Solid"))
		gs_draw_sprite(nullptr, 0, (uint32_t)w, (uint32_t)h);
	gs_matrix_pop();
}

void Frame(const Multiview::Rect &r, int t, uint32_t rgb)
{
	Box(r.x, r.y, r.w, t, rgb);
	Box(r.x, r.y + r.h - t, r.w, t, rgb);
	Box(r.x, r.y, t, r.h, rgb);
	Box(r.x + r.w - t, r.y, t, r.h, rgb);
}

/* draws with the base canvas ortho into a rectangle of the multiview */
template<typename F> void InRect(const Multiview::Rect &r, uint32_t baseW, uint32_t baseH, F &&draw)
{
	if (r.w <= 0 || r.h <= 0)
		return;
	gs_viewport_push();
	gs_projection_push();
	gs_matrix_push();
	gs_matrix_identity();
	gs_set_viewport(r.x, r.y, r.w, r.h);
	gs_ortho(0.0f, (float)baseW, 0.0f, (float)baseH, -100.0f, 100.0f);
	draw();
	gs_matrix_pop();
	gs_projection_pop();
	gs_viewport_pop();
}

constexpr uint32_t kRed = 0xE0312B, kOrange = 0xF28C1E, kIdle = 0x3A3F47, kBack = 0x0B0C0E;
constexpr uint32_t kScreenBlue = 0x2F7BEA; /* screen outputs (their tally colour in the window too) */
constexpr uint32_t kHover = 0xE8EEF5;  /* the tile under the mouse (interactive multiview) */

} // namespace

void Multiview::CanvasSize(uint32_t baseW, uint32_t baseH, uint32_t &w, uint32_t &h)
{
	w = baseW;
	h = baseH;
	const uint32_t longSide = std::max(w, h);
	if (longSide > 1920 && longSide > 0) {
		w = (uint32_t)((uint64_t)w * 1920 / longSide);
		h = (uint32_t)((uint64_t)h * 1920 / longSide);
	}
	w = std::max(2u, w & ~1u);
	h = std::max(2u, h & ~1u);
}

Multiview::Layout Multiview::MakeLayout(uint32_t w, uint32_t h, int n)
{
	Layout l;
	l.width = w;
	l.height = h;
	const int W = (int)w, H = (int)h;
	const int cellW = W / 2, cellH = H / 2;
	l.preview = {0, 0, cellW, cellH};
	l.program = {cellW, 0, W - cellW, cellH};
	if (n <= 0 || W <= 0 || H <= 0)
		return l;
	const int areaH = H - cellH;
	int cols = 4;
	for (;; cols++) {
		const int tw = W / cols, th = tw * H / W;
		const int rows = (n + cols - 1) / cols;
		if (rows * th <= areaH || cols >= std::max(4, n))
			break;
	}
	const int tw = W / cols, th = tw * H / W;
	const int used = std::min(n, cols);
	const int x0 = (W - used * tw) / 2;
	for (int i = 0; i < n; i++)
		l.tiles.push_back({x0 + (i % cols) * tw, cellH + (i / cols) * th, tw, th});
	return l;
}

int Multiview::HitTest(const Layout &l, const std::vector<int> &shown, int extras, double x, double y)
{
	auto in = [x, y](const Rect &r) { return r.w > 0 && r.h > 0 && x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h; };
	if (in(l.preview))
		return kPreview;
	if (in(l.program))
		return kProgram;
	const int n = (int)shown.size();
	for (int k = 0; k < (int)l.tiles.size(); k++) {
		if (!in(l.tiles[k]))
			continue;
		if (k < n)
			return shown[k];
		if (k - n < extras)
			return kScreenSlot - (k - n);
		return kNone;
	}
	return kNone;
}

bool Multiview::ViewToCanvas(double lx, double ly, double rx, double ry, uint32_t cx, uint32_t cy, uint32_t baseW, uint32_t baseH,
			     double &x, double &y)
{
	x = y = -1.0;
	const interact::Box b = interact::Letterbox(cx, cy, baseW, baseH); /* as SourceDisplay draws it */
	if (!b.Valid())
		return false;
	uint32_t cw = 0, ch = 0;
	CanvasSize(baseW, baseH, cw, ch);
	const double px = lx * rx - b.x, py = ly * ry - b.y;
	if (px < 0 || py < 0 || px >= b.w || py >= b.h)
		return false;
	x = px * cw / b.w;
	y = py * ch / b.h;
	return true;
}

std::string Multiview::ClickCommand(int slot, bool right)
{
	if (slot < 0)
		return std::string();
	return (right ? "preview " : "program ") + std::to_string(slot + 1);
}

std::vector<int> Multiview::ShownInputs() const
{
	std::vector<int> shown;
	for (int i = 0; i < sw_->InputCount(); i++) {
		obs_source_t *src = sw_->InputSourceRef(i); /* the window may remove an input meanwhile */
		if (src && (obs_source_get_output_flags(src) & OBS_SOURCE_VIDEO))
			shown.push_back(i);
		obs_source_release(src);
	}
	return shown;
}

int Multiview::SlotAt(double lx, double ly, double rx, double ry, uint32_t cx, uint32_t cy) const
{
	obs_video_info ovi = {};
	if (!obs_get_video_info(&ovi) || !ovi.base_width || !ovi.base_height)
		return kNone;
	double x = 0, y = 0;
	if (!ViewToCanvas(lx, ly, rx, ry, cx, cy, ovi.base_width, ovi.base_height, x, y))
		return kNone;
	uint32_t cw = 0, ch = 0;
	CanvasSize(ovi.base_width, ovi.base_height, cw, ch);
	const std::vector<int> shown = ShownInputs();
	int extras = 0;
	{
		std::lock_guard<std::mutex> lock(drawerMutex_);
		extras = (int)extra_.size();
	}
	return HitTest(MakeLayout(cw, ch, (int)shown.size() + extras), shown, extras, x, y);
}

Multiview::Multiview(Switcher *sw) : sw_(sw)
{
	Register();
	link_ = new Link();
	link_->mv = this;
	obs_data_t *s = obs_data_create();
	obs_data_set_int(s, "link", (long long)(uintptr_t)link_);
	source_ = obs_source_create_private("myobs_multiview", "MyOBS multiview", s);
	obs_data_release(s);
	if (!source_) {
		delete link_;
		link_ = nullptr;
	}
}

Multiview::~Multiview()
{
	if (link_) {
		std::lock_guard<std::mutex> lock(link_->m); /* waits for a composition in progress */
		link_->mv = nullptr;
	}
	obs_source_release(source_); /* the source deletes the link */
	obs_enter_graphics();
	{
		std::lock_guard<std::mutex> lock(labelMutex_);
		for (auto &[slot, l] : labels_)
			if (l.tex)
				gs_texture_destroy(l.tex);
		for (gs_texture_t *t : trash_)
			gs_texture_destroy(t);
		labels_.clear();
		trash_.clear();
	}
	if (canvas_)
		gs_texrender_destroy(canvas_);
	obs_leave_graphics();
	for (obs_source_t *s : extra_)
		obs_source_release(s);
}

void Multiview::SetExtraTiles(std::vector<obs_source_t *> sources)
{
	for (obs_source_t *&s : sources)
		s = obs_source_get_ref(s);
	std::vector<obs_source_t *> old;
	{
		std::lock_guard<std::mutex> lock(drawerMutex_);
		old.swap(extra_);
		extra_ = std::move(sources);
	}
	for (obs_source_t *s : old)
		obs_source_release(s);
}

void Multiview::SetLabel(int slot, uint32_t w, uint32_t h, std::vector<uint8_t> bgra)
{
	std::lock_guard<std::mutex> lock(labelMutex_);
	Label &l = labels_[slot];
	if (bgra.size() < (size_t)w * h * 4)
		w = h = 0;
	l.w = w;
	l.h = h;
	l.data = std::move(bgra);
	l.dirty = true;
}

void Multiview::ClearLabels()
{
	std::lock_guard<std::mutex> lock(labelMutex_);
	for (auto &[slot, l] : labels_) {
		l.w = l.h = 0;
		l.data.clear();
		l.dirty = true;
	}
}

void Multiview::SetTileDrawer(std::function<bool(obs_source_t *, uint32_t, uint32_t)> drawer)
{
	std::lock_guard<std::mutex> lock(drawerMutex_);
	drawer_ = std::move(drawer);
}

bool Multiview::InUse() const
{
	const uint64_t t = lastUse_.load();
	return t && os_gettime_ns() - t < 1000000000ull;
}

Multiview::Stats Multiview::GetStats() const
{
	std::lock_guard<std::mutex> lock(statsMutex_);
	return stats_;
}

void Multiview::UploadLabels()
{
	std::lock_guard<std::mutex> lock(labelMutex_);
	for (gs_texture_t *t : trash_)
		gs_texture_destroy(t);
	trash_.clear();
	for (auto &[slot, l] : labels_) {
		if (!l.dirty)
			continue;
		l.dirty = false;
		if (l.tex)
			gs_texture_destroy(l.tex);
		l.tex = nullptr;
		if (l.w && l.h) {
			const uint8_t *planes[1] = {l.data.data()};
			l.tex = gs_texture_create(l.w, l.h, GS_BGRA, 1, planes, 0);
		}
	}
}

void Multiview::DrawLabel(int slot, const Rect &r, bool big, double fixedScale)
{
	gs_texture_t *tex = nullptr;
	uint32_t lw = 0, lh = 0;
	{
		std::lock_guard<std::mutex> lock(labelMutex_);
		auto it = labels_.find(slot);
		if (it == labels_.end() || !it->second.tex)
			return;
		tex = it->second.tex;
		lw = it->second.w;
		lh = it->second.h;
	}
	if (!lw || !lh)
		return;
	double scale = fixedScale > 0.0 ? fixedScale : r.h * (big ? 0.085 : 0.15) / lh;
	if (lw * scale > r.w - 12)
		scale = (r.w - 12) / (double)lw;
	const int w = std::max(1, (int)(lw * scale)), h = std::max(1, (int)(lh * scale));
	const int x = r.x + (r.w - w) / 2;
	const int y = r.y + r.h - h - std::max(4, r.h / 40);
	gs_effect_t *effect = obs_get_base_effect(OBS_EFFECT_DEFAULT);
	gs_effect_set_texture(gs_effect_get_param_by_name(effect, "image"), tex);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	gs_matrix_push();
	gs_matrix_translate3f((float)x, (float)y, 0.0f);
	while (gs_effect_loop(effect, "Draw"))
		gs_draw_sprite(tex, 0, (uint32_t)w, (uint32_t)h);
	gs_matrix_pop();
	gs_blend_state_pop();
}

void Multiview::Compose(uint32_t cw, uint32_t ch)
{
	obs_video_info ovi = {};
	if (!obs_get_video_info(&ovi) || !ovi.base_width || !ovi.base_height)
		return;
	const uint64_t start = os_gettime_ns();
	UploadLabels();
	if (!canvas_)
		canvas_ = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	if (!canvas_)
		return;
	gs_texrender_reset(canvas_);
	if (!gs_texrender_begin(canvas_, cw, ch))
		return;
	const bool srgb = gs_framebuffer_srgb_enabled();
	gs_enable_framebuffer_srgb(false);
	vec4 clear;
	vec4_set(&clear, ((kBack >> 16) & 0xFF) / 255.0f, ((kBack >> 8) & 0xFF) / 255.0f, (kBack & 0xFF) / 255.0f, 1.0f);
	gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
	gs_ortho(0.0f, (float)cw, 0.0f, (float)ch, -100.0f, 100.0f);

	/* tiles: inputs with a picture (microphones have none), numbered as inputs */
	const std::vector<int> shown = ShownInputs();
	const int n = (int)shown.size();
	std::vector<obs_source_t *> extra; /* screen outputs after the inputs */
	{
		std::lock_guard<std::mutex> lock(drawerMutex_);
		for (obs_source_t *s : extra_)
			extra.push_back(obs_source_get_ref(s));
	}
	const Layout l = MakeLayout(cw, ch, n + (int)extra.size());
	const int program = sw_->Program(), preview = sw_->Preview(), hover = hover_.load();
	const uint32_t bw = ovi.base_width, bh = ovi.base_height;
	const int t = std::max(2, (int)ch / 270);   /* tile tally border */
	const int tb = std::max(3, (int)ch / 180);  /* big monitors */
	const int gap = std::max(1, (int)ch / 540); /* between tiles */
	auto inner = [](const Rect &r, int d) { return Rect{r.x + d, r.y + d, r.w - 2 * d, r.h - 2 * d}; };

	std::function<bool(obs_source_t *, uint32_t, uint32_t)> drawer;
	{
		std::lock_guard<std::mutex> lock(drawerMutex_);
		drawer = drawer_;
	}
	/* input i's scene, held while it is drawn (an input removed meanwhile is simply not drawn) */
	auto scene = [&](int i, bool thumb) {
		obs_source_t *s = sw_->InputSceneRef(i);
		if (!s)
			return;
		gs_blend_state_push();
		gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
		if (!(thumb && drawer && drawer(s, bw, bh)))
			obs_source_video_render(s);
		gs_blend_state_pop();
		obs_source_release(s);
	};

	/* Preview and Program */
	const Rect pv = inner(l.preview, gap), pg = inner(l.program, gap);
	Box(pv.x, pv.y, pv.w, pv.h, 0x000000);
	Box(pg.x, pg.y, pg.w, pg.h, 0x000000);
	InRect(inner(pv, tb), bw, bh, [&]() { scene(preview, false); });
	InRect(inner(pg, tb), bw, bh, []() { obs_render_main_texture_src_color_only(); });
	gs_enable_framebuffer_srgb(false);
	Frame(pv, tb, kOrange);
	Frame(pg, tb, kRed);
	DrawLabel(kPreview, pv, true);
	DrawLabel(kProgram, pg, true);

	/* inputs: every tile label at one size (the longest name sets it), not each its own */
	double tileScale = 0.0;
	{
		std::lock_guard<std::mutex> lock(labelMutex_);
		for (int k = 0; k < n && k < (int)l.tiles.size(); k++) {
			auto it = labels_.find(shown[k]);
			if (it == labels_.end() || !it->second.w || !it->second.h)
				continue;
			const Rect r = inner(l.tiles[k], gap);
			double sc = r.h * 0.15 / it->second.h;
			if (it->second.w * sc > r.w - 12)
				sc = (r.w - 12) / (double)it->second.w;
			tileScale = tileScale > 0.0 ? std::min(tileScale, sc) : sc;
		}
	}
	for (int k = 0; k < n && k < (int)l.tiles.size(); k++) {
		const int i = shown[k];
		const Rect r = inner(l.tiles[k], gap);
		Box(r.x, r.y, r.w, r.h, 0x000000);
		InRect(inner(r, t), bw, bh, [&]() { scene(i, true); });
		gs_enable_framebuffer_srgb(false);
		const bool onAir = i == program, inPreview = i == preview;
		Frame(r, onAir || inPreview ? t : std::max(1, t / 2), onAir ? kRed : inPreview ? kOrange : kIdle);
		if (i == hover) /* under the mouse: a light frame inside the tally */
			Frame(inner(r, t), std::max(2, t), kHover);
		DrawLabel(i, r, false, tileScale);
	}
	for (int k = 0; k < (int)extra.size(); k++) {
		if (n + k < (int)l.tiles.size()) {
			const Rect r = inner(l.tiles[n + k], gap);
			Box(r.x, r.y, r.w, r.h, 0x000000);
			InRect(inner(r, t), bw, bh, [&]() {
				gs_blend_state_push();
				gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
				obs_source_video_render(extra[k]);
				gs_blend_state_pop();
			});
			gs_enable_framebuffer_srgb(false);
			Frame(r, t, kScreenBlue);
			DrawLabel(kScreenSlot - k, r, false, tileScale);
		}
		obs_source_release(extra[k]);
	}

	gs_enable_framebuffer_srgb(srgb);
	gs_texrender_end(canvas_);
	ready_ = true;
	std::lock_guard<std::mutex> lock(statsMutex_);
	stats_.composed++;
	stats_.composeMs = (os_gettime_ns() - start) / 1000000.0;
	stats_.width = cw;
	stats_.height = ch;
}

void Multiview::Render()
{
	lastUse_ = os_gettime_ns();
	obs_video_info ovi = {};
	if (!obs_get_video_info(&ovi) || !ovi.base_width || !ovi.base_height)
		return;
	uint32_t cw = 0, ch = 0;
	CanvasSize(ovi.base_width, ovi.base_height, cw, ch);
	const uint64_t frameTime = obs_get_video_frame_time();
	if (frameTime != lastFrameTime_ || !ready_) {
		lastFrameTime_ = frameTime;
		frameNo_++;
		/* the program first: fewer multiview pictures when the frame rate is high or the GPU is busy */
		uint64_t every = 1;
		if (ovi.fps_den && ovi.fps_num / ovi.fps_den > 30)
			every = 2;
		const double budget = ovi.fps_num ? 1e9 * ovi.fps_den / ovi.fps_num : 0.0;
		if (budget > 0 && (double)obs_get_average_frame_time_ns() > 0.7 * budget)
			every = 4;
		if (!ready_ || frameNo_ % every == 0) {
			Compose(cw, ch);
		} else {
			std::lock_guard<std::mutex> lock(statsMutex_);
			stats_.skipped++;
		}
	}
	gs_texture_t *tex = ready_ && canvas_ ? gs_texrender_get_texture(canvas_) : nullptr;
	if (!tex)
		return;
	gs_effect_t *effect = obs_get_base_effect(OBS_EFFECT_DEFAULT);
	gs_eparam_t *image = gs_effect_get_param_by_name(effect, "image");
	const bool previous = gs_framebuffer_srgb_enabled();
	gs_enable_framebuffer_srgb(false);
	gs_effect_set_texture(image, tex);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_ZERO);
	while (gs_effect_loop(effect, "Draw"))
		gs_draw_sprite(tex, 0, ovi.base_width, ovi.base_height);
	gs_blend_state_pop();
	gs_enable_framebuffer_srgb(previous);
}

} // namespace myobs
