/* MyOBS «NDI» output: sends a picture of the program (Program, Preview, clean program, multiview, a
 * screen bus, an input - whatever video mix MyOBS gives the output) with one sound bus as an NDI
 * source on the network.
 *
 * The picture comes from the engine already downloaded from the graphics card (the engine copies
 * every frame through a ring of staging textures, so the renderer never waits) in the mix's format:
 * NV12 / I420 / UYVY / BGRA go out as they are (BT.709, limited range for YUV, as NDI expects),
 * other formats are converted to NV12. Frames are sent asynchronously (NDI compresses on its own
 * threads) from two alternating buffers, at the project frame rate, with a time code of the time of
 * day shared by picture and sound: both from the engine's own time stamps (one clock, os_gettime_ns), so they
 * never drift apart; ndiframe::AvSyncMeter measures it for «Аналитика». Receivers' tally (program / preview) and the number of receivers
 * are read through the procedure "get_ndi_stats". */

#ifndef QT_TRANSLATE_NOOP
#define QT_TRANSLATE_NOOP(scope, x) x
#endif

#include <obs-module.h>
#include <util/platform.h>

#include <Processing.NDI.Lib.h>

#include "ndi-frame.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <mutex>
#include <string>
#include <vector>

namespace {

const NDIlib_v6 *g_lib = nullptr;

class NdiOutput {
public:
	NdiOutput(obs_data_t *settings, obs_output_t *output) : output_(output)
	{
		Update(settings);
		proc_handler_add(obs_output_get_proc_handler(output),
				 "void get_ndi_stats(out int connections, out bool program, out bool preview, out int frames, "
				 "out int audio_frames, out int avg_us, out int max_us, out int width, out int height, out string format, "
				 "out bool av_measured, out int av_offset_us, out int av_drift_us, out int av_max_drift_us)",
				 &NdiOutput::ProcStats, this);
	}

	~NdiOutput() { Close(); }

	void Update(obs_data_t *s)
	{
		std::lock_guard<std::mutex> lock(mutex_);
		name_ = obs_data_get_string(s, "ndi_name");
		groups_ = obs_data_get_string(s, "groups");
		audio_ = obs_data_get_bool(s, "audio");
	}

	bool Start()
	{
		if (!g_lib) {
			obs_output_set_last_error(output_, QT_TRANSLATE_NOOP("Plugins", "NDI Runtime not found. Install NDI Tools or NDI Runtime (ndi.video) and restart MyOBS."));
			return false;
		}
		video_t *video = obs_output_video(output_);
		const video_output_info *vi = video ? video_output_get_info(video) : nullptr;
		if (!vi) {
			obs_output_set_last_error(output_, "no picture");
			return false;
		}
		/* formats NDI takes as they are; anything else becomes NV12 (BT.709, limited range) */
		format_ = vi->format;
		if (format_ != VIDEO_FORMAT_NV12 && format_ != VIDEO_FORMAT_I420 && format_ != VIDEO_FORMAT_UYVY &&
		    format_ != VIDEO_FORMAT_BGRA && format_ != VIDEO_FORMAT_BGRX && format_ != VIDEO_FORMAT_RGBA) {
			video_scale_info conv = {};
			conv.format = VIDEO_FORMAT_NV12;
			conv.width = vi->width;
			conv.height = vi->height;
			conv.colorspace = VIDEO_CS_709;
			conv.range = VIDEO_RANGE_PARTIAL;
			obs_output_set_video_conversion(output_, &conv);
			format_ = VIDEO_FORMAT_NV12;
		} else if ((format_ == VIDEO_FORMAT_NV12 || format_ == VIDEO_FORMAT_I420) &&
			   (vi->range == VIDEO_RANGE_FULL || (vi->colorspace != VIDEO_CS_709 && vi->colorspace != VIDEO_CS_DEFAULT))) {
			/* NDI's YUV is BT.709 limited range: a full-range or non-709 mix is converted */
			video_scale_info conv = {};
			conv.format = format_;
			conv.width = vi->width;
			conv.height = vi->height;
			conv.colorspace = VIDEO_CS_709;
			conv.range = VIDEO_RANGE_PARTIAL;
			obs_output_set_video_conversion(output_, &conv);
		} else {
			obs_output_set_video_conversion(output_, nullptr);
		}
		width_ = vi->width;
		height_ = vi->height;
		fpsNum_ = (int)vi->fps_num;
		fpsDen_ = (int)vi->fps_den;
		audio_convert_info ac = {};
		ac.format = AUDIO_FORMAT_FLOAT_PLANAR;
		ac.samples_per_sec = 48000;
		ac.speakers = SPEAKERS_STEREO;
		obs_output_set_audio_conversion(output_, &ac);
		/* time code: the engine clock tied to the time of day (100 ns units since 1970) */
		const int64_t wall = std::chrono::duration_cast<std::chrono::nanoseconds>(
					     std::chrono::system_clock::now().time_since_epoch())
					     .count() / 100;
		tcOffset_ = wall - (int64_t)(os_gettime_ns() / 100);
		{
			std::lock_guard<std::mutex> lock(mutex_);
			NDIlib_send_create_t c;
			c.p_ndi_name = name_.empty() ? "MyOBS" : name_.c_str();
			c.p_groups = groups_.empty() ? nullptr : groups_.c_str();
			c.clock_video = false; /* the engine paces the frames */
			c.clock_audio = false;
			send_ = g_lib->send_create(&c);
			if (!send_) {
				obs_output_set_last_error(output_, "NDI sender could not be created (name in use?)");
				return false;
			}
			frames_ = 0;
			audioFrames_ = 0;
			sync_.Reset();
			costSumNs_ = 0;
			costMaxNs_ = 0;
			costCount_ = 0;
		}
		if (!obs_output_can_begin_data_capture(output_, 0)) {
			Close();
			return false;
		}
		blog(LOG_INFO, "[MyOBS NDI] output '%s': %ux%u %s, %d/%d fps, sound %s", name_.c_str(), width_, height_,
		     get_video_format_name(format_), fpsNum_, fpsDen_, audio_ ? "on" : "off");
		return obs_output_begin_data_capture(output_, 0);
	}

