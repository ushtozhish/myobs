/* MyOBS «Клип» — a media input built like an editing timeline, not like a player.
 *
 * OBS's media source "pushes": a thread decodes and queues timestamped frames, and OBS
 * looks for a matching one on every tick. On start, seek or take the queue is empty or
 * holds an old frame — the micro-flash measured by the MyOBS switch test.
 *
 * This input "pulls": every video tick computes the clip frame NUMBER that must be on
 * screen (clip time advances only while playing) and hands exactly that frame to OBS
 * from a cache that a worker thread fills ahead of time. The source is async and
 * unbuffered, so OBS always shows the last frame handed over: a paused clip keeps its
 * picture, and a clip that goes on air already shows the right frame on the very first
 * program frame. An empty or foreign frame cannot occur by construction.
 *
 * Two independent rules (the properties window shows them as two blocks):
 *   On air ("play_mode" + "loop"): HOW it plays - once, backwards, loop, ping-pong, backwards in a loop.
 *   Off air ("offair"): WHETHER it plays while not on air (vMix behaviour, chosen per clip):
 *     0  pause on the last shown frame, continue from it when back on air (default);
 *     1  from the start: while off air the clip stands on its start frame (in point; backwards: out
 *        point) and does not play; every time it goes on air it plays from there;
 *     2  never stop playing (in its play mode: with «loop» a constant loop).
 *   The play mode never makes a clip play off air: only mode 2 does, or an explicit action of the
 *   operator off air (▶ under Preview, clip/play, media/play, a trigger) - until the clip goes on air;
 *   from then on the off-air rule applies again. «On air» = libobs active: the program (also as a
 *   layer or an overlay on air), a screen bus, an NDI output or a call's return showing this input.
 *   An operator's seek off air (seek bar, step, clip/seek) is kept: in mode 1 it plays from there.
 *
 * Decoding: H.264/HEVC through the NVIDIA video engine (D3D11VA) when the stream allows
 * it, otherwise libavcodec on the CPU. Every clip keeps 8 frames ready ahead; a still clip
 * decodes them once and then idles. Short-GOP H.264 (key frame every 10 frames, no B-frames) is
 * the working codec: any frame is at most 9 decodes away.
 *
 * Sound follows the same clock: every video tick hands OBS exactly the samples the clip
 * time advanced by (nothing while still), decoded and resampled to the OBS rate on its
 * own thread from a second handle on the file, so it can never stall the picture.
 * After a jump (start, resume, seek, loop) the sound fades in over 5 ms: no click.
 *
 * In / out points ("in_frame", "out_frame") limit what plays: start, loop, end and the
 * "video ended" trigger are at them. Play modes ("play_mode" + "loop"): forward once / loop,
 * ping-pong (forward, back, forward... the turn frame twice, as a mirror), reverse once / loop.
 * Reverse decodes GOP by GOP: from each key frame forward, all frames of the GOP are kept, so
 * every frame is decoded once (short GOP: cheap; a long GOP costs more, logged and shown).
 * Reverse sound is the sound played backwards (decoded in 1.5 s chunks ahead), continuous
 * through the ping-pong turns - no fade, no click.
 */

/* texts shown in the program are English; MyOBS translates them (context "Plugins") */
#ifndef QT_TRANSLATE_NOOP
#define QT_TRANSLATE_NOOP(scope, x) x
#endif

#include <obs-module.h>
#include <util/platform.h>
#include <media-io/video-io.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/hwcontext.h>
#include <libavutil/imgutils.h>
#include <libavutil/pixdesc.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
}

#include <atomic>
#include <cmath>
#include <condition_variable>
#include <algorithm>
#include <map>
#include <set>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "frameclock.hpp"
#include "hwadapter.hpp"

OBS_DECLARE_MODULE()

namespace {

constexpr int kAheadPlaying = 8; /* frames kept ready ahead of a playing clip */

video_format ToObsFormat(int f)
{
	switch (f) {
	case AV_PIX_FMT_YUV420P:
	case AV_PIX_FMT_YUVJ420P:
		return VIDEO_FORMAT_I420;
	case AV_PIX_FMT_NV12:
		return VIDEO_FORMAT_NV12;
	case AV_PIX_FMT_YUV422P:
	case AV_PIX_FMT_YUVJ422P:
		return VIDEO_FORMAT_I422;
	case AV_PIX_FMT_YUV444P:
	case AV_PIX_FMT_YUVJ444P:
		return VIDEO_FORMAT_I444;
	case AV_PIX_FMT_YUYV422:
		return VIDEO_FORMAT_YUY2;
	case AV_PIX_FMT_UYVY422:
		return VIDEO_FORMAT_UYVY;
	case AV_PIX_FMT_YUV420P10LE:
		return VIDEO_FORMAT_I010;
	case AV_PIX_FMT_P010LE:
		return VIDEO_FORMAT_P010;
	case AV_PIX_FMT_YUV422P10LE:
		return VIDEO_FORMAT_I210;
	case AV_PIX_FMT_BGRA:
		return VIDEO_FORMAT_BGRA;
	case AV_PIX_FMT_RGBA:
		return VIDEO_FORMAT_RGBA;
	default:
		return VIDEO_FORMAT_NONE;
	}
}

video_colorspace ToObsSpace(const AVFrame *f)
{
	switch (f->colorspace) {
	case AVCOL_SPC_BT709:
		return f->color_trc == AVCOL_TRC_IEC61966_2_1 ? VIDEO_CS_SRGB : VIDEO_CS_709;
	case AVCOL_SPC_FCC:
	case AVCOL_SPC_BT470BG:
	case AVCOL_SPC_SMPTE170M:
	case AVCOL_SPC_SMPTE240M:
		return VIDEO_CS_601;
	default:
		return f->height >= 720 ? VIDEO_CS_709 : VIDEO_CS_601;
	}
}

enum AVPixelFormat PickHwFormat(AVCodecContext *, const enum AVPixelFormat *fmts)
{
	for (const enum AVPixelFormat *p = fmts; *p != AV_PIX_FMT_NONE; p++)
		if (*p == AV_PIX_FMT_D3D11)
			return *p;
	/* The stream cannot go through the video engine (e.g. 4:2:2): first software format. */
	for (const enum AVPixelFormat *p = fmts; *p != AV_PIX_FMT_NONE; p++) {
		const AVPixFmtDescriptor *d = av_pix_fmt_desc_get(*p);
		if (d && !(d->flags & AV_PIX_FMT_FLAG_HWACCEL))
			return *p;
	}
	return fmts[0];
}

/* Decoded sound of a clip, addressed by sample number at the OBS rate (stereo float).
 *
 * Forward play keeps one second ready ahead of the wanted position (decoded in sequence).
 * Reverse play keeps the second BEFORE it: chunks of 1.5 s are decoded forward from a seek
 * and put in front of what is there. Each chunk is decoded a little past the old start and
 * replaces it there (the first frame after a seek is not exact in AAC): the joins are seamless. */
class AudioTrack {
public:
	~AudioTrack() { Close(); }

	void Open(const std::string &path, uint32_t rate)
	{
		Close();
		path_ = path;
		rate_ = rate;
		stop_ = false;
		thread_ = std::thread([this]() { Run(); });
	}

	void Close()
	{
		{
			std::lock_guard<std::mutex> lock(mutex_);
			stop_ = true;
		}
		cv_.notify_all();
		if (thread_.joinable())
			thread_.join();
		std::lock_guard<std::mutex> lock(mutex_);
		left_.clear();
		right_.clear();
		start_ = 0;
		soundEnd_ = -1;
		has_ = false;
	}

	bool Has() const { return has_.load(); }

	/* the position the clip plays at and its direction (+1 forward, -1 reverse) */
	void SetWant(int64_t pos, int dir)
	{
		const bool d = dir_.exchange(dir) != dir;
		if (want_.exchange(pos) != pos || d)
			cv_.notify_one();
	}

	/* Samples [pos, pos + n); missing ones are silence. Returns false if any was missing. */
	bool Read(int64_t pos, int n, float *l, float *r, uint8_t *have = nullptr)
	{
		std::lock_guard<std::mutex> lock(mutex_);
		/* past the end of the file's sound there is nothing (not silence): the gap fades */
		const int64_t end = std::min(start_ + (int64_t)left_.size(), soundEnd_ >= 0 ? soundEnd_ : INT64_MAX);
		bool complete = true;
		for (int i = 0; i < n; i++) {
			const int64_t p = pos + i;
			if (p >= start_ && p < end) {
				l[i] = left_[(size_t)(p - start_)];
				r[i] = right_[(size_t)(p - start_)];
				if (have)
					have[i] = 1;
			} else {
				l[i] = r[i] = 0.0f;
				complete = false;
				if (have)
					have[i] = 0;
			}
		}
		return complete;
	}

private:
	enum class Job { None, Jump, Append, Prepend };

	/* what the buffer needs for the wanted position. Called under mutex_. */
	Job Need(int64_t w, int d) const
	{
		const int64_t end = start_ + (int64_t)left_.size();
		const int64_t r = (int64_t)rate_;
		if (left_.empty() || w > end + r / 4 || w < start_ - r / 4)
			return Job::Jump;
		if (d > 0) {
			if (w < start_)
				return Job::Jump;
			if (!eof_ && end < w + r)
				return Job::Append;
		} else if (start_ > 0 && w - start_ < r * 6 / 10) {
			return Job::Prepend;
		}
		return Job::None;
	}

	void SeekTo(int64_t pos, int64_t back = 2048)
	{
		/* a little earlier: the first frame after a seek is not exact, it falls before pos */
		const int64_t ts = first_ + av_rescale_q(std::max<int64_t>(0, pos - back), AVRational{1, (int)rate_}, tb_);
		av_seek_frame(fmt_, stream_, ts, AVSEEK_FLAG_BACKWARD);
		avcodec_flush_buffers(ctx_);
		swr_close(swr_);
		swr_init(swr_);
		eofDec_ = false;
	}

	/* next decoded piece: its first sample number and the samples; false at the end of the file */
	bool DecodeFrame(int64_t &pos, std::vector<float> &l, std::vector<float> &r)
	{
		for (;;) {
			int rr = avcodec_receive_frame(ctx_, frame_);
			if (rr == AVERROR(EAGAIN)) {
				if (eofDec_)
					return false;
				if (av_read_frame(fmt_, pkt_) < 0) {
					avcodec_send_packet(ctx_, nullptr);
					eofDec_ = true;
				} else {
					if (pkt_->stream_index == stream_)
						avcodec_send_packet(ctx_, pkt_);
					av_packet_unref(pkt_);
				}
				continue;
			}
			if (rr < 0)
				return false;
			const int64_t pts = frame_->best_effort_timestamp != AV_NOPTS_VALUE ? frame_->best_effort_timestamp
											   : frame_->pts;
			const int outMax = std::max(swr_get_out_samples(swr_, frame_->nb_samples), 1);
			l.resize((size_t)outMax);
			r.resize((size_t)outMax);
			uint8_t *out[2] = {reinterpret_cast<uint8_t *>(l.data()), reinterpret_cast<uint8_t *>(r.data())};
			const int got = swr_convert(swr_, out, outMax, (const uint8_t *const *)frame_->extended_data,
						    frame_->nb_samples);
			av_frame_unref(frame_);
			if (got <= 0)
				continue;
			l.resize((size_t)got);
			r.resize((size_t)got);
			pos = pts != AV_NOPTS_VALUE ? (int64_t)std::llround((double)(pts - first_) * av_q2d(tb_) * rate_) : -1;
			return true;
		}
	}

