// What each screen output shows (engine side): ScreenFeeds (a screen shows Program, Preview, an input...)
// and ScreenBuses (a screen with a switcher of its own - below).
//
// A screen shows an input independently of the program: the input is made active while it is on a
// screen (clips play, cameras run), exactly as if it were on air, and released when it leaves the
// screen. One input on several screens is counted once per screen. Program / Preview / Multiview feeds
// need no activation (they show what is already active or shown; the multiview only draws).
#pragma once

#include <obs.h>
#include <graphics/graphics.h>

#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace myobs {

class ScreenFeeds {
public:
	// ProgramClean: without overlays; Bus: the screen's own switcher (ScreenBuses)
	enum class Kind { Off, Program, Preview, Input, ProgramClean, Multiview, Bus };

	~ScreenFeeds()
	{
		for (auto &[id, f] : feeds_)
			Release(f);
	}

	/* source: the input's scene for Kind::Input */
	void Show(const std::string &screen, Kind kind, obs_source_t *source = nullptr)
	{
		std::lock_guard<std::mutex> lock(mutex_);
		Feed &f = feeds_[screen];
		if (f.kind == kind && f.source == source)
			return;
		obs_source_t *keep = kind == Kind::Input ? obs_source_get_ref(source) : nullptr;
		if (keep)
			obs_source_inc_active(keep); /* new one first: an input that stays keeps running */
		Release(f);
		f.kind = keep || kind != Kind::Input ? kind : Kind::Off;
		f.source = keep;
	}

	Kind FeedKind(const std::string &screen) const
	{
		std::lock_guard<std::mutex> lock(mutex_);
		auto it = feeds_.find(screen);
		return it == feeds_.end() ? Kind::Off : it->second.kind;
	}

	obs_source_t *Source(const std::string &screen) const
	{
		std::lock_guard<std::mutex> lock(mutex_);
		auto it = feeds_.find(screen);
		return it == feeds_.end() ? nullptr : it->second.source;
	}

private:
	struct Feed {
		Kind kind = Kind::Off;
		obs_source_t *source = nullptr; // referenced and active
	};
	static void Release(Feed &f)
	{
		if (f.source) {
			obs_source_dec_active(f.source);
			obs_source_release(f.source);
		}
		f.source = nullptr;
		f.kind = Kind::Off;
	}
	mutable std::mutex mutex_;
	std::map<std::string, Feed> feeds_;
};

// ---- Screen buses («Экраны»): every screen has a program channel of its own ----
//
// Like vMix's outputs with their own switching: the operator sends the input in Preview (or any input)
// to screen N - the LED wall, a hall screen - with CUT / FADE / MERGE, never touching the program. The
// screen keeps it until the next send or «black». Requests are queued from any thread and executed in
// the engine tick (frame-exact, like the program switcher); the fade advances one step per frame and
// is blended on the GPU by the screen's own picture source (ScreenBuses::Source).
//
// Playback is ONE everywhere: an input on a screen is active (a clip plays) exactly as on air, counted
// once per screen. The same clip on Program, in an overlay and on screens is the same playback: taking
// it to air or into an overlay never restarts or pauses it while a screen shows it (it stays active),
// and when it leaves the program it plays on on the screen without a stall. Play policy of a send:
// Restart - the clip starts from its in point (the shared playback: if it is visible on the program now,
// the program jumps too - Send reports RestartsProgram, the window warns); Continue - from where it is
// now, playing; OffAirMode - what the clip's «off air» setting does when it is activated (pause & resume
// / from the start / it kept playing). Inputs that are not clips just run.
//
// Sound: per screen silent (default - an LED wall has no speakers) or into one bus (e.g. the hall PA on
// bus B): the input's sound goes there while it is on that screen, independent of its routes and
// automix, fading in / out with the screen transition (CUT: the switcher's short ramp). See
// AudioBus::SetScreenSound.
//
// MERGE on a screen: a smooth (eased) crossfade - the program's element matching needs layers of both
// pictures; two different clips have nothing in common, where MERGE is a FADE anyway.

class Switcher;

enum class ScreenTransition { Cut = 0, Fade = 1, Merge = 2 };
enum class ScreenPlay { Restart = 0, Continue = 1, OffAirMode = 2 };
const char *ScreenTransitionName(ScreenTransition t); // "cut" | "fade" | "merge"
bool ScreenTransitionFromName(const std::string &n, ScreenTransition &out);
const char *ScreenPlayName(ScreenPlay p); // "restart" | "continue" | "offair"
bool ScreenPlayFromName(const std::string &n, ScreenPlay &out);

