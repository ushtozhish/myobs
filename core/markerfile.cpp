// The recorded file's check (markerfile.hpp).
#include "markerfile.hpp"
#include "marker.hpp"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libswscale/swscale.h>
}

#include <cstdio>
#include <vector>

namespace myobs {
namespace marker {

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
	const int a = av_find_best_stream(fmt, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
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
		av_packet_unref(pkt);
	}
	if (!stop) {
		avcodec_send_packet(dec, nullptr);
		while (avcodec_receive_frame(dec, f) >= 0)
			take(f);
	}
	av_frame_free(&f);
	av_packet_free(&pkt);
	sws_freeContext(sws);
	avcodec_free_context(&dec);
	avformat_close_input(&fmt);
	return r;
}

} // namespace marker
} // namespace myobs
