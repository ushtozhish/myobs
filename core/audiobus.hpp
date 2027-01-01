// MyOBS audio routing: buses and audio devices, separate from the picture.
//
// libobs mixes into the output the sound of the sources in the output channels and of everything
// their active trees enumerate; a source met in two trees is mixed on its own, bypassing both.
// So the picture and the sound are split:
//   * channel 0 holds the program picture (ProgramMix). It enumerates nothing, so the video chain
//     adds no sound; inputs on air are activated as its active children (clips play, cameras run).
//   * channel 1 holds the audio router (this class's source): a composite audio source.
//
// Buses: up to 6 (libobs mixes). Bus 0 «Мастер-стрим» is what the stream and the recording get;
// buses 1.. (A, B, ...) are further mixes (extra recording tracks, monitoring, PA).
// Each input routes to any set of buses and any set of audio devices («кубики» of the routing
// matrix); each bus can also be sent to devices. Automix (vMix «Auto mixing», formerly AFV): the input
// sounds only while its picture is on air; on every transition its sound fades in / out over the
// transition time (CUT: a short ramp, Switcher::SetCutRampMs). Gains move with ramps (no clicks).
// Each bus has a master level and mute (its meter is taken after them) and goes to its libobs mix
// («стрим и запись»), to devices and to calls (sinks «call:…», or all of them). Monitoring device
// (the operator's headphones, like a console): it hears its monitor source (bus M by default, post bus
// fader, or another bus, or nothing) on top of what is routed to it; while any input has PFL on it
// hears only the PFL inputs, before their faders, instead.
//
// Timing: every input is taken by its timestamp in the same engine audio tick, so everything sent
// to one bus or one device is summed sample-exactly - inputs never cut into each other.
// Every input is held one tick (21 ms) and output a tick later: the router then knows whether the
// input's sound continues, and fades it out at the end of a tick before its sound stops, or in at
// the start of the tick where it begins - no source (clip, NDI, camera, call) can make a click by a
// missing tick or a hard start. The whole sound is 21 ms behind its timestamps. Each device
// has its own clock: its sink keeps a constant delay with a drift buffer (drift.hpp).
#pragma once

#include <obs.h>

#include "audiofx.hpp"

#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

namespace myobs {

constexpr int kMaxBuses = 8;    // Мастер + A..G (vMix)
constexpr int kOutputMixes = 6; // libobs mixes: buses 0..5 can go to «стрим и запись» (stream / tracks)
constexpr const char *kCallSinkPrefix = "call:";

void RegisterCoreSources(); // once, after obs_startup

/* Receiver of one tick of stereo audio (48 kHz) for an audio device (or a test). */
class AudioSink {
public:
	virtual ~AudioSink() = default;
	virtual void Push(const float *l, const float *r, size_t frames) = 0; /* engine audio thread */
	/* the engine time (libobs timestamp) of the tick about to be pushed; before Push, 0 = unknown */
	virtual void TickTime(uint64_t tsNs) { (void)tsNs; }
};

/* A source has sound for the router. (A clip renders its sound itself, tick by tick, through a
 * companion source it hands out with the proc "get_sound_source" - the libobs queue dropped
 * pieces of it. The clip's fader still applies.) */
inline bool SourceHasAudio(obs_source_t *s)
{
	return s && (obs_source_get_output_flags(s) & OBS_SOURCE_AUDIO) != 0;
}

/* Console fader taper, shared by the fader widgets and the fader automation: position 0..1 along the
 * fader <-> dB; 0 dB sits at 3/4 of the travel; at or below kFaderMinDb = −∞. Automation moves the
 * fader evenly along this travel, as a hand would. */
constexpr double kFaderMinDb = -90.0, kFaderMaxDb = 10.0;
inline double FaderPosFromDb(double db)
{
	static const double t[][2] = {{0.0, kFaderMinDb}, {0.04, -60}, {0.14, -40}, {0.25, -30}, {0.38, -20},
				      {0.54, -10},        {0.645, -5}, {0.75, 0},   {0.875, 5},  {1.0, kFaderMaxDb}};
	db = db < kFaderMinDb ? kFaderMinDb : db > kFaderMaxDb ? kFaderMaxDb : db;
	for (int i = 1; i < 10; i++)
		if (db <= t[i][1])
			return t[i - 1][0] + (t[i][0] - t[i - 1][0]) * (db - t[i - 1][1]) / (t[i][1] - t[i - 1][1]);
	return 1.0;
}
inline double FaderDbFromPos(double p)
{
	static const double t[][2] = {{0.0, kFaderMinDb}, {0.04, -60}, {0.14, -40}, {0.25, -30}, {0.38, -20},
				      {0.54, -10},        {0.645, -5}, {0.75, 0},   {0.875, 5},  {1.0, kFaderMaxDb}};
	p = p < 0.0 ? 0.0 : p > 1.0 ? 1.0 : p;
	if (p < 0.004)
		return kFaderMinDb;
	for (int i = 1; i < 10; i++)
		if (p <= t[i][0])
			return t[i - 1][1] + (t[i][1] - t[i - 1][1]) * (p - t[i - 1][0]) / (t[i][0] - t[i - 1][0]);
	return kFaderMaxDb;
}

class AudioBus {
public:
	AudioBus();
	~AudioBus(); // takes the router out of the output first
	AudioBus(const AudioBus &) = delete;
	AudioBus &operator=(const AudioBus &) = delete;

