#include "screenfeeds.hpp"

#include "clipcontrol.hpp"
#include "switcher.hpp"

#include <graphics/vec4.h>
#include <util/platform.h>

#include <algorithm>
#include <cmath>

namespace myobs {

struct ScreenBuses::Link {
	std::mutex m;
	ScreenBuses *owner = nullptr;
	int screen = 0;
	bool counts = true; // drawing it means the screen is shown (false: the multiview's look)
};

namespace {

const char *kScreenFadeEffect = R"(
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

technique Fade
{
	pass
	{
		vertex_shader = VSDefault(v_in);
		pixel_shader  = PSFade(v_in);
	}
}
)";

void RegisterScreenSource()
{
	static bool done = false;
	if (done)
		return;
	done = true;
	obs_source_info info = {};
	info.id = "myobs_screen_bus";
	info.type = OBS_SOURCE_TYPE_INPUT;
	info.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW | OBS_SOURCE_CAP_DISABLED;
	info.get_name = [](void *) { return "MyOBS screen"; };
	info.create = [](obs_data_t *settings, obs_source_t *) -> void * {
		return reinterpret_cast<void *>((uintptr_t)obs_data_get_int(settings, "link"));
	};
	info.destroy = [](void *data) { delete static_cast<ScreenBuses::Link *>(data); };
	info.get_width = [](void *) -> uint32_t {
		obs_video_info ovi = {};
		return obs_get_video_info(&ovi) ? ovi.base_width : 0;
	};
	info.get_height = [](void *) -> uint32_t {
		obs_video_info ovi = {};
		return obs_get_video_info(&ovi) ? ovi.base_height : 0;
	};
	info.video_render = [](void *data, gs_effect_t *) {
		auto *link = static_cast<ScreenBuses::Link *>(data);
		if (!link)
			return;
		std::lock_guard<std::mutex> lock(link->m);
		if (link->owner)
			link->owner->Render(link->screen, link->counts);
	};
	obs_register_source(&info);
}

/* the scene into a texture (nothing = transparent black) */
bool RenderInto(gs_texrender_t *tr, obs_source_t *scene, uint32_t w, uint32_t h)
{
	gs_texrender_reset(tr);
	if (!gs_texrender_begin(tr, w, h))
		return false;
	vec4 clear;
	vec4_zero(&clear);
	gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
	gs_ortho(0.0f, (float)w, 0.0f, (float)h, -100.0f, 100.0f);
	if (scene) {
		gs_blend_state_push();
		gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
		obs_source_video_render(scene);
		gs_blend_state_pop();
	}
	gs_texrender_end(tr);
	return true;
}

void Deactivate(obs_source_t *&scene, obs_source_t *&input, bool active)
{
	if (scene) {
		if (active)
			obs_source_dec_active(scene);
		obs_source_release(scene);
	}
	obs_source_release(input);
	scene = nullptr;
	input = nullptr;
}

} // namespace

const char *ScreenTransitionName(ScreenTransition t)
{
	return t == ScreenTransition::Fade ? "fade" : t == ScreenTransition::Merge ? "merge" : "cut";
}

bool ScreenTransitionFromName(const std::string &n, ScreenTransition &out)
{
	for (ScreenTransition t : {ScreenTransition::Cut, ScreenTransition::Fade, ScreenTransition::Merge})
		if (n == ScreenTransitionName(t)) {
			out = t;
			return true;
		}
	return false;
}

const char *ScreenPlayName(ScreenPlay p)
{
	return p == ScreenPlay::Restart ? "restart" : p == ScreenPlay::Continue ? "continue" : "offair";
}

bool ScreenPlayFromName(const std::string &n, ScreenPlay &out)
{
	for (ScreenPlay p : {ScreenPlay::Restart, ScreenPlay::Continue, ScreenPlay::OffAirMode})
		if (n == ScreenPlayName(p)) {
			out = p;
			return true;
		}
	return false;
}

