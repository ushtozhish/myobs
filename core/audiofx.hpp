// MyOBS sound processing of one input or one bus («Обработка»), in this fixed order:
//   gain (trim) -> channels (L / R routing, phase) -> noise gate -> parametric EQ (up to 8 bands)
//   -> compressor -> reverb -> limiter
// Inputs: then the fader, «Звук», automix, buses. Buses: the bus sum goes through it, then the bus
// fader and mute, then everything the bus feeds (stream / recording mixes, devices, calls).
//
// Where it runs (one chain per input, the same for every input type):
//  - an input whose sound libobs queues (microphone, camera, NDI, call, Zoom, browser): a private
//    libobs audio filter «myobs_input_fx» on the input itself - libobs runs it before its fader;
//  - an input that renders its own sound (a clip): the router runs the chain on the clip's tick
//    before the fader (AudioBus::SelfProcess);
//  - a bus: the router runs the bus chain on the bus sum before the bus fader.
//
// DSP: biquads (RBJ cookbook) with double coefficients and state, coefficients recomputed every
// 16 samples from smoothed parameters (no zipper noise, no clicks); band on / off and type changes
// cross-fade; gate, compressor and limiter on / off cross-fade over ~10 ms. The limiter is a
// look-ahead brickwall (1–5 ms) on sample peaks plus inter-sample estimates: its output never goes
// over the ceiling. Stereo-linked detectors. Parameters are set from the UI thread at any time.
#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

struct obs_source;
typedef struct obs_source obs_source_t;

namespace myobs::fx {

constexpr int kMaxBands = 8;
constexpr int kMaxChannels = 8;
// Every gain of the sound (an input's trim, the bus / Master gain, the compressor's makeup, a send to a
// bus): up to +40 dB; the bottom of a gain control is −∞ (its value at kGainMinDb or below = silence).
constexpr double kGainMaxDb = 40.0;
constexpr double kGainMaxLin = 100.0; // +40 dB
constexpr double kGainMinDb = -60.0;
constexpr double kEqOutputDb = 24.0; // the EQ's output gain: ±24 dB

enum class BandType : int { Bell = 0, LowShelf, HighShelf, LowCut, HighCut, Notch };
// The channels block: what reaches the left and the right channel (a stereo mic with one live side: «left to both»)
enum class ChannelMode : int { Stereo = 0, LeftBoth, RightBoth, Swap, Mono };
const char *ChannelModeKey(ChannelMode m); // "stereo", "left", "right", "swap", "mono"
bool ChannelModeFromKey(const char *key, ChannelMode &out);
const char *BandTypeKey(BandType t); // "bell", "lowshelf", ... (saved, commands)
bool BandTypeFromKey(const char *key, BandType &out);

struct Band {
	bool on = true;
	BandType type = BandType::Bell;
	double freq = 1000.0; // Hz
	double gain = 0.0;    // dB (bell, shelves)
	double q = 0.707;     // bell / notch / shelves / 12 dB cuts
	int slope = 12;       // cuts: 12, 24 or 48 dB/oct
};

struct Params {
	double trim = 1.0; // linear gain before everything (input gain / bus gain), 0..100 (+40 dB)
	bool bypass = false; // all effects off at once (the gain stays)

	ChannelMode channels = ChannelMode::Stereo; // not bypassed: it fixes the signal, not an effect
	bool invertL = false, invertR = false;      // phase of the left / right channel

	bool gateOn = false;
	double gateThreshold = -50.0; // dBFS
	double gateAttack = 1.0;      // ms
	double gateHold = 80.0;       // ms
	double gateRelease = 150.0;   // ms
	double gateRange = -60.0;     // dB attenuation while closed (-90 = mute)

	bool eqOn = false;
	int bands = 0; // bands in use (0..8)
	std::array<Band, kMaxBands> band{};
	double eqOutput = 0.0; // dB, the EQ's output gain after its bands (±24, only while the EQ is on)

	bool compOn = false;
	double compThreshold = -18.0; // dBFS
	double compRatio = 3.0;       // :1
	double compAttack = 10.0;     // ms
	double compRelease = 120.0;   // ms
	double compKnee = 6.0;        // dB
	double compMakeup = 0.0;      // dB (-12..+40)

	bool revOn = false;
	double revRoom = 0.5;     // size of the room 0..1 (the length of its reflections)
	double revDecay = 1.6;    // s, the tail (RT60), 0.2..10
	double revPreDelay = 15;  // ms before the reflections, 0..200
	double revDamp = 0.4;     // 0..1: how fast the highs die (a dull, carpeted room = 1)
	double revWidth = 1.0;    // 0 mono .. 1 wide
	double revMix = 0.25;     // 0 dry .. 1 only the reverb
	bool revSolo = false;     // listening to the reverb alone (as mix 1), not saved