class ScreenBuses {
public:
	static constexpr int kMax = 8; // screens 0..7 (commands and the window count from 1)

	explicit ScreenBuses(Switcher *sw);
	~ScreenBuses();
	ScreenBuses(const ScreenBuses &) = delete;
	ScreenBuses &operator=(const ScreenBuses &) = delete;

	enum class SendResult { Ok, BadScreen, BadInput, RestartsProgram };
	// Any thread. The input goes to the screen at the next engine frame; a send during a running screen
	// transition waits for its end (last one wins). ms: FADE / MERGE length (0 = a CUT).
	SendResult Send(int screen, int input, ScreenTransition tr, uint32_t ms, ScreenPlay play);
	bool Black(int screen, uint32_t ms); // to black (0 = at once)

	// State as of the last engine frame (any thread).
	int Input(int screen) const;     // the input shown (or coming in), -1 = black
	bool Transitioning(int screen) const;
	float Level(int screen) const;   // 0..1 of the running transition
	uint32_t ScreensOf(int input) const; // bit per screen that shows (or brings in) the input
	bool VisibleOnProgram(int input) const; // on air, coming on air or in a shown overlay
	uint64_t Sends(int screen) const; // executed sends + blacks (tests, UI refresh)

	// The screen's picture: a private source (valid while this object lives).
	obs_source_t *Source(int screen) const;
	// The same picture for looking only (the multiview's screen tiles): drawing it does not count as the
	// screen being shown. A screen holds its input on air (clips play, cameras open) only while its picture
	// goes somewhere: a monitor window, an NDI / SRT output, a call's return - anything drawing Source()
	// within the last second. A screen nobody shows keeps its input waiting (a clip on its first frame,
	// or where it was): shown again, the input goes on air by its own rules (a clip «from the start»).
	obs_source_t *LookSource(int screen) const;
	bool Shown(int screen) const;     // its picture goes somewhere now (the input is held on air)
	uint32_t ShownMask() const;       // bit per screen

	// Sound of a screen: -1 = silent (default), else a bus (0 = Мастер, 1 = A...).
	void SetSoundBus(int screen, int bus);
	int SoundBus(int screen) const;

	// Called by the screen sources (graphics thread).
	void Render(int screen, bool counts = true);
	struct Link;

private:
	struct Request {
		bool black = false;
		obs_source_t *scene = nullptr; // referenced
		obs_source_t *input = nullptr; // referenced
		ScreenTransition tr = ScreenTransition::Cut;
		uint32_t frames = 0;
		ScreenPlay play = ScreenPlay::OffAirMode;
	};
	struct Bus {
		obs_source_t *self = nullptr; // the screen's picture source
		Link *link = nullptr;          // its handle on this object
		obs_source_t *look = nullptr; // the same picture for looking only (multiview)
		Link *lookLink = nullptr;
		std::atomic<uint64_t> drawnNs{0}; // last time Source() was drawn (graphics thread)
		std::atomic<bool> shown{false};    // a/b are active (engine thread sets it)
		/* engine thread */
		obs_source_t *a = nullptr, *aIn = nullptr; // scene and input shown (referenced, active)
		obs_source_t *b = nullptr, *bIn = nullptr; // coming in
		bool toBlack = false;                       // a transition to black (b == nullptr)
		ScreenTransition tr = ScreenTransition::Cut;
		float t = 0.0f, step = 0.0f;
		std::deque<Request> queue; // under mutex_
		gs_texrender_t *texA = nullptr, *texB = nullptr;
		/* state for other threads */
		std::atomic<obs_source_t *> shownIn{nullptr}; // not referenced: identity only
		std::atomic<obs_source_t *> leavingIn{nullptr};
		std::atomic<float> level{0.0f};
		std::atomic<bool> busy{false};
		std::atomic<int> sound{-1};
		std::atomic<uint64_t> sends{0};
	};
	static void TickCallback(void *data, float seconds);
	std::atomic<float> tickSeconds_{0.0f}; // engine time of this tick (transitions keep their length when late)
	void Tick();
	void Execute(int screen, Request &r);
	void Hold(Bus &b, bool on); // a/b on air or not (engine thread)
	void Finish(Bus &b);
	void UpdateSound(uint32_t rampMs);
	static void Release(Request &r);
	int IndexOf(obs_source_t *input) const;
	uint32_t Frames(uint32_t ms) const;

	Switcher *sw_;
	Bus buses_[kMax];
	std::atomic<bool> soundDirty_{false};
	gs_effect_t *effect_ = nullptr;
	mutable std::mutex mutex_;
	std::map<obs_source_t *, uint32_t> soundNow_; // input -> buses it sounds into (engine thread)
};

} // namespace myobs
