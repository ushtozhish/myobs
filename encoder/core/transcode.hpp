// MyOBS Encoder: one file to the working codec (libavformat / libavcodec / libavfilter / libswresample).
//
// The working codec is the decision of the operator and what MyOBS records itself (core/recorder.hpp,
// core/encoders.cpp: H.264 High, key frame every 10 frames, no B-frames, CBR 40 Mbit/s, Rec.709 limited):
//   video  H.264 High 4:2:0 8 bit, a key frame (IDR) every 10 frames, no B-frames, CBR 40 Mbit/s,
//          constant frame rate (a variable rate is made constant), progressive (interlaced is
//          deinterlaced with bwdif), Rec.709 limited range, the project's size and rate or the source's;
//   sound  PCM 24 bit 48 kHz stereo (default) or AAC 320 kbit/s; loudness EBU R128 -23 / -16 LUFS on request;
//   file   MKV (a file cut by a crash stays readable; myobs-clip seeks by its index).
// Encoder: NVIDIA NVENC, else AMD AMF, else Intel Quick Sync (through Media Foundation: the FFmpeg of
// the OBS dependencies has no libvpl), else x264 - the graphics card chosen by its name.
// Only the range in..out (source frames, as the «Клип» input numbers them) is encoded, frame-exactly.
// No Qt, no libobs: the Encoder window, the tests and MyOBS's tests use it.
#pragma once

#include "media.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace myobs::enc {

enum class Deinterlace { Auto = 0, Always = 1, Off = 2 };
/* the sound decides the container (OutputExtension): AAC goes into .mp4, PCM into .mov - MP4 does not carry
 * PCM for editors (Resolve, Premiere). The numbers are stored in the settings: never renumber. */
enum class AudioCodec { Pcm24 = 0, Aac320 = 1, Pcm16 = 2 };

inline const char *OutputExtension(AudioCodec a)
{
	return a == AudioCodec::Aac320 ? "mp4" : "mov";
}
enum class Family { Auto = 0, Nvenc = 1, Amf = 2, Qsv = 3, X264 = 4 };

/* the quality levels: their bit rate at 1080 (Mbit/s, CBR); a bigger picture gets more (4K about 3 times) */
constexpr int kQualityLevels = 4;
constexpr int kQualityMbps1080[kQualityLevels] = {20, 40, 80, 150};
// the bit rate of a level for a picture of w x h (kbps); level -1 = fixed (kbps given)
int QualityKbps(int level, int w, int h, int fixedKbps = 40000);
// the alpha working codec: ProRes 4444 (every frame a key frame, the alpha kept, 4:4:4 - sharp colour edges of graphics);
// its quantiser for a quality level (smaller = finer, bigger file)
int AlphaQuant(int level);

/* the video codec of the output */
enum class VCodec {
	Auto = 0,  // the working codec H.264; a file with alpha -> ProRes 4444 with its alpha (if keepAlpha)
	H264 = 1,  // the working codec H.264 always (an alpha is lost)
	ProRes = 2 // ProRes of the chosen profile, every frame a key frame, in a .mov
};
constexpr int kProResProfiles = 6; // Proxy, LT, 422, HQ, 4444, 4444 XQ (4444 and XQ can carry alpha)
const char *ProResProfileName(int p);   // "Proxy", "LT", "422", "422 HQ", "4444", "4444 XQ"
const char *ProResProfileOption(int p); // prores_ks: proxy, lt, standard, hq, 4444, 4444xq

struct Settings {
	int width = 0, height = 0;   // 0 = as the source (its display size)
	int fpsNum = 0, fpsDen = 1;  // 0 = as the source (a standard rate close to it)
	Deinterlace deinterlace = Deinterlace::Auto;
	int loudness = 0;            // 0 = as it is; -23 or -16 LUFS (EBU R128 integrated, one linear gain)
	AudioCodec audio = AudioCodec::Aac320; /* the file is then .mp4 */
	Family family = Family::Auto;
	std::string gpu;             // graphics card name (DXGI description); empty = the first one that encodes
	int kbps = 40000;            // CBR (quality -1)
	int quality = -1;            // -1 = kbps as given; 0..3 = economy / working / high / maximum (QualityKbps)
	bool keepAlpha = true;       // keep a source's alpha where the codec can (ProRes 4444 / XQ; H.264 has none)
	VCodec codec = VCodec::Auto;
	int prores = 4;              // ProRes profile 0..5 (VCodec::ProRes)
	int keyint = 10;             // frames between key frames
	bool lowPriority = false;    // fewer encoder threads (MyOBS is on air)
};

