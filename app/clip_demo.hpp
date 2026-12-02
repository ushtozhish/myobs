/* The demo's own clip (--demo-screenshots): 6 s at 25 fps, 2.39:1 like the operator's films, a
 * key frame every 10 frames, the time written large on every frame - so the seek bar, the in / out
 * brackets and the play modes can be looked at on the CI screenshots. Encoded with libavcodec
 * (H.264 when the build has it, else MPEG-4 / MJPEG), no sound. */
#pragma once

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/opt.h>
}

#include <QFont>
#include <QImage>
#include <QLinearGradient>
#include <QPainter>
#include <QString>

#include <algorithm>
#include <cmath>

namespace clipdemo {

inline bool MakeClip(const QString &path, int seconds = 6)
{
	constexpr int W = 1024, H = 428, fps = 25;
	const QByteArray file = path.toUtf8();
	AVFormatContext *fmt = nullptr;
	if (avformat_alloc_output_context2(&fmt, nullptr, "matroska", file.constData()) < 0 || !fmt)
		return false;
	const AVCodec *codec = nullptr;
	for (const char *name : {"libx264", "mpeg4", "mjpeg"})
		if ((codec = avcodec_find_encoder_by_name(name)) != nullptr)
			break;
	AVCodecContext *ctx = codec ? avcodec_alloc_context3(codec) : nullptr;
	AVStream *st = ctx ? avformat_new_stream(fmt, nullptr) : nullptr;
	AVFrame *frame = av_frame_alloc();
	AVPacket *pkt = av_packet_alloc();
	bool ok = false;
	if (st) {
		ctx->width = W;
		ctx->height = H;
		ctx->time_base = AVRational{1, fps};
		ctx->framerate = AVRational{fps, 1};
		ctx->gop_size = 10;
		ctx->max_b_frames = 0;
		ctx->pix_fmt = codec->id == AV_CODEC_ID_MJPEG ? AV_PIX_FMT_YUVJ420P : AV_PIX_FMT_YUV420P;
		ctx->bit_rate = 3000000;
		if (fmt->oformat->flags & AVFMT_GLOBALHEADER)
			ctx->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
		if (codec->id == AV_CODEC_ID_H264) {
			av_opt_set(ctx->priv_data, "preset", "ultrafast", 0);
			av_opt_set(ctx->priv_data, "x264opts", "keyint=10:min-keyint=10:scenecut=0", 0);
		}
		ok = avcodec_open2(ctx, codec, nullptr) >= 0 && avcodec_parameters_from_context(st->codecpar, ctx) >= 0;
		st->time_base = ctx->time_base;
		st->avg_frame_rate = ctx->framerate;
	}
	if (ok)
		ok = avio_open(&fmt->pb, file.constData(), AVIO_FLAG_WRITE) >= 0 && avformat_write_header(fmt, nullptr) >= 0;
	auto drain = [&]() {
		while (avcodec_receive_packet(ctx, pkt) >= 0) {
			av_packet_rescale_ts(pkt, ctx->time_base, st->time_base);
			pkt->stream_index = st->index;
			av_interleaved_write_frame(fmt, pkt);
		}
	};
	if (ok) {
		frame->format = ctx->pix_fmt;
		frame->width = W;
		frame->height = H;
		ok = av_frame_get_buffer(frame, 32) >= 0;
	}
	const int total = seconds * fps;
	QImage img(W, H, QImage::Format_RGB32);
	for (int n = 0; ok && n < total; n++) {
		/* the picture: a colour sweep, the time and frame number large, a bar of the position */
		QPainter g(&img);
		QLinearGradient grad(0, 0, W, H);
		grad.setColorAt(0, QColor::fromHsv((n * 3) % 360, 160, 120));
		grad.setColorAt(1, QColor::fromHsv((n * 3 + 140) % 360, 180, 40));
		g.fillRect(img.rect(), grad);
		g.setPen(QPen(QColor(255, 255, 255, 50), 2));
		const int shift = (n * 8) % 128;
		for (int x = -128 + shift; x < W; x += 128)
			g.drawLine(x, 0, x, H);
		g.setPen(Qt::white);
		g.setFont(QFont("Segoe UI", 64, QFont::Bold));
		g.drawText(QRect(0, 40, W, 180), Qt::AlignCenter,
			   QString("%1:%2").arg(n / fps / 60, 2, 10, QChar('0')).arg(n / fps % 60, 2, 10, QChar('0')) +
				   QString(":%1").arg(n % fps, 2, 10, QChar('0')));
		g.setFont(QFont("Segoe UI", 26));
		g.drawText(QRect(0, 220, W, 60), Qt::AlignCenter, QString("MyOBS clip · frame %1").arg(n));
		g.fillRect(QRect(40, H - 50, W - 80, 16), QColor(0, 0, 0, 120));
		g.fillRect(QRect(40, H - 50, (W - 80) * (n + 1) / total, 16), QColor("#f2b01e"));
		g.end();
		/* RGB -> YUV 4:2:0 (BT.601 for MPEG-4 / MJPEG, the decoder's default; close enough for H.264) */
		if (av_frame_make_writable(frame) < 0)
			break;
		const bool full = ctx->pix_fmt == AV_PIX_FMT_YUVJ420P;
		for (int y = 0; y < H; y++) {
			const QRgb *row = reinterpret_cast<const QRgb *>(img.constScanLine(y));
			uint8_t *Y = frame->data[0] + (size_t)y * frame->linesize[0];
			for (int x = 0; x < W; x++) {
				const double r = qRed(row[x]), gg = qGreen(row[x]), b = qBlue(row[x]);
				const double l = 0.299 * r + 0.587 * gg + 0.114 * b;
				Y[x] = (uint8_t)std::clamp((int)std::lround(full ? l : 16 + l * 219.0 / 255.0), 0, 255);
			}
		}
		for (int y = 0; y < H / 2; y++) {
			const QRgb *row = reinterpret_cast<const QRgb *>(img.constScanLine(y * 2));
			uint8_t *U = frame->data[1] + (size_t)y * frame->linesize[1];
			uint8_t *V = frame->data[2] + (size_t)y * frame->linesize[2];
			for (int x = 0; x < W / 2; x++) {
				const QRgb p = row[x * 2];
				const double r = qRed(p), gg = qGreen(p), b = qBlue(p);
				const double u = -0.168736 * r - 0.331264 * gg + 0.5 * b, v = 0.5 * r - 0.418688 * gg - 0.081312 * b;
				const double k = full ? 1.0 : 224.0 / 255.0;
				U[x] = (uint8_t)std::clamp((int)std::lround(128 + u * k), 0, 255);
				V[x] = (uint8_t)std::clamp((int)std::lround(128 + v * k), 0, 255);
			}
		}
		frame->pts = n;
		if (avcodec_send_frame(ctx, frame) < 0)
			break;
		drain();
	}
	if (ok) {
		avcodec_send_frame(ctx, nullptr);
		drain();
		av_write_trailer(fmt);
	}
	if (fmt->pb)
		avio_closep(&fmt->pb);
	av_packet_free(&pkt);
	av_frame_free(&frame);
	if (ctx)
		avcodec_free_context(&ctx);
	avformat_free_context(fmt);
	return ok;
}

} // namespace clipdemo
