// Recording of one input on its own («● REC» on a tile), next to the program recording.
//
// Picture: the input's scene rendered in its own view (an extra video mix of the engine at the
// program format), encoded by an encoder from the pool (encoders.hpp) with the recording settings.
// Sound: one track with the input's own sound after its fader and mute - before AFV, automation and
// buses, so an input off air is still recorded with its sound (AudioBus::SetInputTap). It goes through
// a drift buffer into an audio output of its own, timed like the engine's sound.
// Container by the file extension (MKV: a recording cut by a crash stays readable).
#pragma once

#include <obs.h>

#include "audiobus.hpp"
#include "recorder.hpp"

#include <memory>
#include <string>

namespace myobs {

class InputRecorder {
public:
	explicit InputRecorder(AudioBus &bus) : bus_(bus) {}
	~InputRecorder() { Stop(); }
	InputRecorder(const InputRecorder &) = delete;
	InputRecorder &operator=(const InputRecorder &) = delete;

	// scene: the input's scene (picture); input: the input itself (sound). s.path = the file.
	bool Start(obs_source_t *scene, obs_source_t *input, const RecordSettings &s);
	void Stop(); // waits until the file is closed
	bool Active() const { return output_ && obs_output_active(output_); }
	std::string Error() const { return error_; }
	std::string Path() const { return path_; }
	std::string VideoEncoderId() const { return videoId_; }

private:
	struct Tap;
	static bool AudioInput(void *param, uint64_t startTs, uint64_t endTs, uint64_t *newTs, uint32_t mixers,
			       struct audio_output_data *mixes);
	void Release();

	AudioBus &bus_;
	obs_source_t *input_ = nullptr; // referenced while the tap is on
	obs_view_t *view_ = nullptr;
	video_t *video_ = nullptr;
	audio_t *audio_ = nullptr;
	std::shared_ptr<Tap> tap_;
	obs_encoder_t *venc_ = nullptr;
	obs_encoder_t *aenc_ = nullptr;
	obs_output_t *output_ = nullptr;
	std::string error_, path_, videoId_;
};

} // namespace myobs