// the output is ProRes for this source (then a .mov), and whether it keeps the source's alpha
bool OutputIsProRes(const Settings &s, const MediaInfo &m);
bool OutputKeepsAlpha(const Settings &s, const MediaInfo &m);

struct Job {
	std::string input;
	std::string output;      // the finished file (.mov, also .mp4 / .mkv); written as output + ".part" and renamed at the end
	int64_t inFrame = 0;     // first source frame (source rate)
	int64_t outFrame = -1;   // last source frame, -1 = the end
};

struct Progress {
	double fraction = 0.0;   // 0..1 of the whole job
	int64_t frames = 0;      // frames written
	int64_t total = 0;       // frames to write
	double fps = 0.0;        // frames written per second (speed)
};

struct Result {
	bool ok = false;
	bool cancelled = false;
	std::string error;          // English, short
	std::string encoder;        // "NVIDIA NVENC (h264_nvenc)", "x264 (libx264)"...
	int64_t frames = 0;         // video frames written
	int fpsNum = 0, fpsDen = 1; // the file's rate
	int width = 0, height = 0;
	int64_t audioSamples = 0;   // per channel, 48 kHz
	double segStart = 0.0;      // the source range encoded (seconds from the source's first frame)
	double segEnd = 0.0;
	bool deinterlaced = false;
	double loudnessIn = 0.0;    // measured LUFS (loudness on)
	double gainDb = 0.0;        // applied
	std::vector<std::string> notes; // what the log should say (gain limited by the peak, sound missing...)
};

/* graphics cards (Windows: DXGI adapters without the software renderer; empty elsewhere) */
struct Gpu {
	int index = 0;
	std::string name;
	unsigned vendor = 0; // 0x10DE NVIDIA, 0x1002 AMD, 0x8086 Intel
};
std::vector<Gpu> Gpus();

/* the encoders this FFmpeg build has, in the order Auto tries them (open tested on a tiny picture) */
struct EncoderChoice {
	Family family;
	std::string codec; // "h264_nvenc", "h264_amf", "h264_mf", "libx264"
	std::string title; // "NVIDIA NVENC"
};
std::vector<EncoderChoice> Candidates(const Settings &s);
/* which one really opens on this computer (first that does), "" = none */
std::string WorkingEncoderTitle(const Settings &s);

/* the rate an «as the source» output gets: a standard rate within 0.5 %, else the source's own */
void OutputRate(const MediaInfo &m, const Settings &s, int &num, int &den);
/* the size: the source's display size (square pixels), even; or the project's */
void OutputSize(const MediaInfo &m, const Settings &s, int &w, int &h);

using ProgressFn = std::function<void(const Progress &)>;
Result Transcode(const Job &job, const Settings &s, const std::atomic<bool> *cancel = nullptr,
		 const ProgressFn &progress = {});

/* EBU R128 / ITU-R BS.1770-4 integrated loudness of 48 kHz stereo float (LUFS, -70 = silence) */
class LoudnessMeter {
public:
	LoudnessMeter();
	void Add(const float *l, const float *r, size_t n);
	double Integrated() const;
	float Peak() const { return peak_; }

private:
	struct Biquad {
		double b0, b1, b2, a1, a2, z1 = 0, z2 = 0;
		double Run(double x)
		{
			const double y = b0 * x + z1;
			z1 = b1 * x - a1 * y + z2;
			z2 = b2 * x - a2 * y;
			return y;
		}
	};
	Biquad shelf_[2], hp_[2];
	double sum_ = 0.0;     // of the current 100 ms step
	size_t inStep_ = 0;
	std::vector<double> steps_; // mean square of every 100 ms step
	float peak_ = 0.0f;
};

} // namespace myobs::enc
