#include "transcode.hpp"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavfilter/avfilter.h>
#include <libavfilter/buffersink.h>
#include <libavfilter/buffersrc.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/opt.h>
#include <libavutil/pixdesc.h>
#include <libswresample/swresample.h>
}

#include <algorithm>
#include <chrono>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <memory>
#include <thread>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <dxgi.h>
#endif

#ifndef AV_PROFILE_H264_HIGH
#define AV_PROFILE_H264_HIGH 100
#endif

namespace myobs::enc {

namespace fs = std::filesystem;

namespace {

constexpr int kRate = 48000;

fs::path U8Path(const std::string &s)
{
	return fs::path(std::u8string(s.begin(), s.end()));
}

std::string AvError(int e)
{
	char buf[AV_ERROR_MAX_STRING_SIZE] = {};
	av_strerror(e, buf, sizeof(buf));
	return buf;
}

/* pixel formats an encoder takes (FFmpeg 7.1+: avcodec_get_supported_config) */
std::vector<AVPixelFormat> PixFormats(const AVCodec *c)
{
	std::vector<AVPixelFormat> v;
#if LIBAVCODEC_VERSION_INT >= AV_VERSION_INT(61, 13, 100)
	const void *list = nullptr;
	int n = 0;
	if (avcodec_get_supported_config(nullptr, c, AV_CODEC_CONFIG_PIX_FORMAT, 0, &list, &n) >= 0 && list)
		for (int i = 0; i < n; i++)
			v.push_back(static_cast<const AVPixelFormat *>(list)[i]);
#else
	if (c->pix_fmts)
		for (const AVPixelFormat *p = c->pix_fmts; *p != AV_PIX_FMT_NONE; p++)
			v.push_back(*p);
#endif
	return v;
}

AVPixelFormat EncoderPixFormat(const AVCodec *c)
{
	const auto list = PixFormats(c);
	if (list.empty() || std::find(list.begin(), list.end(), AV_PIX_FMT_YUV420P) != list.end())
		return AV_PIX_FMT_YUV420P;
	if (std::find(list.begin(), list.end(), AV_PIX_FMT_NV12) != list.end())
		return AV_PIX_FMT_NV12;
	return list.front();
}

int ThreadsFor(const Settings &s)
{
	if (!s.lowPriority)
		return 0; /* automatic */
	const unsigned n = std::thread::hardware_concurrency();
	return (int)std::max(1u, n / 4);
}

/* ordinal of the card among the cards of its maker (NVENC's "gpu": CUDA numbers NVIDIA cards only) */
int VendorOrdinal(const std::string &gpu, unsigned vendor)
{
	int k = 0;
	for (const Gpu &g : Gpus()) {
		if (g.vendor != vendor)
			continue;
		if (g.name == gpu)
			return k;
		k++;
	}
	return -1;
}

} // namespace

const char *ProResProfileName(int p)
{
	static const char *n[kProResProfiles] = {"Proxy", "LT", "422", "422 HQ", "4444", "4444 XQ"};
	return n[std::clamp(p, 0, kProResProfiles - 1)];
}

const char *ProResProfileOption(int p)
{
	static const char *n[kProResProfiles] = {"proxy", "lt", "standard", "hq", "4444", "4444xq"};
	return n[std::clamp(p, 0, kProResProfiles - 1)];
}

bool OutputIsProRes(const Settings &s, const MediaInfo &m)
{
	return s.codec == VCodec::ProRes || (s.codec == VCodec::Auto && m.alpha && s.keepAlpha);
}

bool OutputKeepsAlpha(const Settings &s, const MediaInfo &m)
{
	if (!m.alpha || !s.keepAlpha)
		return false;
	return s.codec == VCodec::Auto || (s.codec == VCodec::ProRes && std::clamp(s.prores, 0, kProResProfiles - 1) >= 4);
}

int AlphaQuant(int level)
{
	static const int q[kQualityLevels] = {12, 8, 5, 3};
	return level >= 0 && level < kQualityLevels ? q[level] : 8;
}

int QualityKbps(int level, int w, int h, int fixedKbps)
{
	if (level < 0 || level >= kQualityLevels)
		return fixedKbps;
	const double pixels = std::max(1.0, (double)w * h);
	const double k = std::pow(std::max(1.0, pixels / (1920.0 * 1080.0)), 0.8); /* 4K: x3 */
	return (int)std::clamp(kQualityMbps1080[level] * 1000.0 * k, 2000.0, 400000.0);
}

namespace {

/* An opened H.264 encoder with the working codec's settings; nullptr if this one does not open here. */
AVCodecContext *OpenVideoEncoder(const EncoderChoice &e, const Settings &s, int w, int h, AVRational fps, bool globalHeader,
				 std::string &error)
{
	const AVCodec *codec = avcodec_find_encoder_by_name(e.codec.c_str());
	if (!codec) {
		error = e.codec + " is not in this FFmpeg";
		return nullptr;
	}
	AVCodecContext *c = avcodec_alloc_context3(codec);
	c->width = w;
	c->height = h;
	c->pix_fmt = EncoderPixFormat(codec);
	c->time_base = AVRational{fps.den, fps.num};
	c->framerate = fps;
	c->sample_aspect_ratio = AVRational{1, 1};
	c->gop_size = std::max(1, s.keyint);
	c->keyint_min = std::max(1, s.keyint);
	c->max_b_frames = 0;
	c->bit_rate = (int64_t)QualityKbps(s.quality, w, h, s.kbps) * 1000;
	const bool best = s.quality >= 2; /* high / maximum: the encoder's slower, finer settings */
	c->rc_max_rate = c->bit_rate;
	c->rc_min_rate = c->bit_rate;
	c->rc_buffer_size = (int)std::min<int64_t>(INT32_MAX, c->bit_rate); /* one second */
	c->profile = AV_PROFILE_H264_HIGH;
	c->color_range = AVCOL_RANGE_MPEG;
	c->colorspace = AVCOL_SPC_BT709;
	c->color_primaries = AVCOL_PRI_BT709;
	c->color_trc = AVCOL_TRC_BT709;
	c->field_order = AV_FIELD_PROGRESSIVE;
	c->thread_count = ThreadsFor(s);
	if (globalHeader)
		c->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
	AVDictionary *o = nullptr;
	switch (e.family) {
	case Family::Nvenc: {
		av_dict_set(&o, "preset", best ? "p7" : "p5", 0);
		av_dict_set(&o, "tune", "hq", 0);
		av_dict_set(&o, "rc", "cbr", 0);
		av_dict_set(&o, "profile", "high", 0);
		av_dict_set(&o, "forced-idr", "1", 0);
		av_dict_set(&o, "no-scenecut", "1", 0);
		av_dict_set(&o, "strict_gop", "1", 0);
		const int ord = s.gpu.empty() ? -1 : VendorOrdinal(s.gpu, 0x10DE);
		if (ord >= 0)
			av_dict_set_int(&o, "gpu", ord, 0);
		break;
	}
	case Family::Amf:
		av_dict_set(&o, "usage", "transcoding", 0);
		av_dict_set(&o, "quality", "quality", 0);
		av_dict_set(&o, "rc", "cbr", 0);
		av_dict_set(&o, "profile", "high", 0);
		av_dict_set(&o, "enforce_hrd", "1", 0);
		av_dict_set(&o, "filler_data", "1", 0);
		av_dict_set(&o, "gops_per_idr", "1", 0);
		break;
	case Family::Qsv:
		av_dict_set(&o, "rate_control", "cbr", 0);
		av_dict_set(&o, "hw_encoding", "1", 0);
		break;
	default:
		av_dict_set(&o, "preset", best ? "medium" : "veryfast", 0);
		av_dict_set(&o, "profile", "high", 0);
		av_dict_set(&o, "x264-params",
			    ("keyint=" + std::to_string(c->gop_size) + ":min-keyint=" + std::to_string(c->gop_size) +
			     ":scenecut=0:bframes=0:nal-hrd=cbr:force-cfr=1:colorprim=bt709:transfer=bt709:colormatrix=bt709")
				    .c_str(),
			    0);
		break;
	}
	const int r = avcodec_open2(c, codec, &o);
	av_dict_free(&o);
	if (r < 0) {
		error = e.codec + ": " + AvError(r);
		avcodec_free_context(&c);
		return nullptr;
	}
	return c;
}

struct FormatCloser {
	void operator()(AVFormatContext *f) const
	{
		if (f)
			avformat_close_input(&f);
	}
};

/* the selection of source frames for constant-rate ticks: tick n shows the last frame at or before
 * its time (with a tolerance of under half a frame) */
struct Ticker {
	double start = 0.0, step = 0.0, tol = 0.0;
	double Time(int64_t n) const { return start + n * step; }
};

} // namespace

/* ---- graphics cards ---- */

std::vector<Gpu> Gpus()
{
	std::vector<Gpu> list;
#ifdef _WIN32
	HMODULE dxgi = LoadLibraryW(L"dxgi.dll");
	if (!dxgi)
		return list;
	using CreateFactory1 = HRESULT(WINAPI *)(REFIID, void **);
	auto create = reinterpret_cast<CreateFactory1>(GetProcAddress(dxgi, "CreateDXGIFactory1"));
	IDXGIFactory1 *factory = nullptr;
	if (create && SUCCEEDED(create(__uuidof(IDXGIFactory1), reinterpret_cast<void **>(&factory))) && factory) {
		for (UINT i = 0;; i++) {
			IDXGIAdapter1 *a = nullptr;
			if (factory->EnumAdapters1(i, &a) == DXGI_ERROR_NOT_FOUND || !a)
				break;
			DXGI_ADAPTER_DESC1 d = {};
			if (SUCCEEDED(a->GetDesc1(&d)) && !(d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) && d.VendorId != 0x1414) {
				Gpu g;
				g.index = (int)i;
				const int n = WideCharToMultiByte(CP_UTF8, 0, d.Description, -1, nullptr, 0, nullptr, nullptr);
				if (n > 1) {
					g.name.resize((size_t)n - 1);
					WideCharToMultiByte(CP_UTF8, 0, d.Description, -1, g.name.data(), n, nullptr, nullptr);
				}
				g.vendor = d.VendorId;
				list.push_back(g);
			}
			a->Release();
		}
		factory->Release();
	}
	FreeLibrary(dxgi);
#endif
	return list;
}

std::vector<EncoderChoice> Candidates(const Settings &s)
{
	const EncoderChoice nv{Family::Nvenc, "h264_nvenc", "NVIDIA NVENC"};
	const EncoderChoice amf{Family::Amf, "h264_amf", "AMD AMF"};
	const EncoderChoice qsv{Family::Qsv, "h264_mf", "Intel Quick Sync"};
	const EncoderChoice x264{Family::X264, "libx264", "x264"};
	std::vector<EncoderChoice> order;
	auto add = [&](const EncoderChoice &e) {
		for (const auto &o : order)
			if (o.family == e.family)
				return;
		if (avcodec_find_encoder_by_name(e.codec.c_str()))
			order.push_back(e);
	};
	switch (s.family) {
	case Family::Nvenc:
		add(nv);
		break;
	case Family::Amf:
		add(amf);
		break;
	case Family::Qsv:
		add(qsv);
		break;
	case Family::X264:
		break;
	case Family::Auto: {
		/* the chosen card's own encoder first */
		unsigned vendor = 0;
		for (const Gpu &g : Gpus())
			if (s.gpu.empty() ? vendor == 0 : g.name == s.gpu)
				vendor = g.vendor;
		if (vendor == 0x10DE)
			add(nv);
		else if (vendor == 0x1002)
			add(amf);
		else if (vendor == 0x8086)
			add(qsv);
		add(nv);
		add(amf);
		add(qsv);
		break;
	}
	}
	add(x264); /* always the last resort */
	return order;
}

std::string WorkingEncoderTitle(const Settings &s)
{
	for (const EncoderChoice &e : Candidates(s)) {
		std::string err;
		if (AVCodecContext *c = OpenVideoEncoder(e, s, 640, 360, AVRational{50, 1}, true, err)) {
			avcodec_free_context(&c);
			return e.title;
		}
	}
	return std::string();
}

void OutputRate(const MediaInfo &m, const Settings &s, int &num, int &den)
{
	if (s.fpsNum > 0 && s.fpsDen > 0) {
		num = s.fpsNum;
		den = s.fpsDen;
		return;
	}
	num = m.fpsNum > 0 ? m.fpsNum : 25;
	den = m.fpsNum > 0 ? m.fpsDen : 1;
	const double f = (double)num / den;
	static const int standard[][2] = {{24000, 1001}, {24, 1}, {25, 1}, {30000, 1001}, {30, 1}, {48, 1},
					  {50, 1},       {60000, 1001}, {60, 1}, {100, 1}, {120000, 1001}, {120, 1}};
	for (const auto &r : standard)
		if (std::fabs(f - (double)r[0] / r[1]) <= f * 0.005) {
			num = r[0];
			den = r[1];
			return;
		}
	if (f > 120.0 || f < 10.0) { /* a container clock, not a frame rate */
		num = 25;
		den = 1;
	}
}

void OutputSize(const MediaInfo &m, const Settings &s, int &w, int &h)
{
	if (s.width > 0 && s.height > 0) {
		w = s.width & ~1;
		h = s.height & ~1;
		return;
	}
	const double sar = m.sarDen > 0 ? (double)m.sarNum / m.sarDen : 1.0;
	w = (int)std::lround(m.width * (sar > 0 ? sar : 1.0)) & ~1;
	h = m.height & ~1;
	w = std::max(w, 16);
	h = std::max(h, 16);
}

/* ---- loudness (ITU-R BS.1770-4 at 48 kHz) ---- */

LoudnessMeter::LoudnessMeter()
{
	for (int c = 0; c < 2; c++) {
		shelf_[c] = {1.53512485958697, -2.69169618940638, 1.19839281085285, -1.69065929318241, 0.73248077421585};
		hp_[c] = {1.0, -2.0, 1.0, -1.99004745483398, 0.99007225036621};
	}
}

void LoudnessMeter::Add(const float *l, const float *r, size_t n)
{
	const size_t step = kRate / 10; /* 100 ms */
	for (size_t i = 0; i < n; i++) {
		peak_ = std::max(peak_, std::max(std::fabs(l[i]), std::fabs(r[i])));
		const double a = hp_[0].Run(shelf_[0].Run(l[i]));
		const double b = hp_[1].Run(shelf_[1].Run(r[i]));
		sum_ += a * a + b * b;
		if (++inStep_ == step) {
			steps_.push_back(sum_ / step);
			sum_ = 0.0;
			inStep_ = 0;
		}
	}
}

double LoudnessMeter::Integrated() const
{
	/* 400 ms blocks overlapping by 75 % = 4 steps of 100 ms */
	std::vector<double> blocks;
	for (size_t i = 3; i < steps_.size(); i++)
		blocks.push_back((steps_[i] + steps_[i - 1] + steps_[i - 2] + steps_[i - 3]) / 4.0);
	auto lufs = [](double ms) { return ms > 0 ? -0.691 + 10.0 * std::log10(ms) : -200.0; };
	double sum = 0.0;
	size_t n = 0;
	for (double b : blocks)
		if (lufs(b) > -70.0) {
			sum += b;
			n++;
		}
	if (!n)
		return -70.0;
	const double relative = lufs(sum / n) - 10.0;
	sum = 0.0;
	n = 0;
	for (double b : blocks)
		if (lufs(b) > -70.0 && lufs(b) > relative) {
			sum += b;
			n++;
		}
	return n ? lufs(sum / n) : -70.0;
}

/* ---- the job ---- */

namespace {

class Work {
public:
	Work(const Job &job, const Settings &s, const std::atomic<bool> *cancel, const ProgressFn &progress)
		: job_(job),
		  s_(s),
		  cancel_(cancel),
		  progress_(progress)
	{
	}
	~Work() { Free(); }

