/* Freeze watch: a thread of its own (it keeps running when the interface or the engine stops) that writes a
 * dump of every thread (crashdump::WriteHang: %LOCALAPPDATA%\MyOBS\crashes\myobs-hang-<time>.dmp + .txt
 * with the log) when
 *   - the interface thread did not answer for 5 s (uiwatch only sees the pauses it lived through: a thread
 *     stuck for good never comes back to say so), or
 *   - the engine drew no frame for 5 s (the graphics thread stuck: the picture on air stands still).
 * One dump per freeze, at most 5 per start; when the freeze ends the log says how long it lasted - so a 12-hour
 * show leaves the evidence of what stopped it, with the stacks. */
#pragma once

#ifdef _WIN32
#include "crashdump.hpp"

#include <obs.h>

#include <QCoreApplication>
#include <QObject>
#include <QTimer>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>

namespace hangwatch {

class Watch {
public:
	static constexpr int kFreezeMs = 5000;
	static constexpr int kMaxDumps = 5;

	~Watch() { Stop(); }

	/* UI thread, once the engine runs */
	void Start()
	{
		if (thread_.joinable())
			return;
		beat_ = new QTimer(QCoreApplication::instance());
		beat_->setInterval(200);
		QObject::connect(beat_, &QTimer::timeout, [this]() { uiNs_ = Now(); });
		beat_->start();
		uiNs_ = Now();
		thread_ = std::thread([this]() { Run(); });
	}

	/* UI thread; before the engine shuts down (no frames then is not a freeze) */
	void Stop()
	{
		if (beat_) {
			beat_->stop();
			delete beat_;
			beat_ = nullptr;
		}
		{
			std::lock_guard<std::mutex> l(m_);
			quit_ = true;
		}
		cv_.notify_all();
		if (thread_.joinable())
			thread_.join();
	}

	int Dumps() const { return dumps_.load(); }

private:
	static int64_t Now()
	{
		return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
	}

	void Run()
	{
		uint32_t frames = obs_get_total_frames();
		int64_t framesAt = Now();
		bool uiFrozen = false, engineFrozen = false;
		int64_t uiFrozenAt = 0, engineFrozenAt = 0;
		std::unique_lock<std::mutex> l(m_);
		while (!cv_.wait_for(l, std::chrono::milliseconds(250), [this]() { return quit_; })) {
			const int64_t now = Now();
			/* the interface */
			const int64_t silent = now - uiNs_.load();
			if (silent > kFreezeMs && !uiFrozen) {
				uiFrozen = true;
				uiFrozenAt = now - silent;
				blog(LOG_ERROR, "[MyOBS freeze] the interface has not answered for %lld ms", (long long)silent);
				Dump("the interface did not answer for 5 s (stacks of every thread: the UI thread is the stuck one)");
			} else if (silent < 1000 && uiFrozen) {
				uiFrozen = false;
				blog(LOG_WARNING, "[MyOBS freeze] the interface is back after %lld ms", (long long)(now - uiFrozenAt));
			}
			/* the engine: frames still drawn */
			const uint32_t f = obs_get_total_frames();
			if (f != frames) {
				frames = f;
				framesAt = now;
				if (engineFrozen) {
					engineFrozen = false;
					blog(LOG_WARNING, "[MyOBS freeze] the engine draws again after %lld ms", (long long)(now - engineFrozenAt));
				}
			} else if (now - framesAt > kFreezeMs && !engineFrozen && obs_get_video()) {
				engineFrozen = true;
				engineFrozenAt = framesAt;
				blog(LOG_ERROR, "[MyOBS freeze] the engine has drawn no frame for %lld ms", (long long)(now - framesAt));
				Dump("the engine drew no frame for 5 s (the picture on air stands still; see the graphics thread)");
			}
		}
	}

	void Dump(const char *what)
	{
		if (dumps_.fetch_add(1) >= kMaxDumps)
			return;
		crashdump::WriteHang(what);
	}

	std::thread thread_;
	std::mutex m_;
	std::condition_variable cv_;
	bool quit_ = false;
	std::atomic<int64_t> uiNs_{0};
	std::atomic<int> dumps_{0};
	QTimer *beat_ = nullptr;
};

} // namespace hangwatch
#endif