	/* inputs: routes = bit per bus (bit 0 = Мастер-стрим) */
	void Add(obs_source_t *input, uint32_t routes = 0x1, bool afv = true);
	void Remove(obs_source_t *input);
	void SetRoute(obs_source_t *input, int bus, bool on);
	uint32_t Routes(obs_source_t *input) const;
	// the name of an input (not a call) that goes to both buses ("" none): a bus cut out of the other would
	// take its voice too (echo cancellation of a bus, aec_ui.hpp)
	std::string SharedInput(int busA, int busB) const;
	void SetAfv(obs_source_t *input, bool afv);
	bool Afv(obs_source_t *input) const;
	void SetAutomix(obs_source_t *input, bool on) { SetAfv(input, on); } // «Автомикс» = AFV
	bool Automix(obs_source_t *input) const { return Afv(input); }

	/* audio devices (or any sink): keyed by id */
	void AddSink(const std::string &id, std::shared_ptr<AudioSink> sink);
	void RemoveSink(const std::string &id);
	void SetInputToSink(obs_source_t *input, const std::string &id, bool on);
	bool InputToSink(obs_source_t *input, const std::string &id) const;
	void SetBusToSink(int bus, const std::string &id, bool on);
	bool BusToSink(int bus, const std::string &id) const;
	// Mix-minus of a sink (a call's return feed): these inputs are taken out of everything the sink gets
	// - of each bus sent to it, also where they come through a bus mixed into Мастер («M») - while they
	// stay in the buses themselves (the stream still has the guest). A call's sink gets its call input
	// (Calls::Attach). Inputs are not referenced; a removed input leaves every list.
	void SetSinkMinus(const std::string &id, std::vector<obs_source_t *> inputs);
	std::vector<obs_source_t *> SinkMinus(const std::string &id) const;
	// The sink's mix-minus on (default) or off (it gets the buses with those inputs in). Changing it, or
	// the buses a sink gets, crossfades over kSinkFadeMs (no click when a guest's return changes live).
	void SetSinkMinusEnabled(const std::string &id, bool on);
	bool SinkMinusEnabled(const std::string &id) const;
	static constexpr float kSinkFadeMs = 30.0f;

	// Fader automation (triggers, «volume … за N с»): moves the input's REAL fader - the source's
	// volume, which the tile and mixer faders show - in dB over rampMs, a step per engine audio tick
	// (the router ramps a clip's own sound inside the tick). remember: keep the fader position from
	// before the first remembered move, for RestoreVolume («как было»). fromSilence: the fader jumps to
	// −∞ first. Moving the fader by hand (any other volume change) stops a running move.
	void RampVolume(obs_source_t *input, float target, uint32_t rampMs, bool fromSilence = false, bool remember = false);
	// Back to the remembered fader position (or stays where it is if none), over rampMs.
	void RestoreVolume(obs_source_t *input, uint32_t rampMs, bool fromSilence = false);
	bool VolumeRamping(obs_source_t *input) const;
	// What the router applies on top of the fader: the automix gain (0..1), for meters.
	float MixGain(obs_source_t *input) const;

