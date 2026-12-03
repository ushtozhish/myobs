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

	/* network quality of the guest (what the receiver measures; the plugin's NACK/RTCP/REMB side) */
	bool netActive = false;
	int videoKbps = 0, audioKbps = 0;
	int targetKbps = 0;          // what the guest is asked to send (REMB)
	double lossPercent = 0.0;    // network loss before repair
	double residualLossPercent = 0.0; // left after NACK repair
	int rttMs = 0, jitterMs = 0;
	long long nacks = 0, recovered = 0, lost = 0, keyframes = 0;
	bool overuse = false;        // the path queues up: the guest is being slowed down
	double fps = 0.0;
	long long noVideoMs = 0;     // since the last decoded picture
	long long stalls = 0;        // picture pauses longer than 1 s
	long long longestStallMs = 0;
	bool hwDecode = false;
	std::string decoder;         // "VP9 GPU" / "VP9 CPU"
	long long audioConcealedMs = 0, audioLate = 0;
	int quality = 1;             // CallQuality

	/* «слабая связь у гостя»: loss above 5 % or no picture for more than a second */
	bool Weak() const { return guest && ((netActive && lossPercent > 5.0) || (videoFrames > 0 && noVideoMs > 1000)); }
	/* 0..4 bars for the tile */
	int Bars() const
	{
		if (!guest || !netActive)
			return 0;
		if (Weak())
			return 1;
		if (lossPercent < 1.0 && rttMs < 150 && jitterMs < 30)
			return 4;
		if (lossPercent < 2.0 && rttMs < 300)
			return 3;
		return 2;
	}
};

/* what the operator asks from the guest (resolution box, start and maximum bit rate):
 * 0 «Низкое» 640 px / 0.9 Mbit/s, 1 «Среднее» 1280 px / 2.5 Mbit/s (default),
 * 2 «Высокое» 1920 px / 6 Mbit/s, 3 «Максимальное» 1920 px / 12 Mbit/s.
 * The receiver adapts below the maximum to what the guest's network carries. */
enum class CallQuality { Low = 0, Medium = 1, High = 2, Max = 3 };
constexpr int kCallQualityCount = 4;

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
// without overlays, the preview, the multiview, one input, nothing (black: the guest link stays
// the same, the picture can come back), or what a screen bus shows now (core/screenfeeds ScreenBuses).
// Saved as numbers: append only.
enum class ReturnVideo { Program = 0, Clean = 1, Preview = 2, Multiview = 3, Input = 4, None = 5, Screen = 6 };
constexpr int kReturnVideoCount = 7;
constexpr int kGuestBusKeep = -1; // sound to the guest stays as it is
constexpr int kGuestBusNone = -2; // no sound to the guest

struct CallReturn {
	bool video = false; // the return feed carries a picture (the guest link asks for it)
	ReturnVideo source = ReturnVideo::Program;
	obs_source_t *input = nullptr; // ReturnVideo::Input: the input itself (not referenced; held weakly)
	int screen = 0;                // ReturnVideo::Screen: the screen bus (0 = screen 1)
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
	uint64_t ReturnStarts(obs_source_t *call) const; // return connections started (tests: changes never restart it)

	static CallStatus Status(obs_source_t *call);
	/* quality preset of a call (setting myobs_call_quality); applied at once, also during a call */
	static int Quality(obs_source_t *call);
	static void SetQuality(obs_source_t *call, int quality);
	static const char *QualityName(int quality); // English: "Low", "Medium", "High", "Maximum"
	static int QualityFromText(const std::string &text); // 0..3, names (en/ru) or numbers; -1 unknown
	static std::string StreamId(obs_source_t *call);
	static std::string ReturnStreamId(obs_source_t *call); // stream the guest views: "<id>_r"
	/* link for the guest: https://vdo.ninja/?push=<id>&webcam[&password..]&view=<id>_r[format, hint].
	 * The same whatever the guest is sent back (picture, sound): changing those never changes the link. */
	static std::string GuestLink(obs_source_t *call, const CallReturn &r);
	static std::string NewStreamId(); // "myobs" + 8 random characters

	/* What the return picture draws: the program sets a resolver that gives a new reference to the
	 * source for a kind (program, clean program, preview scene, multiview, the input's scene), or
	 * nullptr (black). Called on the graphics thread. Without one: the program output / the input. */
	using FeedResolver = std::function<obs_source_t *(ReturnVideo kind, obs_source_t *input, int screen)>;
	void SetFeedResolver(FeedResolver resolver);
	obs_source_t *ResolveFeed(ReturnVideo kind, obs_source_t *input, int screen = 0);
	static std::string ReturnVideoName(ReturnVideo v); // "program", "clean", ..., "screen"
	static int ReturnVideoFromText(const std::string &text); // the names above, -1 unknown
	/* An input is about to be deleted: every call that shows it to the guest goes to the program
	 * without overlays (no black frame for the guest, the connection stays). Returns how many. */
	int InputRemoved(obs_source_t *input);
	/* the return's choice in the call input's own settings (project): myobs_return_video,
	 * myobs_return_source, myobs_return_input (input name), myobs_return_screen */
	static void SaveReturnSettings(obs_source_t *call, const CallReturn &r);
	/* back from the settings; findInput(name) gives the input (nullptr: gone -> program without overlays) */
	/* «Звук гостю»: the bus the guest hears (0 = Мастер, 1 = A...; kGuestBusNone = silence) and whether
	 * without himself (mix-minus). Live: the router crossfades, the connection stays. Saved in the call's
	 * settings (myobs_return_bus, myobs_return_minus). */
	void SetGuestSound(obs_source_t *call, int bus, bool minus);
	int GuestSoundBus(obs_source_t *call) const; // the first bus sent to the call, kGuestBusNone if none
	bool GuestSoundMinus(obs_source_t *call) const;
	/* from the settings (after load): false if the call has no saved choice (the mixer's own routing stays) */
	bool ApplySavedGuestSound(obs_source_t *call);
	static CallReturn ReturnFromSettings(obs_source_t *call, const std::function<obs_source_t *(const std::string &)> &findInput);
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
