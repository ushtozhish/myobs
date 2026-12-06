#include "dshow-filter.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>

using namespace DShow;

extern volatile long g_vcamLocks;

namespace {

constexpr long long kInterval30 = 333333; /* 100 ns units */

long long IntervalOf(uint32_t num, uint32_t den)
{
	if (!num || !den)
		return kInterval30;
	return (long long)(10000000.0 * den / num + 0.5);
}

uint64_t Now100ns()
{
	return (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count() / 100;
}

void Sleep100nsUntil(uint64_t t)
{
	for (;;) {
		const uint64_t now = Now100ns();
		if (now >= t)
			return;
		const uint64_t left = t - now;
		if (left > 20000) /* > 2 ms: sleep, else spin out the rest */
			Sleep((DWORD)((left - 15000) / 10000));
		else
			Sleep(0);
	}
}

} // namespace

VCamFilter::VCamFilter() : OutputFilter()
{
	InterlockedIncrement(&g_vcamLocks);
	AddRef();
	start_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
	stop_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);

	/* what MyOBS sends now comes first; then the usual webcam sizes. Every size in NV12, I420 and YUY2
	 * (some applications take only one of them); the picture is fitted into the size asked for. */
	uint32_t w = 0, h = 0, num = 30, den = 1;
	const bool live = reader_.WriterFormat(w, h, num, den);
	reader_.Close();
	struct Size {
		int w, h;
		long long interval;
	};
	std::vector<Size> sizes;
	if (live)
		sizes.push_back({(int)w, (int)h, IntervalOf(num, den)});
	const bool vertical = live && h > w;
	const Size defaults[] = {{1920, 1080, kInterval30}, {1280, 720, kInterval30}, {960, 540, kInterval30}, {640, 360, kInterval30},
				 {1080, 1920, kInterval30}, {720, 1280, kInterval30}};
	for (const Size &s : defaults) {
		bool dup = false;
		for (const Size &o : sizes)
			dup = dup || (o.w == s.w && o.h == s.h && o.interval == s.interval);
		if (!dup)
			sizes.push_back(s);
	}
	if (vertical) /* a vertical project: its shapes before the landscape ones */
		std::stable_partition(sizes.begin(), sizes.end(), [](const Size &s) { return s.h > s.w; });
	for (const Size &s : sizes) {
		AddVideoFormat(VideoFormat::NV12, s.w, s.h, s.interval);
		AddVideoFormat(VideoFormat::I420, s.w, s.h, s.interval);
		AddVideoFormat(VideoFormat::YUY2, s.w, s.h, s.interval);
	}
	SetVideoFormat(VideoFormat::NV12, sizes[0].w, sizes[0].h, sizes[0].interval);
	th_ = std::thread([this] { Thread(); });
}

VCamFilter::~VCamFilter()
{
	SetEvent(stop_);
	if (th_.joinable())
		th_.join();
	CloseHandle(start_);
	CloseHandle(stop_);
	InterlockedDecrement(&g_vcamLocks);
}

const wchar_t *VCamFilter::FilterName() const
{
	return MYOBS_VCAM_NAME_W;
}

STDMETHODIMP VCamFilter::Pause()
{
	HRESULT hr = OutputFilter::Pause();
	if (FAILED(hr))
		return hr;
	InterlockedExchange(&active_, 1);
	SetEvent(start_);
	return S_OK;
}

STDMETHODIMP VCamFilter::Run(REFERENCE_TIME tStart)
{
	InterlockedExchange64(&streamStart_, (LONGLONG)tStart);
	InterlockedExchange(&active_, 1);
	SetEvent(start_);
	return OutputFilter::Run(tStart);
}

STDMETHODIMP VCamFilter::Stop()
{
	InterlockedExchange(&active_, 0);
	return OutputFilter::Stop();
}

uint64_t VCamFilter::GetTime()
{
	if (!!clock) {
		REFERENCE_TIME rt;
		if (SUCCEEDED(clock->GetTime(&rt)))
			return (uint64_t)rt;
	}
	return Now100ns();
}

void VCamFilter::Thread()
{
	HANDLE h[2] = {start_, stop_};
	if (WaitForMultipleObjects(2, h, FALSE, INFINITE) != WAIT_OBJECT_0)
		return;
	timeBeginPeriod(1);
	uint64_t cur = Now100ns();
	/* Sample times are STREAM time (reference clock minus the graph's start), what every renderer schedules
	 * on: with raw clock time the samples look days ahead and a player (or our own test graph) shows one frame
	 * and waits. The first frame leaves at the stream time of now, the next ones one interval apart. */
	const uint64_t clockBase = GetTime();
	uint64_t filterTime = (uint64_t)InterlockedCompareExchange64(&streamStart_, 0, 0);
	while (WaitForSingleObject(stop_, 0) == WAIT_TIMEOUT) {
		uint64_t interval = (uint64_t)GetInterval();
		if (interval < 50000 || interval > 10000000)
			interval = kInterval30;
		if (active_)
			Frame(filterTime, interval);
		else
			reader_.Close(); /* stopped: the shared memory is let go */
		cur += interval;
		const uint64_t now = Now100ns();
		if (now > cur + 4 * interval) { /* far behind (the computer slept): no burst of frames */
			cur = now;
			filterTime = (uint64_t)InterlockedCompareExchange64(&streamStart_, 0, 0) + (GetTime() - clockBase);
		}
		Sleep100nsUntil(cur);
		filterTime += interval;
	}
	timeEndPeriod(1);
}

void VCamFilter::Frame(uint64_t ts, uint64_t interval)
{
	const int cx = GetCX(), cy = GetCY();
	if (cx < 2 || cy < 2)
		return;
	const VideoFormat format = GetVideoFormat();
	uint8_t *ptr = nullptr;
	if (!LockSampleData(&ptr))
		return;
	const size_t pixels = (size_t)cx * cy;
	if (format == VideoFormat::NV12) {
		reader_.Fill(myobs_vcam::Nv12Out(ptr, (uint32_t)cx, (uint32_t)cy));
	} else {
		nv12_.resize(pixels * 3 / 2);
		reader_.Fill(myobs_vcam::Nv12Out(nv12_.data(), (uint32_t)cx, (uint32_t)cy));
		const uint8_t *y = nv12_.data(), *uv = nv12_.data() + pixels;
		if (format == VideoFormat::I420) {
			std::memcpy(ptr, y, pixels);
			uint8_t *u = ptr + pixels, *v = u + pixels / 4;
			for (size_t i = 0; i < pixels / 4; i++) {
				u[i] = uv[2 * i];
				v[i] = uv[2 * i + 1];
			}
		} else { /* YUY2: Y0 U Y1 V */
			for (int r = 0; r < cy; r++) {
				const uint8_t *yr = y + (size_t)r * cx, *uvr = uv + (size_t)(r / 2) * cx;
				uint8_t *o = ptr + (size_t)r * cx * 2;
				for (int c = 0; c < cx; c += 2) {
					o[2 * c] = yr[c];
					o[2 * c + 1] = uvr[c];
					o[2 * c + 2] = yr[c + 1];
					o[2 * c + 3] = uvr[c + 1];
				}
			}
		}
	}
	UnlockSampleData((long long)ts, (long long)(ts + interval));
}