	void Stop()
	{
		obs_output_end_data_capture(output_);
		Close();
	}

	void Video(video_data *frame)
	{
		const uint64_t t0 = os_gettime_ns();
		std::lock_guard<std::mutex> lock(mutex_);
		if (!send_)
			return;
		NDIlib_video_frame_v2_t f;
		f.xres = (int)width_;
		f.yres = (int)height_;
		f.frame_rate_N = fpsNum_;
		f.frame_rate_D = fpsDen_;
		f.picture_aspect_ratio = 0.0f; /* square pixels */
		f.frame_format_type = NDIlib_frame_format_type_progressive;
		f.timecode = myobs::ndiframe::Timecode(frame->timestamp, tcOffset_);
		sync_.Video(f.timecode, fpsNum_ ? (int64_t)10'000'000 * fpsDen_ / fpsNum_ : 0);
		std::vector<uint8_t> &buf = buffers_[next_];
		switch (format_) {
		case VIDEO_FORMAT_NV12:
			f.FourCC = NDIlib_FourCC_video_type_NV12;
			f.line_stride_in_bytes = (int)myobs::ndiframe::PackNv12(frame->data[0], frame->linesize[0], frame->data[1],
										 frame->linesize[1], width_, height_, buf);
			f.p_data = buf.data();
			break;
		case VIDEO_FORMAT_I420:
			f.FourCC = NDIlib_FourCC_video_type_I420;
			f.line_stride_in_bytes = (int)myobs::ndiframe::PackI420(frame->data[0], frame->linesize[0], frame->data[1],
										 frame->linesize[1], frame->data[2], frame->linesize[2],
										 width_, height_, buf);
			f.p_data = buf.data();
			break;
		default: { /* packed: one plane, copied (the engine reuses its frame after this call) */
			f.FourCC = format_ == VIDEO_FORMAT_UYVY   ? NDIlib_FourCC_video_type_UYVY
				   : format_ == VIDEO_FORMAT_BGRA ? NDIlib_FourCC_video_type_BGRA
				   : format_ == VIDEO_FORMAT_RGBA ? NDIlib_FourCC_video_type_RGBA
								  : NDIlib_FourCC_video_type_BGRX;
			const size_t bytes = (size_t)frame->linesize[0] * height_;
			buf.resize(bytes);
			std::memcpy(buf.data(), frame->data[0], bytes);
			f.line_stride_in_bytes = (int)frame->linesize[0];
			f.p_data = buf.data();
		}
		}
		/* asynchronous: NDI keeps the buffer until the next frame, so the two buffers alternate */
		g_lib->send_send_video_async_v2(send_, &f);
		next_ ^= 1;
		frames_++;
		const uint64_t cost = os_gettime_ns() - t0;
		costSumNs_ += cost;
		costCount_++;
		if (cost > costMaxNs_)
			costMaxNs_ = cost;
	}

