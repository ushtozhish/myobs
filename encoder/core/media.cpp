#include "media.hpp"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/pixdesc.h>
}

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>

namespace myobs::enc {

namespace {

std::string FieldOrderName(AVFieldOrder f)
{
	switch (f) {
	case AV_FIELD_PROGRESSIVE:
		return "progressive";
	case AV_FIELD_TT:
		return "tt";
	case AV_FIELD_BB:
		return "bb";
	case AV_FIELD_TB:
		return "tb";
	case AV_FIELD_BT:
		return "bt";
	default:
		return "";
	}
}

} // namespace

MediaInfo Probe(const std::string &path)
{
	MediaInfo m;
	AVFormatContext *fmt = nullptr;
	if (avformat_open_input(&fmt, path.c_str(), nullptr, nullptr) < 0) {
		m.error = "the file does not open";
		return m;
	}
	if (avformat_find_stream_info(fmt, nullptr) < 0) {
		avformat_close_input(&fmt);
		m.error = "the file is not a video";
		return m;
	}
	m.container = fmt->iformat && fmt->iformat->name ? fmt->iformat->name : "";
	const int vi = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
	const int ai = av_find_best_stream(fmt, AVMEDIA_TYPE_AUDIO, -1, vi, nullptr, 0);
	if (vi < 0) {
		avformat_close_input(&fmt);
		m.error = "no video in the file";
		return m;
	}
	AVStream *st = fmt->streams[vi];
	const AVCodecParameters *par = st->codecpar;
	const AVCodecDescriptor *desc = avcodec_descriptor_get(par->codec_id);
	m.vcodec = desc ? desc->name : "unknown";
	if (const char *p = avcodec_profile_name(par->codec_id, par->profile))
		m.profile = p;
	const AVPixFmtDescriptor *pd = av_pix_fmt_desc_get((AVPixelFormat)par->format);
	m.pixfmt = pd ? pd->name : "";
	m.bitDepth = pd ? pd->comp[0].depth : 8;
	m.alpha = pd && (pd->flags & AV_PIX_FMT_FLAG_ALPHA);
	m.width = par->width;
	m.height = par->height;
	if (par->sample_aspect_ratio.num > 0 && par->sample_aspect_ratio.den > 0) {
		m.sarNum = par->sample_aspect_ratio.num;
		m.sarDen = par->sample_aspect_ratio.den;
	}
	const AVRational rate = av_guess_frame_rate(fmt, st, nullptr);
	m.fpsNum = rate.num > 0 ? rate.num : 25;
	m.fpsDen = rate.num > 0 ? rate.den : 1;
	m.fieldOrder = FieldOrderName(par->field_order);
	m.interlaced = par->field_order != AV_FIELD_PROGRESSIVE && par->field_order != AV_FIELD_UNKNOWN;
	if (const char *cs = av_color_space_name(par->color_space))
		m.colorSpace = par->color_space == AVCOL_SPC_UNSPECIFIED ? "" : cs;
	m.colorRange = par->color_range == AVCOL_RANGE_JPEG ? "pc" : par->color_range == AVCOL_RANGE_MPEG ? "tv" : "";
	m.bframes = par->video_delay > 0;
	if (st->duration > 0 && st->duration != AV_NOPTS_VALUE)
		m.duration = st->duration * av_q2d(st->time_base);
	else if (fmt->duration > 0)
		m.duration = fmt->duration / (double)AV_TIME_BASE;
	m.frames = (int64_t)std::llround(m.duration * m.Fps());
	if (ai >= 0) {
		const AVCodecParameters *ap = fmt->streams[ai]->codecpar;
		const AVCodecDescriptor *ad = avcodec_descriptor_get(ap->codec_id);
		m.hasAudio = true;
		m.acodec = ad ? ad->name : "unknown";
		m.sampleRate = ap->sample_rate;
		m.channels = ap->ch_layout.nb_channels;
	}

	/* packets of the first seconds: key frame distance, reordering (B-frames), frame durations (VFR) */
	AVPacket *pkt = av_packet_alloc();
	int64_t n = 0, lastKey = -1, gop = 0, maxPts = AV_NOPTS_VALUE;
	int keys = 0;
	std::vector<int64_t> pts;
	while (n < 400 && keys < 6 && av_read_frame(fmt, pkt) >= 0) {
		if (pkt->stream_index == vi) {
			if (pkt->flags & AV_PKT_FLAG_KEY) {
				if (lastKey >= 0)
					gop = std::max(gop, n - lastKey);
				lastKey = n;
				keys++;
			}
			if (pkt->pts != AV_NOPTS_VALUE) {
				if (maxPts != AV_NOPTS_VALUE && pkt->pts < maxPts)
					m.bframes = true; /* a frame shown before one already sent */
				maxPts = maxPts == AV_NOPTS_VALUE ? pkt->pts : std::max(maxPts, pkt->pts);
				pts.push_back(pkt->pts);
			}
			n++;
		}
		av_packet_unref(pkt);
	}
	av_packet_free(&pkt);
	m.gop = keys <= 1 ? (int)n : (int)gop;
	if (pts.size() >= 8) {
		std::sort(pts.begin(), pts.end());
		std::map<int64_t, int> durations;
		for (size_t i = 1; i < pts.size(); i++)
			durations[pts[i] - pts[i - 1]]++;
		/* containers with a millisecond clock (MKV) round 1001/30000 to 33 / 34: a jitter of one tick is CFR */
		int64_t lo = durations.begin()->first, hi = durations.rbegin()->first;
		const double frameTicks = rate.num > 0 ? 1.0 / (av_q2d(rate) * av_q2d(st->time_base)) : 0.0;
		m.vfr = frameTicks > 0 && (hi - lo) > std::max<double>(1.0, frameTicks * 0.1);
	}

	/* interlace flags of the first decoded frames (many files do not set the stream's field order) */
	if (const AVCodec *codec = avcodec_find_decoder(par->codec_id)) {
		AVCodecContext *dec = avcodec_alloc_context3(codec);
		if (dec && avcodec_parameters_to_context(dec, par) >= 0) {
			dec->thread_count = 1;
			if (avcodec_open2(dec, codec, nullptr) >= 0) {
				av_seek_frame(fmt, vi, st->start_time != AV_NOPTS_VALUE ? st->start_time : 0, AVSEEK_FLAG_BACKWARD);
				AVPacket *p = av_packet_alloc();
				AVFrame *f = av_frame_alloc();
				int decoded = 0, reads = 0;
				while (decoded < 3 && reads < 200 && av_read_frame(fmt, p) >= 0) {
					reads++;
					if (p->stream_index == vi && avcodec_send_packet(dec, p) >= 0)
						while (avcodec_receive_frame(dec, f) >= 0) {
							if (f->flags & AV_FRAME_FLAG_INTERLACED) {
								m.interlaced = true;
								if (m.fieldOrder.empty() || m.fieldOrder == "progressive")
									m.fieldOrder = (f->flags & AV_FRAME_FLAG_TOP_FIELD_FIRST) ? "tt" : "bb";
							}
							if (m.colorSpace.empty() && f->colorspace != AVCOL_SPC_UNSPECIFIED)
								if (const char *cs = av_color_space_name(f->colorspace))
									m.colorSpace = cs;
							decoded++;
						}
					av_packet_unref(p);
				}
				av_frame_free(&f);
				av_packet_free(&p);
			}
		}
		avcodec_free_context(&dec);
	}
	avformat_close_input(&fmt);
	m.ok = true;
	return m;
}

bool IsWorkingCodec(const MediaInfo &m, std::vector<std::string> *reasons)
{
	std::vector<std::string> r;
	if (!m.ok)
		r.push_back(m.error.empty() ? "not readable" : m.error);
	else if (m.alpha && m.vcodec == "prores") {
		/* the alpha working codec: ProRes 4444 (every frame a key frame); only interlace or a variable rate differ */
		if (m.interlaced)
			r.push_back("interlaced");
		if (m.vfr)
			r.push_back("variable frame rate");
	} else {
		if (m.vcodec != "h264")
			r.push_back("codec " + ShortCodecName(m.vcodec) + " (not H.264)");
		if (m.pixfmt != "yuv420p" && m.pixfmt != "yuvj420p" && m.pixfmt != "nv12")
			r.push_back("pixels " + m.pixfmt + " (not 4:2:0 8 bit)");
		if (m.gop <= 0 || m.gop > 10)
			r.push_back("key frame every " + std::to_string(m.gop) + " frames (not 10 or fewer)");
		if (m.bframes)
			r.push_back("B-frames");
		if (m.vfr)
			r.push_back("variable frame rate");
		if (m.interlaced)
			r.push_back("interlaced");
		if (m.hasAudio && m.acodec.rfind("pcm_", 0) != 0 && m.acodec != "aac")
			r.push_back("sound " + m.acodec + " (not PCM / AAC)");
	}
	const bool ok = r.empty();
	if (reasons)
		*reasons = std::move(r);
	return ok;
}

std::string ShortCodecName(const std::string &c)
{
	static const std::map<std::string, std::string> names = {
		{"h264", "H.264"},       {"hevc", "HEVC"},     {"prores", "ProRes"},   {"dnxhd", "DNxHD"},
		{"mpeg2video", "MPEG-2"}, {"mpeg4", "MPEG-4"}, {"av1", "AV1"},         {"vp9", "VP9"},
		{"vp8", "VP8"},          {"mjpeg", "MJPEG"},   {"cfhd", "CineForm"},   {"dvvideo", "DV"},
		{"hap", "HAP"},          {"qtrle", "QT RLE"},  {"rawvideo", "RAW"},    {"pcm_s16le", "PCM 16"},
		{"pcm_s24le", "PCM 24"}, {"pcm_s32le", "PCM 32"}, {"pcm_f32le", "PCM float"}, {"aac", "AAC"},
		{"mp3", "MP3"},          {"ac3", "AC-3"},      {"eac3", "E-AC-3"},     {"opus", "Opus"},
		{"flac", "FLAC"}};
	auto it = names.find(c);
	return it != names.end() ? it->second : c;
}

std::string VideoSummary(const MediaInfo &m)
{
	if (!m.ok)
		return std::string();
	char rate[32];
	const double fps = m.Fps();
	if (std::fabs(fps - std::round(fps)) < 0.005)
		std::snprintf(rate, sizeof(rate), "%d", (int)std::lround(fps));
	else
		std::snprintf(rate, sizeof(rate), "%.2f", fps);
	std::string s = ShortCodecName(m.vcodec);
	if (!m.profile.empty() && m.vcodec != "h264")
		s += " " + m.profile;
	s += " " + std::to_string(m.width) + "×" + std::to_string(m.height) + " " + rate + (m.interlaced ? "i" : "p");
	if (m.vfr)
		s += " VFR";
	if (m.pixfmt.find("422") != std::string::npos)
		s += " 4:2:2";
	else if (m.pixfmt.find("444") != std::string::npos)
		s += " 4:4:4";
	if (m.bitDepth > 8)
		s += " " + std::to_string(m.bitDepth) + " bit";
	if (m.vcodec == "h264")
		s += " GOP " + std::to_string(m.gop) + (m.bframes ? " B" : "");
	return s;
}

std::string AudioSummary(const MediaInfo &m)
{
	if (!m.ok || !m.hasAudio)
		return std::string();
	char khz[16];
	if (m.sampleRate % 1000 == 0)
		std::snprintf(khz, sizeof(khz), "%d", m.sampleRate / 1000);
	else
		std::snprintf(khz, sizeof(khz), "%.1f", m.sampleRate / 1000.0);
	return ShortCodecName(m.acodec) + " " + khz + " kHz " + std::to_string(m.channels) + " ch";
}

std::string Timecode(int64_t frame, double fps)
{
	if (frame < 0)
		frame = 0;
	const int64_t base = fps > 0 ? (int64_t)std::llround(fps) : 25;
	const int64_t ff = frame % base, total = frame / base;
	char buf[96];
	std::snprintf(buf, sizeof(buf), "%02lld:%02lld:%02lld:%02lld", (long long)(total / 3600), (long long)(total / 60 % 60),
		      (long long)(total % 60), (long long)ff);
	return buf;
}

} // namespace myobs::enc
