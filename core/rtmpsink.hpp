// A local RTMP server that takes one stream and counts what arrives (FFmpeg's RTMP listen mode).
// For the automatic tests and the demo screenshots: a platform that really receives the stream,
// without the internet. Header only: needs FFmpeg (avformat, avcodec, avutil) in the program
// that includes it.
#pragma once

extern "C" {
#include <libavformat/avformat.h>
#include <libavutil/dict.h>
}

#include <atomic>
#include <cstring>
#include <string>
#include <thread>

namespace myobs {

class RtmpSink {
public:
	~RtmpSink() { Stop(); }

	/* FFmpeg was built with the RTMP protocol */
	static bool Available()
	{
		void *opaque = nullptr;
		while (const char *name = avio_enum_protocols(&opaque, 0))
			if (std::strcmp(name, "rtmp") == 0)
				return true;
		return false;
	}

	/* listens on 127.0.0.1:port; takes a stream, and the next one after it ends */
	void Start(int port, const std::string &app = "live")
	{
		Stop();
		stop_ = false;
		url_ = "rtmp://127.0.0.1:" + std::to_string(port) + "/" + app;
		thread_ = std::thread([this]() { Run(); });
	}

	void Stop()
	{
		stop_ = true;
		if (thread_.joinable())
			thread_.join();
	}

	std::atomic<int> connections{0};
	std::atomic<int> videoPackets{0}, keyframes{0}, audioPackets{0};
	std::atomic<long long> bytes{0};
	std::atomic<bool> receiving{false};

private:
	static int Interrupt(void *opaque) { return static_cast<RtmpSink *>(opaque)->stop_.load() ? 1 : 0; }

	void Run()
	{
		avformat_network_init();
		while (!stop_) {
			AVFormatContext *fmt = avformat_alloc_context();
			fmt->interrupt_callback.callback = Interrupt;
			fmt->interrupt_callback.opaque = this;
			AVDictionary *opts = nullptr;
			av_dict_set(&opts, "listen", "1", 0);
			const AVInputFormat *flv = av_find_input_format("flv");
			if (avformat_open_input(&fmt, url_.c_str(), flv, &opts) < 0) {
				av_dict_free(&opts);
				if (!stop_)
					std::this_thread::sleep_for(std::chrono::milliseconds(200));
				continue; /* fmt is freed by avformat_open_input on failure */
			}
			av_dict_free(&opts);
			connections++;
			receiving = true;
			AVPacket *pkt = av_packet_alloc();
			while (!stop_ && av_read_frame(fmt, pkt) >= 0) {
				bytes += pkt->size;
				if (pkt->stream_index < (int)fmt->nb_streams) {
					const AVMediaType t = fmt->streams[pkt->stream_index]->codecpar->codec_type;
					if (t == AVMEDIA_TYPE_VIDEO) {
						videoPackets++;
						if (pkt->flags & AV_PKT_FLAG_KEY)
							keyframes++;
					} else if (t == AVMEDIA_TYPE_AUDIO) {
						audioPackets++;
					}
				}
				av_packet_unref(pkt);
			}
			receiving = false;
			av_packet_free(&pkt);
			avformat_close_input(&fmt);
		}
	}

	std::string url_;
	std::atomic<bool> stop_{true};
	std::thread thread_;
};

} // namespace myobs
