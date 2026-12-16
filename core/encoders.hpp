// Encoders shared between outputs.
//
// The recorder and every streaming platform ask this pool for their encoders. Two outputs that
// ask for the same settings get the same encoder: the picture is encoded once and the packets go
// to the file and to every platform (OBS sends one encoder's packets to many outputs). An encoder
// lives while any output holds it; the pool only keeps weak references.
#pragma once

#include <obs.h>

#include <string>

namespace myobs {

struct VideoEncoderParams {
	std::string encoder;             // encoder id (obs_nvenc_h264_tex, obs_x264, ...); empty = automatic
	bool preferNvenc = true;         // automatic: NVENC H.264 when present, x264 otherwise
	std::string rateControl = "CBR"; // CBR, VBR, CQP (x264: CQP = CRF)
	uint32_t kbps = 6000;
	uint32_t quality = 20;     // CQP / CRF value
	std::string preset;        // empty = the encoder's working default
	uint32_t keyintFrames = 100;
	bool repeatHeaders = false; // MPEG-TS (SRT/RIST): SPS/PPS with every key frame
	video_t *video = nullptr;   // picture to encode; nullptr = the program (per-input recordings: their own)
	bool exclusive = false;     // never shared: its bitrate changes while it runs (adaptive SRT, streamer.hpp)
};

/* The settings as they will really be used (encoder chosen, preset and rate control checked). */
struct ResolvedVideo {
	std::string id, family, rateControl, preset;
	uint32_t kbps = 0, quality = 0, keyintFrames = 0;
	bool repeatHeaders = false;
	std::string Key() const;
};
ResolvedVideo ResolveVideo(const VideoEncoderParams &p);

/* Two settings that give one encoder (the second output shares the first one's encoder). */
inline bool SameVideoEncoder(const VideoEncoderParams &a, const VideoEncoderParams &b)
{
	return ResolveVideo(a).Key() == ResolveVideo(b).Key();
}

/* A new reference (release with obs_encoder_release); nullptr: the encoder is not available.
 * shared = true: an output already had an encoder with these settings, this is the same one. */
obs_encoder_t *AcquireVideoEncoder(const VideoEncoderParams &p, const char *name, ResolvedVideo *used = nullptr,
				   bool *shared = nullptr);
/* AAC of one bus (mix index); adts = MPEG-TS outputs (SRT/RIST). */
obs_encoder_t *AcquireAudioEncoder(size_t mix, uint32_t kbps, bool adts, const char *name, bool *shared = nullptr);

} // namespace myobs
