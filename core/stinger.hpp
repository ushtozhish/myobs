// MyOBS stinger transitions: a short video with alpha played over the switch (like vMix / OBS).
//
// The whole stinger is decoded once when it is chosen (LoadStinger, any thread, ~seconds) into
// RGBA frames (premultiplied alpha, at most the canvas size) and its sound into stereo float at the
// engine rate. While it plays nothing is decoded: the program (program.hpp) uploads the frame of the
// current switcher tick to one GPU texture, so the first frame is ready at once and the cut point
// is exact to the frame (switcher.hpp).
// Files: MOV ProRes 4444 (alpha), WebM VP8/VP9 with alpha (decoded by libvpx, like OBS), any other
// video FFmpeg reads (alpha if the pixel format has it), or a PNG sequence (choose its first file:
// name_00000.png, the number is the frame). Length up to kMaxStingerSec.
#pragma once

#include <obs.h>

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace myobs {

constexpr double kMaxStingerSec = 10.0;
constexpr int kStingerSlots = 2;

struct StingerClip {
	std::string path;
	uint32_t width = 0, height = 0; // of the frames (fit into the canvas, aspect kept)
	double fps = 30.0;
	std::vector<std::vector<uint8_t>> frames; // RGBA, premultiplied, width * height * 4
	std::vector<float> audio[2];              // stereo at sampleRate (empty: no sound)
	uint32_t sampleRate = 48000;
	bool alpha = false; // the file has an alpha channel
	double DurationMs() const { return frames.empty() || fps <= 0 ? 0.0 : frames.size() * 1000.0 / fps; }
};

// Decodes the file (blocking). canvasW/H: frames larger than the canvas are scaled down to fit it.
// pngFps: frame rate of a PNG sequence. Returns nullptr and sets *error when it fails.
std::shared_ptr<const StingerClip> LoadStinger(const std::string &path, uint32_t canvasW, uint32_t canvasH,
					       uint32_t sampleRate, double pngFps, std::string *error);

// The stinger's sound in the audio router: an input-like source (never shown in the mixer) whose
// sound renders itself tick by tick (like a clip: proc "get_sound_source"). Play() starts a clip's
// sound from its start; Stop() fades it out. Thread-safe.
class StingerSound {
public:
	StingerSound();
	~StingerSound();
	obs_source_t *Source() const { return source_; } // add it to the router (not referenced)
	void Play(std::shared_ptr<const StingerClip> clip);
	void Stop();
	bool Playing() const;
	// audio thread: one tick of N samples
	bool Render(uint64_t *ts, struct obs_source_audio_mix *out, uint32_t mixers, size_t channels);

private:
	obs_source_t *source_ = nullptr;
	obs_source_t *sound_ = nullptr;
	void *link_ = nullptr; // owned by sound_
	mutable std::mutex mutex_;
	std::shared_ptr<const StingerClip> clip_;
	size_t pos_ = 0;
	bool stopping_ = false;
};

} // namespace myobs
