// MyOBS calls (VDO.Ninja guests, input type «Звонок», source "vdoninja_source").
//
// One place for everything a call needs besides its picture and sound:
//   * the guest link (what the operator sends to the guest);
//   * state of the call (signaling / guest / frames) for the tile and the log;
//   * ducking: while the guest talks (his level above a threshold), chosen inputs and buses go
//     down by N dB with attack / hold / release; applied by the audio router (AudioBus::Render);
//   * return feed to the guest: the buses the mixer sends to the call (destination «звонок» /
//     «все звонки»: the AudioBus sink "call:<stream id>"; mix-minus = a bus without the guest himself)
//     and optionally the program picture, published by the call input itself as stream
//     "<stream id>_r", which the guest link views (&view=...). It runs while any bus goes to the call.
#pragma once

#include <obs.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace myobs {

constexpr const char *kCallSourceId = "vdoninja_source";

struct CallStatus {
	bool known = false;     // the call input answered (plugin loaded)
	bool running = false;   // the receiver is started
	bool signaling = false; // connected to the signaling server
	bool guest = false;     // the guest is connected
	long long videoFrames = 0;
	long long audioFrames = 0;
	int width = 0;
	int height = 0;
	std::string event; // last step, as in the log
};

struct CallDuck {
	bool enabled = false;
	float thresholdDb = -40.0f; // guest level (peak, dBFS) that counts as talking
	float depthDb = 15.0f;      // how far the targets go down
	uint32_t attackMs = 40;     // to full depth
	uint32_t holdMs = 300;      // keeps ducked after the guest stops
	uint32_t releaseMs = 600;   // back to 0 dB
	std::vector<obs_source_t *> inputs; // ducked inputs (not referenced: held weakly)
	uint32_t buses = 0;                 // ducked buses: bit per bus (everything on it except this call)
};

// What the guest sees in the return feed (when it carries a picture): the program, the program
// without overlays, the preview, the multiview, one input, or nothing (black: the guest link stays
// the same, the picture can come back).
enum class ReturnVideo { Program = 0, Clean = 1, Preview = 2, Multiview = 3, Input = 4, None = 5 };
constexpr int kGuestBusKeep = -1; // sound to the guest stays as it is
constexpr int kGuestBusNone = -2; // no sound to the guest

struct CallReturn {
	bool video = false; // the return feed carries a picture (the guest link asks for it)
	ReturnVideo source = ReturnVideo::Program;
	obs_source_t *input = nullptr; // ReturnVideo::Input: the input itself (not referenced; held weakly)
};

class AudioBus;
class Calls {
public:
	static Calls &Get();

	static bool IsCall(obs_source_t *source);

	/* the program registers every call input it has: meters the guest (ducking) and adds the call's
	 * return sink to the audio router (destination of buses) */
	void Attach(obs_source_t *call, AudioBus *bus);
	void Detach(obs_source_t *call); // also stops its return feed
	std::vector<obs_source_t *> List() const;
	static std::string SinkId(obs_source_t *call); // "call:<stream id>"
	obs_source_t *CallForSink(const std::string &sinkId) const;

	/* ducking */
	void SetDuck(obs_source_t *call, const CallDuck &duck);
	CallDuck Duck(obs_source_t *call) const;
	float GuestPeakDb(obs_source_t *call) const; // recent guest peak (for the settings window), -inf if none
	bool Talking(obs_source_t *call) const;
	float DuckGain(obs_source_t *input) const; // current gain of an input from all ducking calls (1 = none)

	/* audio thread (AudioBus::Render): BeginTick once per tick, then the gain ramps of the tick */
	void BeginTick(uint64_t tickNs);
	void InputRamp(obs_source_t *input, float *g0, float *g1) const;
	void BusRamp(int bus, obs_source_t *input, float *g0, float *g1) const;

	/* return feed */
	void SetReturn(obs_source_t *call, const CallReturn &r); // options; restarts a running feed
	CallReturn Return(obs_source_t *call) const;
	uint32_t ReturnBuses(obs_source_t *call) const; // buses the router sends to the call
	// UI thread, ~2 Hz: starts the return feed of a call while a bus goes to it, stops it otherwise.
	void Update();
	bool ReturnRunning(obs_source_t *call, std::string *error = nullptr) const;
	double ReturnPeak(obs_source_t *call) const; // last peak sent to the guest (linear)

	static CallStatus Status(obs_source_t *call);
	static std::string StreamId(obs_source_t *call);
	static std::string ReturnStreamId(obs_source_t *call); // stream the guest views: "<id>_r"
	/* link for the guest: https://vdo.ninja/?push=<id>&webcam[&password..]&view=<id>_r[&novideo] */
	static std::string GuestLink(obs_source_t *call, const CallReturn &r);
	static std::string NewStreamId(); // "myobs" + 8 random characters

	/* What the return picture draws: the program sets a resolver that gives a new reference to the
	 * source for a kind (program, clean program, preview scene, multiview, the input's scene), or
	 * nullptr (black). Called on the graphics thread. Without one: the program output / the input. */
	using FeedResolver = std::function<obs_source_t *(ReturnVideo kind, obs_source_t *input)>;
	void SetFeedResolver(FeedResolver resolver);
	obs_source_t *ResolveFeed(ReturnVideo kind, obs_source_t *input);
	static std::string ReturnVideoName(ReturnVideo v);
	/* Trigger «что отправить гостю»: the picture of the return (if the call's return carries one)
	 * and its sound: bus 0..5 only, kGuestBusNone, or kGuestBusKeep. False if not a known call. */
	bool ApplyGuestFeed(obs_source_t *call, ReturnVideo video, obs_source_t *input, int bus);

private:
	Calls() = default;
	struct Call;
	static void OnAudio(void *param, obs_source_t *source, const struct audio_data *data, bool muted);
	Call *Find(obs_source_t *call);
	const Call *Find(obs_source_t *call) const;

	bool StartReturn(Call &c, std::string *error);
	void ApplyFeed(Call &c);
	void StopReturn(Call &c);

	mutable std::mutex mutex_;
	std::vector<std::unique_ptr<Call>> calls_;
	uint64_t lastTickNs_ = 0;
	std::mutex resolverMutex_;
	FeedResolver resolver_;
};

} // namespace myobs
