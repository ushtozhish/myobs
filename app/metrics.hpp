/* Show metrics: one line a second into %LOCALAPPDATA%\MyOBS\metrics\metrics-<start time>.csv for the whole
 * run - what a long show (12 hours) leaves behind to see where it got slow, what grew, what dropped:
 *   time, seconds since the start, render time and the frame budget (ms), frames drawn / late / skipped by the
 *   encoder (totals), CPU (all / MyOBS) and GPU load (%), UI stalls and the longest (ms), the program's
 *   memory (private / working set, MB), handles, GDI objects, threads, freeze dumps written, and every
 *   active output: name frames-dropped/frames-total, congestion %.
 * About 200 bytes a second: 12 hours ≈ 9 MB. The newest 30 files are kept. */
#pragma once

#ifdef _WIN32
#include "sysload.hpp"
#include "uiwatch.hpp"

#include <obs.h>
#include <util/platform.h>

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QStandardPaths>
#include <QString>

#include <windows.h>
#include <psapi.h>
#include <tlhelp32.h>

#include <atomic>
#include <cstdio>
#include <thread>
#include <string>

namespace metrics {

class Recorder {
public:
	~Recorder()
	{
		if (f_)
			std::fclose(f_);
	}

	QString Path() const { return path_; }

	/* UI thread, from the status timer (any rate: one line a second) */
	void Sample(const SysLoad &sys, int freezeDumps)
	{
		const qint64 now = QDateTime::currentMSecsSinceEpoch();
		if (now - lastMs_ < 1000)
			return;
		lastMs_ = now;
		if (!f_ && !Open())
			return;
		obs_video_info ovi = {};
		obs_get_video_info(&ovi);
		const double budget = ovi.fps_num ? 1000.0 * ovi.fps_den / ovi.fps_num : 0.0;
		video_t *video = obs_get_video();
		PROCESS_MEMORY_COUNTERS_EX mem = {};
		GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS *)&mem, sizeof(mem));
		DWORD handles = 0;
		GetProcessHandleCount(GetCurrentProcess(), &handles);
		const DWORD gdi = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
		if (++threadsEvery_ >= 10) { /* a thread snapshot is not free (seconds on a busy machine): every 10 s, off the
					      * interface thread; the line shows the last count */
			threadsEvery_ = 0;
			static std::atomic<DWORD> counted{0};
			static std::atomic<bool> counting{false};
			if (!counting.exchange(true))
				std::thread([]() {
					counted = CountThreads();
					counting = false;
				}).detach();
			threads_ = counted.load();
		}
		const uiwatch::Stats ui = uiwatch::Watchdog::Get().GetStats();
		std::string outs;
		obs_enum_outputs(
			[](void *p, obs_output_t *o) {
				if (!obs_output_active(o))
					return true;
				auto *s = static_cast<std::string *>(p);
				char buf[256];
				std::snprintf(buf, sizeof(buf), "%s%s %d/%d %.0f%%", s->empty() ? "" : "; ", obs_output_get_name(o),
					      obs_output_get_frames_dropped(o), obs_output_get_total_frames(o), obs_output_get_congestion(o) * 100.0);
				*s += buf;
				return true;
			},
			&outs);
		for (char &c : outs)
			if (c == ',' || c == '\n')
				c = ' ';
		std::fprintf(f_, "%s,%lld,%.2f,%.2f,%u,%u,%u,%.0f,%.0f,%.0f,%llu,%.0f,%.1f,%.1f,%lu,%lu,%lu,%d,%s\n",
			     QDateTime::currentDateTime().toString("yyyy-MM-dd HH:mm:ss").toUtf8().constData(), (long long)((now - startMs_) / 1000),
			     obs_get_average_frame_time_ns() / 1e6, budget, obs_get_total_frames(), obs_get_lagged_frames(),
			     video ? video_output_get_skipped_frames(video) : 0u, sys.cpu, sys.myobsCpu, sys.gpu, (unsigned long long)ui.stalls,
			     ui.longestMs, mem.PrivateUsage / 1048576.0, mem.WorkingSetSize / 1048576.0, (unsigned long)handles, (unsigned long)gdi,
			     (unsigned long)threads_, freezeDumps, outs.c_str());
		if (++flushEvery_ >= 10) { /* on disk at least every 10 s (a crash loses at most that) */
			flushEvery_ = 0;
			std::fflush(f_);
		}
	}

private:
	bool Open()
	{
		if (failed_)
			return false;
		const QString dir = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + "/MyOBS/metrics";
		QDir().mkpath(dir);
		/* the newest 30 are kept */
		const QFileInfoList old = QDir(dir).entryInfoList({"metrics-*.csv"}, QDir::Files, QDir::Time);
		for (int i = 29; i < old.size(); i++)
			QFile::remove(old[i].absoluteFilePath());
		path_ = dir + "/metrics-" + QDateTime::currentDateTime().toString("yyyy-MM-dd_HH-mm-ss") + ".csv";
		f_ = _wfopen(reinterpret_cast<const wchar_t *>(QDir::toNativeSeparators(path_).utf16()), L"w");
		if (!f_) {
			failed_ = true;
			return false;
		}
		startMs_ = QDateTime::currentMSecsSinceEpoch();
		std::fputs("time,seconds,render_ms,budget_ms,frames,late_frames,encoder_skipped,cpu_all,cpu_myobs,gpu,ui_stalls,ui_longest_ms,"
			   "private_mb,working_set_mb,handles,gdi,threads,freeze_dumps,outputs\n",
			   f_);
		blog(LOG_INFO, "[MyOBS metrics] %s", path_.toUtf8().constData());
		return true;
	}

	static DWORD CountThreads()
	{
		HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
		if (snap == INVALID_HANDLE_VALUE)
			return 0;
		DWORD n = 0;
		const DWORD me = GetCurrentProcessId();
		THREADENTRY32 te = {};
		te.dwSize = sizeof(te);
		for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te))
			if (te.th32OwnerProcessID == me)
				n++;
		CloseHandle(snap);
		return n;
	}

	FILE *f_ = nullptr;
	QString path_;
	bool failed_ = false;
	qint64 lastMs_ = 0, startMs_ = 0;
	int threadsEvery_ = 10, flushEvery_ = 0;
	DWORD threads_ = 0;
};

} // namespace metrics
#endif