	void Audio(audio_data *frames)
	{
		std::lock_guard<std::mutex> lock(mutex_);
		if (!send_ || !audio_ || !frames->frames)
			return;
		NDIlib_audio_frame_v2_t a;
		a.sample_rate = 48000;
		a.no_channels = 2;
		a.no_samples = (int)frames->frames;
		a.timecode = myobs::ndiframe::Timecode(frames->timestamp, tcOffset_); /* the same clock as the picture */
		sync_.Audio(a.timecode, frames->frames, 48000);
		a.channel_stride_in_bytes = myobs::ndiframe::PackPlanarFloat(frames->data, 2, frames->frames, audioBuf_);
		a.p_data = audioBuf_.data();
		g_lib->send_send_audio_v2(send_, &a);
		audioFrames_++;
	}

private:
	void Close()
	{
		std::lock_guard<std::mutex> lock(mutex_);
		if (send_) {
			g_lib->send_send_video_async_v2(send_, nullptr); /* NDI lets go of the last buffer */
			g_lib->send_destroy(send_);
		}
		send_ = nullptr;
	}

	static void ProcStats(void *data, calldata_t *cd)
	{
		auto *self = static_cast<NdiOutput *>(data);
		std::lock_guard<std::mutex> lock(self->mutex_);
		NDIlib_tally_t tally;
		int connections = 0;
		if (self->send_) {
			connections = g_lib->send_get_no_connections(self->send_, 0);
			g_lib->send_get_tally(self->send_, &tally, 0);
		}
		calldata_set_int(cd, "connections", connections);
		calldata_set_bool(cd, "program", tally.on_program);
		calldata_set_bool(cd, "preview", tally.on_preview);
		calldata_set_int(cd, "frames", (long long)self->frames_);
		calldata_set_int(cd, "audio_frames", (long long)self->audioFrames_);
		calldata_set_int(cd, "avg_us", self->costCount_ ? (long long)(self->costSumNs_ / self->costCount_ / 1000) : 0);
		calldata_set_int(cd, "max_us", (long long)(self->costMaxNs_ / 1000));
		calldata_set_int(cd, "width", self->width_);
		calldata_set_int(cd, "height", self->height_);
		calldata_set_string(cd, "format", get_video_format_name(self->format_));
		calldata_set_bool(cd, "av_measured", self->audio_ && self->sync_.Measured());
		calldata_set_int(cd, "av_offset_us", (long long)(self->sync_.OffsetMs() * 1000.0));
		calldata_set_int(cd, "av_drift_us", (long long)(self->sync_.DriftMs() * 1000.0));
		calldata_set_int(cd, "av_max_drift_us", (long long)(self->sync_.MaxDriftMs() * 1000.0));
		/* the cost is over the last reading */
		self->costSumNs_ = 0;
		self->costCount_ = 0;
		self->costMaxNs_ = 0;
	}

	obs_output_t *output_;
	std::mutex mutex_;
	std::string name_, groups_;
	bool audio_ = true;
	NDIlib_send_instance_t send_ = nullptr;
	video_format format_ = VIDEO_FORMAT_NV12;
	uint32_t width_ = 0, height_ = 0;
	int fpsNum_ = 30, fpsDen_ = 1;
	int64_t tcOffset_ = 0;
	std::vector<uint8_t> buffers_[2];
	int next_ = 0;
	std::vector<float> audioBuf_;
	myobs::ndiframe::AvSyncMeter sync_; /* «Аналитика»: sound against picture by their time codes */
	uint64_t frames_ = 0, audioFrames_ = 0, costSumNs_ = 0, costMaxNs_ = 0, costCount_ = 0;
};

} // namespace

void MyobsRegisterNdiOutput(const NDIlib_v6 *lib)
{
	g_lib = lib;
	obs_output_info info = {};
	info.id = "myobs_ndi_output";
	info.flags = OBS_OUTPUT_AV;
	info.get_name = [](void *) { return "NDI output"; };
	info.create = [](obs_data_t *settings, obs_output_t *output) -> void * { return new NdiOutput(settings, output); };
	info.destroy = [](void *data) { delete static_cast<NdiOutput *>(data); };
	info.update = [](void *data, obs_data_t *settings) { static_cast<NdiOutput *>(data)->Update(settings); };
	info.start = [](void *data) { return static_cast<NdiOutput *>(data)->Start(); };
	info.stop = [](void *data, uint64_t) { static_cast<NdiOutput *>(data)->Stop(); };
	info.raw_video = [](void *data, video_data *frame) { static_cast<NdiOutput *>(data)->Video(frame); };
	info.raw_audio = [](void *data, audio_data *frames) { static_cast<NdiOutput *>(data)->Audio(frames); };
	info.get_defaults = [](obs_data_t *s) {
		obs_data_set_default_string(s, "ndi_name", "MyOBS Program");
		obs_data_set_default_bool(s, "audio", true);
	};
	obs_register_output(&info);
}