	// Buses: master level (linear, ramped without clicks) and mute, applied to the bus mix - its
	// libobs mix (stream, recording track) and every device / call it is sent to.
	void SetBusLevel(int bus, float level);
	float BusLevel(int bus) const;
	void SetBusMute(int bus, bool mute);
	bool BusMute(int bus) const;
	// Destination «стрим и запись»: the bus goes into its libobs mix (on by default).
	void SetBusToOutput(int bus, bool on);
	bool BusToOutput(int bus) const;
	// Calls are sinks with ids starting with kCallSinkPrefix; «все звонки» sends the bus to every one
	// of them, also to calls added later.
	void SetBusToAllCalls(int bus, bool on);
	bool BusToAllCalls(int bus) const;
	std::vector<std::string> SinkIds() const;
	// Bus meter: highest linear peak per channel (after level and mute) since the last call.
	void TakeBusPeak(int bus, float &l, float &r);

	// Solo (vMix «Solo»; SetPfl = the same flag): while any input or bus is soloed, the headphones
	// (the monitoring device) hear only the soloed inputs and buses instead of their source.
	// Inputs: SoloMode AFL (after the fader and «Звук», before automix - default, like vMix) or PFL
	// (before trim, fader, «Звук» and automix). Buses: after their fader.
	enum class SoloMode { Afl, Pfl };
	void SetSoloMode(SoloMode m);
	SoloMode GetSoloMode() const;
	void SetPfl(obs_source_t *input, bool on);
	bool Pfl(obs_source_t *input) const;
	void SetSolo(obs_source_t *input, bool on) { SetPfl(input, on); }
	bool Solo(obs_source_t *input) const { return Pfl(input); }
	void ClearSolo(); // every input and bus
	bool AnyPfl() const; // any solo (inputs or buses)
	bool AnySolo() const { return AnyPfl(); }
	void SetBusSolo(int bus, bool on);
	bool BusSolo(int bus) const;
	// The headphones: the monitoring device (sink id, "" = none), its level (linear, on everything
	// sent to that device) and its source while nothing is soloed: a bus (0 = Мастер, default) or -1.
	void SetPflSink(const std::string &id);
	std::string PflSink() const;
	void SetHeadphonesSink(const std::string &id) { SetPflSink(id); }
	std::string HeadphonesSink() const { return PflSink(); }
	void SetHeadphonesLevel(float level);
	float HeadphonesLevel() const;
	void SetMonitorBus(int bus);
	int MonitorBus() const;
	bool MonitorHearsPfl() const { return AnyPfl(); }
	// Headphones meter: highest linear peak per channel since the last call.
	void TakeHeadphonesPeak(float &l, float &r);

	// Bus «M» button (vMix): bus 1.. is also summed into the Мастер bus (after its own fader), so
	// Master and the headphones hear it.
	void SetBusToMaster(int bus, bool on);
	bool BusToMaster(int bus) const;

	// Input strip: trim (linear gain before the fader, 0..~16 = +24 dB), balance (-1 left .. 1 right)
	// and the send level to each bus (linear, 1 = as the fader). All ramped within a tick (no clicks).
	// The trim is the first stage of the input's processing (fx::InputChain: gain -> gate -> EQ ->
	// compressor -> limiter), which runs before its fader for every kind of input.
	void SetTrim(obs_source_t *input, float gain);
	float Trim(obs_source_t *input) const;
	// The processing of a bus (gain -> gate -> EQ -> compressor -> limiter on the bus sum, before the
	// bus fader and mute; it reaches everything the bus feeds). Always there (all off by default).
	std::shared_ptr<fx::Chain> BusFx(int bus) const;
	void SetBalance(obs_source_t *input, float pan);
	float Balance(obs_source_t *input) const;
	void SetSendLevel(obs_source_t *input, int bus, float level);
	float SendLevel(obs_source_t *input, int bus) const;

