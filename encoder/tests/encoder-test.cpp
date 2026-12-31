/* MyOBS Encoder: automatic tests of the engine part (no window, no GPU needed - x264 on CI).
 *
 *   1. a synthetic source VFR 29.97 interlaced + sound 44.1 kHz -> the working codec: constant rate,
 *      progressive, a key frame every 10 frames, no B-frames, H.264 High, Rec.709 limited, PCM 24 bit
 *      48 kHz; only in..out, exact to the frame (decoded and the frame numbers read back);
 *   2. PCM against AAC after a seek (what the «Клип» input does): which sound is exact;
 *   3. loudness EBU R128 -23 LUFS;
 *   4. a queue of 3 files; 5. cancel and stop; 6. output names.
 * Exit code 0 = all passed. */
#include "media.hpp"
#include "queue.hpp"
#include "synth.hpp"
#include "transcode.hpp"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/pixdesc.h>
#include <libswresample/swresample.h>
}

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <map>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
using namespace myobs::enc;

namespace {

int g_failed = 0, g_passed = 0;

void Check(bool ok, const std::string &what)
{
	std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", what.c_str());
	std::fflush(stdout);
	(ok ? g_passed : g_failed)++;
}

std::string Dir()
{
	static std::string d = [] {
		fs::path p = fs::temp_directory_path() / "myobs-encoder-test";
		std::error_code ec;
		fs::remove_all(p, ec);
		fs::create_directories(p, ec);
		const std::u8string u = p.u8string();
		return std::string(u.begin(), u.end());
	}();
	return d;
}

std::string In(const std::string &name)
{
	return Dir() + "/" + name;
}

struct Decoded {
	int64_t frames = 0;
	std::vector<int> codes;
	std::vector<int64_t> pts;         // of the video packets, in decode order
	std::vector<bool> keyPackets;     // in decode order
	int bFrames = 0;
	int interlacedFrames = 0;
	int profile = -1;
	std::string vcodec, acodec, pixfmt;
	int colorSpace = -1, colorRange = -1, fieldOrder = -1, videoDelay = -1;
	AVRational tb{1, 1}, avgRate{0, 1};
	int sampleRate = 0, channels = 0;
	int64_t samples = 0;
	double comb = 0.0; /* combing of the picture's middle (interlace) */
	std::vector<float> left;
	float alphaLeft = -1.0f, alphaRight = -1.0f; /* the first frame's alpha (0..1) at a quarter / three quarters of the middle row */
};

/* line-to-line difference against the neighbours' mean in the bar area: high = combed */
double Combing(const AVFrame *f)
{
	double sum = 0.0;
	int n = 0;
	for (int y = f->height / 3 + 2; y < f->height * 5 / 6 - 2; y++) {
		const uint8_t *a = f->data[0] + (size_t)(y - 1) * f->linesize[0];
		const uint8_t *b = f->data[0] + (size_t)y * f->linesize[0];
		const uint8_t *c = f->data[0] + (size_t)(y + 1) * f->linesize[0];
		for (int x = 0; x < f->width; x++) {
			sum += std::fabs(b[x] - (a[x] + c[x]) / 2.0);
			n++;
		}
	}
	return n ? sum / n : 0.0;
}

Decoded Decode(const std::string &path, bool keepSound = false)
{
	Decoded d;
	AVFormatContext *fmt = nullptr;
	if (avformat_open_input(&fmt, path.c_str(), nullptr, nullptr) < 0)
		return d;
	avformat_find_stream_info(fmt, nullptr);
	const int vi = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
	const int ai = av_find_best_stream(fmt, AVMEDIA_TYPE_AUDIO, -1, vi, nullptr, 0);
	AVCodecContext *vd = nullptr, *ad = nullptr;
	if (vi >= 0) {
		const AVCodecParameters *p = fmt->streams[vi]->codecpar;
		d.vcodec = avcodec_get_name(p->codec_id);
		d.profile = p->profile;
		d.pixfmt = av_get_pix_fmt_name((AVPixelFormat)p->format) ? av_get_pix_fmt_name((AVPixelFormat)p->format) : "";
		d.colorSpace = p->color_space;
		d.colorRange = p->color_range;
		d.fieldOrder = p->field_order;
		d.videoDelay = p->video_delay;
		d.tb = fmt->streams[vi]->time_base;
		d.avgRate = fmt->streams[vi]->avg_frame_rate;
		const AVCodec *c = avcodec_find_decoder(p->codec_id);
		vd = avcodec_alloc_context3(c);
		avcodec_parameters_to_context(vd, p);
		avcodec_open2(vd, c, nullptr);
	}
	if (ai >= 0) {
		const AVCodecParameters *p = fmt->streams[ai]->codecpar;
		d.acodec = avcodec_get_name(p->codec_id);
		d.sampleRate = p->sample_rate;
		d.channels = p->ch_layout.nb_channels;
		const AVCodec *c = avcodec_find_decoder(p->codec_id);
		ad = avcodec_alloc_context3(c);
		avcodec_parameters_to_context(ad, p);
		avcodec_open2(ad, c, nullptr);
	}
	AVPacket *pkt = av_packet_alloc();
	AVFrame *f = av_frame_alloc();
	double comb = 0.0;
	auto takeVideo = [&]() {
		while (avcodec_receive_frame(vd, f) >= 0) {
			d.frames++;
			d.codes.push_back(ReadFrameCode(f->data[0], f->linesize[0], f->width, f->height));
			if (const AVPixFmtDescriptor *pd = av_pix_fmt_desc_get((AVPixelFormat)f->format);
			    d.frames == 1 && pd && (pd->flags & AV_PIX_FMT_FLAG_ALPHA) && !(pd->flags & AV_PIX_FMT_FLAG_RGB) && f->data[3]) {
				const int depth = pd->comp[3].depth, y = f->height / 2;
				auto at = [&](int x) {
					const uint8_t *row = f->data[3] + (size_t)y * f->linesize[3];
					const int v = depth > 8 ? ((const uint16_t *)row)[x] : row[x];
					return (float)v / (float)((1 << depth) - 1);
				};
				d.alphaLeft = at(f->width / 4);
				d.alphaRight = at(f->width * 3 / 4);
			}
			if (f->pict_type == AV_PICTURE_TYPE_B)
				d.bFrames++;
			if (f->flags & AV_FRAME_FLAG_INTERLACED)
				d.interlacedFrames++;
			comb += Combing(f);
		}
	};
	auto takeAudio = [&]() {
		while (avcodec_receive_frame(ad, f) >= 0) {
			d.samples += f->nb_samples;
			if (keepSound)
				for (int i = 0; i < f->nb_samples; i++) {
					float v = 0.0f;
					switch (f->format) {
					case AV_SAMPLE_FMT_FLTP:
						v = ((const float *)f->data[0])[i];
						break;
					case AV_SAMPLE_FMT_S32:
						v = ((const int32_t *)f->data[0])[i * f->ch_layout.nb_channels] / 2147483648.0f;
						break;
					case AV_SAMPLE_FMT_S16:
						v = ((const int16_t *)f->data[0])[i * f->ch_layout.nb_channels] / 32768.0f;
						break;
					default:
						break;
					}
					d.left.push_back(v);
				}
		}
	};
	while (av_read_frame(fmt, pkt) >= 0) {
		if (pkt->stream_index == vi) {
			d.pts.push_back(pkt->pts);
			d.keyPackets.push_back((pkt->flags & AV_PKT_FLAG_KEY) != 0);
			if (avcodec_send_packet(vd, pkt) >= 0)
				takeVideo();
		} else if (pkt->stream_index == ai && ad && avcodec_send_packet(ad, pkt) >= 0) {
			takeAudio();
		}
		av_packet_unref(pkt);
	}
	if (vd) {
		avcodec_send_packet(vd, nullptr);
		takeVideo();
	}
	if (ad) {
		avcodec_send_packet(ad, nullptr);
		takeAudio();
	}
	d.comb = d.frames ? comb / d.frames : 0.0;
	av_frame_free(&f);
	av_packet_free(&pkt);
	avcodec_free_context(&vd);
	avcodec_free_context(&ad);
	avformat_close_input(&fmt);
	return d;
}

/* 1. the working codec from a VFR interlaced source, in..out exact */
void TestWorkingCodec()
{
	std::printf("\n== working codec from VFR 29.97 interlaced, sound 44.1 kHz ==\n");
	SynthOptions o; /* 720x480 29.97 interlaced, every 7th frame missing, AAC 44.1 kHz, B-frames, GOP 30 */
	o.seconds = 6.0;
	std::vector<int64_t> present;
	std::string err;
	const std::string src = In("vfr-interlaced.mkv");
	Check(MakeSynthetic(src, o, &err, &present), "synthetic source written " + err);
	const MediaInfo m = Probe(src);
	std::printf("  source: %s | %s | fps %d/%d vfr %d interlaced %d (%s) gop %d B %d\n", VideoSummary(m).c_str(),
		    AudioSummary(m).c_str(), m.fpsNum, m.fpsDen, m.vfr, m.interlaced, m.fieldOrder.c_str(), m.gop, m.bframes);
	Check(m.ok && m.vfr, "source probe: variable frame rate seen");
	Check(m.interlaced, "source probe: interlaced seen");
	Check(std::fabs(m.Fps() - 29.97) < 0.05, "source probe: 29.97 fps (" + std::to_string(m.Fps()) + ")");
	Check(m.hasAudio && m.sampleRate == 44100, "source probe: sound 44.1 kHz");
	Check(!IsWorkingCodec(m), "source probe: not the working codec");
	const Decoded sd = Decode(src);
	Check(sd.interlacedFrames > 0, "source decodes as interlaced frames (" + std::to_string(sd.interlacedFrames) + ")");

	const int64_t in = 30, out = 89; /* 60 frames */
	Job job;
	job.input = src;
	job.output = In("vfr-interlaced_work.mov");
	job.inFrame = in;
	job.outFrame = out;
	Settings s; /* as the source: size 720x480, rate 29.97; PCM 24 in MOV; Auto encoder */
	s.audio = AudioCodec::Pcm24;
	double lastFraction = 0.0;
	int reports = 0;
	const Result r = Transcode(job, s, nullptr, [&](const Progress &p) {
		lastFraction = p.fraction;
		reports++;
	});
	std::printf("  result: ok %d, %s, %lld frames %d/%d %dx%d, samples %lld, segment %.4f..%.4f, deinterlaced %d, error '%s'\n",
		    r.ok, r.encoder.c_str(), (long long)r.frames, r.fpsNum, r.fpsDen, r.width, r.height, (long long)r.audioSamples,
		    r.segStart, r.segEnd, r.deinterlaced, r.error.c_str());
	for (const std::string &n : r.notes)
		std::printf("  note: %s\n", n.c_str());
	Check(r.ok, "transcode finished");
	Check(reports > 0 && lastFraction > 0.99, "progress reported up to 100 %");
	Check(!fs::exists(job.output + ".part"), "no unfinished .part file left");
	const Decoded d = Decode(job.output);
	Check(d.vcodec == "h264", "output: H.264 (" + d.vcodec + ")");
	Check(d.profile == 100, "output: profile High (" + std::to_string(d.profile) + ")");
	Check(d.pixfmt == "yuv420p", "output: 4:2:0 8 bit (" + d.pixfmt + ")");
	Check(d.colorSpace == AVCOL_SPC_BT709 && d.colorRange == AVCOL_RANGE_MPEG, "output: Rec.709 limited range");
	Check(d.frames == out - in + 1, "output: exactly the in..out frames (" + std::to_string(d.frames) + " of " +
					     std::to_string(out - in + 1) + ")");
	Check(d.interlacedFrames == 0 && (d.fieldOrder == AV_FIELD_PROGRESSIVE || d.fieldOrder == AV_FIELD_UNKNOWN),
	      "output: progressive (interlaced frames " + std::to_string(d.interlacedFrames) + ")");
	Check(d.comb < sd.comb * 0.6, "output: no combing left (comb " + std::to_string(d.comb) + " < source " + std::to_string(sd.comb) + ")");
	Check(d.bFrames == 0 && d.videoDelay == 0, "output: no B-frames");
	bool keys = d.keyPackets.size() == (size_t)d.frames;
	std::string keyList;
	for (size_t i = 0; i < d.keyPackets.size(); i++) {
		if (d.keyPackets[i])
			keyList += std::to_string(i) + " ";
		if (d.keyPackets[i] != (i % 10 == 0))
			keys = false;
	}
	Check(keys, "output: a key frame every 10 frames and only there (" + keyList + ")");
	/* constant rate: every packet time is its frame number exactly */
	std::vector<int64_t> pts = d.pts;
	std::sort(pts.begin(), pts.end());
	bool cfr = d.avgRate.num == 30000 && d.avgRate.den == 1001;
	for (size_t i = 0; i < pts.size(); i++)
		if (std::llround(pts[i] * av_q2d(d.tb) * 30000.0 / 1001.0) != (long long)i)
			cfr = false;
	Check(cfr, "output: constant 29.97 fps, every frame at its time (rate " + std::to_string(d.avgRate.num) + "/" +
			   std::to_string(d.avgRate.den) + ")");
	/* the frame numbers: tick n shows source frame in + n, or the one before it where the source has a gap */
	int wrong = 0;
	std::string got;
	for (int64_t n = 0; n < d.frames && n < (int64_t)d.codes.size(); n++) {
		int64_t want = -1;
		for (int64_t c : present)
			if (c <= in + n)
				want = c;
		if (d.codes[(size_t)n] != want)
			wrong++;
		if (n < 12 || n >= d.frames - 3)
			got += std::to_string(d.codes[(size_t)n]) + (d.codes[(size_t)n] != want ? "!" : "") + " ";
	}
	Check(wrong == 0 && !d.codes.empty() && d.codes.front() == in && d.codes.back() == out,
	      "output: frame-exact range " + std::to_string(in) + ".." + std::to_string(out) + ", gaps filled with the frame before (" +
		      got + "; wrong " + std::to_string(wrong) + ")");
	Check(d.acodec == "pcm_s24le" && d.sampleRate == 48000 && d.channels == 2, "output: sound PCM 24 bit 48 kHz stereo (" + d.acodec + ")");
	const int64_t wantSamples = (out - in + 1) * 1001 * 48000 / 30000;
	Check(d.samples == wantSamples, "output: sound exactly as long as the picture (" + std::to_string(d.samples) + " samples, " +
						std::to_string(wantSamples) + " expected)");
	const MediaInfo om = Probe(job.output);
	std::vector<std::string> why;
	const bool working = IsWorkingCodec(om, &why);
	std::string whyText;
	for (const auto &w : why)
		whyText += w + "; ";
	Check(working, "output: recognised as the working codec " + whyText);

	/* the same at 50p 1280x720 (the project's format): rate change and scaling */
	Settings p;
	p.width = 1280;
	p.height = 720;
	p.fpsNum = 50;
	job.output = In("vfr-interlaced_720p50.mkv");
	const Result r2 = Transcode(job, p);
	const Decoded d2 = Decode(job.output);
	const int64_t want2 = (int64_t)std::llround(60.0 * 1001 / 30000 * 50);
	Check(r2.ok && d2.frames == want2, "project format 1280x720 50p: " + std::to_string(d2.frames) + " frames (" +
						   std::to_string(want2) + " expected)");
}

/* 2. sound after a seek: PCM against AAC (the clip seeks a little earlier and decodes from there) */
double SoundErrorAfterSeek(const std::string &path)
{
	const Decoded ref = Decode(path, true);
	double worst = 0.0;
	for (double at : {0.5, 0.77, 1.21}) {
		AVFormatContext *fmt = nullptr;
		if (avformat_open_input(&fmt, path.c_str(), nullptr, nullptr) < 0)
			return 1.0;
		avformat_find_stream_info(fmt, nullptr);
		const int ai = av_find_best_stream(fmt, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
		AVStream *st = fmt->streams[ai];
		const AVCodec *c = avcodec_find_decoder(st->codecpar->codec_id);
		AVCodecContext *dec = avcodec_alloc_context3(c);
		avcodec_parameters_to_context(dec, st->codecpar);
		dec->pkt_timebase = st->time_base;
		avcodec_open2(dec, c, nullptr);
		av_seek_frame(fmt, ai, (int64_t)(at / av_q2d(st->time_base)), AVSEEK_FLAG_BACKWARD);
		AVPacket *pkt = av_packet_alloc();
		AVFrame *f = av_frame_alloc();
		bool first = true;
		while (first && av_read_frame(fmt, pkt) >= 0) {
			if (pkt->stream_index == ai && avcodec_send_packet(dec, pkt) >= 0)
				while (first && avcodec_receive_frame(dec, f) >= 0) {
					const int64_t pos = av_rescale_q(f->pts, st->time_base, AVRational{1, 48000});
					for (int i = 0; i < f->nb_samples && pos + i < (int64_t)ref.left.size(); i++) {
						float v = f->format == AV_SAMPLE_FMT_FLTP ? ((const float *)f->data[0])[i]
							  : f->format == AV_SAMPLE_FMT_S16 ? ((const int16_t *)f->data[0])[i * 2] / 32768.0f
											     : ((const int32_t *)f->data[0])[i * 2] / 2147483648.0f;
						if (pos + i >= 0)
							worst = std::max(worst, (double)std::fabs(v - ref.left[(size_t)(pos + i)]));
					}
					first = false;
				}
			av_packet_unref(pkt);
		}
		av_frame_free(&f);
		av_packet_free(&pkt);
		avcodec_free_context(&dec);
		avformat_close_input(&fmt);
	}
	return worst;
}

void TestPcmOrAac()
{
	std::printf("\n== sound: PCM 24 bit against AAC 320 after a seek ==\n");
	SynthOptions o;
	o.interlaced = false;
	o.dropEvery = 0;
	o.fpsNum = 50;
	o.fpsDen = 1;
	o.seconds = 2.0;
	o.audioRate = 48000;
	const std::string src = In("sound.mkv");
	Check(MakeSynthetic(src, o), "sound source written");
	Job job;
	job.input = src;
	Settings s;
	job.output = In("sound_pcm.mov");
	s.audio = AudioCodec::Pcm24;
	Check(Transcode(job, s).ok, "PCM version written");
	job.output = In("sound_aac.mp4"); /* the default since 0.13: AAC in MP4 */
	s.audio = AudioCodec::Aac320;
	Check(Transcode(job, s).ok, "AAC version written (MP4)");
	job.output = In("sound_pcm16.mov");
	s.audio = AudioCodec::Pcm16;
	Check(Transcode(job, s).ok, "PCM 16 version written (MOV)");
	{
		const Decoded d16 = Decode(In("sound_pcm16.mov"));
		const Decoded dAac = Decode(In("sound_aac.mp4"));
		Check(d16.acodec == "pcm_s16le" && d16.sampleRate == 48000 && d16.channels == 2, "PCM 16: sound PCM 16 bit 48 kHz stereo in MOV (" + d16.acodec + ")");
		Check(dAac.acodec == "aac" && dAac.frames > 0, "AAC: sound AAC in MP4, the picture there (" + dAac.acodec + ")");
	}
	const double pcm16 = SoundErrorAfterSeek(In("sound_pcm16.mov"));
	Check(pcm16 < 1e-4, "PCM 16: exact after a seek to 16 bits (" + std::to_string(pcm16) + ")");
	const double pcm = SoundErrorAfterSeek(In("sound_pcm.mov"));
	const double aac = SoundErrorAfterSeek(In("sound_aac.mp4"));
	std::printf("  largest error of the first decoded block after a seek: PCM %.6f, AAC %.6f\n", pcm, aac);
	Check(pcm < 1e-5, "PCM: exact from the first sample after a seek (" + std::to_string(pcm) + ")");
	Check(aac > pcm, "AAC: the first block after a seek is not exact (" + std::to_string(aac) + ") - PCM for the most exact scrubbing");
}

/* graphics with alpha: ProRes 4444 with its alpha in a .mov, the queue names it .mov */
void TestAlpha()
{
	std::printf("\n== alpha: ProRes 4444 ==\n");
	SynthOptions o;
	o.interlaced = false;
	o.dropEvery = 0;
	o.fpsNum = 25;
	o.fpsDen = 1;
	o.seconds = 1.0;
	o.audioRate = 0;
	o.alpha = true;
	o.container = "mov";
	const std::string src = In("alpha_src.mov");
	std::string err;
	if (!MakeSynthetic(src, o, &err)) {
		Check(false, "alpha source written (" + err + ")");
		return;
	}
	const MediaInfo m = Probe(src);
	Check(m.ok && m.alpha && m.vcodec == "prores", "probe: the source has alpha (" + m.pixfmt + ")");
	Check(IsWorkingCodec(m), "ProRes 4444 with alpha counts as the alpha working codec");
	Job job;
	job.input = src;
	job.output = In("alpha_out.mp4"); /* AAC chose .mp4: ProRes still goes into a MOV container */
	Settings s;
	const Result r = Transcode(job, s);
	Check(r.ok && r.encoder.find("ProRes") != std::string::npos, "transcoded with ProRes 4444 (" + r.encoder + " " + r.error + ")");
	const Decoded d = Decode(In("alpha_out.mp4"));
	std::printf("  out: %s %s, alpha left %.3f right %.3f\n", d.vcodec.c_str(), d.pixfmt.c_str(), d.alphaLeft, d.alphaRight);
	Check(d.vcodec == "prores" && d.alphaLeft >= 0.0f && d.alphaLeft < 0.02f && d.alphaRight > 0.98f,
	      "the alpha is kept: the left half transparent, the right opaque");
	s.keepAlpha = false;
	job.output = In("alpha_off.mkv");
	const Result r2 = Transcode(job, s);
	const Decoded d2 = Decode(job.output);
	Check(r2.ok && d2.vcodec == "h264" && d2.alphaLeft < 0.0f, "alpha off: H.264 as before (" + d2.vcodec + ")");
	OutputRule rule;
	rule.ext = "mp4";
	Check(OutputPath(src, rule, 0, -1).find(".mp4") != std::string::npos, "names: the rule's extension for ordinary files");
	{ /* the codec chosen by hand: ProRes 422 HQ (no alpha there), ProRes 4444 with the alpha off */
		Settings p;
		p.codec = VCodec::ProRes;
		p.prores = 3;
		job.output = In("prores_hq.mov");
		const Result r3 = Transcode(job, p);
		const Decoded d3 = Decode(job.output);
		std::printf("  ProRes HQ: %s %s alpha %.2f\n", r3.encoder.c_str(), d3.pixfmt.c_str(), d3.alphaLeft);
		Check(r3.ok && d3.vcodec == "prores" && d3.pixfmt.find("422") != std::string::npos && d3.alphaLeft < 0.0f,
		      "codec ProRes 422 HQ chosen: 4:2:2, no alpha (" + d3.pixfmt + ")");
		p.prores = 4;
		p.keepAlpha = false;
		job.output = In("prores_noalpha.mov");
		const Result r4 = Transcode(job, p);
		const Decoded d4 = Decode(job.output);
		Check(r4.ok && d4.vcodec == "prores" && d4.alphaLeft < 0.0f, "ProRes 4444 with the alpha off: no alpha (" + d4.pixfmt + ")");
		Check(OutputIsProRes(p, m) && !OutputKeepsAlpha(p, m), "ProRes chosen: a .mov, the alpha off is not kept");
		p.codec = VCodec::H264;
		p.keepAlpha = true;
		Check(!OutputIsProRes(p, m) && !OutputKeepsAlpha(p, m), "H.264 chosen: no ProRes, no alpha even with the alpha on");
		p.quality = -1;
		p.kbps = 12000;
		Check(QualityKbps(p.quality, 3840, 2160, p.kbps) == 12000, "own bit rate: exactly as given at any size");
	}
}

/* 3. loudness */
void TestLoudness()
{
	std::printf("\n== loudness EBU R128 ==\n");
	SynthOptions o;
	o.interlaced = false;
	o.dropEvery = 0;
	o.fpsNum = 25;
	o.fpsDen = 1;
	o.seconds = 5.0;
	o.audioRate = 48000;
	o.level = 0.5;
	const std::string src = In("loud.mkv");
	Check(MakeSynthetic(src, o), "loud source written");
	for (int target : {-23, -16}) {
		Job job;
		job.input = src;
		job.output = In("loud_" + std::to_string(-target) + ".mkv");
		Settings s;
		s.loudness = target;
		const Result r = Transcode(job, s);
		const Decoded d = Decode(job.output, true);
		LoudnessMeter meter;
		meter.Add(d.left.data(), d.left.data(), d.left.size());
		const double got = meter.Integrated();
		std::printf("  target %d: measured in %.2f LUFS, gain %.2f dB, out %.2f LUFS\n", target, r.loudnessIn, r.gainDb, got);
		Check(r.ok && std::fabs(got - target) < 0.6, "loudness " + std::to_string(target) + " LUFS (" + std::to_string(got) + ")");
	}
}

/* 4. queue of three, 5. cancel / stop */
void TestQueue()
{
	std::printf("\n== queue of 3 files ==\n");
	std::vector<std::string> files;
	for (int i = 0; i < 3; i++) {
		SynthOptions o;
		o.interlaced = i == 1;
		o.dropEvery = i == 2 ? 5 : 0;
		o.fpsNum = i == 0 ? 25 : 30000;
		o.fpsDen = i == 0 ? 1 : 1001;
		o.seconds = 2.0;
		o.width = 640;
		o.height = 360;
		files.push_back(In("q" + std::to_string(i) + ".mov"));
		o.container = "mov";
		Check(MakeSynthetic(files.back(), o), "queue source " + std::to_string(i + 1));
	}
	Queue q;
	OutputRule rule;
	rule.folder = Folder::Own;
	rule.ownFolder = In("out");
	q.SetRule(rule);
	int finished = 0;
	q.onFinished = [&](const Item &) { finished++; };
	std::vector<int> ids;
	for (const auto &f : files)
		ids.push_back(q.Add(f, 5, 34));
	q.Start();
	Check(q.WaitIdle(120000), "queue: all three finished in time");
	int done = 0;
	for (const Item &it : q.Snapshot()) {
		const Decoded d = Decode(it.output);
		std::printf("  %s -> %s: state %d, %lld frames %s\n", it.input.c_str(), it.output.c_str(), (int)it.state, (long long)d.frames,
			    it.error.c_str());
		if (it.state == State::Done && IsWorkingCodec(Probe(it.output)) && d.frames == 30)
			done++;
	}
	Check(done == 3 && finished == 3, "queue: 3 files done, each 30 frames in the working codec (" + std::to_string(done) + ")");

	/* skip an existing file */
	rule.existing = Existing::Skip;
	q.SetRule(rule);
	q.Retry(ids[0]);
	q.Start();
	q.WaitIdle(30000);
	Check(q.Get(ids[0]).state == State::Skipped, "queue: «skip» leaves an existing file alone");

	std::printf("\n== cancel and stop ==\n");
	SynthOptions big;
	big.width = 1920;
	big.height = 1080;
	big.interlaced = false;
	big.dropEvery = 0;
	big.fpsNum = 50;
	big.fpsDen = 1;
	big.seconds = 12.0;
	const std::string bigFile = In("big.mkv");
	Check(MakeSynthetic(bigFile, big), "long source written");
	Queue q2;
	OutputRule r2;
	r2.folder = Folder::Own;
	r2.ownFolder = In("out2");
	q2.SetRule(r2);
	const int a = q2.Add(bigFile);
	const int b = q2.Add(files[0]);
	q2.Start();
	auto waitProgress = [&](int id) {
		for (int i = 0; i < 600; i++) {
			const Item it = q2.Get(id);
			if (it.state == State::Running && it.progress.fraction > 0.03)
				return true;
			std::this_thread::sleep_for(std::chrono::milliseconds(50));
		}
		return false;
	};
	Check(waitProgress(a), "cancel: the long file runs");
	const std::string outA = q2.Get(a).output;
	q2.CancelItem(a);
	Check(q2.WaitIdle(60000), "cancel: the queue goes on and ends");
	Check(q2.Get(a).state == State::Cancelled, "cancel: the file is cancelled");
	Check(!fs::exists(outA) && !fs::exists(outA + ".part"), "cancel: no file left behind");
	Check(q2.Get(b).state == State::Done, "cancel: the next file was encoded");
	/* stop: the running file goes back to waiting */
	q2.Retry(a);
	q2.Start();
	Check(waitProgress(a), "stop: the long file runs again");
	q2.Stop();
	for (int i = 0; i < 200 && q2.Busy(); i++)
		std::this_thread::sleep_for(std::chrono::milliseconds(50));
	Check(!q2.Busy() && q2.Get(a).state == State::Waiting && !fs::exists(outA + ".part"), "stop: the file is waiting again, nothing half-written");
}

void TestNames()
{
	std::printf("\n== output names ==\n");
	OutputRule r; /* AAC by default: .mp4 */
	const std::string a = OutputPath("C:/clips/intro.mov", r, 0, -1);
	Check(a == "C:/clips/intro_work.mp4" || a == "C:/clips\\intro_work.mp4", "next to the source, AAC - .mp4: " + a);
	r.ext = OutputExtension(AudioCodec::Pcm16);
	const std::string a2 = OutputPath("C:/clips/intro.mov", r, 0, -1);
	Check(a2 == "C:/clips/intro_work.mov" || a2 == "C:/clips\\intro_work.mov", "PCM - .mov: " + a2);
	Check(QualityKbps(1, 1920, 1080) == 40000 && QualityKbps(-1, 3840, 2160) == 40000 && QualityKbps(0, 1920, 1080) == 20000 &&
		      QualityKbps(3, 1920, 1080) == 150000 && QualityKbps(1, 3840, 2160) > 110000 && QualityKbps(1, 1280, 720) == 40000,
	      "quality levels: 20 / 40 / 80 / 150 Mbit/s at 1080, about x3 at 4K, the fixed rate when no level ("
	      + std::to_string(QualityKbps(1, 3840, 2160)) + " kbps at 4K)");
	r.pattern = "{name}_{preset}_{in}-{out}";
	r.presetTag = "1080p50";
	r.folder = Folder::Own;
	r.ownFolder = "D:/out";
	const std::string b = OutputPath("C:/clips/intro.mov", r, 10, 99);
	Check(b.find("intro_1080p50_10-99.mov") != std::string::npos && b.find("D:/out") == 0, "own folder and pattern: " + b);
	r.pattern = "{name}";
	r.folder = Folder::NextToSource;
	const std::string c = OutputPath("C:/clips/intro.mov", r, 0, -1);
	Check(c != "C:/clips/intro.mov" && c != "C:/clips\\intro.mov", "never over the source: " + c);
}

} // namespace

int main()
{
	av_log_set_level(AV_LOG_ERROR);
	std::printf("MyOBS Encoder tests, FFmpeg %s, working encoder here: %s\n", av_version_info(),
		    WorkingEncoderTitle(Settings()).c_str());
	TestNames();
	TestWorkingCodec();
	TestPcmOrAac();
	TestAlpha();
	TestLoudness();
	TestQueue();
	std::printf("\nMyOBS Encoder tests: %d passed, %d failed\n", g_passed, g_failed);
	return g_failed ? 1 : 0;
}
