// MyOBS switcher core: Preview / Program, CUT, FADE, Merge and stingers on a frame boundary.
//
// Every input is a scene (an input can hold layers). The program output (channel 0) is one transition
// source (ProgramMix, our own CUT / FADE). UI calls (Cut, Fade, SetPreview) only enqueue requests; they are executed in the engine's
// tick, before the frame is rendered, one request per frame. A click during a running fade is kept in
// the queue and executed when the fade ends - never lost, never mixed into the running transition.
// Merge (vMix «Merge», program.hpp): the elements in both pictures move to their new places, the rest
// crossfades; nothing in common = FADE. A stinger (stinger.hpp) plays its frames
// over the program, one per tick; the CUT under it happens on the tick of its cut point.
#pragma once

#include <obs.h>

#include "audiobus.hpp"
#include "colorgrade.hpp"
#include "layers.hpp"
#include "program.hpp"
#include "stinger.hpp"
#include "triggers.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace myobs {

class Switcher {
public:
	struct Event {
		// Merge reports FadeStart / FadeEnd; a stinger StingerStart, then Cut at its cut point, then
		// StingerEnd when its last frame is gone.
		enum class Kind { Cut, FadeStart, FadeEnd, Preview, OverlayIn, OverlayOut, OverlayGone, StingerStart, StingerEnd } kind;
		int program;
		int preview;
		uint64_t frame;   // engine frame counter when executed
		int channel = -1; // overlays: channel 0..3
		int input = -1;   // overlays: the input shown in it
	};

	Switcher();
	~Switcher();
	Switcher(const Switcher &) = delete;
	Switcher &operator=(const Switcher &) = delete;

	// Wraps the source into a scene named like the input. Returns the input index.
	int AddInput(obs_source_t *source, const std::string &name);
	// the input's fit in the frame changed (its settings kFitKey: "fit" | "fill" | "stretch")
	void ApplyFit(int index);
	static constexpr const char *kFitKey = "myobs_fit";

	// «Take»: how an input goes to air when the action itself does not say (tile double click, hot key
	// «input N to air», OSC / MIDI program, trigger «go on air» with «default»). Precedence: the
	// action's own transition > the input's own («Переход в эфир для этого входа», its settings
	// kTakeKey / kTakeMsKey) > the program's default («Переход по умолчанию»). ms 0 = the next level's
	// duration, at the end 500 ms (FADE) / 1000 ms (MERGE).
	enum class TakeKind { Default = 0, Cut, Fade, Merge, Stinger1, Stinger2 };
	struct TakeSpec {
		TakeKind kind = TakeKind::Default;
		uint32_t ms = 0;
	};
	static constexpr const char *kTakeKey = "myobs_take";      // "default" | "cut" | "fade" | "merge" | "stinger1" | "stinger2"
	static constexpr const char *kTakeMsKey = "myobs_take_ms"; // 0 = the default's duration
	static TakeSpec ResolveTake(TakeSpec own, TakeSpec input, TakeSpec global);
	static TakeKind TakeKindFromName(const std::string &name); // unknown / empty = Default
	static const char *TakeKindName(TakeKind k);
	void SetDefaultTake(TakeSpec t);
	TakeSpec DefaultTake() const;
	TakeSpec InputTake(int index) const; // from the input's settings
	// the input to air: Preview = the input, then the resolved transition (queued like a click)
	bool Take(int index, TakeSpec own);
	bool Take(int index) { return Take(index, TakeSpec()); }
	// Removes an input that is not on air and not in a running fade. Returns false if refused.
	bool RemoveInput(int index);
	// Moves input `from` to position `to` (tile drag, command input/move): the others keep their order.
	// Nothing on air changes - the program, Preview, overlays, screens and a running transition keep their
	// inputs; only the numbers (positions) change. Triggers, layers and overlays hold the inputs themselves,
	// so they follow them. False for a bad index or from == to.
	bool MoveInput(int from, int to);
	// where the input that was at `i` is after MoveInput(from, to) (-1 stays -1)
	static int MovedIndex(int i, int from, int to)
	{
		if (i < 0 || from == to)
			return i;
		if (i == from)
			return to;
		if (from < to && i > from && i <= to)
			return i - 1;
		if (from > to && i >= to && i < from)
			return i + 1;
		return i;
	}
	int InputCount() const;
	std::string InputName(int index) const;
	obs_source_t *InputScene(int index) const; // not referenced; valid while the switcher lives
	// a new reference (release it) or nullptr: safe on another thread while inputs are removed
	obs_source_t *InputSceneRef(int index) const;
	obs_source_t *InputSourceRef(int index) const;

