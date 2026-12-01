// MyOBS switcher core: Preview / Program, CUT and Fade on a frame boundary.
//
// Every input is a scene (an input can hold layers). The program output (channel 0) is one transition
// source (ProgramMix, our own CUT / FADE). UI calls (Cut, Fade, SetPreview) only enqueue requests; they are executed in the engine's
// tick, before the frame is rendered, one request per frame. A click during a running fade is kept in
// the queue and executed when the fade ends - never lost, never mixed into the running transition.
#pragma once

#include <obs.h>

#include "audiobus.hpp"
#include "program.hpp"
#include "triggers.hpp"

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
		enum class Kind { Cut, FadeStart, FadeEnd, Preview, OverlayIn, OverlayOut, OverlayGone } kind;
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
	// Removes an input that is not on air and not in a running fade. Returns false if refused.
	bool RemoveInput(int index);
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
	AudioBus &Audio() { return *bus_; }
	obs_source_t *InputSource(int index) const; // the input itself (not its scene)

	// Triggers of an input (see triggers.hpp); replaced as a whole.
	void SetTriggers(int index, std::vector<Trigger> triggers);
	std::vector<Trigger> Triggers(int index) const;
	// Runs an input's triggers of one event now, as if it went on (or off) air (command «trigger»).
	bool FireInputTriggers(int index, TriggerEvent event);
	// Called on the engine thread for ShowScreen actions (screen id, input index).
	void SetScreenHandler(std::function<void(const std::string &, int)> handler);
	// Called on the engine thread for Record actions (operation, target input index).
	void SetRecordHandler(std::function<void(TriggerAction::RecordOp, int)> handler);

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
	void OverlaySetInput(int ch, int index); // content; shown at once if the channel is on
	int OverlayInput(int ch) const;          // content of the channel, -1 = none
	bool OverlayOnAir(int ch) const;         // shown or coming in (as of the last frame)
	bool OverlayDrawn(int ch) const;         // anything of it on the picture (also going out)
	bool InOverlay(int index) const;         // the input is on air in some overlay channel
	// The program without overlays (screens, multiview): a private source, valid while the switcher lives.
	obs_source_t *CleanProgram() const { return mix_->CleanSource(); }

	// Requests (any thread).
	void SetPreview(int index);
	void Cut();
	void Fade(uint32_t ms = 500);

	// State as of the last executed frame (any thread).
	int Program() const { return program_.load(); }
	int Preview() const { return preview_.load(); }
	bool Transitioning() const { return transitioning_.load(); }
	size_t PendingRequests() const;

	// Called on the engine thread after a request is executed (tests, UI refresh).
	void SetEventCallback(std::function<void(const Event &)> cb);

private:
	struct Request {
		enum class Kind { Preview, Cut, Fade } kind;
		int index;
		uint32_t ms;
	};
	struct OverlayRequest {
		enum class Kind { Show, Hide, Toggle, SetInput } kind;
		int ch;
		obs_source_t *input; // nullptr = the channel's content
	};
	struct OverlayState {
		obs_source_t *content = nullptr; // the input (its scene comes from scenes_); not referenced
		OverlayTransition tr = OverlayTransition::Fade;
		uint32_t ms = 500;
		bool on = false; // shown or coming in
	};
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
	struct Scheduled {
		uint64_t due; // os_gettime_ns
		TriggerAction action;
		obs_source_t *self;
	};
	std::vector<Scheduled> scheduled_;
	std::function<void(const std::string &, int)> onScreen_;
	std::function<void(TriggerAction::RecordOp, int)> onRecord_;
	std::map<obs_source_t *, bool> mediaEnded_; // inputs with «video ended» triggers: ended last tick
	void CheckMediaEnded();
	void FireTriggers(int oldProgram, int newProgram);
	void RunAction(const TriggerAction &a, obs_source_t *self);
	int IndexOf(obs_source_t *s) const;
	std::vector<obs_scene_t *> scenes_;
	std::vector<std::string> names_;
	mutable std::mutex mutex_;
	std::deque<Request> queue_;
	std::deque<OverlayRequest> overlayQueue_;
	OverlayState overlays_[kOverlayChannels];
	std::atomic<bool> overlayOn_[kOverlayChannels] = {};
	std::atomic<bool> overlayDrawn_[kOverlayChannels] = {};
	std::function<void(const Event &)> onEvent_;
	std::atomic<int> program_{-1};
	std::atomic<int> preview_{-1};
	std::atomic<bool> transitioning_{false};
	int fadeTarget_ = -1;
	uint64_t frame_ = 0;
};

} // namespace myobs
