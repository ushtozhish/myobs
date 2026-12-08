// The recorded file's check (markerfile.hpp).
#include "markerfile.hpp"
#include "marker.hpp"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
}

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>
#include <vector>

namespace myobs {
namespace marker {

namespace {

/* the sound of the recording, mono 48 kHz, as it comes: the markers' 20 ms gaps found (1 ms windows against
 * the loudness of the last half second) with the tone that was heard just before each */
struct GapFinder {
	struct Gap {
		double t; // file time, s
		int id;   // marker tone before it, -1 none
	};
	std::vector<Gap> gaps;
	double start = -1.0; // file time of sample 0
	uint64_t n = 0;
	double acc = 0;
	int cnt = 0;
	std::vector<float> rmsRing = std::vector<float>(500, 0.0f);
	size_t rmsPos = 0, windows = 0;
	float loud = 0, lastRms = 0;
	int quiet = 0;
	bool loudBefore = false;
	uint64_t quietStart = 0;
	std::vector<float> hist = std::vector<float>(4800, 0.0f), snap;
	size_t histPos = 0;

	void Feed(const float *x, size_t m)
	{
		for (size_t i = 0; i < m; i++, n++) {
			hist[histPos] = x[i];
			histPos = (histPos + 1) % hist.size();
			acc += (double)x[i] * x[i];
			if (++cnt < 48)
				continue;
			const float rms = (float)std::sqrt(acc / 48.0);
			acc = 0;
			cnt = 0;
			rmsRing[rmsPos] = rms;
			rmsPos = (rmsPos + 1) % rmsRing.size();
			if (++windows % 50 == 0) {
				std::vector<float> c(rmsRing);
				std::nth_element(c.begin(), c.begin() + (ptrdiff_t)(c.size() / 2), c.end());
				loud = c[c.size() / 2];
			}
			if (loud < 1e-3f) {
				lastRms = rms;
				continue;
			}
			if (rms < loud * 0.1f) {
				if (quiet == 0) {
					quietStart = n - 47;
					loudBefore = lastRms >= loud * 0.5f;
					snap.assign(hist.begin() + (ptrdiff_t)histPos, hist.end());
					snap.insert(snap.end(), hist.begin(), hist.begin() + (ptrdiff_t)histPos);
				}
				quiet++;
			} else {
				if (quiet >= 15 && quiet <= 25 && loudBefore && rms >= loud * 0.5f && start >= 0)
					gaps.push_back({start + (double)quietStart / 48000.0, DetectTone(snap.data(), snap.size(), 48000)});
				quiet = 0;
			}
			lastRms = rms;
		}
	}
};

struct VRead {
	double t;
	uint32_t id, frame;
};

} // namespace

FileReport InspectFile(const std::string &path, double maxSeconds, const std::string &dumpDir)
{
	FileReport r;
	AVFormatContext *fmt = nullptr;
	if (avformat_open_input(&fmt, path.c_str(), nullptr, nullptr) < 0) {
		r.error = "cannot open";
		return r;
	}
	avformat_find_stream_info(fmt, nullptr);
	const int v = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
	int a = -1; /* the first sound track: Мастер */
	for (unsigned i = 0; i < fmt->nb_streams && a < 0; i++)
		if (fmt->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO)
			a = (int)i;
	if (a >= 0) {
		r.audio = true;
		const AVStream *as = fmt->streams[a];
		if (as->duration > 0)
			r.audioSeconds = as->duration * av_q2d(as->time_base);
		else if (fmt->duration > 0)
			r.audioSeconds = fmt->duration / (double)AV_TIME_BASE;
	}
	if (v < 0) {
		r.error = "no video";
		avformat_close_input(&fmt);
		return r;
	}
	AVStream *st = fmt->streams[v];
	r.fps = av_q2d(st->avg_frame_rate.num ? st->avg_frame_rate : st->r_frame_rate);
	const AVCodec *codec = avcodec_find_decoder(st->codecpar->codec_id);
	AVCodecContext *dec = codec ? avcodec_alloc_context3(codec) : nullptr;
	if (!dec || avcodec_parameters_to_context(dec, st->codecpar) < 0 || avcodec_open2(dec, codec, nullptr) < 0) {
		r.error = "no decoder";
		avcodec_free_context(&dec);
		avformat_close_input(&fmt);
		return r;
	}
	/* the sound: decoded to mono 48 kHz for the gaps */
	AVCodecContext *adec = nullptr;
	SwrContext *swr = nullptr;
	if (a >= 0) {
		const AVCodec *ac = avcodec_find_decoder(fmt->streams[a]->codecpar->codec_id);
		adec = ac ? avcodec_alloc_context3(ac) : nullptr;
		if (adec && (avcodec_parameters_to_context(adec, fmt->streams[a]->codecpar) < 0 || avcodec_open2(adec, ac, nullptr) < 0))
			avcodec_free_context(&adec);
		if (adec) {
			AVChannelLayout mono = AV_CHANNEL_LAYOUT_MONO;
			if (swr_alloc_set_opts2(&swr, &mono, AV_SAMPLE_FMT_FLT, 48000, &adec->ch_layout, adec->sample_fmt, adec->sample_rate,
						0, nullptr) < 0 || swr_init(swr) < 0)
				swr_free(&swr);
		}
	}
	GapFinder gf;
	std::vector<VRead> reads;
	std::vector<float> mono;
	auto feedAudio = [&](AVFrame *af) {
		if (!swr)
			return;
		if (gf.start < 0 && af->best_effort_timestamp != AV_NOPTS_VALUE)
			gf.start = af->best_effort_timestamp * av_q2d(fmt->streams[a]->time_base);
		const int max = swr_get_out_samples(swr, af->nb_samples) + 32;
		mono.resize((size_t)std::max(max, 1));
		uint8_t *out[1] = {(uint8_t *)mono.data()};
		const int got = swr_convert(swr, out, max, (const uint8_t **)af->extended_data, af->nb_samples);
		if (got > 0)
			gf.Feed(mono.data(), (size_t)got);
	};
	constexpr int W = 384, H = 216;
	std::vector<uint8_t> rgba((size_t)W * H * 4);
	SwsContext *sws = nullptr;
	AVPacket *pkt = av_packet_alloc();
	AVFrame *f = av_frame_alloc();
	bool have = false;
	int dumped = 0;
	uint32_t lastId = 0, lastFrame = 0;
	auto take = [&](AVFrame *fr) {
		r.frames++;
		if (fr->best_effort_timestamp != AV_NOPTS_VALUE)
			r.seconds = (fr->best_effort_timestamp - (st->start_time != AV_NOPTS_VALUE ? st->start_time : 0)) * av_q2d(st->time_base);
		sws = sws_getCachedContext(sws, fr->width, fr->height, (AVPixelFormat)fr->format, W, H, AV_PIX_FMT_RGBA, SWS_AREA,
					   nullptr, nullptr, nullptr);
		if (!sws)
			return;
		uint8_t *dst[4] = {rgba.data(), nullptr, nullptr, nullptr};
		int dstStride[4] = {W * 4, 0, 0, 0};
		sws_scale(sws, fr->data, fr->linesize, 0, fr->height, dst, dstStride);
		Code c;
		if (!Decode(rgba.data(), W, H, W * 4, true, c)) {
			r.unreadable++;
			if (have) { /* a mix of two pictures of the same marker in time? */
				float wgt = 0;
				for (uint32_t d = 0; d < 3; d++)
					if (BlendOf(rgba.data(), W, H, W * 4, true, lastId, lastFrame + d, lastFrame + d + 1, &wgt)) {
						r.blends++;
						break;
					}
			}
			if (BarPresent(rgba.data(), W, H, W * 4, true))
				r.transitions++; /* two markers mixed: a FADE / MERGE in the recording */
			have = false; /* mid-transition or another input: the run ends here */
			if (r.unreadSamples.size() < 6 && r.unreadable % 300 == 1)
				r.unreadSamples.push_back(std::to_string(r.frames) + ": " + BarLevels(rgba.data(), W, H, W * 4, true));
			if (!dumpDir.empty() && dumped < 4 && r.unreadable % 400 == 1) {
				const std::string name = dumpDir + "/unread-" + std::to_string(dumped++) + ".ppm";
				if (FILE *o = std::fopen(name.c_str(), "wb")) {
					std::fprintf(o, "P6\n%d %d\n255\n", W, H);
					for (size_t i = 0; i < (size_t)W * H; i++)
						std::fwrite(&rgba[i * 4], 1, 3, o);
					std::fclose(o);
				}
			}
			return;
		}
		r.read++;
		r.ids.insert(c.id);
		if (fr->best_effort_timestamp != AV_NOPTS_VALUE)
			reads.push_back({fr->best_effort_timestamp * av_q2d(st->time_base), c.id, c.frame});
		if (have && c.id == lastId) {
			const uint32_t d = (c.frame - lastFrame) & 0xFFFFFF;
			if (d == 0)
				r.repeats++;
			else if (d > 1 && d < 1000)
				r.jumps++;
		} else if (have) {
			r.switches++;
		}
		have = true;
		lastId = c.id;
		lastFrame = c.frame;
	};
	bool stop = false;
	while (!stop && av_read_frame(fmt, pkt) >= 0) {
		if (pkt->stream_index == v && avcodec_send_packet(dec, pkt) >= 0)
			while (avcodec_receive_frame(dec, f) >= 0) {
				take(f);
				if (maxSeconds > 0 && r.seconds > maxSeconds)
					stop = true;
			}
		if (adec && pkt->stream_index == a && avcodec_send_packet(adec, pkt) >= 0)
			while (avcodec_receive_frame(adec, f) >= 0)
				feedAudio(f);
		av_packet_unref(pkt);
	}
	if (!stop) {
		avcodec_send_packet(dec, nullptr);
		while (avcodec_receive_frame(dec, f) >= 0)
			take(f);
	}
	/* sound against picture: a gap starts at a whole second of the marker's clock; the picture of that marker shows
	 * frame k at the marker's time k / fps. For each gap heard while the same marker is in the picture around it:
	 * the picture's offset (file time - marker time, from the first appearance of each frame) gives the marker
	 * time of the gap; its distance to the nearest whole second is how far the sound is off (+ = sound late). */
	r.gaps = gf.gaps.size();
	{
		const AVRational fr = st->r_frame_rate.num ? st->r_frame_rate : st->avg_frame_rate;
		const double frameDur = fr.num ? (double)fr.den / fr.num : 0.0;
		std::vector<double> errs;
		for (const GapFinder::Gap &g : gf.gaps) {
			if (g.id < 0 || frameDur <= 0)
				continue;
			std::map<uint32_t, double> first;
			for (const VRead &vr : reads)
				if (vr.t >= g.t - 0.5 && vr.t <= g.t + 0.5 && (vr.id % 32) == (uint32_t)g.id) {
					auto it = first.find(vr.frame);
					if (it == first.end() || vr.t < it->second)
						first[vr.frame] = vr.t;
				}
			if (first.size() < 5)
				continue;
			std::vector<double> off;
			for (const auto &[k, t] : first)
				off.push_back(t - k * frameDur);
			std::nth_element(off.begin(), off.begin() + (ptrdiff_t)(off.size() / 2), off.end());
			const double markerTime = g.t - off[off.size() / 2];
			errs.push_back(markerTime - std::round(markerTime));
		}
		r.syncCount = errs.size();
		if (!errs.empty()) {
			std::vector<double> e(errs);
			std::sort(e.begin(), e.end());
			r.syncMedianMs = e[e.size() / 2] * 1000.0;
			std::vector<double> dev;
			for (double x : errs)
				dev.push_back(std::fabs(x - e[e.size() / 2]) * 1000.0);
			std::sort(dev.begin(), dev.end());
			r.syncSpreadMs = dev[std::min(dev.size() - 1, dev.size() * 95 / 100)];
		}
	}
	swr_free(&swr);
	avcodec_free_context(&adec);
	av_frame_free(&f);
	av_packet_free(&pkt);
	sws_freeContext(sws);
	avcodec_free_context(&dec);
	avformat_close_input(&fmt);
	return r;
}

} // namespace marker
} // namespace myobs