	/* appends a decoded piece to (l, r) that start at `start` (empty: it starts there) */
	void Join(std::vector<float> &l, std::vector<float> &r, int64_t &start, int64_t pos, const std::vector<float> &pl,
		  const std::vector<float> &pr)
	{
		const int64_t end = start + (int64_t)l.size();
		if (pos < 0)
			pos = end;
		if (std::llabs(pos - end) < (int64_t)rate_ / 50) /* small timestamp wobble: continuous */
			pos = end;
		size_t skip = 0;
		if (l.empty()) {
			start = pos;
		} else if (pos < end) {
			skip = (size_t)std::min<int64_t>(end - pos, (int64_t)pl.size());
		} else if (pos > end) {
			const size_t gap = (size_t)std::min<int64_t>(pos - end, (int64_t)rate_);
			l.insert(l.end(), gap, 0.0f);
			r.insert(r.end(), gap, 0.0f);
		}
		l.insert(l.end(), pl.begin() + (std::ptrdiff_t)skip, pl.end());
		r.insert(r.end(), pr.begin() + (std::ptrdiff_t)skip, pr.end());
	}

	/* decodes [from, to) (from a seek) into l/r starting exactly at `from` (zeros where missing).
	 * whole: keep every decoded sample past `to` too - the buffer then ends exactly where the decoder
	 * stands, so the next sequential piece (Append) joins without a hole. (Cut at `to`, the next piece
	 * came up to a frame later: glued on as a «wobble» it shifted the sound, just over 20 ms it left a
	 * frame of silence in the buffer - a hard click inside the sound.) */
	void DecodeRange(int64_t from, int64_t to, std::vector<float> &l, std::vector<float> &r, bool whole = false)
	{
		std::vector<float> tl, tr, pl, pr;
		int64_t ts = 0, pos = 0;
		/* a seek may land after `from` (some containers index only the video): then earlier,
		 * finally from the start - a chunk never begins with made-up silence (a click) */
		const int64_t backs[4] = {2048, (int64_t)rate_, (int64_t)rate_ * 4, INT64_MAX / 4};
		for (int attempt = 0; attempt < 4; attempt++) {
			tl.clear();
			tr.clear();
			SeekTo(from, backs[attempt]);
			bool first = true;
			bool late = false;
			while (!stop_.load() && (tl.empty() || ts + (int64_t)tl.size() < to)) {
				if (!DecodeFrame(pos, pl, pr))
					break;
				if (first && pos > from && from > 0) {
					late = true;
					break;
				}
				first = false;
				Join(tl, tr, ts, pos, pl, pr);
			}
			if (!late)
				break;
		}
		seqEnd_ = tl.empty() ? -1 : ts + (int64_t)tl.size();
		if (eofDec_ && !tl.empty() && seqEnd_ < to) {
			std::lock_guard<std::mutex> lock(mutex_);
			soundEnd_ = seqEnd_; /* the file's sound ends here */
		}
		if (whole && !tl.empty() && ts <= from && seqEnd_ > to)
			to = seqEnd_;
		l.assign((size_t)std::max<int64_t>(0, to - from), 0.0f);
		r.assign(l.size(), 0.0f);
		for (size_t i = 0; i < l.size(); i++) {
			const int64_t p = from + (int64_t)i - ts;
			if (p >= 0 && p < (int64_t)tl.size()) {
				l[i] = tl[(size_t)p];
				r[i] = tr[(size_t)p];
			}
		}
	}

	void Run()
	{
		frame_ = av_frame_alloc();
		pkt_ = av_packet_alloc();
		const AVCodec *codec = nullptr;
		AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
		const int64_t R = (int64_t)rate_;
		std::vector<float> pl, pr;

		if (avformat_open_input(&fmt_, path_.c_str(), nullptr, nullptr) < 0 ||
		    avformat_find_stream_info(fmt_, nullptr) < 0)
			goto done;
		stream_ = av_find_best_stream(fmt_, AVMEDIA_TYPE_AUDIO, -1, -1, &codec, 0);
		if (stream_ < 0 || !codec)
			goto done; /* a clip without sound */
		ctx_ = avcodec_alloc_context3(codec);
		if (!ctx_ || avcodec_parameters_to_context(ctx_, fmt_->streams[stream_]->codecpar) < 0 ||
		    avcodec_open2(ctx_, codec, nullptr) < 0)
			goto done;
		if (swr_alloc_set_opts2(&swr_, &stereo, AV_SAMPLE_FMT_FLTP, (int)rate_, &ctx_->ch_layout, ctx_->sample_fmt,
					ctx_->sample_rate, 0, nullptr) < 0 ||
		    swr_init(swr_) < 0)
			goto done;
		tb_ = fmt_->streams[stream_]->time_base;
		first_ = fmt_->streams[stream_]->start_time != AV_NOPTS_VALUE ? fmt_->streams[stream_]->start_time : 0;
		has_ = true;
		blog(LOG_INFO, "[MyOBS Clip] sound: %s, %d Hz, %d ch", codec->name, ctx_->sample_rate,
		     ctx_->ch_layout.nb_channels);

		for (;;) {
			int64_t w;
			int d;
			Job job;
			int64_t from = 0, to = 0;
			{
				std::unique_lock<std::mutex> lock(mutex_);
				cv_.wait_for(lock, std::chrono::milliseconds(100), [&]() {
					return stop_.load() || Need(want_.load(), dir_.load()) != Job::None;
				});
				if (stop_)
					break;
				w = want_.load();
				d = dir_.load();
				job = Need(w, d);
				const int64_t end = start_ + (int64_t)left_.size();
				/* drop what lies well behind the play position */
				if (job != Job::Jump && !left_.empty()) {
					if (d > 0) {
						const int64_t keep = w - R / 2;
						if (keep > start_) {
							const size_t drop =
								(size_t)std::min<int64_t>(keep - start_, (int64_t)left_.size());
							left_.erase(left_.begin(), left_.begin() + (std::ptrdiff_t)drop);
							right_.erase(right_.begin(), right_.begin() + (std::ptrdiff_t)drop);
							start_ += (int64_t)drop;
						}
					} else if (end > w + R / 2) {
						const size_t keepN = (size_t)std::max<int64_t>(0, w + R / 2 - start_);
						left_.resize(keepN);
						right_.resize(keepN);
						eof_ = false;
						seqEnd_ = -1; /* the sequence decoding continued past the new end */
					}
				}
				if (job == Job::None)
					continue;
				if (job == Job::Jump) {
					left_.clear();
					right_.clear();
					eof_ = false;
					from = d > 0 ? w : std::max<int64_t>(0, w - R * 3 / 2);
					to = d > 0 ? w + R / 2 : w + R / 4;
					start_ = from;
				} else if (job == Job::Prepend) {
					from = std::max<int64_t>(0, start_ - R * 3 / 2);
					to = std::min<int64_t>(start_ + 4096, end);
				} else {
					from = end;
				}
			}

			if (job == Job::Append) {
				/* in sequence from the end; after a reverse chunk the decoder is elsewhere: seek */
				if (seqEnd_ < 0 || std::llabs(seqEnd_ - from) > R / 50) {
					SeekTo(from);
					seqEnd_ = from;
				}
				int64_t pos = 0;
				if (!DecodeFrame(pos, pl, pr)) {
					std::lock_guard<std::mutex> lock(mutex_);
					eof_ = true;
					if (start_ + (int64_t)left_.size() == from && seqEnd_ == from)
						soundEnd_ = from; /* the file's sound ends here */
					continue;
				}
				std::lock_guard<std::mutex> lock(mutex_);
				if (start_ + (int64_t)left_.size() != from)
					continue; /* the buffer changed meanwhile */
				int64_t s = start_;
				Join(left_, right_, s, pos, pl, pr);
				seqEnd_ = start_ + (int64_t)left_.size();
				continue;
			}

			std::vector<float> cl, cr;
			DecodeRange(from, to, cl, cr, job == Job::Jump);
			std::lock_guard<std::mutex> lock(mutex_);
			if (job == Job::Jump) {
				if (start_ != from || !left_.empty())
					continue;
				left_ = std::move(cl);
				right_ = std::move(cr);
				if ((int64_t)left_.size() < to - from)
					eof_ = true;
				if (d < 0)
					seqEnd_ = -1;
			} else { /* Prepend: [from, start_) in front, [start_, to) replaces the head */
				const int64_t s = start_;
				if (to <= s || from >= s || (int64_t)left_.size() < to - s)
					continue;
				for (int64_t p = s; p < to; p++) {
					left_[(size_t)(p - s)] = cl[(size_t)(p - from)];
					right_[(size_t)(p - s)] = cr[(size_t)(p - from)];
				}
				left_.insert(left_.begin(), cl.begin(), cl.begin() + (std::ptrdiff_t)(s - from));
				right_.insert(right_.begin(), cr.begin(), cr.begin() + (std::ptrdiff_t)(s - from));
				start_ = from;
				seqEnd_ = -1;
			}
		}

	done:
		av_packet_free(&pkt_);
		av_frame_free(&frame_);
		if (swr_)
			swr_free(&swr_);
		if (ctx_)
			avcodec_free_context(&ctx_);
		if (fmt_)
			avformat_close_input(&fmt_);
	}

	std::string path_;
	uint32_t rate_ = 48000;
	std::thread thread_;
	std::mutex mutex_;
	std::condition_variable cv_;
	std::atomic<bool> stop_{false};
	std::atomic<bool> has_{false};
	std::atomic<int64_t> want_{0};
	std::atomic<int> dir_{1};
	std::vector<float> left_, right_;
	int64_t start_ = 0; /* sample number of left_[0] */
	bool eof_ = false;  /* forward: the file has no more sound after the buffer */
	int64_t soundEnd_ = -1; /* the sample where the file's sound ends (-1: not known yet) */

	/* decoder thread only */
	AVFormatContext *fmt_ = nullptr;
	AVCodecContext *ctx_ = nullptr;
	SwrContext *swr_ = nullptr;
	AVFrame *frame_ = nullptr;
	AVPacket *pkt_ = nullptr;
	int stream_ = -1;
	AVRational tb_ = {1, 1};
	int64_t first_ = 0;
	bool eofDec_ = false;
	int64_t seqEnd_ = -1; /* sample the sequential decoder gives next (-1: unknown) */
};

/* play modes ("play_mode"): forward (once or «Повтор»), ping-pong (forward and back, always
 * repeating), reverse (once or «Повтор») */
enum PlayMode { kForward = 0, kPingPong = 1, kReverse = 2 };

/* The play head: position in the file (seconds) and direction. Going forward the frame shown is
 * the one whose time span holds the position, going back the one whose span ends at it: a
 * reversed clip is the time mirror of the forward one, picture and sound alike. */
struct Head {
	double pos = 0.0;
	int dir = 1;
};

/* The range the clip plays in (in/out points), the mode and the rate: how the head moves. */
struct Course {
	double fps = 0.0;
	int64_t a = 0, b = 0; /* first and last frame of the range (in / out), inclusive */
	int mode = kForward;
	bool loop = false;