ScreenBuses::ScreenBuses(Switcher *sw) : sw_(sw)
{
	RegisterScreenSource();
	for (int i = 0; i < kMax; i++) {
		auto *link = new Link;
		link->owner = this;
		link->screen = i;
		obs_data_t *s = obs_data_create();
		obs_data_set_int(s, "link", (long long)(uintptr_t)link);
		const std::string name = "MyOBS screen " + std::to_string(i + 1);
		buses_[i].self = obs_source_create_private("myobs_screen_bus", name.c_str(), s);
		obs_data_release(s);
		if (buses_[i].self)
			buses_[i].link = link;
		else
			delete link;
		auto *look = new Link;
		look->owner = this;
		look->screen = i;
		look->counts = false;
		s = obs_data_create();
		obs_data_set_int(s, "link", (long long)(uintptr_t)look);
		buses_[i].look = obs_source_create_private("myobs_screen_bus", (name + " (look)").c_str(), s);
		obs_data_release(s);
		if (buses_[i].look)
			buses_[i].lookLink = look;
		else
			delete look;
	}
	obs_add_tick_callback(TickCallback, this);
}

ScreenBuses::~ScreenBuses()
{
	obs_remove_tick_callback(TickCallback, this); /* no tick runs after this */
	for (Bus &b : buses_)
		for (Link *l : {b.link, b.lookLink})
			if (l) {
				std::lock_guard<std::mutex> lock(l->m); /* a render running now ends first */
				l->owner = nullptr;
			}
	obs_enter_graphics();
	for (Bus &b : buses_) {
		if (b.texA)
			gs_texrender_destroy(b.texA);
		if (b.texB)
			gs_texrender_destroy(b.texB);
		b.texA = b.texB = nullptr;
	}
	if (effect_)
		gs_effect_destroy(effect_);
	effect_ = nullptr;
	obs_leave_graphics();
	for (auto &[input, mask] : soundNow_)
		if (mask)
			sw_->Audio().SetScreenSound(input, 0, 20);
	for (Bus &b : buses_) {
		Deactivate(b.a, b.aIn, b.shown);
		Deactivate(b.b, b.bIn, b.shown);
		for (Request &r : b.queue)
			Release(r);
		b.queue.clear();
		obs_source_release(b.self);
		obs_source_release(b.look);
		b.self = b.look = nullptr;
	}
	for (auto &[input, mask] : soundNow_)
		obs_source_release(input);
	soundNow_.clear();
}

void ScreenBuses::Release(Request &r)
{
	obs_source_release(r.scene);
	obs_source_release(r.input);
	r.scene = r.input = nullptr;
}

uint32_t ScreenBuses::Frames(uint32_t ms) const
{
	if (!ms)
		return 0;
	obs_video_info ovi = {};
	double fps = 30.0;
	if (obs_get_video_info(&ovi) && ovi.fps_den)
		fps = (double)ovi.fps_num / ovi.fps_den;
	return std::max<uint32_t>(1, (uint32_t)std::lround(ms * fps / 1000.0));
}

int ScreenBuses::IndexOf(obs_source_t *input) const
{
	if (!input)
		return -1;
	const int n = sw_->InputCount();
	for (int i = 0; i < n; i++)
		if (sw_->InputSource(i) == input)
			return i;
	return -1;
}

bool ScreenBuses::VisibleOnProgram(int input) const
{
	obs_source_t *src = sw_->InputSource(input);
	if (!src)
		return false;
	if (sw_->Program() == input)
		return true;
	for (int ch = 0; ch < kOverlayChannels; ch++)
		if (sw_->OverlayInput(ch) == input && sw_->OverlayDrawn(ch))
			return true;
	/* as a layer of the input on air */
	if (sw_->Program() >= 0)
		for (const MergeElement &e : sw_->MergeElements(sw_->Program()))
			if (e.source == src)
				return true;
	return false;
}

