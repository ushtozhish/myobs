#include "recorder.hpp"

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
	{"obs_x264", "x264 H.264 (процессор)", "x264"},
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
		return {{"p5", "P5 — медленнее (качество, по умолчанию)"},
			{"p1", "P1 — самый быстрый"},
			{"p2", "P2"},
			{"p3", "P3"},
			{"p4", "P4 — средний"},
			{"p6", "P6"},
			{"p7", "P7 — самое высокое качество"}};
	if (family == "amf")
		return {{"quality", "Качество (по умолчанию)"}, {"balanced", "Баланс"}, {"speed", "Скорость"}};
	if (family == "qsv")
		return {{"TU4", "TU4 — баланс (по умолчанию)"},
			{"TU1", "TU1 — самое высокое качество"},
			{"TU2", "TU2"},
			{"TU3", "TU3"},
			{"TU5", "TU5"},
			{"TU6", "TU6"},
			{"TU7", "TU7 — самый быстрый"}};
	if (family == "x264")
		return {{"veryfast", "veryfast (по умолчанию)"}, {"ultrafast", "ultrafast"}, {"superfast", "superfast"},
			{"faster", "faster"},		  {"fast", "fast"},	      {"medium", "medium"},
			{"slow", "slow"}};
	return {};
}

static bool IsH264(const std::string &id)
{
	return id.find("h264") != std::string::npos || id == "obs_qsv11_v2" || id == "obs_x264";
}

bool Recorder::Start(const RecordSettings &s)
{
	Stop();
	error_.clear();
	if (s.path.empty()) {
		error_ = "no file path";
		return false;
	}

	/* video encoder: the chosen one if it is there, otherwise NVENC H.264 or x264 */
	videoId_.clear();
	if (!s.videoEncoder.empty()) {
		if (FindEncoder(s.videoEncoder) && EncoderRegistered(s.videoEncoder.c_str()))
			videoId_ = s.videoEncoder;
		else
			blog(LOG_WARNING, "[MyOBS] recording: encoder %s not available, choosing automatically",
			     s.videoEncoder.c_str());
	}
	if (videoId_.empty())
		videoId_ = s.preferNvenc && EncoderRegistered("obs_nvenc_h264_tex") ? "obs_nvenc_h264_tex" : "obs_x264";
	const std::string family = FindEncoder(videoId_)->family;
	std::string rc = s.rateControl;
	if (rc != "CBR" && rc != "VBR" && rc != "CQP")
		rc = "CBR";
	std::string preset = s.preset;
	{
		const auto presets = EncoderPresets(family);
		bool known = false;
		for (const auto &p : presets)
			known = known || p.first == preset;
		if (!known)
			preset = presets.front().first;
	}
	obs_data_t *vs = obs_data_create();
	obs_data_set_int(vs, "bitrate", s.videoKbps);
	obs_data_set_int(vs, "max_bitrate", s.videoKbps * 3 / 2);
	if (IsH264(videoId_))
		obs_data_set_string(vs, "profile", "high");
	const std::string keyint = std::to_string(s.keyframeEvery);
	if (family == "nvenc") {
		obs_data_set_string(vs, "rate_control", rc.c_str());
		obs_data_set_int(vs, "cqp", s.quality);
		obs_data_set_int(vs, "bf", 0);
		obs_data_set_string(vs, "preset", preset.c_str());
		obs_data_set_string(vs, "opts", ("keyint=" + keyint).c_str());
	} else if (family == "amf") {
		obs_data_set_string(vs, "rate_control", rc.c_str());
		obs_data_set_int(vs, "cqp", s.quality);
		obs_data_set_int(vs, "bf", 0);
		obs_data_set_string(vs, "preset", preset.c_str());
		obs_data_set_string(vs, "ffmpeg_opts", ("keyint=" + keyint).c_str());
	} else if (family == "qsv") {
		/* QSV takes the key frame interval in whole seconds only */
		obs_video_info ovi = {};
		obs_get_video_info(&ovi);
		const double fps = ovi.fps_den ? (double)ovi.fps_num / ovi.fps_den : 50.0;
		obs_data_set_string(vs, "rate_control", rc.c_str());
		obs_data_set_int(vs, "cqp", s.quality);
		obs_data_set_int(vs, "qpi", s.quality);
		obs_data_set_int(vs, "qpp", s.quality);
		obs_data_set_int(vs, "qpb", s.quality);
		obs_data_set_int(vs, "bframes", 0);
		obs_data_set_string(vs, "target_usage", preset.c_str());
		obs_data_set_int(vs, "keyint_sec", std::max<int64_t>(1, (int64_t)(s.keyframeEvery / fps + 0.5)));
	} else {
		obs_data_set_string(vs, "rate_control", rc == "CQP" ? "CRF" : rc.c_str());
		obs_data_set_int(vs, "crf", s.quality);
		obs_data_set_int(vs, "bf", 0);
		obs_data_set_string(vs, "preset", preset.c_str());
		obs_data_set_string(vs, "x264opts",
				    ("keyint=" + keyint + " min-keyint=" + keyint + " bframes=0 scenecut=0").c_str());
	}
	video_ = obs_video_encoder_create(videoId_.c_str(), "MyOBS record video", vs, nullptr);
	obs_data_release(vs);
	if (!video_) {
		error_ = "video encoder " + videoId_ + " not available";
		Release();
		return false;
	}
	obs_encoder_set_video(video_, obs_get_video());

	/* file output */
	obs_data_t *os = obs_data_create();
	obs_data_set_string(os, "path", s.path.c_str());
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
		obs_data_t *as = obs_data_create();
		obs_data_set_int(as, "bitrate", s.audioKbps ? s.audioKbps : 320);
		audio_[track] = obs_audio_encoder_create("ffmpeg_aac", ("MyOBS record audio " + std::to_string(bus)).c_str(),
							 as, bus, nullptr);
		obs_data_release(as);
		if (!audio_[track]) {
			error_ = "audio encoder (ffmpeg_aac) not available";
			Release();
			return false;
		}
		obs_encoder_set_audio(audio_[track], obs_get_audio());
		obs_output_set_audio_encoder(output_, audio_[track], track);
		track++;
	}

	if (!obs_output_start(output_)) {
		const char *e = obs_output_get_last_error(output_);
		error_ = e ? e : "output did not start";
		Release();
		return false;
	}
	blog(LOG_INFO, "[MyOBS] recording to %s (%s %s %s, %u kbit/s, key frame every %u frames, %zu audio tracks)",
	     s.path.c_str(), videoId_.c_str(), rc.c_str(), preset.c_str(), s.videoKbps, s.keyframeEvery, track);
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