	double Lo() const { return (double)a / fps; }
	double Hi() const { return (double)(b + 1) / fps; }

	int64_t FrameOf(const Head &h) const
	{
		const int64_t i = h.dir > 0 ? (int64_t)std::floor(h.pos * fps + 1e-6)
					    : (int64_t)std::ceil(h.pos * fps - 1e-6) - 1;
		return std::clamp(i, a, b);
	}

	/* the head on frame f, going in direction dir */
	Head At(int64_t f, int dir) const
	{
		Head h;
		h.dir = dir;
		f = std::clamp(f, a, b);
		h.pos = dir > 0 ? (double)f / fps : (double)(f + 1) / fps;
		return h;
	}

	int StartDir() const { return mode == kReverse ? -1 : 1; }
	Head Start() const { return At(mode == kReverse ? b : a, StartDir()); }

	/* back into the range (the in/out points changed); true if it moved */
	bool Clamp(Head &h) const
	{
		if (mode == kForward && h.dir < 0)
			h = At(FrameOf(h), 1);
		if (mode == kReverse && h.dir > 0)
			h = At(FrameOf(h), -1);
		const double lo = Lo(), hi = Hi();
		if (h.pos < lo - 1e-9 || h.pos > hi + 1e-9 || (h.dir > 0 && h.pos >= hi - 1e-9) ||
		    (h.dir < 0 && h.pos <= lo + 1e-9)) {
			h = At(FrameOf(h), h.dir);
			return true;
		}
		return false;
	}

	/* Moves the head by s seconds of play. 0: on, 1: jumped (loop), 2: ended (the head stays on
	 * the last frame in play order). A ping-pong turn is no jump: the sound plays on backwards. */
	int Step(Head &h, double s) const
	{
		const double lo = Lo(), hi = Hi(), len = hi - lo;
		if (len <= 0.0)
			return 2;
		int r = 0;
		h.pos += h.dir * s;
		for (int g = 0; g < 16; g++) {
			if (h.dir > 0 && h.pos >= hi - 1e-9) {
				if (mode == kPingPong) {
					h.pos = 2.0 * hi - h.pos;
					h.dir = -1;
				} else if (loop) {
					double k = std::fmod(h.pos - lo, len);
					if (k >= len - 1e-9)
						k = 0.0;
					h.pos = lo + k;
					r = 1;
				} else {
					h = At(b, 1);
					return 2;
				}
			} else if (h.dir < 0 && h.pos <= lo + 1e-9) {
				if (mode == kPingPong) {
					h.pos = 2.0 * lo - h.pos;
					h.dir = 1;
				} else if (loop) {
					double k = std::fmod(lo - h.pos, len);
					if (k >= len - 1e-9)
						k = 0.0;
					h.pos = hi - k;
					r = 1;
				} else {
					h = At(a, -1);
					return 2;
				}
			} else {
				break;
			}
		}
		return r;
	}
};

class Clip;
/* clip <-> its sound source (the source outlives the clip while the router holds it) */
struct SoundLink {
	std::mutex m;
	Clip *clip;
};

class Clip {
public:
	explicit Clip(obs_source_t *source) : source_(source)
	{
		obs_source_set_async_unbuffered(source_, true);
		obs_audio_info ai = {};
		if (obs_get_audio_info(&ai) && ai.samples_per_sec > 0)
			sampleRate_ = ai.samples_per_sec;
		proc_handler_t *ph = obs_source_get_proc_handler(source_);
		proc_handler_add(ph, "void get_stats(out string text)",
				 [](void *data, calldata_t *cd) {
					 const std::string text = static_cast<Clip *>(data)->Stats();
					 calldata_set_string(cd, "text", text.c_str());
				 },
				 this);
		/* the seek bar, the clip commands and the tests read and move the play head here */
		proc_handler_add(ph,
				 "void get_clip_info(out int frame, out int count, out float fps, out int in, out int out, "
				 "out int mode, out bool loop, out bool playing, out bool ended, out int gop, out bool scrubbing, out bool back, "
				 "out bool on_air, out int offair, out bool offair_play, out float shuttle)",
				 [](void *data, calldata_t *cd) { static_cast<Clip *>(data)->Info(cd); }, this);
		proc_handler_add(ph, "void seek_frame(in int frame)",
				 [](void *data, calldata_t *cd) {
					 static_cast<Clip *>(data)->SeekFrame(calldata_int(cd, "frame"));
				 },
				 this);
		proc_handler_add(ph, "void step(in int frames)",
				 [](void *data, calldata_t *cd) {
					 static_cast<Clip *>(data)->StepFrames(calldata_int(cd, "frames"));
				 },
				 this);
		/* in / out / mode at once (settings updates of a video source wait for its next tick) */
		proc_handler_add(ph, "void set_range(in int in, in int out, in int mode, in bool loop)",
				 [](void *data, calldata_t *cd) {
					 static_cast<Clip *>(data)->SetRange(calldata_int(cd, "in"), calldata_int(cd, "out"),
									     (int)calldata_int(cd, "mode"), calldata_bool(cd, "loop"));
				 },
				 this);
		/* «play off air» (Switcher::PlayOffAir): 0 play, 1 restart, 2 stop, 3 release */
		proc_handler_add(ph, "void offair_play(in int op)",
				 [](void *data, calldata_t *cd) { static_cast<Clip *>(data)->OffAirPlay((int)calldata_int(cd, "op")); },
				 this);
		/* J / K / L (Preview): speed in times the normal rate, < 0 backwards, 0 stops; ignored on air */
		proc_handler_add(ph, "void shuttle(in float speed)",
				 [](void *data, calldata_t *cd) { static_cast<Clip *>(data)->Shuttle(calldata_float(cd, "speed")); }, this);
		/* Before the clip goes on air (put in Preview, or the take): the jump it would make on air (an ended clip
		 * or «from the start» back to its start) is made now, so the start frame is decoded and on screen before
		 * the program shows the clip - no flash of the old still frame («микроплан»). off_air_only: not while it
		 * is on air elsewhere (a screen). jumped: a jump was made. */
		proc_handler_add(ph, "void prepare_air(in bool off_air_only, out bool jumped)",
				 [](void *data, calldata_t *cd) {
					 calldata_set_bool(cd, "jumped",
							   static_cast<Clip *>(data)->PrepareAir(calldata_bool(cd, "off_air_only")));
				 },
				 this);
		/* the frame last handed to OBS (on screen), -1 none yet */
		proc_handler_add(ph, "void get_shown(out int frame)",
				 [](void *data, calldata_t *cd) {
					 Clip *c = static_cast<Clip *>(data);
					 std::lock_guard<std::mutex> lock(c->cache_);
					 calldata_set_int(cd, "frame", (long long)c->shown_);
				 },
				 this);
		/* the frame the play head stands on is on screen (decoded and handed to OBS) */
		proc_handler_add(ph, "void frame_ready(out bool ready)",
				 [](void *data, calldata_t *cd) { calldata_set_bool(cd, "ready", static_cast<Clip *>(data)->FrameReady()); },
				 this);
		proc_handler_add(ph, "void scrub(in bool on)",
				 [](void *data, calldata_t *cd) { static_cast<Clip *>(data)->Scrub(calldata_bool(cd, "on")); },
				 this);
		auto *link = new SoundLink{{}, this};
		obs_data_t *s = obs_data_create();
		obs_data_set_int(s, "link", (long long)(uintptr_t)link);
		sound_ = obs_source_create_private("myobs_clip_sound", "MyOBS clip sound", s);
		obs_data_release(s);
		if (sound_)
			link_ = link;
		else
			delete link;
		proc_handler_add(ph, "void get_sound_source(out ptr source)",
				 [](void *data, calldata_t *cd) {
					 calldata_set_ptr(cd, "source", static_cast<Clip *>(data)->sound_);
				 },
				 this);
	}

	~Clip()
	{
		if (link_) {
			std::lock_guard<std::mutex> lock(link_->m);
			link_->clip = nullptr;
		}
		obs_source_release(sound_);
		Close();
	}

	/* ---- settings ---- */

	void Update(obs_data_t *settings)
	{
		const std::string path = obs_data_get_string(settings, "file");
		const int offair = (int)obs_data_get_int(settings, "offair");
		const bool loop = obs_data_get_bool(settings, "loop");
		const int mode = (int)obs_data_get_int(settings, "play_mode");
		const int64_t in = obs_data_get_int(settings, "in_frame");
		const int64_t out = obs_data_get_int(settings, "out_frame");
		const int decodeOn = myobs::hw::Choice(settings);
		{
			std::lock_guard<std::mutex> lock(play_);
			const bool changed = offair != offair_;
			offair_ = offair;
			if (changed) /* «from the start» chosen while off air: the clip goes to its start now */
				ApplyOffAir();
		}
		SetRange(in, out, mode, loop);
		const bool decoderChanged = decodeOn != decodeOn_;
		decodeOn_ = decodeOn;
		if (path != path_ || (decoderChanged && !path_.empty() && thread_.joinable())) {
			Close();
			path_ = path;
			{
				std::lock_guard<std::mutex> lock(play_);
				needStart_ = true;
				ended_ = false;
			}
			Open();
		}
	}

	void SetRange(int64_t in, int64_t out, int mode, bool loop)
	{
		mode = std::clamp(mode, 0, 2);
		in = std::max<int64_t>(0, in);
		{
			std::lock_guard<std::mutex> lock(play_);
			if (mode != mode_ && fps_.load() > 0.0) {
				/* the same frame stays on screen, the direction follows the mode */
				const Course c = CourseNow();
				const int64_t f = c.FrameOf(head_);
				const int dir = mode == kReverse ? -1 : mode == kForward ? 1 : head_.dir;
				Course n = c;
				n.mode = mode;
				head_ = n.At(f, dir);
				jumped_ = true; /* the sound fades over to the new direction */
			}
			mode_ = mode;
			loop_ = loop;
			/* the operator moved the in point off air (Preview: the bracket, «[»): the clip stands on it and goes
			 * on air from it, whatever its off-air rule */
			const bool inMoved = in != inF_ && !onAir_ && fps_.load() > 0.0;
			inF_ = in;
			outF_ = out < 0 ? -1 : std::max(out, in);
			/* «Повтор» (or ping-pong) switched on for a clip that has already ended: it starts again */
			if ((loop || mode == kPingPong) && ended_) {
				ended_ = false;
				Cue();
			}
			ApplyOffAir(); /* «from the start» off air: the start follows the in point and the direction */
			if (inMoved && !forced_) {
				Cue();
				ended_ = false;
				Resolve();
			}
		}
	}

	/* ---- on air / off air ---- */

	void Activate()
	{
		std::lock_guard<std::mutex> lock(play_);
		onAir_ = true;
		forced_ = false; /* an off-air play ends here: on air the play mode rules */
		shuttle_ = 0.0;
		if (offair_ == 1) {
			/* every time on air from the start - or from where the operator moved it off air (seek bar) */
			if (!userMoved_ && !AtStart())
				Cue();
			userPaused_ = false;
			ended_ = false;
		} else if (ended_) {
			/* a clip that has ended plays again from the start when it goes on air again */
			Cue();
			ended_ = false;
		}
		userMoved_ = false;
		/* on air a clip plays, unless the operator paused it himself */
		Resolve();
		blog(LOG_INFO, "[MyOBS Clip] '%s' on air (off air: %s), frame %lld", obs_source_get_name(source_), OffAirName(),
		     fps_.load() > 0.0 ? (long long)CourseNow().FrameOf(head_) : 0LL);
	}