	// Sound of an input (see audiobus.hpp): routes to buses (bit 0 = Мастер-стрим) and AFV.
	// Inputs without sound ignore it. Devices and bus-to-device sends: Audio().
	bool HasAudio(int index) const;
	void SetAudioRoute(int index, int bus, bool on);
	uint32_t AudioRoutes(int index) const;
	void SetAudioOnAir(int index, bool onAir) { SetAudioRoute(index, 0, onAir); }
	bool AudioOnAir(int index) const { return (AudioRoutes(index) & 1u) != 0; }
	void SetAudioAfv(int index, bool afv);
	bool AudioAfv(int index) const;
	// «Автомикс» (vMix «Auto mixing») = AFV: the input's sound follows its picture on air
	void SetAudioAutomix(int index, bool on) { SetAudioAfv(index, on); }
	bool AudioAutomix(int index) const { return AudioAfv(index); }
	// Automix sound on a CUT (and a CUT overlay): faded in / out over this many ms (default 40, 5..500).
	// FADE / Merge / overlay transitions use their own length, a stinger its length to / after its cut point.
	void SetCutRampMs(uint32_t ms);
	uint32_t CutRampMs() const { return cutRampMs_.load(); }
	AudioBus &Audio() { return *bus_; }
	obs_source_t *InputSource(int index) const; // the input itself (not its scene)

	// Layers of an input (layers.hpp): slot 0..kMaxLayers-1, slot 0 lowest. Any thread.
	// SetLayer: false for a bad input / slot or when the layer would contain its host (recursion);
	// an empty spec.input clears the slot. A change of `visible` runs the layer's transition.
	bool SetLayer(int index, int slot, const LayerSpec &spec);
	LayerSpec Layer(int index, int slot) const;
	int LayerCount(int index) const; // filled slots
	void ClearLayer(int index, int slot);
	bool SetLayerVisible(int index, int slot, bool on);
	bool ToggleLayer(int index, int slot);
	bool MoveLayer(int index, int from, int to); // swaps two slots (z-order)
	float LayerAlpha(int index, int slot) const; // opacity applied now (fades included)
	bool CanBeLayer(int host, int layerInput) const; // not itself, not an input that contains the host
	// Colour of ONE layer (colorgrade.hpp): the grade filter on the layer's own source, so only this use of
	// the layer input inside this host is graded - after the input's own grade (which is in every use).
	// Kept with the slot (a new input in the slot keeps it, MoveLayer moves it, clearing the slot drops it).
	// MERGE draws it too (MergeElement::grades). false for an empty slot. Any thread.
	bool SetLayerGrade(int index, int slot, const Grade &g);
	Grade LayerGrade(int index, int slot) const;     // identity when none
	bool HasLayerGrade(int index, int slot) const;   // the slot holds a grade (bypassed or not)
	bool LayerGraded(int index, int slot) const;     // ... that changes the picture now
	obs_source_t *LayerGradeHolderRef(int index, int slot) const; // the layer's source (new reference) or nullptr
	// The base picture of an input (the input itself under its layers), transformed like a layer (layers.hpp:
	// x / y / scale / rotation / crop / opacity / flipH / flipV; input, visible, sound and transition unused).
	// The fit («Картинка в кадре») applies first. Any thread.
	bool SetBase(int index, const LayerSpec &spec);
	LayerSpec Base(int index) const;

