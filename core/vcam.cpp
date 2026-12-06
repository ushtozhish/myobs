#include "vcam.hpp"
#include "devices.hpp"
#include "commands.hpp"

#include "../plugins/myobs-vcam/common/vcam-shm.hpp"

#include <media-io/video-io.h>
#include <util/platform.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

namespace myobs {

namespace {

int64_t NowMs()
{
	return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

} // namespace

/* ---------------- picture ---------------- */

VirtualCam::VirtualCam() : resolver_(std::make_shared<Resolver>()), writer_(std::make_unique<myobs_vcam::Writer>()) {}

VirtualCam::~VirtualCam()
{
	Stop();
	writer_->Close();
}

void VirtualCam::SetResolver(Resolver r)
{
	std::lock_guard<std::mutex> lock(mutex_);
	*resolver_ = std::move(r);
}

bool VirtualCam::Running() const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return running_;
}

VcamConfig VirtualCam::Config() const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return cfg_;
}

std::string VirtualCam::Error() const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return error_;
}

void VirtualCam::SetVideoDelayMs(int ms)
{
	delayMs_ = std::clamp(ms, 0, 500);
	std::lock_guard<std::mutex> lock(mutex_);
	cfg_.videoDelayMs = delayMs_;
}

void VirtualCam::SetSyncTest(bool on)
{
	sync_ = on;
	std::lock_guard<std::mutex> lock(mutex_);
	cfg_.syncTest = on;
}

/* The frames reach us through an output of our own: libobs hands raw frames of a video mix only to an
 * output (or a raw callback of the MAIN mix). A plain video_output_connect() on a view's video leaves the
 * view's mix inactive - it then renders nothing at all (obs.c start_raw_video counts the mix's users), which
 * is why Preview / an input / a screen showed nothing. The output also does the NV12 scaling for us. */
void VirtualCam::RegisterOutput()
{
	static bool done = false;
	if (done)
		return;
	done = true;
	obs_output_info info = {};
	info.id = "myobs_vcam_output";
	info.flags = OBS_OUTPUT_VIDEO;
	info.get_name = [](void *) { return "MyOBS virtual camera"; };
	info.create = [](obs_data_t *settings, obs_output_t *output) -> void * {
		auto *link = reinterpret_cast<OutputLink *>((uintptr_t)obs_data_get_int(settings, "link"));
		if (link)
			link->output = output;
		return link;
	};
	info.destroy = [](void *) {}; /* the link belongs to the camera (it outlives the output) */
	info.start = [](void *data) -> bool {
		auto *link = static_cast<OutputLink *>(data);
		if (!link || !obs_output_can_begin_data_capture(link->output, 0))
			return false;
		return obs_output_begin_data_capture(link->output, 0);
	};
	info.stop = [](void *data, uint64_t) {
		auto *link = static_cast<OutputLink *>(data);
		if (link)
			obs_output_end_data_capture(link->output);
	};
	info.raw_video = [](void *data, video_data *frame) {
		auto *link = static_cast<OutputLink *>(data);
		VirtualCam *cam = link ? link->cam.load() : nullptr;
		if (cam)
			cam->Frame(frame);
	};
	obs_register_output(&info);
}

bool VirtualCam::Connect(std::string &error)
{
	RegisterOutput();
	video_scale_info vsi = {};
	vsi.format = VIDEO_FORMAT_NV12;
	vsi.width = w_;
	vsi.height = h_;
	vsi.range = VIDEO_RANGE_PARTIAL;
	vsi.colorspace = VIDEO_CS_709;
	video_t *video = obs_get_video(); /* Program: the engine's main mix, no extra render */
	if (cfg_.feed != NdiFeed::Program) {
		view_ = std::make_unique<FeedView>();
		if (!view_->Make(*resolver_, cfg_.feed, cfg_.index, "MyOBS Camera", error)) {
			view_.reset();
			return false;
		}
		video = view_->Video();
	}
	if (!video) {
		error = "the picture of the camera did not start";
		view_.reset();
		return false;
	}
	link_ = std::make_unique<OutputLink>();
	link_->cam = this;
	obs_data_t *s = obs_data_create();
	obs_data_set_int(s, "link", (long long)(uintptr_t)link_.get());
	output_ = obs_output_create("myobs_vcam_output", "MyOBS Camera", s, nullptr);
	obs_data_release(s);
	if (!output_) {
		error = "the output of the camera could not be made";
		link_.reset();
		view_.reset();
		return false;
	}
	obs_output_set_media(output_, video, obs_get_audio());
	obs_output_set_video_conversion(output_, &vsi);
	if (!obs_output_start(output_)) {
		const char *e = obs_output_get_last_error(output_);
		error = e && *e ? e : "the picture of the camera did not start";
		obs_output_release(output_);
		output_ = nullptr;
		link_.reset();
		view_.reset();
		return false;
	}
	return true;
}