	/* the jump Activate would make, made now (see prepare_air) */
	bool PrepareAir(bool offAirOnly)
	{
		std::lock_guard<std::mutex> lock(play_);
		if (offAirOnly && onAir_)
			return false;
		bool jump = false;
		if (offair_ == 1 && !userMoved_ && !forced_ && !AtStart()) {
			jump = true;
		} else if (ended_) {
			jump = true;
		}
		if (!jump)
			return false;
		Cue();
		ended_ = false;
		Resolve();
		forceOutput_ = true;
		blog(LOG_INFO, "[MyOBS Clip] '%s' set on its start before going on air", obs_source_get_name(source_));
		return true;
	}

	bool FrameReady()
	{
		int64_t want;
		{
			std::lock_guard<std::mutex> lock(play_);
			if (needStart_ || jumped_ || fps_.load() <= 0.0)
				return false;
			want = CourseNow().FrameOf(head_);
		}
		std::lock_guard<std::mutex> lock(cache_);
		return shown_ == want;
	}

	void Deactivate()
	{
		std::lock_guard<std::mutex> lock(play_);
		onAir_ = false;
		forced_ = false;
		userMoved_ = false;
		ApplyOffAir(); /* 0: frozen on the last shown frame; 1: waits on its start; 2: plays on */
		blog(LOG_INFO, "[MyOBS Clip] '%s' off air (%s)", obs_source_get_name(source_), OffAirName());
	}

	/* ---- every video frame (graphics thread) ---- */

	void Tick(float rawSeconds)
	{
		const double fps = fps_.load();
		if (fps <= 0.0)
			return;
		/* the exact time of the project frames this tick (29.97: 1001/30000 s), not libobs' rounded float:
		 * no frame shown twice, no drift over a long clip (plugins/common/frameclock.hpp) */
		obs_video_info ovi = {};
		const double seconds = obs_get_video_info(&ovi) ? myobs::frameclock::TickSeconds(rawSeconds, ovi.fps_num, ovi.fps_den)
								: (double)rawSeconds;

		int64_t idx;
		bool playing, jumped, shuttle = false;
		double speed = 0.0;
		Head head;
		Course c;
		int req;
		std::vector<int64_t> window;
		{
			std::lock_guard<std::mutex> lock(play_);
			c = CourseNow();
			if (needStart_) {
				head_ = c.Start();
				needStart_ = false;
				jumped_ = true;
			}
			/* J / L shuttle (off air only): the head runs at the shuttle speed, backwards decoded GOP by GOP
			 * like reverse, no loop - it stops at the in / out point; no sound */
			if (shuttle_ != 0.0 && onAir_)
				shuttle_ = 0.0;
			shuttle = shuttle_ != 0.0;
			speed = shuttle_;
			if (shuttle) {
				c.mode = speed < 0.0 ? kReverse : kForward;
				c.loop = false;
				const int d = speed < 0.0 ? -1 : 1;
				if (head_.dir != d)
					head_ = c.At(c.FrameOf(head_), d);
			}
			if (c.Clamp(head_))
				jumped_ = true;
			if (jumped_)
				holdTicks_ = 1;
			/* After a jump (seek, restart, cue) the clock waits until the new frame is decoded
			 * (at most 20 frames): the clip starts on that frame, never skips into the middle. */
			bool hold = false;
			if ((playing_ || shuttle) && holdTicks_ > 0) {
				const int64_t want = c.FrameOf(head_);
				bool ready;
				{
					std::lock_guard<std::mutex> lock(cache_);
					ready = frames_.count(want) != 0;
				}
				if (!ready && holdTicks_ < 20) {
					holdTicks_++;
					hold = true;
				} else {
					/* the frame is there: it goes on screen now, the clock runs from the next tick */
					hold = ready;
					holdTicks_ = 0;
				}
			}
			if (shuttle && !hold) {
				if (c.Step(head_, seconds * std::fabs(speed)) == 2)
					shuttle_ = 0.0; /* at the in / out point: it stands there */
			} else if (playing_ && !hold) {
				const int r = c.Step(head_, seconds);
				if (r == 1)
					jumped_ = true;
				else if (r == 2) {
					playing_ = false;
					ended_ = true;
				}
			}
			idx = c.FrameOf(head_);
			playing = playing_ && !hold && !shuttle; /* holding: no sound either, it starts with the picture */
			head = head_;
			jumped = jumped_;
			jumped_ = false;
		}

		/* The frames coming next in play order: the decoder keeps them ready. Backwards it
		 * decodes a whole GOP from its key frame, so it keeps that many more (no decode twice). */
		const int gop = gop_.load();
		const bool back = c.mode != kForward;
		req = back ? std::clamp(gop + 8, kAheadPlaying, 40) : kAheadPlaying;
		const int keep = back ? req + std::min(gop, 64) : req;
		window.reserve((size_t)keep);
		window.push_back(idx);
		{
			Head h = head;
			const double ahead = (shuttle ? std::max(1.0, std::fabs(speed)) : 1.0) / fps; /* a fast shuttle skips frames */
			for (int k = 1; k < keep; k++) {
				if (c.Step(h, ahead) == 2)
					break;
				window.push_back(c.FrameOf(h));
			}
		}

		AudioTick(c, head, playing, jumped);

		bool changed;
		{
			std::lock_guard<std::mutex> lock(cache_);
			changed = window != window_ || req != req_;
			if (changed) {
				window_ = window;
				req_ = req;
			}
		}
		if (changed)
			cv_.notify_one();

		/* A still clip hands its frame over again once a second and whenever it becomes
		 * visible: a frame given to OBS before the source was ready can get lost, and a
		 * still clip would otherwise never repeat it. */
		std::lock_guard<std::mutex> lock(cache_);
		bool again = false;
		if (idx == shown_ && !playing && (forceOutput_.exchange(false) || ++stillTicks_ >= 30)) {
			stillTicks_ = 0;
			again = true;
		}
		if (idx == shown_ && !again)
			return;
		auto it = frames_.find(idx);
		if (it == frames_.end()) {
			if (playing)
				late_++;
			return; /* not decoded yet: the previous frame stays on screen (never an empty one) */
		}
		Output(it->second);
		shown_ = idx;
		shownCount_++;
	}

	/* Sound for this tick: exactly the samples the play head moved over, in its direction (a
	 * reversed clip plays its sound reversed; a ping-pong turn plays on through the turn - the
	 * wave is continuous there, no click).
	 * Never a hard edge: a stop (pause, off air) fades out over one audio tick (21 ms); a jump while
	 * playing (loop, seek) fades the old place out over one frame - so the sound has no gap - and
	 * the new place fades in. */
	void AudioTick(const Course &c, const Head &head, bool playing, bool jumped)
	{
		if (!audio_.Has())
			return;
		const double R = (double)sampleRate_;
		/* the sound runs kLead ahead of the picture (in play order): that much waits in the ring
		 * and the router */
		Head ah = head;
		/* the sound reaches the end of the range before the picture (no loop): it plays to the very
		 * end and stops there. (Step leaves an ended head on the START of the last frame - read as the
		 * sound's place, that was a jump back by a frame, faded out again every tick: the clicks
		 * at the end of a clip played once.) */
		const bool ends = c.Step(ah, (double)kLead / R) == 2;
		if (ends)
			ah.pos = ah.dir > 0 ? c.Hi() : c.Lo();
		const int64_t target = (int64_t)std::floor(ah.pos * R);
		const int adir = ah.dir;
		audio_.SetWant(target, adir);
		if (jumped || !ends)
			soundEnded_ = false;
		if (!playing) {
			/* libobs takes a source's sound only in whole ticks of 1024 samples and drops a
			 * shorter rest: the tail is one tick of fade-out plus one tick of silence, so what
			 * may be dropped is already silent */
			if (wasPlaying_) {
				Gather(audioPos_, audioPos_ + audioDir_ * 2048);
				Finish(-2);
			}
			wasPlaying_ = false;
			soundEnded_ = false;
			audioPos_ = target;
			audioDir_ = adir;
			fadeIn_ = true;
			return;
		}
		if (soundEnded_) /* the sound has played to the end already: silence until the head moves */
			return;
		/* the way from the last sample to the new one: straight, or through a ping-pong turn */
		const int64_t maxN = (int64_t)sampleRate_ / 5;
		if (ends && !jumped && adir == audioDir_) {
			const int64_t n = (target - audioPos_) * adir;
			if (n >= 0 && n <= maxN && (n > 0 || wasPlaying_)) {
				/* up to the end, faded out over its last 21 ms (a few samples past the end when
				 * the end came with the previous tick already) */
				Gather(audioPos_, target);
				if (wasPlaying_ && (int64_t)left_.size() < 1024)
					Gather(target, target + adir * (1024 - (int64_t)left_.size()));
				Finish(fadeIn_ ? 3 : -3);
				fadeIn_ = true;
				wasPlaying_ = false;
				soundEnded_ = true;
				audioPos_ = target;
				audioDir_ = adir;
				return;
			}
		}
		bool ok;
		int64_t turn = 0;
		if (adir == audioDir_) {
			const int64_t n = (target - audioPos_) * adir;
			ok = n > 0 && n <= maxN;
		} else {
			turn = (int64_t)std::floor((adir < 0 ? c.Hi() : c.Lo()) * R);
			const int64_t n1 = (turn - audioPos_) * audioDir_, n2 = (target - turn) * adir;
			ok = c.mode == kPingPong && n1 >= 0 && n2 >= 0 && n1 + n2 > 0 && n1 + n2 <= maxN;
		}
		if (jumped || !ok) {
			if (wasPlaying_) {
				obs_video_info ovi = {};
				const int64_t frame = obs_get_video_info(&ovi) && ovi.fps_num
							      ? (int64_t)sampleRate_ * ovi.fps_den / ovi.fps_num
							      : sampleRate_ / 50;
				Gather(audioPos_, audioPos_ + audioDir_ * frame);
				Finish(-1); /* the old place fades out, no gap */
			}
			/* faded out: nothing plays until the new place fades in (a second jump right after -
			 * mode, in / out, restart in a row - must not fade the new place out from full level:
			 * that was a hard start of the sound) */
			wasPlaying_ = false;
			audioPos_ = target;
			audioDir_ = adir;
			fadeIn_ = true;
			return;
		}
		if (adir == audioDir_) {
			Gather(audioPos_, target);
		} else {
			Gather(audioPos_, turn);
			Gather(turn, target);
		}
		Finish(fadeIn_ ? 1 : 0);
		fadeIn_ = false;
		wasPlaying_ = true;
		audioPos_ = target;
		audioDir_ = adir;
	}