	// Picture on air changed: `program` (and `incoming` during a fade) get AFV sound; gains move
	// over rampMs.
	void SetPicture(obs_source_t *program, obs_source_t *incoming, uint32_t rampMs);
	// Overlay channel `ch` (0..3) shows `input` (nullptr = nothing): its AFV sound follows the overlay
	// like the program picture, over rampMs.
	void SetOverlayPicture(int ch, obs_source_t *input, uint32_t rampMs);
	// Layers (layers.hpp): the sound of `followers` goes with `host` - while the host's picture is on
	// air (program, incoming, overlay) their Automix counts as on air too. Replaces the host's list.
	void SetSoundFollowers(obs_source_t *host, std::vector<obs_source_t *> followers, uint32_t rampMs);
	// «Играть вне эфира» (Switcher::PlayOffAir): the input's Automix counts as on air while `on` - its
	// sound is live in its buses with the picture off air. Over rampMs.
	void SetLive(obs_source_t *input, bool on, uint32_t rampMs);

	// Screen buses (screenfeeds.hpp): the input's sound also goes into these buses because a screen
	// shows it - independent of its routes and automix (it sounds there while off air), after its trim,
	// effects, fader and «Звук». Each bus fades in / out over rampMs (a step per sample). A bus the input
	// also reaches through its routes takes the louder of the two (never doubled). 0 = none.
	void SetScreenSound(obs_source_t *input, uint32_t buses, uint32_t rampMs);
	uint32_t ScreenSound(obs_source_t *input) const;

	// Tap of one input (per-input recording): every tick its own sound after its fader and mute,
	// before AFV, automation and buses (silence while it has none). nullptr removes it.
	void SetInputTap(obs_source_t *input, std::shared_ptr<AudioSink> tap);

	// Tests: log every input's part of the tick when the Мастер-стрим mix jumps by more than this (0 = off).
	static void SetDebugStep(float threshold);

	// Two-layer meter of an input (linear peaks per channel since the last call): pre = its own signal
	// after trim, before the fader («Звук», automix) - moves also with the fader at −∞; post = what
	// goes to the mix: after the fader, «Звук», automix and balance. 0 if none.
	void TakeInputLevels(obs_source_t *input, float pre[2], float post[2]);

	// Meter for inputs that render their own sound (libobs meters see only queued sound):
	// highest linear peak (after the fader) since the last call, 0 if none.
	static float TakeInputPeak(obs_source_t *input);
	static void TakeInputPeakStereo(obs_source_t *input, float &l, float &r);

	// Called by the router source (audio thread).
	bool Render(uint64_t *tsOut, obs_source_audio_mix *out, uint32_t mixers, size_t channels, size_t sampleRate);
	void Enum(obs_source_enum_proc_t cb, void *param);

