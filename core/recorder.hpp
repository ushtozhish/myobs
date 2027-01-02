// Recording of the program in the working codec.
//
// Video: H.264, 4:2:0, a key frame every 10 frames, no B-frames, constant 40 Mbit/s - instant
// seeking in editing, hardware decoding everywhere. NVIDIA NVENC when present, x264 otherwise.
// Sound: track 1 = bus «Мастер-стрим», tracks 2.. = buses A, B (as chosen), AAC 320 kbit/s.
// Container: hybrid MP4 by default (OBS's own muxer: written in fragments, so a recording cut by a
// crash stays readable, a finished one is a plain MP4); the file extension chooses it (.mp4, .mov -
// hybrid, .mkv). Encoder, rate control, preset, audio bitrate: RecordSettings.
#pragma once

#include <obs.h>

#include <atomic>
#include <string>
#include <utility>
#include <vector>

namespace myobs {

/* the file output for a path: .mp4 / .mov - OBS's hybrid MP4 / MOV muxer (fragments while it records,
 * readable after a crash, a plain file once stopped; H.264, HEVC, AV1 only), anything else - FFmpeg's */
inline const char *FileOutputId(const std::string &path, const char *videoCodec)
{
	const auto dot = path.find_last_of('.');
	std::string ext = dot == std::string::npos ? std::string() : path.substr(dot + 1);
	for (char &c : ext)
		c = (char)((c >= 'A' && c <= 'Z') ? c - 'A' + 'a' : c);
	const std::string codec = videoCodec ? videoCodec : "";
	const bool hybridCodec = codec == "h264" || codec == "hevc" || codec == "av1";
	if (hybridCodec && ext == "mp4")
		return "mp4_output";
	if (hybridCodec && ext == "mov")
		return "mov_output";
	return "ffmpeg_muxer";
}

struct RecordSettings {
	std::string path;          // file to write (.mkv, .mov, .mp4)
	uint32_t videoKbps = 40000;
	uint32_t keyframeEvery = 10; // frames
	uint32_t audioTracks = 0x1;  // bit per bus: bit 0 Мастер-стрим, bit 1 A, bit 2 B
	bool preferNvenc = true;
	/* Settings window («Настройки» → «Запись»); the defaults are the working codec above. */
	std::string videoEncoder;          // encoder id (obs_nvenc_h264_tex, obs_x264, ...); empty = automatic
	std::string rateControl = "CBR";   // CBR, VBR, CQP (x264: CQP = CRF)
	uint32_t quality = 20;             // CQP / CRF value
	std::string preset;                // encoder preset; empty = the encoder's working default
	uint32_t audioKbps = 320;
	/* the recording in parts: a new file every splitMinutes minutes and / or splitMb megabytes (0 = no), each
	 * at a key frame, next to the first with its name and the time it begins */
	uint32_t splitMinutes = 0;
	uint32_t splitMb = 0;
};

/* the split of a recording into the file output's settings (OBS's muxers: max_time_sec / max_size_mb) */
void ApplySplit(obs_data_t *outputSettings, const RecordSettings &s);

/* Video encoders known to the recorder, in the order they are offered. */
struct EncoderInfo {
	const char *id;
	const char *name;
	const char *family; // "nvenc", "amf", "qsv", "x264"
};
const EncoderInfo *KnownEncoders(size_t &count);
bool EncoderRegistered(const char *encoderId);
const EncoderInfo *FindEncoder(const std::string &id); // nullptr: unknown
/* presets of an encoder family: (value, title), the first one is the working default */
std::vector<std::pair<std::string, std::string>> EncoderPresets(const std::string &family);

class Recorder {
public:
	Recorder() = default;
	~Recorder() { Stop(); }
	Recorder(const Recorder &) = delete;
	Recorder &operator=(const Recorder &) = delete;

	bool Start(const RecordSettings &s); // false: see Error()
	void Stop();                         // waits until the file is closed
	bool Active() const { return output_ && obs_output_active(output_); }
	std::string Error() const { return error_; }
	std::string VideoEncoderId() const { return videoId_; }
	obs_encoder_t *VideoEncoder() const { return video_; }
	bool SharedVideo() const { return sharedVideo_; } // the encoder of a stream with the same settings
	obs_output_t *Output() const { return output_; }  // frames written / dropped («Аналитика»)

private:
	void Release();
	obs_output_t *output_ = nullptr;
	obs_encoder_t *video_ = nullptr;
	obs_encoder_t *audio_[6] = {};
	std::string error_;
	std::string videoId_;
	bool sharedVideo_ = false;
};

} // namespace myobs