	/* adds the samples from `from` to `to` in play order (to < from: backwards, from-1 first) */
	void Gather(int64_t from, int64_t to)
	{
		const int64_t n = std::llabs(to - from);
		if (n <= 0)
			return;
		const size_t off = left_.size();
		left_.resize(off + (size_t)n);
		right_.resize(off + (size_t)n);
		have_.resize(off + (size_t)n);
		audio_.Read(std::min(from, to), (int)n, left_.data() + off, right_.data() + off, have_.data() + off);
		if (to < from) {
			std::reverse(left_.begin() + (std::ptrdiff_t)off, left_.end());
			std::reverse(right_.begin() + (std::ptrdiff_t)off, right_.end());
			std::reverse(have_.begin() + (std::ptrdiff_t)off, have_.end());
		}
	}

	/* the gathered samples into the ring; fade: 0 none, 1 = in over the first 5 ms, -1 = out over
	 * all, -2 = out over the first 1024 samples, silence after */
	void Finish(int fade)
	{
		const int64_t n = (int64_t)left_.size();
		if (n > 0) {
			/* also when the chunk before ended in a gap: this one starts from silence and fades in
			 * (a whole chunk of sound after a gap started at full level - the click at a ping-pong
			 * turn and after a CUT while the decoder was late) */
			if (!haveLast_ || std::find(have_.begin(), have_.end(), (uint8_t)0) != have_.end())
				SmoothGaps((size_t)n);
			else
				haveLast_ = true;
			if (fade == 3 || fade == -3) { /* the end: out over the last 1024 samples (3: in at the start too) */
				const int64_t len = std::min<int64_t>(n, 1024);
				for (int64_t i = 0; i < len; i++) {
					const float g = 1.0f - (float)(i + 1) / (float)len;
					left_[(size_t)(n - len + i)] *= g;
					right_[(size_t)(n - len + i)] *= g;
				}
				fade = fade > 0 ? 1 : 0;
			}
			if (fade > 0) {
				const int64_t len = std::min<int64_t>(n, sampleRate_ / 200);
				for (int64_t i = 0; i < len; i++) {
					const float g = (float)(i + 1) / (float)len;
					left_[(size_t)i] *= g;
					right_[(size_t)i] *= g;
				}
			} else if (fade < 0) {
				const int64_t len = fade == -2 ? std::min<int64_t>(n, 1024) : n;
				for (int64_t i = 0; i < n; i++) {
					const float g = i < len ? 1.0f - (float)(i + 1) / (float)len : 0.0f;
					left_[(size_t)i] *= g;
					right_[(size_t)i] *= g;
				}
			}
			/* a hard edge in the clip's own sound (diagnostics: where a click comes from) */
			{
				float prev = lastPushed_, worst = 0.0f;
				int64_t at = -1;
				for (int64_t i = 0; i < n; i++) {
					const float d = std::fabs(left_[(size_t)i] - prev);
					if (d > worst) {
						worst = d;
						at = i;
					}
					prev = left_[(size_t)i];
				}
				if (worst > 0.05f && stepLogs_ < 20) {
					stepLogs_++;
					blog(LOG_WARNING,
					     "[MyOBS Clip] sound step %.4f at sample %lld of a chunk of %lld (fade %d, gaps %d, last before %.4f, dir %d, pos %lld)",
					     worst, (long long)at, (long long)n, fade, (int)std::count(have_.begin(), have_.end(), (uint8_t)0),
					     lastPushed_, audioDir_, (long long)audioPos_);
				}
				lastPushed_ = left_[(size_t)(n - 1)];
			}
			/* into the ring; the engine's audio thread takes it out tick by tick (AudioRender) */
			std::lock_guard<std::mutex> lock(ringMutex_);
			ring_[0].insert(ring_[0].end(), left_.begin(), left_.end());
			ring_[1].insert(ring_[1].end(), right_.begin(), right_.end());
			const size_t cap = (size_t)sampleRate_ * 2; /* nobody takes the sound (not in the router) */
			if (ring_[0].size() > cap) {
				for (auto &q : ring_)
					q.erase(q.begin(), q.begin() + (std::ptrdiff_t)(q.size() - cap));
				ringFadeIn_ = true;
				ringCut_ = true;
			}
		}
		left_.clear();
		right_.clear();
		have_.clear();
	}

	/* Samples the decoder does not have yet (just after a jump, or it fell behind) are silence:
	 * fade the sound out before such a gap and in after it - no hard edge. */
	void SmoothGaps(size_t n)
	{
		constexpr size_t kEdge = 64;
		bool prev = haveLast_;
		for (size_t i = 0; i < n; i++) {
			const bool h = have_[i] != 0;
			if (prev && !h) { /* sound -> gap: fade out what came before */
				if (i >= kEdge) {
					for (size_t k = 0; k < kEdge; k++) {
						const float g = (float)(k + 1) / (float)kEdge;
						left_[i - 1 - k] *= g;
						right_[i - 1 - k] *= g;
					}
				} else { /* partly in the ring already */
					std::lock_guard<std::mutex> lock(ringMutex_);
					for (size_t k = 0; k < kEdge; k++) {
						const float g = (float)(k + 1) / (float)kEdge;
						if (k < i) {
							left_[i - 1 - k] *= g;
							right_[i - 1 - k] *= g;
						} else if (k - i < ring_[0].size()) {
							const size_t j = ring_[0].size() - 1 - (k - i);
							ring_[0][j] *= g;
							ring_[1][j] *= g;
						}
					}
				}
			} else if (!prev && h) { /* gap -> sound: fade in */
				for (size_t k = 0; k < kEdge && i + k < n; k++) {
					const float g = (float)(k + 1) / (float)kEdge;
					left_[i + k] *= g;
					right_[i + k] *= g;
				}
			}
			prev = h;
		}
		haveLast_ = prev;
	}

	/* The clip's sound for one engine tick: exactly 1024 samples from the ring, at the start of
	 * the tick. libobs' own queue (obs_source_output_audio) placed and dropped pieces of the
	 * sound by timestamps - the clicks; this way nothing is placed or dropped. The ring is filled
	 * by the video tick and starts giving sound once kPrime samples wait (absorbs frame jitter). */
	bool AudioRender(uint64_t *ts, obs_source_audio_mix *out, uint32_t mixers, size_t channels)
	{
		constexpr size_t N = AUDIO_OUTPUT_FRAMES;
		constexpr size_t kEdge = 64;
		float l[N] = {}, r[N] = {};
		size_t got = 0;
		bool fadeIn = false;
		{
			std::lock_guard<std::mutex> lock(ringMutex_);
			size_t avail = ring_[0].size();
			if (avail > (size_t)kPrime + 8 * N) { /* nobody took the sound for a while: drop the backlog */
				const size_t drop = avail - (size_t)kPrime;
				for (auto &q : ring_)
					q.erase(q.begin(), q.begin() + (std::ptrdiff_t)drop);
				avail = ring_[0].size();
				ringFadeIn_ = true;
				ringCut_ = true;
			}
			if (ringCut_ && primed_) { /* the ring was cut (backlog dropped): the rest fades in */
				fadeIn = true;
			}
			ringCut_ = false;
			if (!primed_) {
				if (avail < (size_t)kPrime) {
					rendered_ = false;
					return false;
				}
				primed_ = true;
				fadeIn = ringFadeIn_;
				ringFadeIn_ = false;
			}
			got = std::min(avail, N);
			std::copy(ring_[0].begin(), ring_[0].begin() + (std::ptrdiff_t)got, l);
			std::copy(ring_[1].begin(), ring_[1].begin() + (std::ptrdiff_t)got, r);
			for (auto &q : ring_)
				q.erase(q.begin(), q.begin() + (std::ptrdiff_t)got);
			if (got < N) { /* ran dry: what there is fades out, sound starts again once primed */
				primed_ = false;
				ringFadeIn_ = true;
				const size_t len = std::min(got, kEdge);
				for (size_t i = 0; i < len; i++) {
					const float g = 1.0f - (float)(i + 1) / (float)len;
					l[got - len + i] *= g;
					r[got - len + i] *= g;
				}
			}
		}
		if (!got)
			return false;
		if (fadeIn)
			for (size_t i = 0; i < kEdge; i++) {
				const float g = (float)(i + 1) / (float)kEdge;
				l[i] *= g;
				r[i] *= g;
			}
		{ /* diagnostics: a hard edge between ticks or inside one (the ring's own work) */
			float prev = rendered_ ? lastOut_ : 0.0f, worst = 0.0f;
			size_t at = 0;
			for (size_t i = 0; i < N; i++) {
				const float d = std::fabs(l[i] - prev);
				if (d > worst) {
					worst = d;
					at = i;
				}
				prev = l[i];
			}
			if (worst > 0.05f && renderLogs_ < 20) {
				renderLogs_++;
				blog(LOG_WARNING, "[MyOBS Clip] rendered sound step %.4f at sample %zu (got %zu, fade in %d, after a pause %d)",
				     worst, at, got, (int)fadeIn, (int)!rendered_);
			}
			lastOut_ = l[N - 1];
			rendered_ = true;
		}
		for (size_t m = 0; m < MAX_AUDIO_MIXES; m++) {
			if (!(mixers & (1u << m)))
				continue;
			for (size_t c = 0; c < channels; c++)
				if (float *d = out->output[m].data[c])
					std::memcpy(d, c == 1 ? r : (c == 0 ? l : r), sizeof(float) * N);
		}
		/* any non-zero value: the router puts a self-rendering input at the start of the tick */
		*ts = os_gettime_ns();
		return true;
	}


	/* For the switch test: "decoder, decoded, shown, late". */
	std::string Stats() const
	{
		return std::string(hwUsed_.load() ? "hardware" : "CPU") + ", decoded " + std::to_string(decoded_.load()) + ", shown " +
		       std::to_string(shownCount_.load()) + ", late " + std::to_string(late_.load()) +
		       (*error_.load() ? std::string(", error: ") + error_.load() : std::string());
	}

	/* ---- media controls (UI, commands) ---- */

	/* ▶ / ⏸ (seek bar under Preview, clip/play, clip/pause, clip/toggle). Off air a ▶ is the operator's
	 * explicit wish: the clip plays off air (whatever its off-air rule) until ⏸ or until it goes on air;
	 * ⏸ off air gives it back to its off-air rule («from the start»: on its start frame again; it plays on
	 * air as usual). On air ⏸ holds it. */
	void PlayPause(bool pause)
	{
		std::lock_guard<std::mutex> lock(play_);
		if (shuttle_ != 0.0) { /* ▶ / ⏸ during a shuttle: it stops; ▶ plays on at the normal rate */
			shuttle_ = 0.0;
			jumped_ = true;
		}
		if (!pause && ended_) {
			Cue();
			ended_ = false;
		}
		if (!pause) {
			userPaused_ = false;
			if (!onAir_ && offair_ != 2)
				forced_ = true;
		} else if (!onAir_ && forced_) {
			forced_ = false;
			ApplyOffAir(); /* «from the start»: back on the start frame (Preview shows what goes on air) */
		} else {
			userPaused_ = true;
		}
		Resolve();
	}

	void Restart()
	{
		std::lock_guard<std::mutex> lock(play_);
		shuttle_ = 0.0;
		Cue();
		userPaused_ = false;
		ended_ = false;
		Resolve();
	}