void VirtualCam::Disconnect()
{
	if (link_)
		link_->cam = nullptr; /* a frame still on its way to us is dropped, never a use of a gone camera */
	if (output_) {
		if (obs_output_active(output_))
			obs_output_stop(output_);
		obs_output_release(output_);
		output_ = nullptr;
	}
	link_.reset();
	view_.reset();
}

bool VirtualCam::Start(const VcamConfig &c)
{
	std::lock_guard<std::mutex> lock(mutex_);
	error_.clear();
	const bool was = running_;
	if (running_)
		Disconnect();
	running_ = false;
	cfg_ = c;
	cfg_.videoDelayMs = std::clamp(c.videoDelayMs, 0, 500);
	delayMs_ = cfg_.videoDelayMs;
	sync_ = c.syncTest;
	if (!writer_->IsOpen() && !writer_->Open(error_))
		return false;
	obs_video_info ovi = {};
	if (!obs_get_video_info(&ovi)) {
		error_ = "the engine has no video";
		return false;
	}
	myobs_vcam::CameraSize(ovi.base_width, ovi.base_height, c.size, w_, h_);
	fpsNum_ = ovi.fps_num ? ovi.fps_num : 30;
	fpsDen_ = ovi.fps_den ? ovi.fps_den : 1;
	writer_->SetFormat(w_, h_, fpsNum_, fpsDen_);
	{
		std::lock_guard<std::mutex> f(frameMutex_);
		held_.clear();
		if (!was) {
			written_ = 0;
			fps_ = 0;
			lagNs_ = 0;
		}
		/* frames are counted from this start / source change on (a change pauses the picture for a moment) */
		startNs_ = os_gettime_ns();
		writtenAt_ = written_;
		sampleMs_ = NowMs();
		sampleFrames_ = 0;
	}
	if (!Connect(error_)) {
		writer_->SetStopped();
		blog(LOG_WARNING, "[MyOBS] virtual camera: %s", error_.c_str());
		return false;
	}
	running_ = true;
	blog(LOG_INFO, "[MyOBS] virtual camera: %s%s, %ux%u at %u/%u fps%s", NdiFeedKey(c.feed),
	     c.feed == NdiFeed::Bus || c.feed == NdiFeed::Input ? (" " + std::to_string(c.index + 1)).c_str() : "", w_, h_, fpsNum_,
	     fpsDen_, writer_->HasGlobal() ? ", Frame Server reached" : "");
	return true;
}

bool VirtualCam::SetSource(NdiFeed feed, int index)
{
	VcamConfig c = Config();
	c.feed = feed;
	c.index = index;
	if (!Running()) {
		std::lock_guard<std::mutex> lock(mutex_);
		cfg_ = c;
		return true;
	}
	return Start(c);
}

void VirtualCam::Stop()
{
	std::lock_guard<std::mutex> lock(mutex_);
	if (!running_)
		return;
	Disconnect();
	running_ = false;
	{
		std::lock_guard<std::mutex> f(frameMutex_);
		held_.clear();
	}
	writer_->SetStopped();
	blog(LOG_INFO, "[MyOBS] virtual camera: stopped (%llu frames)", (unsigned long long)written_);
}