	/* PFL of a queued input: its sound as it arrives (before the fader), one tick taken per router tick */
	struct PflFifo {
		std::mutex m;
		std::vector<float> ch[2];
		bool primed = false;
		void Push(const float *l, const float *r, size_t frames);
		void TakeAdd(float *l, float *r, size_t frames);
	};

private:
	struct Input {
		obs_source_t *source; // referenced
		uint32_t routes;
		bool afv;
		std::set<std::string> sinks;
		float gain;   // current
		float target; // 0 or 1
		float step;   // per sample
		/* one tick of look-ahead (edges without clicks): the tick being output and whether the
		 * input had sound in the tick before it */
		std::vector<float> held[2];
		obs_source_t *sound = nullptr; // referenced: the clip's self-rendering sound source
		float vol = -1.0f;             // the fader applied to `sound` (last tick)
		bool heldPresent = false;
		bool beforePresent = false;
		bool pfl = false; // solo
		bool live = false; // played off air: sounds as if on air (SetLive)
		float pan = 0.0f, panNow = 0.0f;
		float send[kMaxBuses] = {1, 1, 1, 1, 1, 1, 1, 1};
		float sendNow[kMaxBuses] = {1, 1, 1, 1, 1, 1, 1, 1};
		std::shared_ptr<PflFifo> pflFifo; // queued inputs with PFL on: fed by a capture callback
		std::shared_ptr<AudioSink> tap;    // per-input recording
		/* self-rendering sound: its processing (the router runs it) and its delay line (the sync offset) */
		std::shared_ptr<fx::Chain> chain;
		std::deque<float> delayLine[2];
		size_t delayWant = 0;   // samples
		int64_t delayDrain = 0; // samples of sound still in the delay line after the clip stopped giving sound
		int64_t delayFadeAt = -1; // output samples until the sound comes back after a delay change (fades in), -1 none
		/* screen buses: per-bus gain (0..1) moving to its target, and the gains of the held tick */
		uint32_t scrMask = 0;
		float scr[kMaxBuses] = {};
		float scrTarget[kMaxBuses] = {};
		float scrStep[kMaxBuses] = {};
		float heldScr0[kMaxBuses] = {}, heldScr1[kMaxBuses] = {};
		std::vector<float> heldAuto; // the automix gain of the held tick, per sample
	};
	static void SelfProcess(Input &in, float buf[2][AUDIO_OUTPUT_FRAMES], size_t sampleRate, uint64_t ts);
	struct BusState {
		float level = 1.0f;
		float gain = 1.0f; // applied now (ramps to mute ? 0 : level)
		bool mute = false;
		bool toOutput = true;
		bool allCalls = false;
		bool solo = false;
		bool toMaster = false;
		float peak[2] = {0.0f, 0.0f};
	};
	struct Sink {
		std::shared_ptr<AudioSink> sink;
		uint32_t buses = 0; // buses sent to this device
		std::vector<obs_source_t *> minus; // mix-minus: these inputs never reach this sink
		fx::Chain::ProcessorPtr minusFx[kMaxBuses]; // mix-minus: its own run of each bus's processing
		bool minusOn = true;               // the mix-minus is used (SetSinkMinusEnabled)
		float gPlain[kMaxBuses] = {};      // gain of each bus as it is (crossfaded, audio thread)
		float gMinus[kMaxBuses] = {};      // gain of each bus without the minus inputs
	};
	void Retarget(Input &in, uint32_t rampMs, size_t sampleRate);
	static void PflCapture(void *param, obs_source_t *, const struct audio_data *data, bool muted);
	static void PreCapture(void *param, obs_source_t *source, const struct audio_data *data, bool muted);
	static void StopPfl(Input &in);
	Input *Find(obs_source_t *s);
	const Input *Find(obs_source_t *s) const;
	static void KeepMixActive(void *, size_t, struct audio_data *) {}

	obs_source_t *bus_ = nullptr;
	void *link_ = nullptr; // BusLink, owned by the router source
	mutable std::mutex mutex_;
	std::vector<Input> inputs_;
	std::map<std::string, Sink> sinks_;
	BusState busState_[kMaxBuses];
	std::shared_ptr<fx::Chain> busFx_[kMaxBuses];
	std::string pflSink_;
	int monitorBus_ = 0;
	SoloMode soloMode_ = SoloMode::Afl;
	float hpLevel_ = 1.0f, hpGain_ = 1.0f;
	float hpPeak_[2] = {0.0f, 0.0f};
	/* fader automation: own lock, the volume is set outside mutex_ */
	struct VolumeRamp {
		double fromPos = 0.0, toPos = 0.75; // along the fader travel (FaderPosFromDb)
		float target = 1.0f;
		uint64_t start = 0, ns = 1;
		float last = -1.0f; // what the ramp set last (a different volume = moved by hand)
	};
	void StepVolumes();
	mutable std::mutex rampMutex_;
	std::map<obs_source_t *, VolumeRamp> ramps_;
	std::map<obs_source_t *, float> savedVolume_;
	obs_source_t *program_ = nullptr;
	obs_source_t *incoming_ = nullptr;
	obs_source_t *overlays_[4] = {}; // inputs shown in the overlay channels (AFV follows them too)
	std::map<obs_source_t *, std::vector<obs_source_t *>> followers_; // host -> its layers with sound
	obs_source_t *clock_ = nullptr; // silent queued source: its timestamp is the start of the tick
	uint64_t clockNext_ = 0;
	uint64_t lastTs_ = 0; // timestamp of the last tick output (a tick with no input sound still goes out)
};

} // namespace myobs
