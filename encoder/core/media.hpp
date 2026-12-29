// MyOBS Encoder: what a video file is (probe) and whether it is already in the working codec.
//
// The working codec is what MyOBS itself records (core/recorder.hpp, core/encoders.cpp) and what the
// «Клип» input (plugins/myobs-clip) seeks in instantly: H.264 High 4:2:0 8 bit, a key frame every 10
// frames, no B-frames, constant frame rate, progressive. Sound PCM (or AAC as MyOBS records).
// Shared by the Encoder (queue column «Source»), MyOBS (the codec badge on a clip tile) and the tests.
// libavformat / libavcodec only: no Qt, no libobs.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace myobs::enc {

struct MediaInfo {
	bool ok = false;
	std::string error;     // why it could not be read (English, shown through the Encoder's texts)
	std::string container; // "matroska,webm", "mov,mp4,m4a,3gp,3g2,mj2"...
	double duration = 0.0; // seconds (the video stream's, else the file's)

	/* video */
	std::string vcodec;    // "h264", "prores", "hevc"...
	std::string profile;   // "High", "Main"... (empty: unknown)
	std::string pixfmt;    // "yuv420p", "yuv422p10le"...
	int bitDepth = 8;
	bool alpha = false;    // the picture has an alpha channel (ProRes 4444, QuickTime PNG / Animation, RGBA...)
	int width = 0, height = 0;
	int sarNum = 1, sarDen = 1;
	int fpsNum = 0, fpsDen = 1; // the rate frames are numbered by (av_guess_frame_rate, as the clip does)
	bool vfr = false;           // frame durations differ (phones, screen recordings)
	bool interlaced = false;    // the stream or its first frames say so
	std::string fieldOrder;     // "progressive", "tt", "bb", "tb", "bt", "" = unknown
	int64_t frames = 0;         // frames at fpsNum/fpsDen over the duration
	int gop = 0;                // the longest distance between key frames seen (0: unknown)
	bool bframes = false;       // frames are reordered (B-frames)
	std::string colorSpace;     // "bt709", "bt470bg", ...
	std::string colorRange;     // "tv" (limited), "pc" (full)

	/* sound (the first audio stream) */
	bool hasAudio = false;
	std::string acodec;
	int sampleRate = 0;
	int channels = 0;

	double Fps() const { return fpsDen ? (double)fpsNum / fpsDen : 0.0; }
};

MediaInfo Probe(const std::string &path);

/* Already in the working codec? reasons: what differs (English words, short), empty when it is. */
bool IsWorkingCodec(const MediaInfo &m, std::vector<std::string> *reasons = nullptr);

/* "H.264 1920×1080 50p", "ProRes 422 HQ 3840×2160 25i VFR"; sound: "PCM 48 kHz 2 ch" */
std::string VideoSummary(const MediaInfo &m);
std::string AudioSummary(const MediaInfo &m);
/* a short codec name for a tile badge: "H.264", "HEVC", "ProRes" */
std::string ShortCodecName(const std::string &codec);

/* "00:01:02:03" (frames at fps) */
std::string Timecode(int64_t frame, double fps);

} // namespace myobs::enc
