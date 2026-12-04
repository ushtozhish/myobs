#include "frames.hpp"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libswscale/swscale.h>
}

#include <algorithm>
#include <cmath>
#include <deque>

namespace myobs::enc {

struct FrameReader::Impl {
	AVFormatContext *fmt = nullptr;
	AVCodecContext *dec = nullptr;
	SwsContext *sws = nullptr;
	AVPacket *pkt = nullptr;
	AVFrame *frame = nullptr;
	int vi = -1;
	AVRational rate{25, 1};
	AVRational tb{1, 1000};
	int64_t start = 0;
	int64_t count = 0;
	int64_t next = -1; /* the frame the decoder gives next without a seek */
	bool eof = false;
	int outW = 0, outH = 0;
	std::deque<Picture> cache;

	~Impl()
	{
		sws_freeContext(sws);
		av_frame_free(&frame);
		av_packet_free(&pkt);
		avcodec_free_context(&dec);
		if (fmt)
			avformat_close_input(&fmt);
	}

	int64_t IndexOf(int64_t pts) const
	{
		const double t = (pts - start) * av_q2d(tb);
		return (int64_t)std::llround(t * av_q2d(rate));
	}

	void Keep(const AVFrame *f, int64_t n)
	{
		for (const Picture &p : cache)
			if (p.frame == n)
				return;
		Picture p;
		p.frame = n;
		p.width = outW;
		p.height = outH;
		p.interlaced = (f->flags & AV_FRAME_FLAG_INTERLACED) != 0;
		p.rgb.resize((size_t)outW * outH * 3);
		sws = sws_getCachedContext(sws, f->width, f->height, (AVPixelFormat)f->format, outW, outH, AV_PIX_FMT_RGB24,
					   SWS_BILINEAR, nullptr, nullptr, nullptr);
		if (!sws)
			return;
		uint8_t *dst[1] = {p.rgb.data()};
		const int stride[1] = {outW * 3};
		sws_scale(sws, f->data, f->linesize, 0, f->height, dst, stride);
		cache.push_back(std::move(p));
		while (cache.size() > 48)
			cache.pop_front();
	}

	const Picture *Cached(int64_t n) const
	{
		for (const Picture &p : cache)
			if (p.frame == n)
				return &p;
		return nullptr;
	}

	void Seek(int64_t n)
	{
		/* a little earlier than the frame: the key frame before it */
		const int64_t ts = start + av_rescale_q(std::max<int64_t>(0, n), AVRational{rate.den, rate.num}, tb);
		const int i = av_index_search_timestamp(fmt->streams[vi], ts, AVSEEK_FLAG_BACKWARD);
		if (i >= 0)
			av_seek_frame(fmt, vi, avformat_index_get_entry(fmt->streams[vi], i)->timestamp, AVSEEK_FLAG_BACKWARD);
		else if (av_seek_frame(fmt, vi, ts, AVSEEK_FLAG_BACKWARD) < 0)
			av_seek_frame(fmt, vi, start, AVSEEK_FLAG_BACKWARD);
		avcodec_flush_buffers(dec);
		eof = false;
		next = -1;
	}