	/* played off air by a command / trigger: runs whatever the off-air mode says */
	void OffAirPlay(int op)
	{
		std::lock_guard<std::mutex> lock(play_);
		switch (op) {
		case 0: /* play */
			if (ended_) {
				Cue();
				ended_ = false;
			}
			userPaused_ = false;
			forced_ = !onAir_; /* on air it plays anyway: no off-air play left behind for later */
			break;
		case 1: /* restart */
			Cue();
			ended_ = false;
			userPaused_ = false;
			forced_ = !onAir_;
			break;
		case 2: /* stop: back to the start, waits */
			forced_ = false;
			Cue();
			ended_ = false;
			userPaused_ = onAir_ || offair_ == 2; /* «keep playing» off air: it waits too */
			break;
		default: /* release: it ended */
			forced_ = false;
			break;
		}
		Resolve();
	}

	void Stop()
	{
		std::lock_guard<std::mutex> lock(play_);
		Cue();
		userPaused_ = true;
		ended_ = false;
		Resolve();
	}

	int64_t TimeMs()
	{
		std::lock_guard<std::mutex> lock(play_);
		const double fps = fps_.load();
		if (fps <= 0.0)
			return 0;
		const double t = head_.dir > 0 ? head_.pos : head_.pos - 1.0 / fps;
		return std::max<int64_t>(0, (int64_t)std::llround(t * 1000.0));
	}

	void SetTimeMs(int64_t ms)
	{
		std::lock_guard<std::mutex> lock(play_);
		const double fps = fps_.load();
		if (fps <= 0.0)
			return;
		const Course c = CourseNow();
		const double t = std::max(0.0, ms / 1000.0);
		const int64_t f = (int64_t)std::floor(t * fps + 1e-6);
		head_ = c.At(f, c.mode == kReverse ? -1 : c.mode == kForward ? 1 : head_.dir);
		if (head_.dir > 0 && f >= c.a && f <= c.b)
			head_.pos = t; /* forward: the exact time inside the frame */
		needStart_ = false;
		jumped_ = true;
		userMoved_ = !onAir_;
		/* rewinding an ended clip cues it again: on air it plays on from there */
		ended_ = false;
		Resolve();
	}

	/* frame-exact seek (seek bar, commands); a clip off air shows the frame and plays from it on air */
	void SeekFrame(int64_t f)
	{
		std::lock_guard<std::mutex> lock(play_);
		if (fps_.load() <= 0.0)
			return;
		const Course c = CourseNow();
		head_ = c.At(f, c.mode == kReverse ? -1 : c.mode == kForward ? 1 : head_.dir);
		needStart_ = false;
		jumped_ = true;
		ended_ = false;
		shuttle_ = 0.0;
		userMoved_ = !onAir_;
		Resolve();
	}

	/* one frame back / forward in the file (the clip pauses) */
	void StepFrames(int64_t n)
	{
		std::lock_guard<std::mutex> lock(play_);
		if (fps_.load() <= 0.0)
			return;
		const Course c = CourseNow();
		head_ = c.At(c.FrameOf(head_) + n, head_.dir);
		needStart_ = false;
		jumped_ = true;
		ended_ = false;
		shuttle_ = 0.0;
		/* on air a step holds the clip; off air it only stops an off-air play (on air it plays as usual) */
		if (onAir_)
			userPaused_ = true;
		else
			forced_ = false;
		userMoved_ = !onAir_;
		Resolve();
	}

	/* J / L: the head runs at `speed` (off air only - Preview; on air it is ignored), K / 0 stops it */
	void Shuttle(double speed)
	{
		std::lock_guard<std::mutex> lock(play_);
		if (onAir_ || fps_.load() <= 0.0)
			return;
		speed = std::clamp(speed, -16.0, 16.0);
		forced_ = false; /* the shuttle replaces an off-air play; K (0) stops both */
		if (speed != 0.0)
			ended_ = false;
		shuttle_ = speed;
		userMoved_ = true; /* «from the start» goes on air from where the operator left it */
		jumped_ = true;
		Resolve();
	}

	/* while the operator drags the seek bar the clip stands (no sound), then goes on as it was */
	void Scrub(bool on)
	{
		std::lock_guard<std::mutex> lock(play_);
		scrubbing_ = on;
		Resolve();
	}

	void Info(calldata_t *cd)
	{
		std::lock_guard<std::mutex> lock(play_);
		const double fps = fps_.load();
		const Course c = CourseNow();
		calldata_set_int(cd, "frame", fps > 0.0 ? (long long)c.FrameOf(head_) : 0);
		calldata_set_int(cd, "count", (long long)count_.load());
		calldata_set_float(cd, "fps", fps);
		calldata_set_int(cd, "in", (long long)inF_);
		calldata_set_int(cd, "out", (long long)outF_);
		calldata_set_int(cd, "mode", mode_);
		calldata_set_bool(cd, "loop", loop_);
		calldata_set_bool(cd, "playing", playing_);
		calldata_set_bool(cd, "ended", ended_);
		calldata_set_int(cd, "gop", gop_.load());
		calldata_set_bool(cd, "scrubbing", scrubbing_);
		calldata_set_bool(cd, "back", head_.dir < 0);
		calldata_set_bool(cd, "on_air", onAir_);
		calldata_set_int(cd, "offair", offair_);
		calldata_set_bool(cd, "offair_play", forced_);
		calldata_set_float(cd, "shuttle", shuttle_);
	}

	int64_t DurationMs() const
	{
		const double fps = fps_.load();
		return fps > 0.0 ? (int64_t)(count_.load() * 1000.0 / fps) : 0;
	}

	/* Whether the clip time runs. Called under play_. The play mode is not in it: off air only the
	 * off-air rule «keep playing» (2) or the operator's explicit off-air play (forced_) run the clock. */
	void Resolve() { playing_ = !userPaused_ && !ended_ && !scrubbing_ && (onAir_ || offair_ == 2 || forced_); }

	/* Off air (and not played off air by the operator): the clip does what its off-air rule says.
	 * 1 «from the start»: on its start frame, still; 0 «pause»: where it is, still; 2: plays on.
	 * Called under play_. */
	void ApplyOffAir()
	{
		if (!onAir_ && !forced_ && offair_ == 1 && !userMoved_) {
			if (!AtStart())
				Cue();
			ended_ = false;
		}
		Resolve();
	}

	obs_media_state State()
	{
		std::lock_guard<std::mutex> lock(play_);
		if (fps_.load() <= 0.0)
			return OBS_MEDIA_STATE_NONE;
		if (ended_)
			return OBS_MEDIA_STATE_ENDED;
		return playing_ ? OBS_MEDIA_STATE_PLAYING : OBS_MEDIA_STATE_PAUSED;
	}

private:
	/* the range and mode as set now. Called under play_. */
	Course CourseNow() const
	{
		Course c;
		c.fps = fps_.load();
		c.mode = mode_;
		c.loop = loop_;
		const int64_t count = count_.load();
		const int64_t last = count > 0 ? count - 1 : (int64_t)1 << 40; /* length not known yet */
		c.a = std::min(inF_, last);
		c.b = outF_ < 0 ? last : std::clamp(outF_, c.a, last);
		return c;
	}

	/* the head to the start of the play order (in point; reverse: out point). Called under play_. */
	void Cue()
	{
		userMoved_ = false;
		if (fps_.load() > 0.0) {
			head_ = CourseNow().Start();
			jumped_ = true;
		} else {
			needStart_ = true;
		}
	}

	/* the head stands on the start of the play order (or will, once the file is open). Called under play_. */
	bool AtStart() const
	{
		if (needStart_ || fps_.load() <= 0.0)
			return needStart_;
		const Course c = CourseNow();
		const Head s = c.Start();
		return c.FrameOf(head_) == c.FrameOf(s) && head_.dir == s.dir;
	}

	const char *OffAirName() const
	{
		return offair_ == 1 ? "from the start" : offair_ == 2 ? "keep playing" : "pause";
	}

	/* ---- decoder thread ---- */

	void Open()
	{
		if (path_.empty())
			return;
		stop_ = false;
		thread_ = std::thread([this]() { Run(); });
		audio_.Open(path_, sampleRate_);
	}

	void Close()
	{
		audio_.Close();
		{
			std::lock_guard<std::mutex> lock(cache_);
			stop_ = true;
		}
		cv_.notify_all();
		if (thread_.joinable())
			thread_.join();
		std::lock_guard<std::mutex> lock(cache_);
		for (auto &kv : frames_)
			av_frame_free(&kv.second);
		frames_.clear();
		window_.clear();
		shown_ = -1;
		fps_ = 0.0;
		count_ = 0;
	}

	bool OpenFile()
	{
		if (avformat_open_input(&fmt_, path_.c_str(), nullptr, nullptr) < 0) {
			error_ = QT_TRANSLATE_NOOP("Plugins", "the file did not open");
			blog(LOG_WARNING, "[MyOBS Clip] cannot open '%s'", path_.c_str());
			return false;
		}
		if (avformat_find_stream_info(fmt_, nullptr) < 0) {
			error_ = QT_TRANSLATE_NOOP("Plugins", "no stream information");
			return false;
		}
		const AVCodec *codec = nullptr;
		stream_ = av_find_best_stream(fmt_, AVMEDIA_TYPE_VIDEO, -1, -1, &codec, 0);
		if (stream_ < 0 || !codec) {
			error_ = QT_TRANSLATE_NOOP("Plugins", "no video");
			return false;
		}
		AVStream *st = fmt_->streams[stream_];
		ctx_ = avcodec_alloc_context3(codec);
		if (!ctx_ || avcodec_parameters_to_context(ctx_, st->codecpar) < 0)
			return false;

		hw_ = false;
		if ((st->codecpar->codec_id == AV_CODEC_ID_H264 || st->codecpar->codec_id == AV_CODEC_ID_HEVC) && decodeOn_ != myobs::hw::kCpu) {
			/* on the chosen graphics card (auto: the one that draws the program) */
			const std::string device = myobs::hw::DeviceString(decodeOn_);
			if (av_hwdevice_ctx_create(&hwDevice_, AV_HWDEVICE_TYPE_D3D11VA, device.empty() ? nullptr : device.c_str(), nullptr, 0) == 0) {
				ctx_->hw_device_ctx = av_buffer_ref(hwDevice_);
				ctx_->get_format = PickHwFormat;
				hw_ = true;
			}
		}
		if (!hw_) {
			ctx_->thread_count = 0;
			ctx_->thread_type = FF_THREAD_SLICE | FF_THREAD_FRAME;
		}
		if (avcodec_open2(ctx_, codec, nullptr) < 0) {
			error_ = QT_TRANSLATE_NOOP("Plugins", "the decoder did not open");
			return false;
		}
		hwUsed_ = hw_;

		const AVRational rate = av_guess_frame_rate(fmt_, st, nullptr);
		if (rate.num <= 0 || rate.den <= 0)
			return false;
		rate_ = rate;
		timeBase_ = st->time_base;
		start_ = st->start_time != AV_NOPTS_VALUE ? st->start_time : 0;
		int64_t count = st->nb_frames;
		if (count <= 0 && fmt_->duration > 0)
			count = (int64_t)std::llround(fmt_->duration / (double)AV_TIME_BASE * av_q2d(rate));
		const int gop = ScanGop();
		gop_ = gop;
		count_ = count;
		fps_ = av_q2d(rate);
		blog(LOG_INFO, "[MyOBS Clip] '%s': %s, %dx%d, %.3f fps, %lld frames, key frame every %d frames%s, %s decode",
		     path_.c_str(), codec->name, ctx_->width, ctx_->height, av_q2d(rate), (long long)count, gop,
		     gop > kLongGop ? " (long GOP: reverse play may stutter)" : "", hw_ ? "video engine (D3D11VA)" : "CPU");
		return true;
	}

