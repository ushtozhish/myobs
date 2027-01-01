// MyOBS echo cancellation («Эхоподавление») of a microphone input: WebRTC AEC3 (the freedesktop
// «webrtc-audio-processing» library, v2.x) removes from the microphone what the speakers play - a call
// guest's voice that comes out of the studio speakers and back into the studio microphone no longer goes
// back to the guest.
//
// Reference («опора», the far end): what goes to the speakers, taken from the router (AudioBus::Render)
// tick by tick - a bus after its processing, level and mute ("bus:N"), the headphones / monitoring
// device's feed ("hp"), or what any output device gets ("dev:<sink id>"). The reference is queued per
// canceller (a ring of up to 2 s); AEC3 finds the delay between the reference and the echo in the
// microphone itself (about 0..500 ms); a longer path (a device with a big delay setting) takes
// `refDelayMs` on top.
//
// Processing: in 10 ms frames at the engine's sample rate (APM resamples internally to its native
// rate), mono or stereo capture (the first two channels), stereo reference. The canceller adds one
// frame (10 ms) of latency while it is on; switching it on / off crossfades over 10 ms (no click).
// It runs first in the input's processing (before trim, gate, EQ...: AEC3 wants the raw linear
// microphone), from the input's libobs filter (audiofx.cpp), on the capture thread of the input.
//
// A build without the library compiles and runs: Available() is false and Process passes the sound on.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace myobs::aec {

bool Available();            // built with webrtc-audio-processing
const char *LibraryName();   // e.g. "WebRTC AEC3 (webrtc-audio-processing v2.1)", or "" if not available
bool StrengthAvailable();    // the suppressor strength can be set (AEC3's config reachable)

// Reference keys
constexpr const char *kHeadphonesRef = "hp";
constexpr const char *kCallsRef = "calls"; // automatic: the voices of every call guest (the default)
std::string BusRef(int bus);                 // "bus:0" = Мастер, "bus:1" = A ...
std::string DeviceRef(const std::string &id); // "dev:<sink id>"
// Is anybody listening to this key / to any key (cheap: the router calls it every tick)
bool RefWanted(const std::string &key);
bool AnyRefWanted();
// The router feeds one tick of what goes to the speakers (planar stereo, the engine's rate)
void FeedRef(const std::string &key, const float *l, const float *r, size_t frames, double sampleRate);

// AEC3's residual echo suppressor: Soft (the studio voice stays most natural while both talk, a little more
// echo tail may pass), Normal (AEC3's own tuning), High (least echo, the studio voice may duck while the
// guest talks). The linear canceller is the same in all three.
enum class Strength : int { Normal = 0, High = 1, Soft = 2 };
const char *StrengthKey(Strength s); // "normal", "high", "soft"
bool StrengthFromKey(const char *key, Strength &out);

struct Settings {
	bool on = false;
	std::string ref = kCallsRef;
	Strength strength = Strength::Normal;
	double refDelayMs = 0.0; // extra delay of the reference, 0..1000 ms (AEC3 itself covers ~0..500 ms)
	void Clamp();
};

// What the operator sees (updated about 10 times a second, read from the UI thread).
struct Stats {
	bool running = false;   // processing now
	double refDb = -120.0;  // level of the reference (dBFS, peak of the last ~100 ms)
	double micDb = -120.0;  // the microphone before the canceller
	double outDb = -120.0;  // after it
	double reductionDb = 0.0; // how much quieter the microphone got while the reference plays (dB, smoothed)
	double erleDb = -1.0;   // AEC3's echo return loss enhancement (dB), < 0 unknown
	double erlDb = -1.0;    // echo return loss (dB, the room: speakers -> microphone), < 0 unknown
	int delayMs = -1;       // AEC3's delay estimate between the reference and the echo (+ refDelayMs), -1 unknown
	bool echo = false;      // echo found in the microphone (reference playing and the delay locked)
	uint64_t frames = 0;    // 10 ms frames processed since it was switched on
};

class Canceller {
public:
	Canceller();
	~Canceller();
	Canceller(const Canceller &) = delete;
	Canceller &operator=(const Canceller &) = delete;

	void Set(const Settings &s); // any thread
	Settings Get() const;
	Stats GetStats() const;
	bool On() const;

	// Capture thread: planar float, `channels` planes (the first two are processed; more pass on)
	void Process(float *const *data, size_t channels, size_t frames, double sampleRate);

	struct Impl;

private:
	std::unique_ptr<Impl> d_;
};

// One canceller per input (created on first use; ForgetInput when the input goes away).
std::shared_ptr<Canceller> ForInput(const void *input);
std::shared_ptr<Canceller> FindInput(const void *input);
// One canceller per bus (the return to the guests): it works on the bus's sum of everything but the calls, so
// the guests still hear each other
std::shared_ptr<Canceller> ForBus(int bus);
std::shared_ptr<Canceller> FindBus(int bus);
void ForgetInput(const void *input);

} // namespace myobs::aec