	// Triggers of an input (see triggers.hpp); replaced as a whole.
	void SetTriggers(int index, std::vector<Trigger> triggers);
	std::vector<Trigger> Triggers(int index) const;
	// Runs an input's triggers of one event now, as if it went on (or off) air (command «trigger»).
	bool FireInputTriggers(int index, TriggerEvent event);
	// Global triggers («Глобальные триггеры»: recording / stream started / stopped; no input of their own).
	void SetGlobalTriggers(std::vector<Trigger> triggers);
	std::vector<Trigger> GlobalTriggers() const;
	bool FireGlobalTriggers(TriggerEvent event);
	// «Тест» of the trigger editor: these actions now (their delays, enabled ones, chain), as if the event
	// of input `index` happened (-1: a global trigger).
	void TestFire(int index, const Trigger &trigger);
	// Command actions (TriggerAction::Kind::Command): the line is handed over on the engine thread right
	// after the tick that runs it, outside the switcher's lock (the program posts it to its window
	// thread; tests may run it at once). frame = that tick's frame counter.
	void SetCommandHandler(std::function<void(const std::string &line, uint64_t frame)> handler);
	uint64_t Frame() const { return frameNow_.load(); }

	// «Играть вне эфира»: a clip or an audio file input plays without going on air. Its sound is live in
	// its buses (Automix does not silence it) until it is stopped or reaches its end; the picture stays
	// where it is (not on air). Pause keeps it live (silent); Stop / the end give the sound back to
	// Automix. Play on an ended / stopped input starts it from the start. Any thread.
	enum class MediaOp { Play, Pause, Stop, Restart, Toggle };
	bool PlayOffAir(int index, MediaOp op);
	bool PlayingOffAir(int index) const;
	// Called on the engine thread for ShowScreen actions (screen id, input index).
	void SetScreenHandler(std::function<void(const std::string &, int)> handler);
	// Called on the engine thread for Record actions (operation, target input index).
	void SetRecordHandler(std::function<void(TriggerAction::RecordOp, int)> handler);
	// Called on the engine thread after a SendToGuest action was applied (Calls::ApplyGuestFeed):
	// the call input's index and the action (the program saves it).
	void SetGuestHandler(std::function<void(int, const TriggerAction &)> handler);
	// Called on the engine thread after a Route action changed an input's bus (input index, bus, on):
	// the program shows and saves it.
	void SetRouteHandler(std::function<void(int, int, bool)> handler);

	// Overlays: kOverlayChannels channels over the program (program.hpp), like vMix. Requests are
	// executed in the engine tick like CUT (also while a program fade runs), all of a tick in order.
	// Toggle with an input: that input on in the channel -> hide; otherwise put it in and show.
	// Toggle without one (-1): show / hide the channel's content. Sound: AFV inputs sound while shown.
	void SetOverlayTransition(int ch, OverlayTransition tr, uint32_t ms);
	OverlayTransition OverlayTransitionOf(int ch) const;
	uint32_t OverlayMs(int ch) const;
	void OverlayShow(int ch, int index = -1);
	void OverlayHide(int ch);
	void OverlayToggle(int ch, int index = -1);
	// a tile's overlay button: an input in ONE channel. On air in `ch` -> it goes out and the channel is left
	// empty when it is gone; otherwise it leaves every other channel (out with its transition, then empty)
	// and comes in on `ch`.
	void OverlayAssign(int ch, int index);
	void OverlaySetInput(int ch, int index); // content; shown at once if the channel is on
	int OverlayInput(int ch) const;          // content of the channel, -1 = none
	bool OverlayOnAir(int ch) const;         // shown or coming in (as of the last frame)
	bool OverlayDrawn(int ch) const;         // anything of it on the picture (also going out)
	bool InOverlay(int index) const;         // the input is on air in some overlay channel
	// Overlay preview (vMix: right click on an overlay button): the channel shown over PREVIEW as it would be
	// on air, never on air. op 0 off, 1 on, 2 toggle; index -1 = the channel's content. Showing the channel on
	// air takes it out of the preview; the next CUT / FADE / MERGE / stinger / T-bar takes every previewed
	// channel on air with its own transition, like vMix («an overlay that is being previewed will be sent to
	// the output automatically when the next transition or cut occurs»). Any thread.
	bool OverlayPreview(int ch, int index, int op);
	int OverlayPreviewInput(int ch) const; // -1 = not previewed
	bool AnyOverlayPreview() const;
	// PREVIEW as the operator sees it: the Preview input and the previewed overlay channels over it (a private
	// source; follows on the next frame; valid while the switcher lives)
	obs_source_t *PreviewView() const { return previewView_; }
	// The program without overlays (screens, multiview): a private source, valid while the switcher lives.
	obs_source_t *CleanProgram() const { return mix_->CleanSource(); }