	/* Distance between key frames (packets only, nothing decoded): the reverse play decodes that
	 * many frames for each GOP. Long GOP (camera files): reverse may stutter, the UI warns. */
	int ScanGop()
	{
		AVPacket *p = av_packet_alloc();
		int64_t n = 0, lastKey = -1, gop = 0;
		int keys = 0;
		while (n < 600 && keys < 4 && av_read_frame(fmt_, p) >= 0) {
			if (p->stream_index == stream_) {
				if (p->flags & AV_PKT_FLAG_KEY) {
					if (lastKey >= 0)
						gop = std::max(gop, n - lastKey);
					lastKey = n;
					keys++;
				}
				n++;
			}
			av_packet_unref(p);
		}
		av_packet_free(&p);
		if (keys <= 1)
			gop = n; /* one key frame in all that was read (or the whole file) */
		av_seek_frame(fmt_, stream_, start_, AVSEEK_FLAG_BACKWARD);
		avcodec_flush_buffers(ctx_);
		return (int)std::clamp<int64_t>(gop, 1, 100000);
	}

	void CloseFile()
	{
		if (sws_)
			sws_freeContext(sws_);
		sws_ = nullptr;
		if (ctx_)
			avcodec_free_context(&ctx_);
		if (hwDevice_)
			av_buffer_unref(&hwDevice_);
		if (fmt_)
			avformat_close_input(&fmt_);
	}

	int64_t IndexOfTs(int64_t pts) const
	{
		return (int64_t)std::llround((double)(pts - start_) * av_q2d(timeBase_) * av_q2d(rate_));
	}

	int64_t IndexOf(const AVFrame *f) const
	{
		int64_t pts = f->best_effort_timestamp != AV_NOPTS_VALUE ? f->best_effort_timestamp : f->pts;
		if (pts == AV_NOPTS_VALUE)
			return -1;
		return IndexOfTs(pts);
	}

	/* the key frame at or before frame idx by the file's index (-1: the file has no index) */
	int64_t KeyBefore(int64_t idx) const
	{
		AVStream *st = fmt_->streams[stream_];
		const int64_t ts = start_ + av_rescale_q(std::max<int64_t>(idx, 0), av_inv_q(rate_), timeBase_);
		const int i = av_index_search_timestamp(st, ts, AVSEEK_FLAG_BACKWARD);
		if (i < 0)
			return -1;
		const AVIndexEntry *e = avformat_index_get_entry(st, i);
		if (!e || !(e->flags & AVINDEX_KEYFRAME))
			return -1;
		return IndexOfTs(e->timestamp);
	}

	void Seek(int64_t idx)
	{
		const int64_t ts = start_ + av_rescale_q(std::max<int64_t>(idx, 0), av_inv_q(rate_), timeBase_);
		/* no key frame at or before ts (the very start of some files): the first one after it */
		if (av_seek_frame(fmt_, stream_, ts, AVSEEK_FLAG_BACKWARD) < 0 && av_seek_frame(fmt_, stream_, ts, 0) < 0)
			blog(LOG_WARNING, "[MyOBS Clip] seek to frame %lld failed", (long long)idx);
		avcodec_flush_buffers(ctx_);
		eof_ = false;
		draining_ = false;
	}

	/* Next decoded frame as the decoder gives it (video engine frames stay in video memory until
	 * the frame is kept), or nullptr at the end of the file / on error. */
	AVFrame *DecodeNext()
	{
		AVFrame *frame = av_frame_alloc();
		AVPacket *pkt = av_packet_alloc();
		AVFrame *result = nullptr;
		for (;;) {
			const int r = avcodec_receive_frame(ctx_, frame);
			if (r == 0) {
				result = frame;
				break;
			}
			if (r == AVERROR_EOF) {
				eof_ = true;
				break;
			}
			if (r != AVERROR(EAGAIN))
				break;
			if (draining_) {
				eof_ = true;
				break;
			}
			const int rr = av_read_frame(fmt_, pkt);
			if (rr < 0) {
				avcodec_send_packet(ctx_, nullptr);
				draining_ = true;
				continue;
			}
			if (pkt->stream_index == stream_)
				avcodec_send_packet(ctx_, pkt);
			av_packet_unref(pkt);
		}
		av_packet_free(&pkt);
		if (result != frame)
			av_frame_free(&frame);
		return result;
	}

	/* Video engine frames are copied to memory; formats OBS cannot show are converted to I420. */
	AVFrame *ToSystemFrame(AVFrame *frame)
	{
		AVFrame *f = frame;
		if (frame->format == AV_PIX_FMT_D3D11) {
			AVFrame *sw = av_frame_alloc();
			if (av_hwframe_transfer_data(sw, frame, 0) < 0) {
				av_frame_free(&sw);
				error_ = QT_TRANSLATE_NOOP("Plugins", "copying a frame from the hardware decoder");
				return nullptr;
			}
			av_frame_copy_props(sw, frame);
			f = sw;
		}
		if (ToObsFormat(f->format) == VIDEO_FORMAT_NONE) {
			/* a picture with alpha (ProRes 4444, QuickTime Animation, PNG 16 bit...): BGRA keeps its transparency */
			const AVPixFmtDescriptor *pd = av_pix_fmt_desc_get((AVPixelFormat)f->format);
			const bool alpha = pd && (pd->flags & AV_PIX_FMT_FLAG_ALPHA);
			const AVPixelFormat target = alpha ? AV_PIX_FMT_BGRA : AV_PIX_FMT_YUV420P;
			AVFrame *conv = av_frame_alloc();
			conv->format = target;
			conv->width = f->width;
			conv->height = f->height;
			if (av_frame_get_buffer(conv, 32) < 0) {
				av_frame_free(&conv);
				if (f != frame)
					av_frame_free(&f);
				return nullptr;
			}
			sws_ = sws_getCachedContext(sws_, f->width, f->height, (AVPixelFormat)f->format, f->width,
						    f->height, target, SWS_BILINEAR, nullptr, nullptr, nullptr);
			if (sws_ && alpha && !(pd->flags & AV_PIX_FMT_FLAG_RGB)) {
				/* YUV with alpha to RGB: the file's matrix and range (HD: Rec.709), full-range RGB out */
				const int cs = f->colorspace == AVCOL_SPC_BT470BG || f->colorspace == AVCOL_SPC_SMPTE170M ||
							       (f->colorspace == AVCOL_SPC_UNSPECIFIED && f->height < 720)
						       ? SWS_CS_ITU601
						       : SWS_CS_ITU709;
				sws_setColorspaceDetails(sws_, sws_getCoefficients(cs), f->color_range == AVCOL_RANGE_JPEG ? 1 : 0,
							 sws_getCoefficients(SWS_CS_ITU709), 1, 0, 1 << 16, 1 << 16);
			}
			if (sws_)
				sws_scale(sws_, f->data, f->linesize, 0, f->height, conv->data, conv->linesize);
			av_frame_copy_props(conv, f);
			if (alpha) { /* RGB now: full range, no matrix */
				conv->color_range = AVCOL_RANGE_JPEG;
				conv->colorspace = AVCOL_SPC_RGB;
			}
			if (f != frame)
				av_frame_free(&f);
			f = conv;
		}
		return f;
	}

	/* First frame of the requested window (play order) that is not decoded yet. Under cache_. */
	bool NextMissing(int64_t &target)
	{
		const size_t n = std::min(window_.size(), (size_t)std::max(req_, 0));
		for (size_t k = 0; k < n; k++) {
			const int64_t idx = window_[k];
			if (!frames_.count(idx) && !failed_.count(idx)) {
				target = idx;
				return true;
			}
		}
		return false;
	}

	/* frames kept: the window (play order) and the one on screen. Under cache_. */
	bool InWindow(int64_t idx) const
	{
		return idx == shown_ || std::find(window_.begin(), window_.end(), idx) != window_.end();
	}

	void Evict()
	{
		for (auto it = frames_.begin(); it != frames_.end();) {
			if (!InWindow(it->first)) {
				av_frame_free(&it->second);
				it = frames_.erase(it);
			} else {
				++it;
			}
		}
		if (failed_.size() > 64)
			failed_.clear();
	}

	void Run()
	{
		if (!OpenFile()) {
			CloseFile();
			return;
		}
		int64_t next = -1; /* index the decoder will produce next without a seek */
		int64_t seekFor = -1, backoff = 0; /* a seek that landed past its frame starts earlier */
		bool justSought = false;
		for (;;) {
			int64_t target = 0;
			{
				std::unique_lock<std::mutex> lock(cache_);
				Evict();
				cv_.wait_for(lock, std::chrono::milliseconds(100),
					     [&]() { return stop_ || NextMissing(target); });
				if (stop_)
					break;
				if (!NextMissing(target))
					continue;
			}

			/* Sequential decoding unless the target is behind, or a key frame lies between here
			 * and the target (a seek is faster). Without an index: one GOP or more ahead. */
			bool seek = next < 0 || target < next;
			if (!seek && target > next + 12) {
				const int64_t key = KeyBefore(target);
				seek = key >= 0 ? key > next + 1 : target > next + std::max(12, gop_.load());
			}
			if (seek) {
				if (target != seekFor)
					backoff = 0;
				Seek(target - backoff);
				seekFor = target;
				justSought = true;
				next = -1;
			}

			AVFrame *raw = DecodeNext();
			if (!raw) {
				if (eof_) {
					/* End of file: frames past it do not exist; looping wraps via the window. */
					std::lock_guard<std::mutex> lock(cache_);
					if (lastIndex_ >= 0 && (count_.load() <= 0 || lastIndex_ + 1 < count_.load()))
						count_ = lastIndex_ + 1; /* the container promised more frames than it has */
					if (count_.load() <= 0 || target >= count_.load())
						failed_.insert(target);
				}
				next = -1;
				continue;
			}
			const int64_t idx = IndexOf(raw);
			if (idx < 0) {
				av_frame_free(&raw);
				continue;
			}
			next = idx + 1;
			lastIndex_ = std::max(lastIndex_, idx);
			decoded_++;
			const bool first = justSought;
			justSought = false;
			bool keep;
			{
				std::lock_guard<std::mutex> lock(cache_);
				keep = !frames_.count(idx) && InWindow(idx);
			}
			/* only kept frames leave the video engine (going back, most decoded frames are not) */
			AVFrame *f = nullptr;
			if (keep) {
				f = ToSystemFrame(raw);
				if (f != raw)
					av_frame_free(&raw);
			} else {
				av_frame_free(&raw);
			}
			std::lock_guard<std::mutex> lock(cache_);
			if (f && !frames_.count(idx)) {
				frames_[idx] = f;
				failed_.erase(idx);
			} else if (f) {
				av_frame_free(&f);
			}
			/* The decoder went past the wanted frame without producing it. Right after a seek:
			 * the seek landed behind it, start earlier. Otherwise the file has no frame with
			 * this number (uneven time stamps): never wait for it again. */
			if (idx > target && !frames_.count(target)) {
				if (first && backoff < 64)
					backoff = backoff * 2 + (idx - target) + 1;
				else
					failed_.insert(target);
			}
		}
		CloseFile();
	}

