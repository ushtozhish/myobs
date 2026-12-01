#include "stinger.hpp"

#include <util/platform.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/dict.h>
#include <libavutil/imgutils.h>
#include <libavutil/opt.h>
#include <libavutil/pixdesc.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
}

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>

namespace myobs {
namespace {

std::string Lower(std::string s)
{
	for (char &c : s)
		c = (char)std::tolower((unsigned char)c);
	return s;
}

/* name_00012.png -> name_%05d.png, start 12; false if the name has no number */
bool PngPattern(const std::string &path, std::string &pattern, int &start)
{
	const size_t slash = path.find_last_of("/\\");
	const size_t dot = path.find_last_of('.');
	if (dot == std::string::npos || (slash != std::string::npos && dot < slash))
		return false;
	size_t end = dot, begin = dot;
	while (begin > (slash == std::string::npos ? 0 : slash + 1) && std::isdigit((unsigned char)path[begin - 1]))
		begin--;
	if (begin == end)
		return false;
	start = std::atoi(path.substr(begin, end - begin).c_str());
	std::string p;
	for (size_t i = 0; i < begin; i++) /* a literal % in the folder or the name */
		p += path[i] == '%' ? std::string("%%") : std::string(1, path[i]);
	pattern = p + "%0" + std::to_string(end - begin) + "d" + path.substr(dot);
	return true;
}

struct Closer {
	AVFormatContext *fmt = nullptr;
	AVCodecContext *video = nullptr;
	AVCodecContext *audio = nullptr;
	SwsContext *sws = nullptr;
	SwrContext *swr = nullptr;
	AVFrame *frame = nullptr;
	AVPacket *pkt = nullptr;
	~Closer()
	{
		av_packet_free(&pkt);
		av_frame_free(&frame);
		swr_free(&swr);
		sws_freeContext(sws);
		avcodec_free_context(&audio);
		avcodec_free_context(&video);
		avformat_close_input(&fmt);
	}
};

std::string AvError(int e)
{
	char buf[AV_ERROR_MAX_STRING_SIZE] = {};
	av_strerror(e, buf, sizeof(buf));
	return buf;
}

} // namespace

std::shared_ptr<const StingerClip> LoadStinger(const std::string &path, uint32_t canvasW, uint32_t canvasH,
					       uint32_t sampleRate, double pngFps, std::string *error)
{
	auto fail = [error](const std::string &e) -> std::shared_ptr<const StingerClip> {
		if (error)
			*error = e;
		blog(LOG_WARNING, "[MyOBS] stinger: %s", e.c_str());
		return nullptr;
	};
	if (path.empty())
		return fail("no file");
	Closer c;
	AVDictionary *opts = nullptr;
	const AVInputFormat *in = nullptr;
	std::string open = path;
	std::string pattern;
	int start = 0;
	if (Lower(path).size() > 4 && Lower(path).substr(path.size() - 4) == ".png" && PngPattern(path, pattern, start)) {
		in = av_find_input_format("image2");
		open = pattern;
		av_dict_set_int(&opts, "start_number", start, 0);
		char rate[32];
		std::snprintf(rate, sizeof(rate), "%.3f", pngFps > 0 ? pngFps : 30.0);
		av_dict_set(&opts, "framerate", rate, 0);
	}
	int r = avformat_open_input(&c.fmt, open.c_str(), in, &opts);
	av_dict_free(&opts);
	if (r < 0)
		return fail("cannot open " + path + ": " + AvError(r));
	if ((r = avformat_find_stream_info(c.fmt, nullptr)) < 0)
		return fail("no stream info: " + AvError(r));
	const int vi = av_find_best_stream(c.fmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
	if (vi < 0)
		return fail("no video in " + path);
	const int ai = av_find_best_stream(c.fmt, AVMEDIA_TYPE_AUDIO, -1, vi, nullptr, 0);
	AVStream *vs = c.fmt->streams[vi];

	/* WebM keeps the alpha of VP8 / VP9 in a side channel only libvpx decodes (as OBS does) */
	const AVCodec *vcodec = nullptr;
	const AVDictionaryEntry *alphaMode = av_dict_get(vs->metadata, "alpha_mode", nullptr, 0);
	if (alphaMode && std::strcmp(alphaMode->value, "1") == 0) {
		if (vs->codecpar->codec_id == AV_CODEC_ID_VP9)
			vcodec = avcodec_find_decoder_by_name("libvpx-vp9");
		else if (vs->codecpar->codec_id == AV_CODEC_ID_VP8)
			vcodec = avcodec_find_decoder_by_name("libvpx");
		if (!vcodec)
			blog(LOG_WARNING, "[MyOBS] stinger: no libvpx decoder, the alpha of %s is lost", path.c_str());
	}
	if (!vcodec)
		vcodec = avcodec_find_decoder(vs->codecpar->codec_id);
	if (!vcodec)
		return fail("no decoder for the video of " + path);
	c.video = avcodec_alloc_context3(vcodec);
	avcodec_parameters_to_context(c.video, vs->codecpar);
	c.video->thread_count = 0;
	if ((r = avcodec_open2(c.video, vcodec, nullptr)) < 0)
		return fail("video decoder: " + AvError(r));

	auto clip = std::make_shared<StingerClip>();
	clip->path = path;
	clip->sampleRate = sampleRate ? sampleRate : 48000;
	AVRational fr = vs->avg_frame_rate.num && vs->avg_frame_rate.den ? vs->avg_frame_rate : vs->r_frame_rate;
	clip->fps = fr.num && fr.den ? av_q2d(fr) : (pngFps > 0 ? pngFps : 30.0);
	if (clip->fps < 1.0 || clip->fps > 240.0)
		clip->fps = 30.0;
	const size_t maxFrames = (size_t)std::ceil(kMaxStingerSec * clip->fps);

	if (ai >= 0) {
		AVStream *as = c.fmt->streams[ai];
		const AVCodec *acodec = avcodec_find_decoder(as->codecpar->codec_id);
		if (acodec) {
			c.audio = avcodec_alloc_context3(acodec);
			avcodec_parameters_to_context(c.audio, as->codecpar);
			if (avcodec_open2(c.audio, acodec, nullptr) < 0)
				avcodec_free_context(&c.audio);
		}
	}

	c.frame = av_frame_alloc();
	c.pkt = av_packet_alloc();
	bool tooLong = false;
	auto takeVideo = [&](AVFrame *f) -> bool {
		if (clip->frames.size() >= maxFrames) {
			tooLong = true;
			return false;
		}
		if (!clip->width) {
			double scale = 1.0;
			if (canvasW && canvasH && ((uint32_t)f->width > canvasW || (uint32_t)f->height > canvasH))
				scale = std::min((double)canvasW / f->width, (double)canvasH / f->height);
			clip->width = std::max(2u, (uint32_t)std::lround(f->width * scale));
			clip->height = std::max(2u, (uint32_t)std::lround(f->height * scale));
			const AVPixFmtDescriptor *d = av_pix_fmt_desc_get((AVPixelFormat)f->format);
			clip->alpha = d && (d->flags & AV_PIX_FMT_FLAG_ALPHA);
		}
		c.sws = sws_getCachedContext(c.sws, f->width, f->height, (AVPixelFormat)f->format, (int)clip->width,
					     (int)clip->height, AV_PIX_FMT_RGBA, SWS_BICUBIC, nullptr, nullptr, nullptr);
		if (!c.sws)
			return false;
		std::vector<uint8_t> rgba((size_t)clip->width * clip->height * 4);
		uint8_t *dst[4] = {rgba.data(), nullptr, nullptr, nullptr};
		int stride[4] = {(int)clip->width * 4, 0, 0, 0};
		sws_scale(c.sws, f->data, f->linesize, 0, f->height, dst, stride);
		if (clip->alpha) /* premultiplied, as the program blends (ONE, INVSRCALPHA) */
			for (size_t i = 0; i < rgba.size(); i += 4) {
				const unsigned a = rgba[i + 3];
				if (a == 255)
					continue;
				rgba[i] = (uint8_t)((rgba[i] * a + 127) / 255);
				rgba[i + 1] = (uint8_t)((rgba[i + 1] * a + 127) / 255);
				rgba[i + 2] = (uint8_t)((rgba[i + 2] * a + 127) / 255);
			}
		clip->frames.push_back(std::move(rgba));
		return true;
	};
	auto takeAudio = [&](AVFrame *f) {
		if (!c.swr) {
			AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
			if (swr_alloc_set_opts2(&c.swr, &stereo, AV_SAMPLE_FMT_FLTP, (int)clip->sampleRate, &f->ch_layout,
						(AVSampleFormat)f->format, f->sample_rate, 0, nullptr) < 0 ||
			    swr_init(c.swr) < 0) {
				swr_free(&c.swr);
				return;
			}
		}
		const int outMax = swr_get_out_samples(c.swr, f->nb_samples);
		if (outMax <= 0)
			return;
		std::vector<float> l((size_t)outMax), rr((size_t)outMax);
		uint8_t *out[2] = {(uint8_t *)l.data(), (uint8_t *)rr.data()};
		const int n = swr_convert(c.swr, out, outMax, (const uint8_t **)f->extended_data, f->nb_samples);
		if (n > 0) {
			clip->audio[0].insert(clip->audio[0].end(), l.begin(), l.begin() + n);
			clip->audio[1].insert(clip->audio[1].end(), rr.begin(), rr.begin() + n);
		}
	};
	auto drain = [&](AVCodecContext *ctx, bool video) {
		while (avcodec_receive_frame(ctx, c.frame) >= 0) {
			if (video)
				takeVideo(c.frame);
			else
				takeAudio(c.frame);
			av_frame_unref(c.frame);
		}
	};
	while (!tooLong && av_read_frame(c.fmt, c.pkt) >= 0) {
		if (c.pkt->stream_index == vi) {
			if (avcodec_send_packet(c.video, c.pkt) >= 0)
				drain(c.video, true);
		} else if (c.audio && c.pkt->stream_index == ai) {
			if (avcodec_send_packet(c.audio, c.pkt) >= 0)
				drain(c.audio, false);
		}
		av_packet_unref(c.pkt);
	}
	avcodec_send_packet(c.video, nullptr);
	drain(c.video, true);
	if (c.audio) {
		avcodec_send_packet(c.audio, nullptr);
		drain(c.audio, false);
	}
	if (clip->frames.empty())
		return fail("no frames decoded from " + path);
	if (tooLong)
		blog(LOG_WARNING, "[MyOBS] stinger %s is longer than %.0f s: cut to that", path.c_str(), kMaxStingerSec);
	/* the sound never runs past the picture */
	const size_t maxSamples = (size_t)std::llround(clip->frames.size() * (double)clip->sampleRate / clip->fps);
	for (auto &ch : clip->audio)
		if (ch.size() > maxSamples)
			ch.resize(maxSamples);
	blog(LOG_INFO, "[MyOBS] stinger %s: %zu frames %ux%u at %.3f fps%s, sound %.2f s", path.c_str(),
	     clip->frames.size(), clip->width, clip->height, clip->fps, clip->alpha ? ", alpha" : ", no alpha",
	     clip->audio[0].size() / (double)clip->sampleRate);
	return clip;
}

/* ---- sound ---- */

namespace {

struct SoundLink {
	std::mutex m;
	StingerSound *owner = nullptr;
};

void RegisterSound()
{
	static bool done = false;
	if (done)
		return;
	done = true;
	obs_source_info info = {};
	info.id = "myobs_stinger_audio";
	info.type = OBS_SOURCE_TYPE_INPUT;
	info.output_flags = OBS_SOURCE_AUDIO | OBS_SOURCE_CAP_DISABLED;
	info.get_name = [](void *) { return "MyOBS stinger"; };
	info.create = [](obs_data_t *, obs_source_t *) -> void * { return reinterpret_cast<void *>(1); };
	info.destroy = [](void *) {};
	obs_register_source(&info);

	obs_source_info sound = {};
	sound.id = "myobs_stinger_sound";
	sound.type = OBS_SOURCE_TYPE_INPUT;
	sound.output_flags = OBS_SOURCE_COMPOSITE | OBS_SOURCE_CAP_DISABLED;
	sound.get_name = [](void *) { return "MyOBS stinger sound"; };
	sound.create = [](obs_data_t *settings, obs_source_t *) -> void * {
		return reinterpret_cast<void *>((uintptr_t)obs_data_get_int(settings, "link"));
	};
	sound.destroy = [](void *data) { delete static_cast<SoundLink *>(data); };
	sound.audio_render = [](void *data, uint64_t *ts, obs_source_audio_mix *out, uint32_t mixers, size_t channels,
				size_t) {
		auto *link = static_cast<SoundLink *>(data);
		std::lock_guard<std::mutex> lock(link->m);
		return link->owner ? link->owner->Render(ts, out, mixers, channels) : false;
	};
	obs_register_source(&sound);
}

} // namespace

StingerSound::StingerSound()
{
	RegisterSound();
	source_ = obs_source_create_private("myobs_stinger_audio", "MyOBS stinger", nullptr);
	auto *link = new SoundLink{{}, this};
	obs_data_t *s = obs_data_create();
	obs_data_set_int(s, "link", (long long)(uintptr_t)link);
	sound_ = obs_source_create_private("myobs_stinger_sound", "MyOBS stinger sound", s);
	obs_data_release(s);
	if (!sound_)
		delete link;
	else
		link_ = link;
	if (source_ && sound_)
		proc_handler_add(obs_source_get_proc_handler(source_), "void get_sound_source(out ptr source)",
				 [](void *data, calldata_t *cd) {
					 calldata_set_ptr(cd, "source", static_cast<StingerSound *>(data)->sound_);
				 },
				 this);
}

StingerSound::~StingerSound()
{
	if (link_) { /* the audio thread may be in Render: unlink under the link's lock */
		auto *link = static_cast<SoundLink *>(link_);
		std::lock_guard<std::mutex> lock(link->m);
		link->owner = nullptr;
	}
	obs_source_release(sound_);
	obs_source_release(source_);
}

void StingerSound::Play(std::shared_ptr<const StingerClip> clip)
{
	std::lock_guard<std::mutex> lock(mutex_);
	clip_ = clip && !clip->audio[0].empty() ? std::move(clip) : nullptr;
	pos_ = 0;
	stopping_ = false;
}

void StingerSound::Stop()
{
	std::lock_guard<std::mutex> lock(mutex_);
	if (clip_)
		stopping_ = true;
}

bool StingerSound::Playing() const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return clip_ != nullptr;
}

bool StingerSound::Render(uint64_t *ts, obs_source_audio_mix *out, uint32_t mixers, size_t channels)
{
	constexpr size_t N = AUDIO_OUTPUT_FRAMES;
	constexpr size_t kEdge = 64;
	float l[N] = {}, r[N] = {};
	{
		std::lock_guard<std::mutex> lock(mutex_);
		if (!clip_)
			return false;
		const size_t total = clip_->audio[0].size();
		const size_t n = pos_ < total ? std::min(N, total - pos_) : 0;
		for (size_t i = 0; i < n; i++) {
			l[i] = clip_->audio[0][pos_ + i];
			r[i] = clip_->audio[1][pos_ + i];
		}
		if (pos_ == 0) /* no click at the start */
			for (size_t i = 0; i < kEdge && i < n; i++) {
				const float g = (float)(i + 1) / (float)kEdge;
				l[i] *= g;
				r[i] *= g;
			}
		pos_ += n;
		const bool end = pos_ >= total || stopping_;
		if (end && n) { /* fade out the last piece */
			const size_t len = std::min(n, kEdge);
			for (size_t i = 0; i < len; i++) {
				const float g = 1.0f - (float)(i + 1) / (float)len;
				l[n - len + i] *= g;
				r[n - len + i] *= g;
			}
		}
		if (end)
			clip_.reset();
		if (!n)
			return false;
	}
	for (size_t m = 0; m < MAX_AUDIO_MIXES; m++) {
		if (!(mixers & (1u << m)))
			continue;
		for (size_t ch = 0; ch < channels; ch++)
			if (float *d = out->output[m].data[ch])
				std::memcpy(d, ch == 0 ? l : r, sizeof(float) * N);
	}
	*ts = os_gettime_ns();
	return true;
}

} // namespace myobs