ScreenBuses::SendResult ScreenBuses::Send(int screen, int input, ScreenTransition tr, uint32_t ms, ScreenPlay play)
{
	if (screen < 0 || screen >= kMax || !buses_[screen].self)
		return SendResult::BadScreen;
	Request r;
	r.scene = sw_->InputSceneRef(input);
	r.input = sw_->InputSourceRef(input);
	if (!r.scene || !r.input) {
		Release(r);
		return SendResult::BadInput;
	}
	r.tr = tr;
	r.frames = tr == ScreenTransition::Cut ? 0 : Frames(ms);
	r.play = play;
	const bool jumps = play == ScreenPlay::Restart && clip::IsClip(r.input) && VisibleOnProgram(input);
	{
		std::lock_guard<std::mutex> lock(mutex_);
		auto &q = buses_[screen].queue;
		if (!q.empty()) { /* waiting behind a running transition: the last one wins */
			Release(q.back());
			q.pop_back();
		}
		q.push_back(r);
	}
	if (jumps)
		blog(LOG_WARNING, "[MyOBS Screens] screen %d: «%s» restarts while it is visible on the program - the program jumps too",
		     screen + 1, obs_source_get_name(r.input));
	return jumps ? SendResult::RestartsProgram : SendResult::Ok;
}

bool ScreenBuses::Black(int screen, uint32_t ms)
{
	if (screen < 0 || screen >= kMax || !buses_[screen].self)
		return false;
	Request r;
	r.black = true;
	r.frames = Frames(ms);
	r.tr = ms ? ScreenTransition::Fade : ScreenTransition::Cut;
	std::lock_guard<std::mutex> lock(mutex_);
	auto &q = buses_[screen].queue;
	if (!q.empty()) {
		Release(q.back());
		q.pop_back();
	}
	q.push_back(r);
	return true;
}

int ScreenBuses::Input(int screen) const
{
	if (screen < 0 || screen >= kMax)
		return -1;
	return IndexOf(buses_[screen].shownIn.load());
}

bool ScreenBuses::Transitioning(int screen) const
{
	return screen >= 0 && screen < kMax && buses_[screen].busy.load();
}

float ScreenBuses::Level(int screen) const
{
	return screen >= 0 && screen < kMax ? buses_[screen].level.load() : 0.0f;
}

uint64_t ScreenBuses::Sends(int screen) const
{
	return screen >= 0 && screen < kMax ? buses_[screen].sends.load() : 0;
}

uint32_t ScreenBuses::ScreensOf(int input) const
{
	obs_source_t *src = sw_->InputSource(input);
	uint32_t m = 0;
	if (!src)
		return 0;
	for (int i = 0; i < kMax; i++)
		if (buses_[i].shownIn.load() == src)
			m |= 1u << i;
	return m;
}

obs_source_t *ScreenBuses::LookSource(int screen) const
{
	return screen >= 0 && screen < kMax ? buses_[screen].look : nullptr;
}

bool ScreenBuses::Shown(int screen) const
{
	return screen >= 0 && screen < kMax && buses_[screen].shown;
}

uint32_t ScreenBuses::ShownMask() const
{
	uint32_t m = 0;
	for (int i = 0; i < kMax; i++)
		if (buses_[i].shown)
			m |= 1u << i;
	return m;
}

void ScreenBuses::Hold(Bus &b, bool on)
{
	if (b.shown == on)
		return;
	/* the shown input and the one coming in go on air (a clip plays by its rules) or wait */
	for (obs_source_t *s : {b.a, b.b})
		if (s) {
			if (on)
				obs_source_inc_active(s);
			else
				obs_source_dec_active(s);
		}
	b.shown = on;
	blog(LOG_INFO, "[MyOBS Screens] screen %d %s", (int)(&b - buses_) + 1,
	     on ? "is shown: its input is on air" : "is shown nowhere: its input waits off air");
}

obs_source_t *ScreenBuses::Source(int screen) const
{
	return screen >= 0 && screen < kMax ? buses_[screen].self : nullptr;
}

void ScreenBuses::SetSoundBus(int screen, int bus)
{
	if (screen < 0 || screen >= kMax)
		return;
	buses_[screen].sound = bus < 0 || bus >= kMaxBuses ? -1 : bus;
	soundDirty_ = true;
}

int ScreenBuses::SoundBus(int screen) const
{
	return screen >= 0 && screen < kMax ? buses_[screen].sound.load() : -1;
}

