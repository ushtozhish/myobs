#include "recorder.hpp"
#include "messages.hpp"

#include "encoders.hpp"

#include <util/platform.h>

#include <algorithm>
#include <chrono>
#include <thread>

namespace myobs {

static const EncoderInfo kEncoders[] = {
	{"obs_nvenc_h264_tex", "NVIDIA NVENC H.264", "nvenc"},
	{"obs_nvenc_hevc_tex", "NVIDIA NVENC HEVC (H.265)", "nvenc"},
	{"obs_nvenc_av1_tex", "NVIDIA NVENC AV1", "nvenc"},
	{"h264_texture_amf", "AMD AMF H.264", "amf"},
	{"h265_texture_amf", "AMD AMF HEVC (H.265)", "amf"},
	{"av1_texture_amf", "AMD AMF AV1", "amf"},
	{"obs_qsv11_v2", "Intel QSV H.264", "qsv"},
	{"obs_qsv11_hevc", "Intel QSV HEVC (H.265)", "qsv"},
	{"obs_qsv11_av1", "Intel QSV AV1", "qsv"},
	{"obs_x264", QT_TRANSLATE_NOOP("Core", "x264 H.264 (CPU)"), "x264"},
};

const EncoderInfo *KnownEncoders(size_t &count)
{
	count = sizeof(kEncoders) / sizeof(kEncoders[0]);
	return kEncoders;
}

const EncoderInfo *FindEncoder(const std::string &id)
{
	for (const EncoderInfo &e : kEncoders)
		if (id == e.id)
			return &e;
	return nullptr;
}

bool EncoderRegistered(const char *encoderId)
{
	return obs_encoder_get_display_name(encoderId) != nullptr;
}

std::vector<std::pair<std::string, std::string>> EncoderPresets(const std::string &family)
{
	if (family == "nvenc")
		return {{"p5", QT_TRANSLATE_NOOP("Core", "P5 — slower (quality, default)")},
			{"p1", QT_TRANSLATE_NOOP("Core", "P1 — fastest")},
			{"p2", "P2"},
			{"p3", "P3"},
			{"p4", QT_TRANSLATE_NOOP("Core", "P4 — medium")},
			{"p6", "P6"},
			{"p7", QT_TRANSLATE_NOOP("Core", "P7 — highest quality")}};
	if (family == "amf")
		return {{"quality", QT_TRANSLATE_NOOP("Core", "Quality (default)")}, {"balanced", QT_TRANSLATE_NOOP("Core", "Balanced")}, {"speed", QT_TRANSLATE_NOOP("Core", "Speed")}};
	if (family == "qsv")
		return {{"TU4", QT_TRANSLATE_NOOP("Core", "TU4 — balanced (default)")},
			{"TU1", QT_TRANSLATE_NOOP("Core", "TU1 — highest quality")},
			{"TU2", "TU2"},
			{"TU3", "TU3"},
			{"TU5", "TU5"},
			{"TU6", "TU6"},
			{"TU7", QT_TRANSLATE_NOOP("Core", "TU7 — fastest")}};
	if (family == "x264")
		return {{"veryfast", QT_TRANSLATE_NOOP("Core", "veryfast (default)")}, {"ultrafast", "ultrafast"}, {"superfast", "superfast"},
			{"faster", "faster"},		  {"fast", "fast"},	      {"medium", "medium"},
			{"slow", "slow"}};
	return {};
}

void ApplySplit(obs_data_t *os, const RecordSettings &s)
{
	if (!s.splitMinutes && !s.splitMb)
		return;
	std::string dir = s.path, stem, ext;
	const auto slash = dir.find_last_of("/\\");
	std::string file = slash == std::string::npos ? dir : dir.substr(slash + 1);
	dir = slash == std::string::npos ? std::string(".") : dir.substr(0, slash);
	const auto dot = file.find_last_of('.');
	stem = dot == std::string::npos ? file : file.substr(0, dot);
	ext = dot == std::string::npos ? std::string("mp4") : file.substr(dot + 1);
	/* the next parts: the first part's name and the time each part begins (OBS's own %-codes) */
	std::string fmt;
	for (char c : stem)
		fmt += c == '%' ? std::string("%%") : std::string(1, c);
	fmt += " %CCYY-%MM-%DD %hh-%mm-%ss";
	obs_data_set_bool(os, "split_file", true);
	obs_data_set_int(os, "max_time_sec", (long long)s.splitMinutes * 60);
	obs_data_set_int(os, "max_size_mb", (long long)s.splitMb);
	obs_data_set_string(os, "directory", dir.c_str());
	obs_data_set_string(os, "format", fmt.c_str());
	obs_data_set_string(os, "extension", ext.c_str());
	obs_data_set_bool(os, "allow_spaces", true);
	obs_data_set_bool(os, "allow_overwrite", false);
}

bool Recorder::Start(const RecordSettings &s)
{
	Stop();
	error_.clear();
	if (s.path.empty()) {
		error_ = "no file path";
		return false;
	}

	/* video encoder: the chosen one if it is there, otherwise NVENC H.264 or x264; an encoder with the
	 * same settings that a stream already uses is shared (encoders.hpp) */
	VideoEncoderParams vp;
	vp.encoder = s.videoEncoder;
	vp.preferNvenc = s.preferNvenc;
	vp.rateControl = s.rateControl;
	vp.kbps = s.videoKbps;
	vp.quality = s.quality;
	vp.preset = s.preset;
	vp.keyintFrames = s.keyframeEvery;
	ResolvedVideo used;
	video_ = AcquireVideoEncoder(vp, "MyOBS record video", &used, &sharedVideo_);
	videoId_ = used.id;
	const std::string &rc = used.rateControl;
	const std::string &preset = used.preset;
	if (!video_) {
		error_ = "video encoder " + videoId_ + " not available";
		Release();
		return false;
	}

	/* file output */
	obs_data_t *os = obs_data_create();
	obs_data_set_string(os, "path", s.path.c_str());
	ApplySplit(os, s);
	const char *outputId = FileOutputId(s.path, obs_encoder_get_codec(video_));
	output_ = obs_output_create(outputId, "MyOBS record", os, nullptr);
	if (!output_ && std::string(outputId) != "ffmpeg_muxer") /* an engine without OBS's own muxer */
		output_ = obs_output_create("ffmpeg_muxer", "MyOBS record", os, nullptr);
	obs_data_release(os);
	if (!output_) {
		error_ = "file output (obs-ffmpeg) not available";
		Release();
		return false;
	}
	obs_output_set_video_encoder(output_, video_);

	/* one AAC track per chosen bus */
	size_t track = 0;
	for (size_t bus = 0; bus < 6; bus++) {
		if (!(s.audioTracks & (1u << bus)))
			continue;
		audio_[track] = AcquireAudioEncoder(bus, s.audioKbps ? s.audioKbps : 320, false,
						    ("MyOBS record audio " + std::to_string(bus)).c_str());
		if (!audio_[track]) {
			error_ = "audio encoder (ffmpeg_aac) not available";
			Release();
			return false;
		}
		obs_output_set_audio_encoder(output_, audio_[track], track);
		track++;
	}

	if (!obs_output_start(output_)) {
		const char *e = obs_output_get_last_error(output_);
		error_ = e ? e : "output did not start";
		Release();
		return false;
	}
	blog(LOG_INFO, "[MyOBS] recording to %s (%s %s %s, %u kbit/s, key frame every %u frames, %zu audio tracks%s; parts: %u min, %u MB)",
	     s.path.c_str(), videoId_.c_str(), rc.c_str(), preset.c_str(), s.videoKbps, s.keyframeEvery, track,
	     sharedVideo_ ? ", video encoder shared with the stream" : "", s.splitMinutes, s.splitMb);
	return true;
}

void Recorder::Stop()
{
	if (output_ && obs_output_active(output_)) {
		obs_output_stop(output_);
		/* the muxer closes the file after the encoders drain */
		for (int i = 0; i < 300 && obs_output_active(output_); i++)
			std::this_thread::sleep_for(std::chrono::milliseconds(20));
	}
	Release();
}

void Recorder::Release()
{
	if (output_)
		obs_output_release(output_);
	output_ = nullptr;
	if (video_)
		obs_encoder_release(video_);
	video_ = nullptr;
	for (auto &a : audio_) {
		if (a)
			obs_encoder_release(a);
		a = nullptr;
	}
}

} // namespace myobs
