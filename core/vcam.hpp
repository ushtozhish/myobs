// «Виртуальная камера» (engine side): a picture of the show as the webcam «MyOBS Camera» and its sound into a
// virtual cable (VB-CABLE «CABLE Input»), which call programs take as their microphone («CABLE Output»).
//
// Picture (VirtualCam): the program (the engine's main mix, no extra render), the program without overlays,
// Preview, the multiview, a screen bus or one input (a view of its own, like the NDI / SRT outputs), at the
// project's size (at most 1920×1080) or 1280×720 / 1920×1080, NV12 BT.709 limited, the project's frame rate,
// into the camera's shared memory (plugins/myobs-vcam). The camera module itself is in the application that
// uses the camera; when nothing is written it shows «MyOBS — камера остановлена».
//
// Sound (VcamSound): a bus (Мастер, A–G) with a mix-minus (the call's own sound never goes back to it) to an
// audio device through the router (AudioBus sink «vcam»). The device sink follows the device's clock with
// an adaptive resampler (DriftBuffer, ±0.1 %), so picture and sound never drift apart: both leave on the
// engine's clock (libobs timestamps), the sound's delay is constant. The alignment is measured: the picture's
// way (engine time -> frame in the shared memory, half a frame for the reader) against the sound's way
// (engine time -> router tick -> device buffer); the difference is the sound's delay by default («Авто»),
// or set by hand (-500..+500 ms; below zero the picture waits instead).
//
// «Проверка синхрона»: the picture flashes white and the sound beeps (1 kHz, 100 ms) at every whole second
// of the engine's clock, so the other side of a call can check them against each other.
#pragma once

#include <obs.h>

#include "audiobus.hpp"
#include "ndiout.hpp" /* NdiFeed, NdiOutputs::Resolver, FeedView */

#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace myobs_vcam {
class Writer;
}

namespace myobs {

struct VcamConfig {
	NdiFeed feed = NdiFeed::Program;
	int index = 0;        // Bus: screen from 0; Input: input from 0
	uint32_t size = 0;    // 0 = the project's (at most 1920×1080), 720, 1080
	int videoDelayMs = 0; // the picture waits (the sound is ahead by itself)
	bool syncTest = false;
};

struct VcamStatus {
	bool running = false;
	uint32_t width = 0, height = 0;
	double fps = 0;
	uint64_t frames = 0;     // written since the start
	uint64_t lost = 0;       // frames the engine did not give (expected by the frame rate - written)
	uint64_t appFrames = 0;  // frames applications took
	bool appReading = false; // an application took a frame in the last 2 s
	uint32_t appWidth = 0, appHeight = 0;
	bool frameServer = false; // the Windows 11 camera's memory (Frame Server) is reached
	double videoLagMs = 0;    // engine time -> frame in the shared memory, plus half a frame (reader)
	std::string error;
};

/* the sync test's flash / beep: inside [0, kSyncPulseNs) of every whole second of the engine's clock */
constexpr uint64_t kSyncPulseNs = 100000000ULL;
inline bool SyncPulseAt(uint64_t tsNs)
{
	return tsNs % 1000000000ULL < kSyncPulseNs;
}

class VirtualCam {
public:
	using Resolver = NdiOutputs::Resolver;

	VirtualCam();
	~VirtualCam();
	VirtualCam(const VirtualCam &) = delete;
	VirtualCam &operator=(const VirtualCam &) = delete;

	void SetResolver(Resolver r);
	bool Start(const VcamConfig &c); // running: takes the new settings (the camera keeps showing frames)
	void Stop();                     // the camera shows the placeholder
	bool Running() const;
	VcamConfig Config() const;
	bool SetSource(NdiFeed feed, int index); // live, no placeholder in between
	void SetVideoDelayMs(int ms);
	void SetSyncTest(bool on);
	VcamStatus Status();
	std::string Error() const;

	/* the output of the camera hands every frame here (engine video thread) */
	void Frame(const video_data *f);

private:
	struct OutputLink {
		obs_output_t *output = nullptr;
		std::atomic<VirtualCam *> cam{nullptr};
	};
	static void RegisterOutput();
	bool Connect(std::string &error);
	void Disconnect();
	void Emit(const uint8_t *y, uint32_t py, const uint8_t *uv, uint32_t puv, uint64_t ts);

