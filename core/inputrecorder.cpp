#include "inputrecorder.hpp"

#include "drift.hpp"
#include "encoders.hpp"
#include "recorder.hpp" /* FileOutputId */

#include <media-io/audio-io.h>

#include <chrono>
#include <thread>
#include <vector>

namespace myobs {

namespace {
constexpr double kTapDelayMs = 60.0; /* drift buffer fill: the sound is stamped this much earlier */
}

struct InputRecorder::Tap : AudioSink {
	DriftBuffer buffer{kTapDelayMs, 48000};
	std::vector<float> interleaved;
	void Push(const float *l, const float *r, size_t frames) override { buffer.Push(l, r, frames); }
};

bool InputRecorder::AudioInput(void *param, uint64_t startTs, uint64_t, uint64_t *newTs, uint32_t mixers,
			       struct audio_output_data *mixes)
{
	auto *self = static_cast<InputRecorder *>(param);
	Tap *tap = self->tap_.get();
	const size_t n = AUDIO_OUTPUT_FRAMES;
	*newTs = startTs - (uint64_t)(kTapDelayMs * 1000000.0);
	if (!tap || !(mixers & 1u))
		return true;
	tap->interleaved.resize(2 * n);
	tap->buffer.Pull(tap->interleaved.data(), n);
	float *l = mixes[0].data[0], *r = mixes[0].data[1];
	for (size_t i = 0; i < n; i++) {
		if (l)
			l[i] = tap->interleaved[2 * i];
		if (r)
			r[i] = tap->interleaved[2 * i + 1];
	}
	return true;
}

bool InputRecorder::Start(obs_source_t *scene, obs_source_t *input, const RecordSettings &s)
{
	Stop();
	error_.clear();
	path_ = s.path;
	if (s.path.empty() || !scene) {
		error_ = "no file path or input";
		return false;
	}

	/* picture: the input's scene in a view of its own, at the program format */
	obs_video_info ovi = {};
	if (!obs_get_video_info(&ovi)) {
		error_ = "no video";
		return false;
	}
	view_ = obs_view_create();
	obs_view_set_source(view_, 0, scene);
	video_ = obs_view_add2(view_, &ovi);
	if (!video_) {
		error_ = "the input's picture (view) did not start";
		Release();
		return false;
	}

	VideoEncoderParams vp;
	vp.encoder = s.videoEncoder;
	vp.preferNvenc = s.preferNvenc;
	vp.rateControl = s.rateControl;
	vp.kbps = s.videoKbps;
	vp.quality = s.quality;
	vp.preset = s.preset;
	vp.keyintFrames = s.keyframeEvery;
	vp.video = video_;
	ResolvedVideo used;
	const std::string name = "MyOBS input record " + std::string(obs_source_get_name(scene));
	venc_ = AcquireVideoEncoder(vp, name.c_str(), &used);
	videoId_ = used.id;
	if (!venc_) {
		error_ = "video encoder " + videoId_ + " not available";
		Release();
		return false;
	}

	/* sound: the input's own sound through a tap of the router into an audio output of its own */
	tap_ = std::make_shared<Tap>();
	audio_output_info ai = {};
	ai.name = "MyOBS input record audio";
	ai.samples_per_sec = 48000;
	ai.format = AUDIO_FORMAT_FLOAT_PLANAR;
	ai.speakers = SPEAKERS_STEREO;
	ai.input_callback = AudioInput;
	ai.input_param = this;
	if (audio_output_open(&audio_, &ai) != AUDIO_OUTPUT_SUCCESS) {
		audio_ = nullptr;
		error_ = "audio output did not open";
		Release();
		return false;
	}
	if (input && SourceHasAudio(input)) {
		input_ = obs_source_get_ref(input);
		bus_.SetInputTap(input_, tap_);
	}
	obs_data_t *as = obs_data_create();
	obs_data_set_int(as, "bitrate", s.audioKbps ? s.audioKbps : 320);
	aenc_ = obs_audio_encoder_create("ffmpeg_aac", (name + " audio").c_str(), as, 0, nullptr);
	obs_data_release(as);
	if (!aenc_) {
		error_ = "audio encoder (ffmpeg_aac) not available";
		Release();
		return false;
	}
	obs_encoder_set_audio(aenc_, audio_);

	obs_data_t *os = obs_data_create();
	obs_data_set_string(os, "path", s.path.c_str());
	ApplySplit(os, s);
	const char *outputId = FileOutputId(s.path, obs_encoder_get_codec(venc_));
	output_ = obs_output_create(outputId, name.c_str(), os, nullptr);
	if (!output_ && std::string(outputId) != "ffmpeg_muxer")
		output_ = obs_output_create("ffmpeg_muxer", name.c_str(), os, nullptr);
	obs_data_release(os);
	if (!output_) {
		error_ = "file output (obs-ffmpeg) not available";
		Release();
		return false;
	}
	obs_output_set_video_encoder(output_, venc_);
	obs_output_set_audio_encoder(output_, aenc_, 0);
	if (!obs_output_start(output_)) {
		const char *e = obs_output_get_last_error(output_);
		error_ = e ? e : "output did not start";
		Release();
		return false;
	}
	blog(LOG_INFO, "[MyOBS] input recording «%s» to %s (%s)", obs_source_get_name(scene), s.path.c_str(),
	     videoId_.c_str());
	return true;
}

void InputRecorder::Stop()
{
	if (output_ && obs_output_active(output_)) {
		obs_output_stop(output_);
		for (int i = 0; i < 300 && obs_output_active(output_); i++)
			std::this_thread::sleep_for(std::chrono::milliseconds(20));
	}
	Release();
}

void InputRecorder::Release()
{
	if (output_)
		obs_output_release(output_);
	output_ = nullptr;
	if (venc_)
		obs_encoder_release(venc_);
	venc_ = nullptr;
	if (aenc_)
		obs_encoder_release(aenc_);
	aenc_ = nullptr;
	if (input_) {
		bus_.SetInputTap(input_, nullptr);
		obs_source_release(input_);
		input_ = nullptr;
	}
	if (audio_)
		audio_output_close(audio_); /* stops its thread: no more calls into the tap */
	audio_ = nullptr;
	tap_.reset();
	if (view_) {
		obs_view_remove(view_);
		obs_view_set_source(view_, 0, nullptr);
		obs_view_destroy(view_);
	}
	view_ = nullptr;
	video_ = nullptr;
}

} // namespace myobs