	/* decodes frames until frame n is cached (or passed); false at the end of the file */
	bool DecodeTo(int64_t n)
	{
		int guard = 0;
		while (guard++ < 2000) {
			const int r = avcodec_receive_frame(dec, frame);
			if (r >= 0) {
				const int64_t pts = frame->best_effort_timestamp != AV_NOPTS_VALUE ? frame->best_effort_timestamp : frame->pts;
				const int64_t idx = pts != AV_NOPTS_VALUE ? IndexOf(pts) : (next >= 0 ? next : 0);
				next = idx + 1;
				/* the frames of the way to n (from n - 40 on) are kept for stepping back */
				if (idx >= n - 40)
					Keep(frame, idx);
				av_frame_unref(frame);
				if (idx >= n)
					return true;
				continue;
			}
			if (r == AVERROR_EOF)
				return false;
			if (eof) {
				avcodec_send_packet(dec, nullptr);
				continue;
			}
			if (av_read_frame(fmt, pkt) < 0) {
				eof = true;
				continue;
			}
			if (pkt->stream_index == vi)
				avcodec_send_packet(dec, pkt);
			av_packet_unref(pkt);
		}
		return false;
	}
};

FrameReader::FrameReader() = default;
FrameReader::~FrameReader() = default;

bool FrameReader::Open(const std::string &path, int maxW, int maxH)
{
	d_ = std::make_unique<Impl>();
	if (avformat_open_input(&d_->fmt, path.c_str(), nullptr, nullptr) < 0 || avformat_find_stream_info(d_->fmt, nullptr) < 0) {
		d_.reset();
		return false;
	}
	d_->vi = av_find_best_stream(d_->fmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
	if (d_->vi < 0) {
		d_.reset();
		return false;
	}
	AVStream *st = d_->fmt->streams[d_->vi];
	for (unsigned i = 0; i < d_->fmt->nb_streams; i++)
		d_->fmt->streams[i]->discard = (int)i == d_->vi ? AVDISCARD_DEFAULT : AVDISCARD_ALL;
	const AVCodec *codec = avcodec_find_decoder(st->codecpar->codec_id);
	d_->dec = codec ? avcodec_alloc_context3(codec) : nullptr;
	if (!d_->dec || avcodec_parameters_to_context(d_->dec, st->codecpar) < 0) {
		d_.reset();
		return false;
	}
	d_->dec->pkt_timebase = st->time_base;
	d_->dec->thread_count = 0;
	if (avcodec_open2(d_->dec, codec, nullptr) < 0) {
		d_.reset();
		return false;
	}
	const AVRational r = av_guess_frame_rate(d_->fmt, st, nullptr);
	if (r.num > 0 && r.den > 0)
		d_->rate = r;
	d_->tb = st->time_base;
	d_->start = st->start_time != AV_NOPTS_VALUE ? st->start_time : 0;
	double dur = st->duration > 0 && st->duration != AV_NOPTS_VALUE ? st->duration * av_q2d(st->time_base)
								       : d_->fmt->duration / (double)AV_TIME_BASE;
	d_->count = std::max<int64_t>(1, (int64_t)std::llround(dur * av_q2d(d_->rate)));
	/* the preview size: inside maxW x maxH, display aspect */
	const AVRational sar = st->codecpar->sample_aspect_ratio.num > 0 ? st->codecpar->sample_aspect_ratio : AVRational{1, 1};
	const double dispW = st->codecpar->width * av_q2d(sar), dispH = st->codecpar->height;
	const double k = std::min(1.0, std::min(maxW / dispW, maxH / dispH));
	d_->outW = std::max(2, (int)(dispW * k) & ~1);
	d_->outH = std::max(2, (int)(dispH * k) & ~1);
	d_->pkt = av_packet_alloc();
	d_->frame = av_frame_alloc();
	return true;
}

void FrameReader::Close()
{
	d_.reset();
}

bool FrameReader::IsOpen() const
{
	return d_ != nullptr;
}

double FrameReader::Fps() const
{
	return d_ ? av_q2d(d_->rate) : 25.0;
}

int64_t FrameReader::Count() const
{
	return d_ ? d_->count : 0;
}

bool FrameReader::Read(int64_t n, Picture &out)
{
	if (!d_)
		return false;
	n = std::clamp<int64_t>(n, 0, d_->count - 1);
	if (const Picture *p = d_->Cached(n)) {
		out = *p;
		return true;
	}
	/* in sequence (play, step forward) or a seek (anything else) */
	if (d_->next < 0 || n < d_->next || n > d_->next + 30)
		d_->Seek(n);
	const bool reached = d_->DecodeTo(n);
	if (const Picture *p = d_->Cached(n)) {
		out = *p;
		return true;
	}
	/* the file has fewer frames than its header said: the last one there is */
	if (!reached && !d_->cache.empty()) {
		int64_t best = -1;
		for (const Picture &p : d_->cache)
			if (p.frame <= n && p.frame > best)
				best = p.frame;
		if (best >= 0) {
			d_->count = std::min(d_->count, best + 1);
			out = *d_->Cached(best);
			return true;
		}
	}
	/* VFR: no frame with exactly this number - the one before it */
	for (int64_t k = n - 1; k >= std::max<int64_t>(0, n - 3); k--)
		if (const Picture *p = d_->Cached(k)) {
			out = *p;
			out.frame = n;
			return true;
		}
	return false;
}

} // namespace myobs::enc
