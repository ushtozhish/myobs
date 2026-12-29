#include "synth.hpp"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/opt.h>
}

#include <cmath>
#include <cstring>

namespace myobs::enc {

namespace {

constexpr double kPi = 3.14159265358979323846;

void DrawFrame(AVFrame *f, int64_t code, bool interlaced, int64_t index)
{
	const int w = f->width, h = f->height;
	for (int y = 0; y < h; y++) {
		uint8_t *row = f->data[0] + (size_t)y * f->linesize[0];
		for (int x = 0; x < w; x++)
			row[x] = (uint8_t)(40 + 120 * x / std::max(1, w - 1)); /* a ramp */
	}
	/* the moving bar: in an interlaced frame the bottom field is half a frame later */
	const int barW = std::max(8, w / 24);
	for (int y = h / 3; y < h * 5 / 6; y++) {
		const bool bottom = (y & 1) == 1;
		const double t = (double)index + (interlaced && bottom ? 0.5 : 0.0);
		const int x0 = (int)std::fmod(t * w / 40.0, (double)(w - barW));
		uint8_t *row = f->data[0] + (size_t)y * f->linesize[0];
		for (int x = x0; x < x0 + barW && x < w; x++)
			row[x] = 230;
	}
	/* the code: 16 blocks */
	const int cy = h / 18, bh = std::max(4, h / 30), bw = std::max(4, w / 40);
	for (int b = 0; b < 16; b++) {
		const uint8_t v = (code >> b) & 1 ? 235 : 16;
		const int cx = (2 * b + 1) * w / 32;
		for (int y = std::max(0, cy - bh); y < std::min(h, cy + bh); y++)
			std::memset(f->data[0] + (size_t)y * f->linesize[0] + std::max(0, cx - bw), v, (size_t)(2 * bw));
	}
	for (int p = 1; p < 3; p++)
		for (int y = 0; y < (h + 1) / 2; y++)
			std::memset(f->data[p] + (size_t)y * f->linesize[p], 128, (size_t)(w + 1) / 2);
}

} // namespace

int ReadFrameCode(const uint8_t *y, int linesize, int width, int height)
{
	const int row = height / 18;
	int code = 0;
	for (int b = 0; b < 16; b++) {
		const uint8_t v = y[(size_t)row * linesize + (2 * b + 1) * width / 32];
		if (v > 60 && v < 190)
			return -1;
		if (v > 126)
			code |= 1 << b;
	}
	return code;
}

bool MakeSynthetic(const std::string &path, const SynthOptions &o, std::string *error, std::vector<int64_t> *codes)
{
	auto fail = [&](const char *why) {
		if (error)
			*error = why;
		return false;
	};
	AVFormatContext *oc = nullptr;
	if (avformat_alloc_output_context2(&oc, nullptr, o.container.c_str(), path.c_str()) < 0 || !oc)
		return fail("no muxer");
	const AVCodec *vc = avcodec_find_encoder_by_name(o.alpha ? "prores_ks" : o.videoCodec.c_str());
	if (o.alpha && !vc) {
		avformat_free_context(oc);
		return fail("no ProRes encoder (alpha)");
	}
	if (!vc)
		vc = avcodec_find_encoder(AV_CODEC_ID_MPEG2VIDEO);
	if (!vc) {
		avformat_free_context(oc);
		return fail("no video encoder");
	}
	AVCodecContext *v = avcodec_alloc_context3(vc);
	v->width = o.width;
	v->height = o.height;
	v->pix_fmt = o.alpha ? AV_PIX_FMT_YUVA444P10LE : AV_PIX_FMT_YUV420P;
	/* a fine clock: a dropped frame leaves a gap of two frame times */
	v->time_base = AVRational{o.fpsDen, o.fpsNum};
	v->framerate = AVRational{o.fpsNum, o.fpsDen};
	v->gop_size = o.gop;
	v->max_b_frames = o.bframes;
	v->bit_rate = 8000000;
	v->color_range = AVCOL_RANGE_MPEG;
	v->colorspace = AVCOL_SPC_SMPTE170M;
	if (o.interlaced) {
		v->flags |= AV_CODEC_FLAG_INTERLACED_DCT | AV_CODEC_FLAG_INTERLACED_ME;
		v->field_order = AV_FIELD_TT;
	}
	if (oc->oformat->flags & AVFMT_GLOBALHEADER)
		v->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
	AVDictionary *opt = nullptr;
	if (std::strcmp(vc->name, "libx264") == 0)
		av_dict_set(&opt, "preset", "ultrafast", 0);
	if (o.alpha)
		av_dict_set(&opt, "profile", "4444", 0);
	int opened = avcodec_open2(v, vc, &opt);
	if (opened < 0 && o.interlaced && std::strcmp(vc->name, "mpeg2video") != 0) {
		/* a libx264 built without interlaced support (the OBS deps): interlaced MPEG-2, as broadcast files are */
		const AVCodec *mpeg2 = avcodec_find_encoder(AV_CODEC_ID_MPEG2VIDEO);
		if (mpeg2) {
			AVCodecContext *m = avcodec_alloc_context3(mpeg2);
			m->width = v->width;
			m->height = v->height;
			m->pix_fmt = v->pix_fmt;
			m->time_base = v->time_base;
			m->framerate = v->framerate;
			m->gop_size = v->gop_size;
			m->max_b_frames = v->max_b_frames;
			m->bit_rate = v->bit_rate;
			m->color_range = v->color_range;
			m->colorspace = v->colorspace;
			m->flags = v->flags;
			m->field_order = v->field_order;
			avcodec_free_context(&v);
			v = m;
			vc = mpeg2;
			AVDictionary *mo = nullptr;
			av_dict_set(&mo, "sc_threshold", "1000000000", 0); /* MPEG-2 closed GOP: no scene cuts */
			opened = avcodec_open2(v, vc, &mo);
			av_dict_free(&mo);
		}
	}
	if (opened < 0) {
		av_dict_free(&opt);
		avcodec_free_context(&v);
		avformat_free_context(oc);
		return fail("the video encoder did not open");
	}
	av_dict_free(&opt);
	AVStream *vs = avformat_new_stream(oc, nullptr);
	avcodec_parameters_from_context(vs->codecpar, v);
	vs->time_base = v->time_base;

	AVCodecContext *a = nullptr;
	AVStream *as = nullptr;
	if (o.audioRate > 0) {
		const AVCodec *ac = avcodec_find_encoder(AV_CODEC_ID_AAC);
		a = avcodec_alloc_context3(ac);
		a->sample_rate = o.audioRate;
		AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
		av_channel_layout_copy(&a->ch_layout, &stereo);
		a->sample_fmt = AV_SAMPLE_FMT_FLTP;
		a->bit_rate = 192000;
		a->time_base = AVRational{1, o.audioRate};
		if (oc->oformat->flags & AVFMT_GLOBALHEADER)
			a->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
		if (avcodec_open2(a, ac, nullptr) < 0) {
			avcodec_free_context(&a);
		} else {
			as = avformat_new_stream(oc, nullptr);
			avcodec_parameters_from_context(as->codecpar, a);
			as->time_base = a->time_base;
		}
	}
	if (avio_open(&oc->pb, path.c_str(), AVIO_FLAG_WRITE) < 0 || avformat_write_header(oc, nullptr) < 0) {
		avcodec_free_context(&v);
		avcodec_free_context(&a);
		if (oc->pb)
			avio_closep(&oc->pb);
		avformat_free_context(oc);
		return fail("the file cannot be written");
	}
	AVPacket *pkt = av_packet_alloc();
	auto drain = [&](AVCodecContext *c, AVStream *st) {
		while (avcodec_receive_packet(c, pkt) >= 0) {
			av_packet_rescale_ts(pkt, c->time_base, st->time_base);
			pkt->stream_index = st->index;
			av_interleaved_write_frame(oc, pkt);
		}
	};
	const int64_t frames = (int64_t)std::llround(o.seconds * o.fpsNum / o.fpsDen);
	const int64_t samples = o.audioRate > 0 ? (int64_t)std::llround(o.seconds * o.audioRate) : 0;
	int64_t sampleAt = 0;
	AVFrame *f = av_frame_alloc();
	f->format = AV_PIX_FMT_YUV420P;
	f->width = o.width;
	f->height = o.height;
	av_frame_get_buffer(f, 0);
	AVFrame *fa = nullptr; /* alpha: the 8-bit picture into 10-bit 4:4:4 + alpha */
	if (o.alpha) {
		fa = av_frame_alloc();
		fa->format = AV_PIX_FMT_YUVA444P10LE;
		fa->width = o.width;
		fa->height = o.height;
		av_frame_get_buffer(fa, 0);
	}
	for (int64_t i = 0; i < frames; i++) {
		/* sound up to this frame's time */
		while (a && sampleAt < samples && sampleAt * o.fpsNum < (i + 1) * (int64_t)o.fpsDen * o.audioRate) {
			AVFrame *af = av_frame_alloc();
			af->nb_samples = a->frame_size > 0 ? a->frame_size : 1024;
			af->format = a->sample_fmt;
			av_channel_layout_copy(&af->ch_layout, &a->ch_layout);
			af->sample_rate = a->sample_rate;
			av_frame_get_buffer(af, 0);
			for (int s = 0; s < af->nb_samples; s++) {
				const double t = (double)(sampleAt + s) / o.audioRate;
				const bool beep = std::fmod(t, 1.0) < 0.05;
				const float val = (float)(o.level * std::sin(2 * kPi * (beep ? 1000.0 : 440.0) * t));
				((float *)af->data[0])[s] = val;
				((float *)af->data[1])[s] = val;
			}
			af->pts = sampleAt;
			sampleAt += af->nb_samples;
			avcodec_send_frame(a, af);
			av_frame_free(&af);
			drain(a, as);
		}
		if (o.dropEvery > 0 && i % o.dropEvery == o.dropEvery - 1)
			continue; /* variable rate: this frame is missing */
		av_frame_make_writable(f);
		DrawFrame(f, i, o.interlaced, i);
		f->pts = i;
		f->flags = o.interlaced ? (AV_FRAME_FLAG_INTERLACED | AV_FRAME_FLAG_TOP_FIELD_FIRST) : 0;
		AVFrame *send = f;
		if (fa) {
			av_frame_make_writable(fa);
			for (int y = 0; y < o.height; y++) {
				const uint8_t *src = f->data[0] + (size_t)y * f->linesize[0];
				auto *Y = (uint16_t *)(fa->data[0] + (size_t)y * fa->linesize[0]);
				auto *U = (uint16_t *)(fa->data[1] + (size_t)y * fa->linesize[1]);
				auto *V = (uint16_t *)(fa->data[2] + (size_t)y * fa->linesize[2]);
				auto *A = (uint16_t *)(fa->data[3] + (size_t)y * fa->linesize[3]);
				for (int x = 0; x < o.width; x++) {
					Y[x] = (uint16_t)(src[x] << 2);
					U[x] = V[x] = 512;
					A[x] = x < o.width / 2 ? 0 : 1023;
				}
			}
			fa->pts = i;
			fa->flags = 0;
			send = fa;
		}
		if (avcodec_send_frame(v, send) < 0)
			break;
		if (codes)
			codes->push_back(i);
		drain(v, vs);
	}
	avcodec_send_frame(v, nullptr);
	drain(v, vs);
	if (a) {
		avcodec_send_frame(a, nullptr);
		drain(a, as);
	}
	av_write_trailer(oc);
	av_frame_free(&f);
	av_frame_free(&fa);
	av_packet_free(&pkt);
	avcodec_free_context(&v);
	avcodec_free_context(&a);
	avio_closep(&oc->pb);
	avformat_free_context(oc);
	return true;
}

} // namespace myobs::enc