void ScreenBuses::TickCallback(void *data, float seconds)
{
	static_cast<ScreenBuses *>(data)->tickSeconds_.store(seconds);
	static_cast<ScreenBuses *>(data)->Tick();
}

void ScreenBuses::Execute(int screen, Request &r)
{
	Bus &b = buses_[screen];
	b.sends++;
	if (r.black) {
		if (!b.a) {
			Release(r);
			return;
		}
		if (!r.frames) {
			Deactivate(b.a, b.aIn, b.shown);
		} else {
			b.toBlack = true;
			b.tr = r.tr;
			b.t = 0.0f;
			b.step = 1.0f / (float)r.frames;
		}
		Release(r);
		return;
	}
	/* the input runs from this frame on (new one first: an input that stays keeps running) - when the
	 * screen is shown somewhere; else it waits and goes on air when the screen is shown (Hold) */
	const bool shown = b.shown;
	if (shown)
		obs_source_inc_active(r.scene);
	if (clip::IsClip(r.input)) {
		if (r.play == ScreenPlay::Restart)
			obs_source_media_restart(r.input); /* executed in the clip's tick of this very frame */
		else if (r.play == ScreenPlay::Continue)
			obs_source_media_play_pause(r.input, false);
	}
	if (r.scene == b.a) { /* already shown: only the play policy */
		if (shown)
			obs_source_dec_active(r.scene);
		Release(r);
		return;
	}
	if (!r.frames) {
		Deactivate(b.a, b.aIn, b.shown);
		b.a = r.scene;
		b.aIn = r.input;
	} else {
		b.b = r.scene;
		b.bIn = r.input;
		b.tr = r.tr;
		b.t = 0.0f;
		b.step = 1.0f / (float)r.frames;
	}
	r.scene = r.input = nullptr; /* the bus holds them now */
}

void ScreenBuses::Finish(Bus &b)
{
	if (b.toBlack) {
		Deactivate(b.a, b.aIn, b.shown);
	} else {
		Deactivate(b.a, b.aIn, b.shown);
		b.a = b.b;
		b.aIn = b.bIn;
		b.b = b.bIn = nullptr;
	}
	b.toBlack = false;
	b.t = 0.0f;
	b.step = 0.0f;
}

void ScreenBuses::Tick()
{
	uint32_t rampMs = 0;
	bool changed = false;
	static uint32_t sweep = 0;
	const bool check = ++sweep % 10 == 0; /* inputs removed from the program: a few times a second */
	const uint64_t now = os_gettime_ns();
	for (int i = 0; i < kMax; i++) {
		Bus &b = buses_[i];
		/* shown: drawn by a monitor, an output or a call in the last moment (on at once, off after 1.5 s:
		 * a window being moved or a frame skipped does not stop the clip) */
		{
			const uint64_t drawn = b.drawnNs.load();
			const uint64_t age = drawn && now > drawn ? now - drawn : (drawn ? 0 : UINT64_MAX);
			if (!b.shown && age < 500000000ULL)
				Hold(b, true);
			else if (b.shown && age > 1500000000ULL)
				Hold(b, false);
		}
		const bool running = b.b || b.toBlack;
		if (running) {
			b.t += b.step * (float)TickSteps(tickSeconds_.load());
			if (b.t >= 1.0f - 1e-4f) {
				Finish(b);
				changed = true;
			}
		}
		if (!(b.b || b.toBlack)) {
			Request r;
			bool have = false;
			{
				std::lock_guard<std::mutex> lock(mutex_);
				if (!b.queue.empty()) {
					r = b.queue.front();
					b.queue.pop_front();
					have = true;
				}
			}
			if (have) {
				const uint32_t ms = (uint32_t)(r.frames * obs_get_frame_interval_ns() / 1000000ULL);
				Execute(i, r);
				rampMs = std::max(rampMs, ms);
				changed = true;
			}
		}
		if (check && ((b.aIn && IndexOf(b.aIn) < 0) || (b.bIn && IndexOf(b.bIn) < 0))) {
			/* its input was removed: the screen goes black at once */
			Deactivate(b.a, b.aIn, b.shown);
			Deactivate(b.b, b.bIn, b.shown);
			b.toBlack = false;
			b.t = b.step = 0.0f;
			changed = true;
		}
		const bool busy = b.b || b.toBlack;
		b.busy = busy;
		b.level = busy ? b.t : 0.0f;
		b.shownIn = b.toBlack ? nullptr : (b.b ? b.bIn : b.aIn);
		b.leavingIn = busy ? b.aIn : nullptr;
	}
	if (changed || soundDirty_.exchange(false))
		UpdateSound(rampMs ? rampMs : (changed ? sw_->CutRampMs() : 200));
}