void VirtualCam::Emit(const uint8_t *y, uint32_t py, const uint8_t *uv, uint32_t puv, uint64_t ts)
{
	if (!writer_->Write(y, py, uv, puv, w_, h_, ts))
		return;
	written_++;
	sampleFrames_++;
	/* the picture's own way: engine time -> in the shared memory (the wanted hold not counted) */
	const double lag = (double)(int64_t)(os_gettime_ns() - ts) - delayMs_.load() * 1e6;
	lagNs_ = lagNs_ == 0 ? lag : lagNs_ + (lag - lagNs_) * 0.05;
}

void VirtualCam::Frame(const video_data *f)
{
	std::lock_guard<std::mutex> lock(frameMutex_);
	if (!f || !f->data[0] || !f->data[1])
		return;
	const uint8_t *y = f->data[0], *uv = f->data[1];
	uint32_t py = f->linesize[0], puv = f->linesize[1];
	const size_t bytes = myobs_vcam::Nv12Bytes(w_, h_);
	if (sync_) {
		/* «Проверка синхрона»: black, white for 100 ms at every whole second, a bar running over the second */
		scratch_.resize(bytes);
		const myobs_vcam::OutPlane o = myobs_vcam::Nv12Out(scratch_.data(), w_, h_);
		const bool flash = SyncPulseAt(f->timestamp);
		myobs_vcam::FillNv12(o, flash ? 235 : 16, 128, 128);
		const uint32_t barW = (uint32_t)((double)(f->timestamp % 1000000000ULL) / 1e9 * w_) & ~1u;
		const uint32_t barH = std::max(2u, (h_ / 24) & ~1u);
		for (uint32_t r = h_ - barH; r < h_; r++)
			std::memset(o.y + (size_t)r * w_, flash ? 16 : 180, barW);
		y = o.y;
		uv = o.uv;
		py = puv = w_;
	}
	const int delay = delayMs_;
	if (delay <= 0) {
		for (Held &h : held_) /* the hold was switched off: the held frames are dropped, not sent late */
			pool_.push_back(std::move(h));
		held_.clear();
		Emit(y, py, uv, puv, f->timestamp);
	} else {
		Held h;
		if (!pool_.empty()) {
			h = std::move(pool_.back());
			pool_.pop_back();
		}
		h.data.resize(bytes);
		for (uint32_t r = 0; r < h_; r++)
			std::memcpy(h.data.data() + (size_t)r * w_, y + (size_t)r * py, w_);
		for (uint32_t r = 0; r < h_ / 2; r++)
			std::memcpy(h.data.data() + (size_t)w_ * h_ + (size_t)r * w_, uv + (size_t)r * puv, w_);
		h.ts = f->timestamp;
		held_.push_back(std::move(h));
		const uint64_t hold = (uint64_t)delay * 1000000ULL;
		while (!held_.empty() && held_.front().ts + hold <= f->timestamp) {
			Held &e = held_.front();
			Emit(e.data.data(), w_, e.data.data() + (size_t)w_ * h_, w_, e.ts);
			pool_.push_back(std::move(e));
			held_.pop_front();
		}
		if (held_.size() > 64) /* never more than 0.5 s at 120 fps */
			held_.pop_front();
	}
	const int64_t now = NowMs();
	if (now - sampleMs_ >= 1000) { /* over a whole second, smoothed: a steady number on the card */
		const double rate = sampleFrames_ * 1000.0 / (double)(now - sampleMs_);
		fps_ = fps_ > 0 ? fps_ + (rate - fps_) * 0.5 : rate;
		sampleFrames_ = 0;
		sampleMs_ = now;
	}
}

VcamStatus VirtualCam::Status()
{
	VcamStatus s;
	std::lock_guard<std::mutex> lock(mutex_);
	s.running = running_;
	s.width = w_;
	s.height = h_;
	s.error = error_;
	s.appFrames = writer_->ReaderFrames();
	s.appReading = writer_->ReaderAgeMs() < 2000;
	writer_->ReaderSize(s.appWidth, s.appHeight);
	s.frameServer = writer_->HasGlobal();
	std::lock_guard<std::mutex> f(frameMutex_);
	s.frames = written_;
	s.fps = running_ ? fps_ : 0;
	if (running_ && startNs_ && os_gettime_ns() > startNs_ + 1500000000ULL) { /* the first moments are not counted */
		const double sec = (double)(os_gettime_ns() - startNs_) / 1e9;
		const double rate = (double)fpsNum_ / fpsDen_;
		const double expected = sec * rate - 2.0 - delayMs_.load() / 1000.0 * rate;
		const double got = (double)(written_ - writtenAt_);
		s.lost = expected > got + 1.0 ? (uint64_t)(expected - got) : 0;
	}
	s.videoLagMs = lagNs_ / 1e6 + 500.0 * fpsDen_ / fpsNum_;
	return s;
}