	Result Run()
	{
		const auto t0 = std::chrono::steady_clock::now();
		info_ = Probe(job_.input);
		if (!info_.ok)
			return Fail(info_.error);
		OutputRate(info_, s_, r_.fpsNum, r_.fpsDen);
		prores_ = OutputIsProRes(s_, info_);
		alpha_ = OutputKeepsAlpha(s_, info_);
		if (info_.alpha && !alpha_)
			r_.notes.push_back(s_.codec == VCodec::H264	? "the source's alpha is not kept: H.264 has none"
					   : !s_.keepAlpha		? "the source's alpha is not kept: alpha off"
									: "the source's alpha is not kept: this ProRes profile has none (4444 / 4444 XQ have)");
		OutputSize(info_, s_, r_.width, r_.height);
		const double rate = info_.Fps() > 0 ? info_.Fps() : 25.0;
		const int64_t in = std::max<int64_t>(0, job_.inFrame);
		inSec_ = in / rate;
		double endSec = job_.outFrame >= 0 ? (job_.outFrame + 1) / rate : info_.duration;
		if (info_.duration > 0)
			endSec = std::min(endSec, std::max(info_.duration, inSec_ + 1.0 / rate));
		if (endSec <= inSec_)
			return Fail("the out point is before the in point");
		const double outFps = (double)r_.fpsNum / r_.fpsDen;
		const bool sameRate = (int64_t)r_.fpsNum * info_.fpsDen == (int64_t)info_.fpsNum * r_.fpsDen;
		count_ = sameRate && job_.outFrame >= 0 ? job_.outFrame - in + 1 : (int64_t)std::llround((endSec - inSec_) * outFps);
		count_ = std::max<int64_t>(1, count_);
		openEnd_ = job_.outFrame < 0;

		/* 1. loudness: the range's sound measured first, one gain for the whole file */
		if (s_.loudness != 0 && info_.hasAudio) {
			LoudnessMeter meter;
			if (!MeasureLoudness(meter, endSec))
				return Fail(cancelled_ ? "cancelled" : "the sound could not be read for loudness");
			r_.loudnessIn = meter.Integrated();
			if (r_.loudnessIn > -69.0) {
				double gain = s_.loudness - r_.loudnessIn;
				const double peakDb = meter.Peak() > 0 ? 20.0 * std::log10(meter.Peak()) : -200.0;
				if (peakDb + gain > -1.0) { /* never louder than -1 dBFS sample peak: no clipping */
					gain = -1.0 - peakDb;
					r_.notes.push_back("loudness gain limited by the peak");
				}
				r_.gainDb = gain;
			} else {
				r_.notes.push_back("silence: no loudness gain");
			}
			share_ = 0.1;
		}
		gain_ = (float)std::pow(10.0, r_.gainDb / 20.0);

		/* 2. decode, filter, encode, write */
		if (!OpenInput(fmt_, true))
			return Fail(error_);
		if (!OpenOutput())
			return Fail(error_);
		if (!Pump())
			return cancelled_ ? Cancelled() : Fail(error_);
		if (!Finish())
			return Fail(error_);
		r_.ok = true;
		r_.segStart = inSec_;
		r_.segEnd = inSec_ + (double)r_.frames * r_.fpsDen / r_.fpsNum;
		(void)t0;
		return r_;
	}

private:
	/* ---- input ---- */
	bool OpenInput(std::unique_ptr<AVFormatContext, FormatCloser> &fmt, bool video)
	{
		AVFormatContext *f = nullptr;
		if (avformat_open_input(&f, job_.input.c_str(), nullptr, nullptr) < 0) {
			error_ = "the file does not open";
			return false;
		}
		fmt.reset(f);
		if (avformat_find_stream_info(f, nullptr) < 0) {
			error_ = "the file is not a video";
			return false;
		}
		vi_ = av_find_best_stream(f, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
		ai_ = av_find_best_stream(f, AVMEDIA_TYPE_AUDIO, -1, vi_, nullptr, 0);
		if (vi_ < 0) {
			error_ = "no video in the file";
			return false;
		}
		AVStream *vs = f->streams[vi_];
		vstart_ = vs->start_time != AV_NOPTS_VALUE ? vs->start_time * av_q2d(vs->time_base) : 0.0;
		for (unsigned i = 0; i < f->nb_streams; i++)
			f->streams[i]->discard = ((int)i == vi_ && video) || (int)i == ai_ ? AVDISCARD_DEFAULT : AVDISCARD_ALL;
		if (video && !OpenDecoder(vs, vdec_))
			return false;
		if (ai_ >= 0 && !OpenDecoder(f->streams[ai_], adec_)) {
			r_.notes.push_back("the sound could not be decoded: the file gets silence");
			f->streams[ai_]->discard = AVDISCARD_ALL;
			ai_ = -1;
		}
		if (ai_ >= 0) {
			AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
			AVChannelLayout inLayout = {};
			if (adec_->ch_layout.order == AV_CHANNEL_ORDER_UNSPEC)
				av_channel_layout_default(&inLayout, adec_->ch_layout.nb_channels);
			else
				av_channel_layout_copy(&inLayout, &adec_->ch_layout);
			swr_free(&swr_);
			const int e = swr_alloc_set_opts2(&swr_, &stereo, AV_SAMPLE_FMT_FLTP, kRate, &inLayout, adec_->sample_fmt,
							  adec_->sample_rate, 0, nullptr);
			av_channel_layout_uninit(&inLayout);
			if (e < 0 || swr_init(swr_) < 0) {
				error_ = "the sound cannot be resampled";
				return false;
			}
		}
		/* to a little before the in point (the decoder needs the key frame before it) */
		const double seekTo = inSec_ - 1.0;
		if (seekTo > 0.0) {
			const int64_t ts = (int64_t)((vstart_ + seekTo) * AV_TIME_BASE);
			if (av_seek_frame(f, -1, ts, AVSEEK_FLAG_BACKWARD) < 0)
				av_seek_frame(f, -1, (int64_t)(vstart_ * AV_TIME_BASE), AVSEEK_FLAG_BACKWARD);
		}
		return true;
	}

	bool OpenDecoder(AVStream *st, AVCodecContext *&ctx)
	{
		const AVCodec *codec = avcodec_find_decoder(st->codecpar->codec_id);
		if (!codec) {
			error_ = "no decoder for " + std::string(avcodec_get_name(st->codecpar->codec_id));
			return false;
		}
		avcodec_free_context(&ctx);
		ctx = avcodec_alloc_context3(codec);
		avcodec_parameters_to_context(ctx, st->codecpar);
		ctx->pkt_timebase = st->time_base;
		ctx->thread_count = ThreadsFor(s_);
		if (avcodec_open2(ctx, codec, nullptr) < 0) {
			error_ = "the decoder did not open";
			return false;
		}
		return true;
	}

	/* the sound of [in, end) through the meter (pass 1) */
	bool MeasureLoudness(LoudnessMeter &meter, double endSec)
	{
		std::unique_ptr<AVFormatContext, FormatCloser> fmt;
		if (!OpenInput(fmt, false) || ai_ < 0)
			return false;
		const int64_t total = (int64_t)std::llround((endSec - inSec_) * kRate);
		int64_t pos = INT64_MIN;
		int64_t done = 0;
		AVPacket *pkt = av_packet_alloc();
		AVFrame *f = av_frame_alloc();
		std::vector<float> l, r;
		auto take = [&](AVFrame *fr) {
			if (pos == INT64_MIN && fr->pts != AV_NOPTS_VALUE)
				pos = (int64_t)std::llround((fr->pts * av_q2d(fmt->streams[ai_]->time_base) - vstart_ - inSec_) * kRate);
			if (pos == INT64_MIN)
				pos = 0;
			const int max = swr_get_out_samples(swr_, fr->nb_samples) + 16;
			l.resize((size_t)max);
			r.resize((size_t)max);
			uint8_t *out[2] = {(uint8_t *)l.data(), (uint8_t *)r.data()};
			const int got = swr_convert(swr_, out, max, (const uint8_t **)fr->extended_data, fr->nb_samples);
			for (int i = 0; i < got; i++, pos++)
				if (pos >= 0 && pos < total) {
					meter.Add(&l[(size_t)i], &r[(size_t)i], 1);
					done++;
				}
		};
		while (pos < total && av_read_frame(fmt.get(), pkt) >= 0) {
			if (cancel_ && cancel_->load()) {
				cancelled_ = true;
				break;
			}
			if (pkt->stream_index == ai_ && avcodec_send_packet(adec_, pkt) >= 0)
				while (avcodec_receive_frame(adec_, f) >= 0)
					take(f);
			av_packet_unref(pkt);
			if (total > 0 && progress_ && (done & 0xFFFF) < 1200) {
				Progress p;
				p.fraction = 0.1 * std::clamp((double)done / total, 0.0, 1.0);
				p.total = count_;
				progress_(p);
			}
		}
		av_frame_free(&f);
		av_packet_free(&pkt);
		avcodec_free_context(&adec_);
		swr_free(&swr_);
		return !cancelled_;
	}

	/* ---- output ---- */
	bool OpenOutput()
	{
		part_ = job_.output + ".part";
		std::error_code ec;
		fs::create_directories(U8Path(job_.output).parent_path(), ec);
		/* the container by the finished file's extension (the part file's own ends in .part): MOV - the working
		 * file (H.264 + PCM 24 bit, opened by Resolve, Premiere and any editor), MP4, MKV */
		std::string ext = job_.output.substr(job_.output.find_last_of('.') == std::string::npos ? job_.output.size() : job_.output.find_last_of('.') + 1);
		for (char &c : ext)
			c = (char)((c >= 'A' && c <= 'Z') ? c - 'A' + 'a' : c);
		const char *format = ext == "mp4" && !prores_ ? "mp4" : ext == "mkv" ? "matroska" : "mov"; /* ProRes: never MP4 */
		if (avformat_alloc_output_context2(&out_, nullptr, format, part_.c_str()) < 0 || !out_) {
			error_ = std::string("the ") + format + " writer is not available";
			return false;
		}
		const bool globalHeader = out_->oformat->flags & AVFMT_GLOBALHEADER;
		const AVRational fps{r_.fpsNum, r_.fpsDen};
		std::string why;
		if (prores_ && !(venc_ = OpenProResEncoder(fps, globalHeader, why))) {
			r_.notes.push_back("ProRes is not available here (" + why + "): H.264 instead");
			prores_ = alpha_ = false;
		}
		for (const EncoderChoice &e : prores_ ? std::vector<EncoderChoice>() : Candidates(s_)) {
			venc_ = OpenVideoEncoder(e, s_, r_.width, r_.height, fps, globalHeader, why);
			if (venc_) {
				r_.encoder = e.title + " (" + e.codec + ")";
				if (s_.family != Family::Auto && e.family != s_.family)
					r_.notes.push_back("the chosen encoder did not open here: " + r_.encoder + " instead");
				break;
			}
			r_.notes.push_back("encoder not available here: " + why);
		}
		if (!venc_) {
			error_ = "no H.264 encoder opens (" + why + ")";
			return false;
		}
		vst_ = avformat_new_stream(out_, nullptr);
		avcodec_parameters_from_context(vst_->codecpar, venc_);
		vst_->time_base = venc_->time_base;
		vst_->avg_frame_rate = fps;
		vst_->r_frame_rate = fps;
		vst_->sample_aspect_ratio = AVRational{1, 1};

		if (ai_ >= 0) {
			const bool aac = s_.audio == AudioCodec::Aac320;
			const bool pcm16 = s_.audio == AudioCodec::Pcm16;
			const AVCodec *codec = avcodec_find_encoder(aac ? AV_CODEC_ID_AAC : pcm16 ? AV_CODEC_ID_PCM_S16LE : AV_CODEC_ID_PCM_S24LE);
			if (!codec) {
				error_ = "no sound encoder";
				return false;
			}
			aenc_ = avcodec_alloc_context3(codec);
			aenc_->sample_rate = kRate;
			AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
			av_channel_layout_copy(&aenc_->ch_layout, &stereo);
			aenc_->sample_fmt = aac ? AV_SAMPLE_FMT_FLTP : pcm16 ? AV_SAMPLE_FMT_S16 : AV_SAMPLE_FMT_S32;
			aenc_->bits_per_raw_sample = aac ? 0 : pcm16 ? 16 : 24;
			aenc_->time_base = AVRational{1, kRate};
			if (aac)
				aenc_->bit_rate = 320000;
			if (globalHeader)
				aenc_->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
			if (avcodec_open2(aenc_, codec, nullptr) < 0) {
				error_ = "the sound encoder did not open";
				return false;
			}
			ast_ = avformat_new_stream(out_, nullptr);
			avcodec_parameters_from_context(ast_->codecpar, aenc_);
			ast_->time_base = aenc_->time_base;
			/* PCM in blocks of 20 ms: every block starts on a whole millisecond (MKV's clock), so a seek finds
			 * its sound exactly; AAC has its own 1024 */
			frameSize_ = aenc_->frame_size > 0 ? aenc_->frame_size : kRate / 50;
		}
		av_dict_set(&out_->metadata, "encoder", "MyOBS Encoder", 0);
		if (avio_open(&out_->pb, part_.c_str(), AVIO_FLAG_WRITE) < 0) {
			error_ = "the file cannot be written: " + part_;
			return false;
		}
		ioOpen_ = true;
		if (avformat_write_header(out_, nullptr) < 0) {
			error_ = "the file header could not be written";
			return false;
		}
		const double outFps = (double)r_.fpsNum / r_.fpsDen;
		audioTotal_ = av_rescale(count_, (int64_t)r_.fpsDen * kRate, r_.fpsNum);
		ticker_.start = inSec_;
		ticker_.step = 1.0 / outFps;
		return true;
	}

	bool BuildFilter(const AVFrame *f)
	{
		AVStream *st = fmt_->streams[vi_];
		const AVRational sar = f->sample_aspect_ratio.num > 0 ? f->sample_aspect_ratio : AVRational{1, 1};
		const bool flagged = info_.interlaced || (f->flags & AV_FRAME_FLAG_INTERLACED);
		const bool deint = s_.deinterlace == Deinterlace::Always || (s_.deinterlace == Deinterlace::Auto && flagged);
		const double rate = info_.Fps() > 0 ? info_.Fps() : 25.0;
		const double outFps = (double)r_.fpsNum / r_.fpsDen;
		const bool fields = deint && outFps > rate * 1.9; /* 25i -> 50p: a frame of every field */
		const double inFps = fields ? rate * 2.0 : rate;
		ticker_.tol = 0.45 / std::max(inFps, outFps);
		srcStep_ = 1.0 / inFps;
		r_.deinterlaced = deint;

		std::string chain;
		if (deint)
			chain += std::string("bwdif=mode=") + (fields ? "send_field" : "send_frame") + ":parity=auto:deint=" +
				 (s_.deinterlace == Deinterlace::Always ? "all" : "interlaced") + ",";
		/* the picture into the frame keeping its proportions (display aspect), bands where it differs */
		const double dispW = f->width * av_q2d(sar), dispH = f->height;
		int sw = r_.width, sh = r_.height;
		if (std::fabs(dispW / dispH - (double)r_.width / r_.height) > 0.01) {
			if (dispW / dispH > (double)r_.width / r_.height)
				sh = (int)std::lround(r_.width * dispH / dispW) & ~1;
			else
				sw = (int)std::lround(r_.height * dispW / dispH) & ~1;
		}
		const char *inMatrix = "bt709";
		switch (f->colorspace) {
		case AVCOL_SPC_BT470BG:
		case AVCOL_SPC_SMPTE170M:
			inMatrix = "bt601";
			break;
		case AVCOL_SPC_SMPTE240M:
			inMatrix = "smpte240m";
			break;
		case AVCOL_SPC_BT2020_NCL:
		case AVCOL_SPC_BT2020_CL:
			inMatrix = "bt2020";
			break;
		case AVCOL_SPC_BT709:
			break;
		default:
			inMatrix = f->height >= 720 ? "bt709" : "bt601"; /* unspecified: by size, as players do */
		}
		const char *inRange = f->color_range == AVCOL_RANGE_JPEG ? "pc" : "tv";
		const AVPixFmtDescriptor *pd = av_pix_fmt_desc_get((AVPixelFormat)f->format);
		if (pd && (pd->flags & AV_PIX_FMT_FLAG_RGB))
			inRange = "pc";
		chain += "scale=" + std::to_string(sw) + ":" + std::to_string(sh) + ":flags=bicubic:in_color_matrix=" + inMatrix +
			 ":in_range=" + inRange + ":out_color_matrix=bt709:out_range=tv";
		if (sw != r_.width || sh != r_.height)
			chain += ",pad=" + std::to_string(r_.width) + ":" + std::to_string(r_.height) + ":" + std::to_string((r_.width - sw) / 2) +
				 ":" + std::to_string((r_.height - sh) / 2) + ":black";
		if (alpha_) /* bands of a different shape: transparent, not black */
			for (const char *b : {":black", ":color=black"})
				if (const size_t at = chain.rfind(b); at != std::string::npos && chain.find(",pad=") != std::string::npos) {
					chain.replace(at, std::strlen(b), ":color=black@0");
					break;
				}
		const char *pix = av_get_pix_fmt_name(venc_->pix_fmt);
		chain += std::string(",format=") + pix + ",setsar=1";

		graph_ = avfilter_graph_alloc();
		char args[512];
		std::snprintf(args, sizeof(args), "video_size=%dx%d:pix_fmt=%d:time_base=%d/%d:pixel_aspect=%d/%d", f->width, f->height,
			      f->format, st->time_base.num, st->time_base.den, sar.num, sar.den);
		if (avfilter_graph_create_filter(&src_, avfilter_get_by_name("buffer"), "in", args, nullptr, graph_) < 0 ||
		    avfilter_graph_create_filter(&sink_, avfilter_get_by_name("buffersink"), "out", nullptr, nullptr, graph_) < 0) {
			error_ = "the picture filters are not available";
			return false;
		}
		AVFilterInOut *outputs = avfilter_inout_alloc();
		AVFilterInOut *inputs = avfilter_inout_alloc();
		outputs->name = av_strdup("in");
		outputs->filter_ctx = src_;
		outputs->pad_idx = 0;
		outputs->next = nullptr;
		inputs->name = av_strdup("out");
		inputs->filter_ctx = sink_;
		inputs->pad_idx = 0;
		inputs->next = nullptr;
		const int e = avfilter_graph_parse_ptr(graph_, chain.c_str(), &inputs, &outputs, nullptr);
		avfilter_inout_free(&inputs);
		avfilter_inout_free(&outputs);
		if (e < 0 || avfilter_graph_config(graph_, nullptr) < 0) {
			error_ = "the picture filters could not be set up (" + chain + ")";
			return false;
		}
		filterDesc_ = chain;
		return true;
	}

	/* ---- the loop ---- */
	bool Pump()
	{
		AVPacket *pkt = av_packet_alloc();
		AVFrame *f = av_frame_alloc();
		bool ok = true;
		started_ = std::chrono::steady_clock::now();
		while (ok && !(videoDone_ && AudioDone())) {
			if (cancel_ && cancel_->load()) {
				cancelled_ = true;
				ok = false;
				break;
			}
			const int rd = av_read_frame(fmt_.get(), pkt);
			if (rd < 0)
				break; /* the end of the file */
			if (pkt->stream_index == vi_ && !videoDone_) {
				if (avcodec_send_packet(vdec_, pkt) >= 0)
					while (ok && avcodec_receive_frame(vdec_, f) >= 0)
						ok = VideoFrame(f);
			} else if (pkt->stream_index == ai_ && !AudioDone()) {
				if (avcodec_send_packet(adec_, pkt) >= 0)
					while (ok && avcodec_receive_frame(adec_, f) >= 0)
						ok = AudioFrame(f);
			}
			av_packet_unref(pkt);
		}
		/* the end: what the decoders and filters still hold */
		if (ok && !videoDone_) {
			avcodec_send_packet(vdec_, nullptr);
			while (ok && avcodec_receive_frame(vdec_, f) >= 0)
				ok = VideoFrame(f);
			if (ok && src_) {
				if (av_buffersrc_add_frame_flags(src_, nullptr, 0) >= 0)
					ok = DrainFilter();
			}
			if (ok)
				ok = VideoEnd();
		}
		if (ok && ai_ >= 0 && !AudioDone()) {
			avcodec_send_packet(adec_, nullptr);
			while (ok && avcodec_receive_frame(adec_, f) >= 0)
				ok = AudioFrame(f);
		}
		av_frame_free(&f);
		av_packet_free(&pkt);
		return ok && !cancelled_;
	}

	bool VideoFrame(AVFrame *f)
	{
		if (!graph_ && !BuildFilter(f))
			return false;
		if (f->pts == AV_NOPTS_VALUE)
			f->pts = f->best_effort_timestamp;
		if (av_buffersrc_add_frame_flags(src_, f, AV_BUFFERSRC_FLAG_KEEP_REF) < 0) {
			error_ = "the picture filter refused a frame";
			return false;
		}
		return DrainFilter();
	}

	bool DrainFilter()
	{
		AVFrame *g = av_frame_alloc();
		bool ok = true;
		while (ok && !videoDone_ && av_buffersink_get_frame(sink_, g) >= 0) {
			const AVRational tb = av_buffersink_get_time_base(sink_);
			const double t = g->pts != AV_NOPTS_VALUE ? g->pts * av_q2d(tb) - vstart_ : lastT_ + ticker_.step;
			ok = Offer(g, t);
			av_frame_unref(g);
		}
		av_frame_free(&g);
		return ok;
	}

	/* a filtered frame at source time t: the ticks before it get the frame before it */
	bool Offer(AVFrame *g, double t)
	{
		while (!videoDone_ && cur_ && t > ticker_.Time(tick_) + ticker_.tol) {
			if (!EmitTick())
				return false;
		}
		if (videoDone_)
			return true;
		if (!cur_)
			cur_ = av_frame_alloc();
		else
			av_frame_unref(cur_);
		av_frame_ref(cur_, g);
		curT_ = t;
		lastT_ = t;
		return true;
	}

	/* the end of the source: an open end stops after the last frame's time; a set out point is filled */
	bool VideoEnd()
	{
		if (!cur_) {
			error_ = "no picture in the range";
			return false;
		}
		while (!videoDone_) {
			/* an open end: the file ends where its last frame ends */
			if (openEnd_ && ticker_.Time(tick_) >= curT_ + srcStep_ - ticker_.tol) {
				count_ = tick_; /* the file is shorter than its header said */
				audioTotal_ = av_rescale(count_, (int64_t)r_.fpsDen * kRate, r_.fpsNum);
				videoDone_ = true;
				return FlushVideo();
			}
			if (!EmitTick())
				return false;
		}
		return true;
	}

	bool EmitTick()
	{
		AVFrame *e = av_frame_clone(cur_);
		e->pts = tick_;
		e->pict_type = AV_PICTURE_TYPE_NONE;
		e->flags &= ~(AV_FRAME_FLAG_INTERLACED | AV_FRAME_FLAG_TOP_FIELD_FIRST | AV_FRAME_FLAG_KEY);
		e->color_range = AVCOL_RANGE_MPEG;
		e->colorspace = AVCOL_SPC_BT709;
		e->color_primaries = AVCOL_PRI_BT709;
		e->color_trc = AVCOL_TRC_BT709;
		e->sample_aspect_ratio = AVRational{1, 1};
		e->duration = 1;
		const int sent = avcodec_send_frame(venc_, e);
		av_frame_free(&e);
		if (sent < 0) {
			error_ = "the encoder refused a frame: " + AvError(sent);
			return false;
		}
		tick_++;
		if (!WritePackets(venc_, vst_))
			return false;
		if (tick_ >= count_) {
			videoDone_ = true;
			if (!FlushVideo())
				return false;
		}
		Report();
		return true;
	}

	bool FlushVideo()
	{
		avcodec_send_frame(venc_, nullptr);
		return WritePackets(venc_, vst_);
	}

	bool WritePackets(AVCodecContext *c, AVStream *st)
	{
		AVPacket *p = av_packet_alloc();
		bool ok = true;
		int e;
		while ((e = avcodec_receive_packet(c, p)) >= 0) {
			if (c == venc_)
				r_.frames++;
			av_packet_rescale_ts(p, c->time_base, st->time_base);
			p->stream_index = st->index;
			if (av_interleaved_write_frame(out_, p) < 0) {
				error_ = "writing the file failed (disk full?)";
				ok = false;
				break;
			}
		}
		av_packet_free(&p);
		return ok;
	}

	/* ---- sound ---- */
	bool AudioDone() const { return ai_ < 0 || audioWritten_ >= audioTotal_; }

	bool AudioFrame(AVFrame *fr)
	{
		if (apos_ == INT64_MIN) {
			const double t = fr->pts != AV_NOPTS_VALUE ? fr->pts * av_q2d(fmt_->streams[ai_]->time_base) - vstart_ : inSec_;
			apos_ = (int64_t)std::llround((t - inSec_) * kRate);
		}
		const int max = swr_get_out_samples(swr_, fr->nb_samples) + 16;
		tmpL_.resize((size_t)max);
		tmpR_.resize((size_t)max);
		uint8_t *out[2] = {(uint8_t *)tmpL_.data(), (uint8_t *)tmpR_.data()};
		const int got = swr_convert(swr_, out, max, (const uint8_t **)fr->extended_data, fr->nb_samples);
		for (int i = 0; i < got; i++, apos_++) {
			if (apos_ < audioQueued_)
				continue; /* before the in point (or already there) */
			while (audioQueued_ < apos_ && audioQueued_ < audioTotal_) { /* a gap: silence */
				qL_.push_back(0.0f);
				qR_.push_back(0.0f);
				audioQueued_++;
			}
			if (audioQueued_ >= audioTotal_)
				break;
			qL_.push_back(tmpL_[(size_t)i] * gain_);
			qR_.push_back(tmpR_[(size_t)i] * gain_);
			audioQueued_++;
		}
		return WriteAudio(false);
	}

	bool WriteAudio(bool end)
	{
		if (!aenc_)
			return true;
		if (end)
			while (audioQueued_ < audioTotal_) {
				qL_.push_back(0.0f);
				qR_.push_back(0.0f);
				audioQueued_++;
			}
		size_t at = 0;
		while (qL_.size() - at >= (size_t)frameSize_ || (end && at < qL_.size())) {
			const int n = (int)std::min<size_t>((size_t)frameSize_, qL_.size() - at);
			AVFrame *a = av_frame_alloc();
			a->nb_samples = n;
			a->format = aenc_->sample_fmt;
			av_channel_layout_copy(&a->ch_layout, &aenc_->ch_layout);
			a->sample_rate = kRate;
			if (av_frame_get_buffer(a, 0) < 0) {
				av_frame_free(&a);
				error_ = "out of memory";
				return false;
			}
			if (aenc_->sample_fmt == AV_SAMPLE_FMT_FLTP) {
				std::memcpy(a->data[0], &qL_[at], sizeof(float) * (size_t)n);
				std::memcpy(a->data[1], &qR_[at], sizeof(float) * (size_t)n);
			} else if (aenc_->sample_fmt == AV_SAMPLE_FMT_S16) { /* S16 interleaved */
				int16_t *d = (int16_t *)a->data[0];
				for (int i = 0; i < n; i++) {
					auto q = [](float v) {
						v = std::clamp(v, -1.0f, 1.0f);
						return (int16_t)std::lrint(v * 32767.0f);
					};
					d[2 * i] = q(qL_[at + (size_t)i]);
					d[2 * i + 1] = q(qR_[at + (size_t)i]);
				}
			} else { /* S32 interleaved: 24 bit in the high bytes */
				int32_t *d = (int32_t *)a->data[0];
				for (int i = 0; i < n; i++) {
					auto q = [](float v) {
						v = std::clamp(v, -1.0f, 1.0f);
						const int32_t s24 = (int32_t)std::lrint(v * 8388607.0f);
						return (int32_t)((uint32_t)s24 << 8);
					};
					d[2 * i] = q(qL_[at + (size_t)i]);
					d[2 * i + 1] = q(qR_[at + (size_t)i]);
				}
			}
			a->pts = audioWritten_;
			const int sent = avcodec_send_frame(aenc_, a);
			av_frame_free(&a);
			if (sent < 0) {
				error_ = "the sound encoder refused a frame";
				return false;
			}
			audioWritten_ += n;
			at += (size_t)n;
			if (!WritePackets(aenc_, ast_))
				return false;
		}
		qL_.erase(qL_.begin(), qL_.begin() + (ptrdiff_t)at);
		qR_.erase(qR_.begin(), qR_.begin() + (ptrdiff_t)at);
		return true;
	}

	bool Finish()
	{
		if (aenc_) {
			if (!WriteAudio(true))
				return false;
			avcodec_send_frame(aenc_, nullptr);
			if (!WritePackets(aenc_, ast_))
				return false;
		}
		r_.audioSamples = audioWritten_;
		if (av_write_trailer(out_) < 0) {
			error_ = "the file could not be finished";
			return false;
		}
		avio_closep(&out_->pb);
		ioOpen_ = false;
		std::error_code ec;
		fs::remove(U8Path(job_.output), ec);
		fs::rename(U8Path(part_), U8Path(job_.output), ec);
		if (ec) {
			error_ = "the finished file could not be renamed: " + ec.message();
			return false;
		}
		part_.clear();
		return true;
	}

	void Report()
	{
		if (!progress_)
			return;
		const auto now = std::chrono::steady_clock::now();
		if (now - lastReport_ < std::chrono::milliseconds(100) && tick_ < count_)
			return;
		lastReport_ = now;
		Progress p;
		p.frames = tick_;
		p.total = count_;
		p.fraction = share_ + (1.0 - share_) * std::clamp((double)tick_ / std::max<int64_t>(1, count_), 0.0, 1.0);
		const double sec = std::chrono::duration<double>(now - started_).count();
		p.fps = sec > 0.2 ? tick_ / sec : 0.0;
		progress_(p);
	}

	Result Fail(const std::string &why)
	{
		Free();
		r_.ok = false;
		r_.error = why;
		return r_;
	}

	Result Cancelled()
	{
		Free();
		r_.ok = false;
		r_.cancelled = true;
		r_.error = "cancelled";
		return r_;
	}

	void Free()
	{
		if (out_) {
			if (ioOpen_)
				avio_closep(&out_->pb);
			avformat_free_context(out_);
			out_ = nullptr;
		}
		if (!part_.empty()) { /* an unfinished file never stays */
			std::error_code ec;
			fs::remove(U8Path(part_), ec);
			part_.clear();
		}
		avfilter_graph_free(&graph_);
		av_frame_free(&cur_);
		avcodec_free_context(&venc_);
		avcodec_free_context(&aenc_);
		avcodec_free_context(&vdec_);
		avcodec_free_context(&adec_);
		swr_free(&swr_);
		fmt_.reset();
	}

	Job job_;
	Settings s_;
	const std::atomic<bool> *cancel_;
	ProgressFn progress_;
	MediaInfo info_;
	Result r_;
	std::string error_;
	bool cancelled_ = false;
	double share_ = 0.0; /* of the progress taken by the loudness pass */
	float gain_ = 1.0f;

	std::unique_ptr<AVFormatContext, FormatCloser> fmt_;
	int vi_ = -1, ai_ = -1;
	double vstart_ = 0.0, inSec_ = 0.0;
	AVCodecContext *vdec_ = nullptr, *adec_ = nullptr, *venc_ = nullptr, *aenc_ = nullptr;
	bool prores_ = false; /* the output is ProRes */
	bool alpha_ = false;  /* and keeps the source's alpha (4444 / XQ) */

	/* ProRes of the chosen profile (Auto: 4444 for a file with alpha), every frame a key frame; a quality level
	 * sets its quantiser, «own bit rate» leaves the profile's own rate */
	AVCodecContext *OpenProResEncoder(AVRational fps, bool globalHeader, std::string &why)
	{
		const int profile = s_.codec == VCodec::ProRes ? std::clamp(s_.prores, 0, kProResProfiles - 1) : 4;
		const AVCodec *codec = avcodec_find_encoder_by_name("prores_ks");
		if (!codec) {
			why = "prores_ks is not in this FFmpeg";
			return nullptr;
		}
		AVCodecContext *c = avcodec_alloc_context3(codec);
		c->width = r_.width;
		c->height = r_.height;
		c->pix_fmt = profile < 4 ? AV_PIX_FMT_YUV422P10LE : alpha_ ? AV_PIX_FMT_YUVA444P10LE : AV_PIX_FMT_YUV444P10LE;
		c->time_base = AVRational{fps.den, fps.num};
		c->framerate = fps;
		c->sample_aspect_ratio = AVRational{1, 1};
		c->color_range = AVCOL_RANGE_MPEG;
		c->colorspace = AVCOL_SPC_BT709;
		c->color_primaries = AVCOL_PRI_BT709;
		c->color_trc = AVCOL_TRC_BT709;
		c->field_order = AV_FIELD_PROGRESSIVE;
		c->thread_count = ThreadsFor(s_);
		if (s_.quality >= 0) {
			c->flags |= AV_CODEC_FLAG_QSCALE;
			c->global_quality = FF_QP2LAMBDA * AlphaQuant(s_.quality);
		}
		if (globalHeader)
			c->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
		AVDictionary *o = nullptr;
		av_dict_set(&o, "profile", ProResProfileOption(profile), 0);
		av_dict_set(&o, "alpha_bits", alpha_ ? "16" : "0", 0);
		av_dict_set(&o, "vendor", "apl0", 0);
		const int r = avcodec_open2(c, codec, &o);
		av_dict_free(&o);
		if (r < 0) {
			char e[128] = {};
			av_strerror(r, e, sizeof(e));
			why = std::string("prores_ks: ") + e;
			avcodec_free_context(&c);
			return nullptr;
		}
		r_.encoder = std::string("ProRes ") + ProResProfileName(profile) + (alpha_ ? " + alpha" : "") + " (prores_ks)";
		if (alpha_)
			r_.notes.push_back("the source has alpha: ProRes keeps it");
		return c;
	}
	SwrContext *swr_ = nullptr;
	AVFilterGraph *graph_ = nullptr;
	AVFilterContext *src_ = nullptr, *sink_ = nullptr;
	std::string filterDesc_;
	AVFormatContext *out_ = nullptr;
	bool ioOpen_ = false;
	AVStream *vst_ = nullptr, *ast_ = nullptr;
	std::string part_;

	Ticker ticker_;
	int64_t count_ = 0, tick_ = 0;
	bool openEnd_ = false, videoDone_ = false;
	AVFrame *cur_ = nullptr;
	double curT_ = 0.0, lastT_ = 0.0, srcStep_ = 0.04;

	int frameSize_ = 1024;
	int64_t apos_ = INT64_MIN, audioQueued_ = 0, audioWritten_ = 0, audioTotal_ = 0;
	std::vector<float> qL_, qR_, tmpL_, tmpR_;

	std::chrono::steady_clock::time_point started_, lastReport_;
};

} // namespace

Result Transcode(const Job &job, const Settings &s, const std::atomic<bool> *cancel, const ProgressFn &progress)
{
	Work w(job, s, cancel, progress);
	return w.Run();
}

} // namespace myobs::enc