	bool limOn = false;
	double limCeiling = -1.0;  // dBFS
	double limRelease = 60.0;  // ms
	double limLookahead = 2.0; // ms (1..5)

	bool Routing() const { return channels != ChannelMode::Stereo || invertL || invertR; }
	bool AnyEffect() const { return Routing() || (!bypass && (gateOn || (eqOn && (bands > 0 || eqOutput != 0.0)) || compOn || revOn || limOn)); }
	void Clamp();
};

// The first stage of an input, before its echo cancellation: the channels (routing, phase) and the gain (trim),
// ramped from `trimNow` (updated) to p.trim over the buffer
void PreStage(const Params &p, float *const *data, size_t channels, size_t frames, double &trimNow);

// Presets of the EQ (bands only): "voice", "music", "phone", "flat"
bool EqPreset(const char *key, Params &p);
// Presets of the reverb (its knobs, not on / off): "room", "studio", "hall", "plate", "church"
bool ReverbPreset(const char *key, Params &p);
// The preset the reverb's knobs are at now ("" = none: the operator's own)
const char *ReverbPresetOf(const Params &p);
// The reverb's answer to a click (no dry sound, no mix): left / right at `rate` for `seconds` - the same lines
// as the processor's (for the picture of the tail in the sound window and the tests)
void ReverbImpulse(const Params &p, double rate, double seconds, std::vector<float> &left, std::vector<float> &right);
// Reverb time of a comb filter of `delay` seconds with feedback g: the feedback for a wanted RT60
double ReverbFeedback(double delaySec, double rt60);

// Static math shared by the DSP, the UI curve and the tests
struct Biquad {
	double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0; // normalised (a0 = 1)
};
// The sections of one band (cuts of 24 / 48 dB/oct are 2 / 4 Butterworth sections); returns their count.
int DesignBand(const Band &b, double sampleRate, Biquad out[4]);
double BiquadDb(const Biquad &q, double freq, double sampleRate); // |H| in dB at freq
double BandDb(const Band &b, double freq, double sampleRate);
double EqDb(const Params &p, double freq, double sampleRate); // all bands in use + the output gain (0 if the EQ is off)
// Compressor gain computer: gain change in dB (<= 0) for an input level in dBFS (no makeup)
double CompressorGainDb(double levelDb, double threshold, double ratio, double knee);

// Shared state of one chain: its parameters (UI -> audio), meters and the analyser (audio -> UI).
class Chain {
public:
	class Processor;
	struct ProcessorDeleter {
		void operator()(Processor *p) const;
	};
	using ProcessorPtr = std::unique_ptr<Processor, ProcessorDeleter>;

	Chain();
	~Chain();
	Chain(const Chain &) = delete;
	Chain &operator=(const Chain &) = delete;
	Params Get() const;
	// the audio thread's copy: false (out untouched) when the interface holds the parameters just now
	bool TryGet(Params &out) const;
	void Set(const Params &p); // everything but the gain (`trim` is ignored: SetTrim)
	void SetTrim(double lin);
	double Trim() const;
	bool Active() const; // any effect on (the «FX» badge)

	// Gain reduction meters, dB (<= 0), of the last block processed (0 while idle)
	void Reduction(float &gate, float &comp, float &lim) const;
	// Analyser: while somebody watches it (SetAnalyser(true)), the last `n` samples (mono) before the
	// EQ (`pre`) and after the whole chain (`post`), oldest first. False if not enough yet.
	void SetAnalyser(bool on);
	bool Analyser() const { return analyser_.load(); }
	bool Spectrum(std::vector<float> &pre, std::vector<float> &post, size_t n);

	// Runs the chain on planar float audio (the main processor of this chain). pre: the channels and the gain were
	// applied already (an input: they come before its echo cancellation, see PreStage) - the chain starts after them.
	void Process(float *const *data, size_t channels, size_t frames, double sampleRate, bool pre = false);

	// A second processor with the same parameters and its own state (bus chains: the mix-minus of a
	// call runs the bus without the guest through one of these). No meters, no analyser.
	ProcessorPtr NewProcessor();
	static void Run(Processor &p, float *const *data, size_t channels, size_t frames, double sampleRate);

	/* internal */
	struct Shared;
	std::shared_ptr<Shared> shared_;

private:
	ProcessorPtr main_;
	std::atomic<bool> analyser_{false};
};

// The chain of an input (created when first asked; lives while the input lives).
std::shared_ptr<Chain> InputChain(obs_source_t *input);
// The chain of an input if it has one (no creation), else null.
std::shared_ptr<Chain> FindInputChain(obs_source_t *input);
// Puts the libobs filter that runs the chain on a queued-sound input (once).
void AttachInputFilter(obs_source_t *input);
void RegisterFxFilter();

} // namespace myobs::fx