	// Requests (any thread).
	void SetPreview(int index);
	void Cut();
	void Fade(uint32_t ms = 500);
	void Merge(uint32_t ms = 1000);                         // with the MERGE settings (SetMergeOptions)
	void Merge(uint32_t ms, const MergeOptions &own);       // with its own (command / hot key / MIDI)
	void SetMergeOptions(const MergeOptions &o);
	MergeOptions MergeDefaults() const;
	// The visible elements of an input's picture for MERGE: the input itself, then its visible layers
	// (layers of layers flattened, transforms composed), bottom first. Any thread.
	std::vector<MergeElement> MergeElements(int index) const;
	// T-bar: which transition the bar moves (FADE, or MERGE with the MERGE settings)
	void SetTBarTransition(MixTransition k) { tbarKind_ = (int)k; }
	MixTransition TBarTransition() const { return (MixTransition)tbarKind_.load(); }
	void Stinger(int slot); // slot 0..kStingerSlots-1; a slot without a clip does a CUT
	// T-bar: a manual FADE by a fader (like vMix). pos 0..1 = where the bar is (any thread). Moving the bar
	// away from the end it rests at starts a FADE of Preview at that level; at the other end the transition
	// is done (Preview on air, the former program to Preview) and the bar rests there - the next transition
	// goes back the other way; back at its rest end the transition is cancelled. Requests during it wait
	// (Preview) or finish it (CUT at once, FADE / MERGE over their length, a stinger as a CUT). Automix
	// sound follows the picture at the middle of the bar. While an automatic transition runs the bar waits.
	void SetTBar(float pos);
	float TBar() const { return tbarPos_.load(); }       // where the bar is (0..1)
	// where the bar is going: the position asked for and not yet taken by the engine frame, else TBar() (MIDI soft
	// takeover: a fader that sends faster than the frame rate is not lost)
	float TBarTarget() const
	{
		const float w = tbarWant_.load();
		return w >= 0.0f ? w : tbarPos_.load();
	}
	float TBarRest() const { return tbarRest_.load(); }  // the end it rests at (0 or 1)
	bool ManualTransition() const { return manual_.load(); }

	// Stinger slots (any thread): the decoded clip (nullptr = none), cut point in ms from its start,
	// whether its sound plays (into Мастер-стрим).
	void SetStinger(int slot, std::shared_ptr<const StingerClip> clip, uint32_t cutMs, bool audio);
	std::shared_ptr<const StingerClip> StingerOf(int slot) const;
	uint32_t StingerCutMs(int slot) const;
	bool StingerAudio(int slot) const;
	obs_source_t *StingerSoundSource() const; // the stinger's sound in the router (tests)
	float FadeLevel() const { return fadeLevel_.load(); } // running FADE / Merge 0..1 (tests)
	float StingerProgress() const { return stProgress_.load(); } // running stinger 0..1, -1 if none

	// State as of the last executed frame (any thread).
	int Program() const { return program_.load(); }
	int Preview() const { return preview_.load(); }
	bool Transitioning() const { return transitioning_.load(); }
	size_t PendingRequests() const;