void ScreenBuses::UpdateSound(uint32_t rampMs)
{
	std::map<obs_source_t *, uint32_t> want;
	for (Bus &b : buses_) {
		const int bus = b.sound.load();
		obs_source_t *in = b.toBlack ? nullptr : (b.b ? b.bIn : b.aIn);
		if (bus >= 0 && in)
			want[in] |= 1u << bus;
	}
	for (auto &[in, mask] : want)
		if (!soundNow_.count(in) || soundNow_[in] != mask) {
			sw_->Audio().SetScreenSound(in, mask, rampMs);
			if (!soundNow_.count(in))
				obs_source_get_ref(in); /* kept while it sounds (identity for the router) */
			soundNow_[in] = mask;
		}
	for (auto it = soundNow_.begin(); it != soundNow_.end();) {
		if (want.count(it->first)) {
			++it;
			continue;
		}
		sw_->Audio().SetScreenSound(it->first, 0, rampMs);
		obs_source_release(it->first);
		it = soundNow_.erase(it);
	}
}

void ScreenBuses::Render(int screen, bool counts)
{
	if (screen < 0 || screen >= kMax)
		return;
	Bus &b = buses_[screen];
	if (counts)
		b.drawnNs = os_gettime_ns(); /* a monitor, an output or a call shows this screen */
	if (!b.b && !b.toBlack) {
		if (b.a)
			obs_source_video_render(b.a);
		return;
	}
	obs_video_info ovi = {};
	if (!obs_get_video_info(&ovi))
		return;
	const uint32_t w = ovi.base_width, h = ovi.base_height;
	if (!b.texA)
		b.texA = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	if (!b.texB)
		b.texB = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	if (!effect_) {
		char *err = nullptr;
		effect_ = gs_effect_create(kScreenFadeEffect, "myobs_screen_fade.effect", &err);
		if (err) {
			blog(LOG_ERROR, "[MyOBS Screens] fade effect: %s", err);
			bfree(err);
		}
	}
	float t = std::clamp(b.t, 0.0f, 1.0f);
	if (b.tr == ScreenTransition::Merge) /* eased: soft start and landing */
		t = t * t * (3.0f - 2.0f * t);
	if (!b.texA || !b.texB || !effect_) {
		obs_source_t *s = t < 0.5f ? b.a : b.b;
		if (s)
			obs_source_video_render(s);
		return;
	}
	RenderInto(b.texA, b.a, w, h);
	RenderInto(b.texB, b.toBlack ? nullptr : b.b, w, h);
	gs_texture_t *ta = gs_texrender_get_texture(b.texA);
	gs_texture_t *tb = gs_texrender_get_texture(b.texB);
	if (!ta || !tb)
		return;
	const bool previous = gs_framebuffer_srgb_enabled();
	gs_enable_framebuffer_srgb(true);
	gs_effect_set_texture_srgb(gs_effect_get_param_by_name(effect_, "tex_a"), ta);
	gs_effect_set_texture_srgb(gs_effect_get_param_by_name(effect_, "tex_b"), tb);
	gs_effect_set_float(gs_effect_get_param_by_name(effect_, "fade_val"), t);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	while (gs_effect_loop(effect_, "Fade"))
		gs_draw_sprite(ta, 0, w, h);
	gs_blend_state_pop();
	gs_enable_framebuffer_srgb(previous);
}

} // namespace myobs