/* ---------------- sound ---------------- */

class VcamSound::Tap : public AudioSink {
public:
	Tap(std::shared_ptr<AudioSink> out, std::atomic<bool> *sync) : out_(std::move(out)), sync_(sync) {}

	void TickTime(uint64_t tsNs) override
	{
		tick_ = tsNs;
		if (out_)
			out_->TickTime(tsNs);
	}

	void Push(const float *l, const float *r, size_t n) override
	{
		const uint64_t tickNs = n * 1000000000ULL / 48000ULL;
		const uint64_t ts = tick_ ? tick_ : next_;
		tick_ = 0;
		next_ = ts + tickNs;
		if (ts) { /* the sound's own way up to the device: engine time of the tick -> now */
			const double lag = (double)(int64_t)(os_gettime_ns() - ts);
			if (lag > -1e9 && lag < 5e9)
				lag_ = lag_.load() == 0 ? lag : lag_.load() + (lag - lag_.load()) * 0.05;
		}
		if (!out_)
			return;
		if (!sync_->load() || !ts) {
			out_->Push(l, r, n);
			return;
		}
		/* «Проверка синхрона»: only the beeps, 1 kHz for 100 ms at every whole second of the engine's clock */
		beep_.resize(n);
		for (size_t i = 0; i < n; i++) {
			const uint64_t t = ts + i * 1000000000ULL / 48000ULL;
			const uint64_t inSec = t % 1000000000ULL;
			float v = 0.0f;
			if (inSec < kSyncPulseNs) {
				const double sec = inSec / 1e9;
				const double edge = std::min(1.0, std::min(sec, kSyncPulseNs / 1e9 - sec) / 0.002); /* 2 ms fades */
				v = (float)(0.5 * edge * std::sin(2.0 * 3.14159265358979 * 1000.0 * sec));
			}
			beep_[i] = v;
		}
		out_->Push(beep_.data(), beep_.data(), n);
	}

	double LagMs() const { return lag_.load() / 1e6; }

private:
	std::shared_ptr<AudioSink> out_;
	std::atomic<bool> *sync_;
	uint64_t tick_ = 0, next_ = 0;
	std::atomic<double> lag_{0};
	std::vector<float> beep_;
};

VcamSound::VcamSound(AudioBus &bus) : bus_(bus)
{
	factory_ = [](const std::string &id, double delayMs) -> std::shared_ptr<AudioSink> {
		auto s = std::make_shared<DeviceSink>(id, delayMs);
		s->SetMaxDrift(0.001); /* ±0.1 %: follows any crystal (±200 ppm and more), inaudible */
		return s;
	};
}

VcamSound::~VcamSound()
{
	Stop();
}

bool VcamSound::Start(const std::string &deviceId, int bus, std::vector<obs_source_t *> minus)
{
	if (running_ && deviceId == device_) {
		SetBus(bus);
		SetMinus(std::move(minus));
		return true;
	}
	Stop();
	if (deviceId.empty())
		return false;
	out_ = factory_ ? factory_(deviceId, kBaseDelayMs + extraMs_) : nullptr;
	if (!out_)
		return false;
	tap_ = std::make_shared<Tap>(out_, &sync_);
	device_ = deviceId;
	bus_.AddSink(kSinkId, tap_);
	busIndex_ = std::clamp(bus, 0, kMaxBuses - 1);
	bus_.SetBusToSink(busIndex_, kSinkId, true);
	bus_.SetSinkMinus(kSinkId, std::move(minus));
	running_ = true;
	return true;
}