	// Called on the engine thread after a request is executed (tests, UI refresh).
	void SetEventCallback(std::function<void(const Event &)> cb);

private:
	struct Request {
		enum class Kind { Preview, Cut, Fade, Merge, Stinger } kind;
		int index;
		uint32_t ms;
		bool ownMerge = false; // Merge: `merge` given by the caller, else the MERGE settings
		MergeOptions merge{};
	};
	struct OverlayRequest {
		enum class Kind { Show, Hide, Toggle, SetInput, Assign } kind;
		int ch;
		obs_source_t *input; // nullptr = the channel's content
	};
	struct OverlayState {
		obs_source_t *content = nullptr; // the input (its scene comes from scenes_); not referenced
		OverlayTransition tr = OverlayTransition::Fade;
		uint32_t ms = 500;
		bool on = false; // shown or coming in
	};
	// an on-air request (CUT, FADE, Merge, stinger): while a transition runs, the last click wins - it
	// replaces the on-air request still waiting (mutex held)
	void PushOnAirLocked(Request r);
	void RunOverlay(const OverlayRequest &r);
	void OverlayGo(int ch, bool in);
	uint32_t Frames(uint32_t ms) const;
	void EmitOverlay(Event::Kind kind, int ch);
	static void TickCallback(void *data, float seconds);
	void Tick();
	void Emit(Event::Kind kind);

