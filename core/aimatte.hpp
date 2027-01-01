// MyOBS «AI: человек» key: the person cut out of any background by a neural network, without a green screen
// (a DJ who films himself with his phone; a guest at home).
//
// The network: Robust Video Matting (RVM, MobileNetV3, ByteDance / University of Washington, GPL-3.0): a
// recurrent matting network - it keeps what it saw in the frames before, so the edge does not flicker, and its
// alpha is a real matte (hair, motion blur), not a hard mask. It runs in ONNX Runtime on the video card through
// DirectML (any DirectX 12 card: NVIDIA, AMD, Intel), on the processor when there is none.
// Files (installed next to the program, bin/64bit/ai): onnxruntime.dll (the DirectML build), DirectML.dll,
// rvm_mobilenetv3_fp32.onnx. Loaded on first use; without them the key says so and keeps the picture.
//
// One Matter per keyed input: frames go in (RGBA 8-bit, the size the quality asks), its own thread runs the
// network on the newest frame (an older one waiting is dropped: the network never falls behind the video),
// the alpha comes back with the number of the frame it belongs to. The keyer (keyer.cpp) holds the last
// frames of the picture and shows the one whose alpha is ready: the video is late by the network's time
// (one or two frames), and the matte sits exactly on the picture even on fast hands.
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace myobs {

// how finely the network looks: what it is fed and its own inner size (RVM's downsample ratio)
enum class AiQuality { Fast = 0, Accurate = 1, Max = 2 };
struct AiSize {
	uint32_t w, h;  // the frame fed to the network (16:9 or the input's own shape)
	float ratio;    // RVM downsample_ratio: the network's inner picture = w * ratio
};
// for an input of cx x cy
AiSize AiSizeFor(AiQuality q, uint32_t cx, uint32_t cy);
const char *AiQualityName(AiQuality q); // English (QT_TRANSLATE_NOOP "Core")

// the runtime: loaded once (any thread); false and why when it cannot be
bool AiAvailable(std::string *why = nullptr);
// where the files are looked for (bin/64bit/ai next to the program; MYOBS_AI_DIR overrides)
std::string AiDir();
// the loaded runtime for the other networks (facetrack.cpp): the Ort::Env and DirectML's
// OrtSessionOptionsAppendExecutionProvider_DML (nullptr when the build has none); false and why without it
bool AiRuntime(void **ortEnv, void **appendDml, std::string *why = nullptr);

struct AiStatus {
	bool ready = false;      // the network is loaded
	bool gpu = false;        // DirectML (video card) or the processor
	std::string device;      // what runs it ("DirectML" / "CPU") and why not, when it failed
	double ms = 0.0;         // the network's time per frame (average)
	double fps = 0.0;        // alphas made per second
	uint64_t dropped = 0;    // frames skipped because the network was busy
	std::string error;
};

class AiMatter {
public:
	AiMatter();
	~AiMatter();
	AiMatter(const AiMatter &) = delete;
	AiMatter &operator=(const AiMatter &) = delete;

	// a frame to cut (RGBA 8-bit rows, w x h), its number; replaces a frame still waiting
	void Push(uint64_t frame, const uint8_t *rgba, uint32_t w, uint32_t h, uint32_t stride, float ratio);
	// the newest alpha (w x h, 0..255) if one is newer than `afterFrame`; false otherwise
	bool Take(uint64_t afterFrame, uint64_t &frame, std::vector<uint8_t> &alpha, uint32_t &w, uint32_t &h);
	// forget what the network saw (a cut to another picture: its memory would mislead the first frames)
	void Reset();
	AiStatus Status();
	// tests: wait until the frame pushed last has its alpha (ms); false on timeout
	bool WaitIdle(int ms);

private:
	struct Impl;
	std::unique_ptr<Impl> d_;
};

} // namespace myobs