void VcamSound::Stop()
{
	if (!running_)
		return;
	bus_.RemoveSink(kSinkId);
	tap_.reset();
	out_.reset();
	device_.clear();
	running_ = false;
}

void VcamSound::SetBus(int bus)
{
	bus = std::clamp(bus, 0, kMaxBuses - 1);
	if (running_ && bus != busIndex_) {
		bus_.SetBusToSink(bus, kSinkId, true);
		bus_.SetBusToSink(busIndex_, kSinkId, false);
	}
	busIndex_ = bus;
}

void VcamSound::SetMinus(std::vector<obs_source_t *> minus)
{
	if (running_)
		bus_.SetSinkMinus(kSinkId, std::move(minus));
}

void VcamSound::SetDelayMs(double extraMs)
{
	extraMs = std::clamp(extraMs, 0.0, 500.0);
	const bool jump = std::fabs(extraMs - extraMs_) > 20.0;
	extraMs_ = extraMs;
	if (auto *d = dynamic_cast<DeviceSink *>(out_.get()))
		d->SetDelayMs(kBaseDelayMs + extraMs_, jump);
}

double VcamSound::AudioLagMs() const
{
	if (!tap_)
		return 0;
	double ms = tap_->LagMs();
	if (ms == 0)
		return 0;
	ms += 1024.0 * 1000.0 / 48000.0; /* the router holds every input one tick (audiobus.hpp) */
	if (auto *d = dynamic_cast<DeviceSink *>(out_.get())) {
		if (!d->Running())
			return 0;
		ms += d->LatencyMs() - extraMs_; /* its own way, the wanted extra delay not counted */
	}
	return ms;
}

double VcamSound::DriftRatio() const
{
	auto *d = dynamic_cast<DeviceSink *>(out_.get());
	return d ? d->Ratio() : 1.0;
}

uint64_t VcamSound::Underruns() const
{
	auto *d = dynamic_cast<DeviceSink *>(out_.get());
	return d ? d->Underruns() : 0;
}

std::string VcamSound::Error() const
{
	auto *d = dynamic_cast<DeviceSink *>(out_.get());
	return d ? d->Error() : std::string();
}

/* ---------------- commands ---------------- */

bool ParseVcamSource(const std::string &what, const std::string &which, const std::function<int(const std::string &)> &findInput,
		     NdiFeed &feed, int &index)
{
	index = 0;
	if (what == "program" || what == "clean" || what == "preview" || what == "multiview") {
		feed = NdiFeedFromKey(what);
		return true;
	}
	if (what == "screen") {
		const int n = std::atoi(which.c_str());
		if (n < 1)
			return false;
		feed = NdiFeed::Bus;
		index = n - 1;
		return true;
	}
	if (what == "input") {
		const int i = findInput ? findInput(which) : -1;
		if (i < 0)
			return false;
		feed = NdiFeed::Input;
		index = i;
		return true;
	}
	return false;
}

void RegisterVcamCommands(VcamCommandHooks h)
{
	CommandBus &bus = Commands();
	auto hooks = std::make_shared<VcamCommandHooks>(std::move(h));
	bus.Register("vcam/start", [hooks](const CommandArgs &) { return hooks->start && hooks->start(); });
	bus.Register("vcam/stop", [hooks](const CommandArgs &) { return hooks->stop && hooks->stop(); });
	bus.Register("vcam/toggle", [hooks](const CommandArgs &) {
		if (!hooks->running || !hooks->start || !hooks->stop)
			return false;
		return hooks->running() ? hooks->stop() : hooks->start();
	});
	bus.Register("vcam/source", [hooks](const CommandArgs &a) {
		if (a.empty() || !hooks->source)
			return false;
		std::string which;
		for (size_t i = 1; i < a.size(); i++) /* an input's name may be several words */
			which += (i > 1 ? " " : "") + a[i].text;
		NdiFeed feed;
		int index = 0;
		if (!ParseVcamSource(a[0].text, which, hooks->findInput, feed, index))
			return false;
		return hooks->source(feed, index);
	});
}

} // namespace myobs