	mutable std::mutex mutex_;   // config, pipeline
	std::mutex frameMutex_;      // the frame thread's state
	std::shared_ptr<Resolver> resolver_;
	VcamConfig cfg_;
	bool running_ = false;
	std::unique_ptr<FeedView> view_;
	obs_output_t *output_ = nullptr;
	std::unique_ptr<OutputLink> link_; /* outlives the output: a frame in flight finds it */
	std::unique_ptr<myobs_vcam::Writer> writer_;
	uint32_t w_ = 0, h_ = 0, fpsNum_ = 30, fpsDen_ = 1;
	std::string error_;
	std::atomic<int> delayMs_{0};
	std::atomic<bool> sync_{false};
	/* frames held back for the picture delay */
	struct Held {
		std::vector<uint8_t> data;
		uint64_t ts;
	};
	std::deque<Held> held_;
	std::vector<Held> pool_;
	std::vector<uint8_t> scratch_;
	uint64_t startNs_ = 0, written_ = 0, writtenAt_ = 0;
	double lagNs_ = 0;
	int64_t sampleMs_ = 0;
	uint64_t sampleFrames_ = 0;
	double fps_ = 0;
};

/* the sound of the camera: a sink of the router to an audio device (the virtual cable) */
class VcamSound {
public:
	static constexpr const char *kSinkId = "vcam";
	static constexpr double kBaseDelayMs = 40.0; // the device buffer's own target (like every device)
	// makes the sink for a device (default: DeviceSink, a WASAPI device with the drift resampler)
	using SinkFactory = std::function<std::shared_ptr<AudioSink>(const std::string &deviceId, double delayMs)>;

	explicit VcamSound(AudioBus &bus);
	~VcamSound();
	VcamSound(const VcamSound &) = delete;
	VcamSound &operator=(const VcamSound &) = delete;

	void SetFactory(SinkFactory f) { factory_ = std::move(f); }
	// deviceId empty: no sound (the camera runs without it)
	bool Start(const std::string &deviceId, int bus, std::vector<obs_source_t *> minus);
	void Stop();
	bool Running() const { return running_; }
	std::string Device() const { return device_; }
	void SetBus(int bus);
	void SetMinus(std::vector<obs_source_t *> minus);
	// extra delay of the sound over the device's base delay (>= 0; the picture waits for the rest)
	void SetDelayMs(double extraMs);
	double DelayMs() const { return extraMs_; }
	void SetSyncTest(bool on) { sync_ = on; }
	// engine time of a tick -> heard at the device: the router's lag + the device buffer (resampler + WASAPI);
	// 0 until measured
	double AudioLagMs() const;
	double DriftRatio() const; // device clock / engine clock as the resampler follows it (1 = same)
	uint64_t Underruns() const;
	std::string Error() const;
	// the sink itself (tests read what it got)
	std::shared_ptr<AudioSink> Out() const { return out_; }

private:
	class Tap;
	AudioBus &bus_;
	SinkFactory factory_;
	std::shared_ptr<Tap> tap_;
	std::shared_ptr<AudioSink> out_;
	std::string device_;
	int busIndex_ = 0;
	double extraMs_ = 0;
	bool running_ = false;
	std::atomic<bool> sync_{false};
};

/* commands vcam/start|stop|toggle|source (catalogue: commands.cpp, category «Выходы»); the program and the
 * tests give what they do */
struct VcamCommandHooks {
	std::function<bool()> start, stop, running;
	std::function<bool(NdiFeed feed, int index)> source; // index: screen from 0 / input from 0
	std::function<int(const std::string &nameOrNumber)> findInput; // -1: none
};
void RegisterVcamCommands(VcamCommandHooks hooks);
// «program», «clean», «preview», «multiview», «screen 2», «input 3» / «input Камера 1» -> feed and index
bool ParseVcamSource(const std::string &what, const std::string &which, const std::function<int(const std::string &)> &findInput,
		     NdiFeed &feed, int &index);

/* the alignment «Авто»: how much the sound must wait (> 0) or the picture (< 0), from the measured lags */
inline double VcamAutoOffsetMs(double videoLagMs, double audioLagMs)
{
	return videoLagMs - audioLagMs;
}

/* VB-CABLE (or another virtual cable): its playback end («CABLE Input», MyOBS plays into it) and its recording
 * end («CABLE Output», the call program's microphone). Windows only; empty elsewhere. */
struct CableInfo {
	bool found = false;
	std::string renderId, renderName, captureId, captureName;
};
CableInfo FindCable();
// sets both ends to 48 kHz stereo when they are not (the shared-mode format, as the Sound control panel
// does); returns what it did, for the outputs page: "ok" (already), "set", or "failed: …"
std::string EnsureCableFormat(const CableInfo &c);

} // namespace myobs