	/* ---- hand a frame to OBS (graphics thread, under cache_) ---- */

	void Output(const AVFrame *f)
	{
		obs_source_frame out = {};
		const video_format format = ToObsFormat(f->format);
		if (format == VIDEO_FORMAT_NONE)
			return;
		for (int i = 0; i < MAX_AV_PLANES && i < AV_NUM_DATA_POINTERS; i++) {
			out.data[i] = f->data[i];
			out.linesize[i] = (uint32_t)std::abs(f->linesize[i]);
		}
		out.width = (uint32_t)f->width;
		out.height = (uint32_t)f->height;
		out.format = format;
		out.timestamp = os_gettime_ns();
		const bool full = f->color_range == AVCOL_RANGE_JPEG || f->format == AV_PIX_FMT_YUVJ420P ||
				  f->format == AV_PIX_FMT_YUVJ422P || f->format == AV_PIX_FMT_YUVJ444P;
		const video_range_type range = full ? VIDEO_RANGE_FULL : VIDEO_RANGE_PARTIAL;
		out.full_range = full;
		out.trc = VIDEO_TRC_DEFAULT;
		if (!video_format_get_parameters_for_format(ToObsSpace(f), range, format, out.color_matrix,
							    out.color_range_min, out.color_range_max))
			return;
		obs_source_output_video(source_, &out);
	}

	static constexpr int kLongGop = 30; /* more frames between key frames: reverse may stutter */

	obs_source_t *source_;
	std::string path_;

	/* sound (graphics thread, except the track's own thread) */
	AudioTrack audio_;
	uint32_t sampleRate_ = 48000;
	int64_t audioPos_ = 0;
	int audioDir_ = 1;
	bool fadeIn_ = true;
	bool wasPlaying_ = false;
	std::vector<float> left_, right_;
	std::vector<uint8_t> have_;
	bool haveLast_ = false; /* the last sample emitted was real sound */
	bool soundEnded_ = false; /* the sound played to the end of the range (once): nothing until the head moves */
	/* diagnostics of hard edges in the sound (log lines «sound step») */
	float lastPushed_ = 0.0f;
	int stepLogs_ = 0;
	float lastOut_ = 0.0f; /* audio thread */
	bool rendered_ = false;
	int renderLogs_ = 0;
	static constexpr int64_t kPrime = 2048;           /* samples waiting before the sound starts */
	static constexpr int64_t kLead = kPrime + 1024;   /* ring + the router's one tick of look-ahead */
	obs_source_t *sound_ = nullptr; /* the companion that gives the sound to the engine */
	SoundLink *link_ = nullptr;     /* owned by sound_ */
	std::mutex ringMutex_;
	std::deque<float> ring_[2];
	bool primed_ = false;
	bool ringFadeIn_ = true;
	bool ringCut_ = false; /* old sound was dropped from the ring: what follows fades in */

	/* playback (play_) */
	std::mutex play_;
	Head head_;
	bool needStart_ = true; /* the head goes to the start once the file is open */
	bool jumped_ = false;   /* the head jumped (seek, loop, restart): the sound fades over */
	int holdTicks_ = 0;     /* >0: the clock waits for the frame after a jump */
	bool playing_ = false;
	bool userPaused_ = false;
	bool ended_ = false;
	bool onAir_ = false;
	bool scrubbing_ = false;
	int offair_ = 0;
	bool forced_ = false; /* played off air by the operator (▶, media/play, a trigger): until ⏸ / stop / its end / on air */
	bool userMoved_ = false; /* the operator moved the head off air (seek, step): mode 1 goes on air from there */
	double shuttle_ = 0.0;   /* J / L shuttle speed off air (0: none) */
	int mode_ = kForward;
	bool loop_ = false;
	int64_t inF_ = 0;  /* in point (first frame played) */
	int64_t outF_ = -1; /* out point (last frame played), -1: the end of the file */

	/* shared with the decoder (cache_) */
	std::mutex cache_;
	std::condition_variable cv_;
	std::map<int64_t, AVFrame *> frames_;
	std::set<int64_t> failed_; /* frames that do not exist (past the real end of the file) */
	std::vector<int64_t> window_; /* frames coming next in play order (kept) */
	int req_ = 0;                 /* the first req_ of them are decoded ahead */
	bool stop_ = false;
	std::thread thread_;
	std::atomic<double> fps_{0.0};
	std::atomic<int64_t> count_{0};
	std::atomic<int> gop_{12};
	int64_t shown_ = -1;
	int stillTicks_ = 0;
	std::atomic<bool> forceOutput_{false};

public:
	void Show() { forceOutput_ = true; }

private:
	std::atomic<uint64_t> late_{0};
	std::atomic<uint64_t> shownCount_{0};
	std::atomic<uint64_t> decoded_{0};
	std::atomic<bool> hwUsed_{false};
	std::atomic<const char *> error_{""};

	/* decoder thread only */
	AVFormatContext *fmt_ = nullptr;
	AVCodecContext *ctx_ = nullptr;
	AVBufferRef *hwDevice_ = nullptr;
	SwsContext *sws_ = nullptr;
	int stream_ = -1;
	bool hw_ = false;
	int decodeOn_ = myobs::hw::kAuto; /* hwadapter.hpp: the card that decodes */
	bool eof_ = false;
	bool draining_ = false;
	AVRational rate_ = {0, 1};
	AVRational timeBase_ = {1, 1};
	int64_t start_ = 0;
	int64_t lastIndex_ = -1;
};

/* ---------------------------------------------------------------------------------------- */

const char *GetName(void *)
{
	return QT_TRANSLATE_NOOP("Plugins", "Clip");
}

void *Create(obs_data_t *settings, obs_source_t *source)
{
	auto *c = new Clip(source);
	c->Update(settings);
	return c;
}

void Destroy(void *data)
{
	delete static_cast<Clip *>(data);
}

void Defaults(obs_data_t *settings)
{
	obs_data_set_default_int(settings, "offair", 0);
	obs_data_set_default_bool(settings, "loop", false);
	obs_data_set_default_int(settings, "play_mode", kForward);
	obs_data_set_default_int(settings, "in_frame", 0);
	obs_data_set_default_int(settings, "out_frame", -1);
	obs_data_set_default_int(settings, myobs::hw::kSetting, myobs::hw::kAuto);
}

obs_properties_t *Properties(void *)
{
	obs_properties_t *props = obs_properties_create();
	obs_properties_add_path(props, "file", QT_TRANSLATE_NOOP("Plugins", "File"), OBS_PATH_FILE,
				QT_TRANSLATE_NOOP("Plugins", "Video (*.mp4 *.mov *.mkv *.avi *.mxf *.m4v *.ts *.mts *.webm);;All files (*.*)"), nullptr);
	obs_property_t *p = obs_properties_add_list(props, "offair", QT_TRANSLATE_NOOP("Plugins", "Off air"), OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, QT_TRANSLATE_NOOP("Plugins", "From the start when going on air"), 1);
	obs_property_list_add_int(p, QT_TRANSLATE_NOOP("Plugins", "Pause, continue from the same frame"), 0);
	obs_property_list_add_int(p, QT_TRANSLATE_NOOP("Plugins", "Keep playing"), 2);
	obs_properties_add_bool(props, "loop", QT_TRANSLATE_NOOP("Plugins", "Loop"));
	p = obs_properties_add_list(props, "play_mode", QT_TRANSLATE_NOOP("Plugins", "Play"), OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, QT_TRANSLATE_NOOP("Plugins", "Forward"), kForward);
	obs_property_list_add_int(p, QT_TRANSLATE_NOOP("Plugins", "Ping-pong"), kPingPong);
	obs_property_list_add_int(p, QT_TRANSLATE_NOOP("Plugins", "Reverse"), kReverse);
	obs_properties_add_int(props, "in_frame", QT_TRANSLATE_NOOP("Plugins", "In point (frame)"), 0, 100000000, 1);
	obs_properties_add_int(props, "out_frame", QT_TRANSLATE_NOOP("Plugins", "Out point (frame, -1 = end)"), -1, 100000000, 1);
	myobs::hw::AddProperty(props);
	return props;
}

} // namespace

bool obs_module_load(void)
{
	obs_source_info info = {};
	info.id = "myobs_clip";
	info.type = OBS_SOURCE_TYPE_INPUT;
	info.output_flags = OBS_SOURCE_ASYNC_VIDEO | OBS_SOURCE_AUDIO | OBS_SOURCE_DO_NOT_DUPLICATE |
			    OBS_SOURCE_CONTROLLABLE_MEDIA;
	info.get_name = GetName;
	info.create = Create;
	info.destroy = Destroy;
	info.get_defaults = Defaults;
	info.get_properties = Properties;
	info.update = [](void *data, obs_data_t *settings) { static_cast<Clip *>(data)->Update(settings); };
	info.activate = [](void *data) { static_cast<Clip *>(data)->Activate(); };
	info.show = [](void *data) { static_cast<Clip *>(data)->Show(); };
	info.deactivate = [](void *data) { static_cast<Clip *>(data)->Deactivate(); };
	info.video_tick = [](void *data, float seconds) { static_cast<Clip *>(data)->Tick(seconds); };
	info.media_play_pause = [](void *data, bool pause) { static_cast<Clip *>(data)->PlayPause(pause); };
	info.media_restart = [](void *data) { static_cast<Clip *>(data)->Restart(); };
	info.media_stop = [](void *data) { static_cast<Clip *>(data)->Stop(); };
	info.media_get_duration = [](void *data) { return static_cast<Clip *>(data)->DurationMs(); };
	info.media_get_time = [](void *data) { return static_cast<Clip *>(data)->TimeMs(); };
	info.media_set_time = [](void *data, int64_t ms) { static_cast<Clip *>(data)->SetTimeMs(ms); };
	info.media_get_state = [](void *data) { return static_cast<Clip *>(data)->State(); };
	info.icon_type = OBS_ICON_TYPE_MEDIA;
	obs_register_source(&info);

	/* The clip's sound: a private companion (composite + audio_render; libobs refuses composite
	 * async sources) that the router takes from the clip ("get_sound_source"). */
	obs_source_info sound = {};
	sound.id = "myobs_clip_sound";
	sound.type = OBS_SOURCE_TYPE_INPUT;
	sound.output_flags = OBS_SOURCE_COMPOSITE | OBS_SOURCE_CAP_DISABLED;
	sound.get_name = [](void *) { return "MyOBS clip sound"; };
	sound.create = [](obs_data_t *settings, obs_source_t *) -> void * {
		return reinterpret_cast<void *>((uintptr_t)obs_data_get_int(settings, "link"));
	};
	sound.destroy = [](void *data) { delete static_cast<SoundLink *>(data); };
	sound.audio_render = [](void *data, uint64_t *ts, obs_source_audio_mix *out, uint32_t mixers, size_t channels,
				size_t) {
		auto *link = static_cast<SoundLink *>(data);
		std::lock_guard<std::mutex> lock(link->m);
		return link->clip ? link->clip->AudioRender(ts, out, mixers, channels) : false;
	};
	obs_register_source(&sound);
	blog(LOG_INFO, "[MyOBS Clip] loaded");
	return true;
}

const char *obs_module_name(void)
{
	return "MyOBS Clip";
}