	std::unique_ptr<ProgramMix> mix_; // channel 0: the program picture
	std::unique_ptr<AudioBus> bus_;
	std::vector<obs_source_t *> sources_; // the inputs themselves (scenes hold the references)
	std::vector<std::vector<Trigger>> triggers_;
	std::vector<Trigger> globalTriggers_;
	struct Scheduled {
		uint64_t due; // os_gettime_ns
		TriggerAction action;
		obs_source_t *self;
	};
	std::vector<Scheduled> scheduled_;
	std::function<void(const std::string &, uint64_t)> onCommand_;
	std::vector<std::string> commandsDue_;     // command lines of this tick (run after the lock)
	std::atomic<uint64_t> frameNow_{0};
	uint64_t tickNs_ = 0;                      // when this tick started (delays count from it)
	std::atomic<float> tickSeconds_{0.0f};     // engine time since the last tick (more than a frame when frames were late)
	int endOld_ = -1, endNew_ = -1;            // a transition running: OffAirEnd / OnAirEnd at its end
	obs_source_t *lastPreview_ = nullptr;      // PreviewIn / PreviewOut
	std::vector<obs_source_t *> offAirLive_;   // inputs playing off air (PlayOffAir)
	void ScheduleLocked(const Trigger &t, obs_source_t *self, uint64_t now);
	void FireLocked(int index, TriggerEvent ev);
	void FireEndLocked(int oldProgram, int newProgram);
	void CheckOffAirLocked();
	void TickLocked();
	void RunDueLocked();
	std::function<void(const std::string &, int)> onScreen_;
	std::function<void(TriggerAction::RecordOp, int)> onRecord_;
	std::function<void(int, const TriggerAction &)> onGuest_;
	std::function<void(int, int, bool)> onRoute_;
	std::atomic<uint32_t> cutRampMs_{40};
	struct StingerSlot {
		std::shared_ptr<const StingerClip> clip;
		uint32_t cutMs = 0;
		bool audio = true;
	};
	StingerSlot stingers_[kStingerSlots];
	std::unique_ptr<StingerSound> stingerSound_;
	/* the running stinger (engine thread) */
	std::shared_ptr<const StingerClip> stClip_;
	bool stActive_ = false;
	bool stCutDone_ = false;
	uint32_t stFrame_ = 0, stTotal_ = 0, stCut_ = 0;
	double stProgFps_ = 30.0;
	void StingerCut();
	void StingerTick();
	std::atomic<float> fadeLevel_{0.0f};
	std::atomic<float> tbarPos_{0.0f}, tbarWant_{-1.0f}, tbarRest_{0.0f};
	std::atomic<bool> manual_{false};
	bool manualSoundIn_ = false;
	void TBarMove(float pos);
	void ManualFinish(bool byBar);
	std::atomic<float> stProgress_{-1.0f};
	std::map<obs_source_t *, bool> mediaEnded_; // inputs with «video ended» triggers: ended last tick
	void CheckMediaEnded();
	void CheckTimers(); // timers of title inputs (titles.hpp): advance one tick, fire their triggers
	uint32_t titleOut_[kOverlayChannels] = {}; // a title playing its out animation: ticks until the channel goes
	uint32_t titleWait_ = 0;      // the program's title plays its Out before a CUT / FADE: ticks left
	bool titleWaitDone_ = false;  // its Out has played: the waiting request runs now
	uint32_t clipWait_ = 0;       // the clip being taken jumps to its start: ticks left to wait for that frame
	int clipWaitIndex_ = -1;      // its input
	bool clipWaitDone_ = false;   // the frame is on screen (or the wait is over): the waiting request runs now
	void FireTriggers(int oldProgram, int newProgram);
	void RunAction(const TriggerAction &a, obs_source_t *self);
	int IndexOf(obs_source_t *s) const;
	std::vector<MergeElement> MergeElementsLocked(int index) const;
	void StartMergeLocked(int from, int to, const MergeOptions &o); // after StartFade / StartManual (Merge)
	MergeOptions mergeDefaults_;
	std::atomic<int> tbarKind_{0};
	struct LayerSlot {
		LayerSpec spec;
		obs_source_t *src = nullptr;      // our layer source (referenced)
		obs_sceneitem_t *item = nullptr;  // its item in the host scene
	};
	std::vector<std::array<LayerSlot, kMaxLayers>> layers_; // per input
	bool ContainsLocked(obs_source_t *a, obs_source_t *b, int depth) const;
	void ClearLayerLocked(int index, int slot);
	void ReorderLayersLocked(int index);
	void ApplyLayerLocked(int index, int slot, bool animate);
	void UpdateSoundFollowersLocked(uint32_t rampMs);
	bool LayerVisibleLocked(int index, int slot, int op); // op 0 off, 1 on, 2 toggle
	void DropLayersOfLocked(int index);
	struct BaseState {
		LayerSpec spec;
		obs_source_t *opacity = nullptr; // our filter on the input source while opacity < 1 (referenced)
		uint32_t w = 0, h = 0;           // the source size the transform was computed for
	};
	std::vector<BaseState> base_; // per input
	void ApplyBaseLocked(int index);
	void CheckBaseSizesLocked(); // tick: a source changed its size -> the base transform again
	std::vector<obs_scene_t *> scenes_;
	std::vector<std::string> names_;
	mutable std::mutex mutex_;
	std::deque<Request> queue_;
	TakeSpec defaultTake_{TakeKind::Cut, 0};
	void QueueTakeLocked(int index, TakeSpec resolved);
	TakeSpec InputTakeLocked(int index) const;
	std::deque<OverlayRequest> overlayQueue_;
	OverlayState overlays_[kOverlayChannels];
	std::atomic<bool> overlayOn_[kOverlayChannels] = {};
	std::atomic<bool> overlayDrawn_[kOverlayChannels] = {};
	obs_source_t *overlayPreview_[kOverlayChannels] = {}; // previewed input per channel; not referenced
	bool overlayClearOnGone_[kOverlayChannels] = {};      // the channel's content goes when its picture is gone
	/* the overlay preview plays like on air, again and again: in (its transition; a title its In), held,
	 * out, a pause. Per channel: when the cycle started, the part it is in, the title / clip it moves */
	uint64_t ovPvStart_[kOverlayChannels] = {};
	int ovPvSeg_[kOverlayChannels] = {};
	obs_source_t *ovPvSrc_[kOverlayChannels] = {}; // not referenced
	bool ovPvTitle_[kOverlayChannels] = {};        // its title is played by the preview (TitlePreviewPlay)
	std::atomic<int> previewCount_{0};
	void UpdatePreviewViewLocked();   // tick: what PreviewView draws
	obs_source_t *previewView_ = nullptr;
	static obs_source_t *CreatePreviewView();
	// overlays: (scene, progress 0..1 of its transition, slide) in channel order
	struct PreviewOverlay {
		obs_source_t *scene;
		float t;
		bool slide;
	};
	static void PreviewViewSet(obs_source_t *view, obs_source_t *base, const std::vector<PreviewOverlay> &overlays);
	std::function<void(const Event &)> onEvent_;
	std::atomic<int> program_{-1};
	std::atomic<int> preview_{-1};
	std::atomic<bool> transitioning_{false};
	int fadeTarget_ = -1;
	uint64_t frame_ = 0;
};

// media/play|pause|stop|restart|toggle <input>: Switcher::PlayOffAir (core/triggers.cpp)
void RegisterMediaCommands(Switcher *sw);

} // namespace myobs
