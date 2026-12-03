/* MyOBS: load of the computer for the status line (header-only).
 * Measured on its own thread twice a second: the GPU counters of Windows (PDH) take 50-150 ms to collect on a
 * machine with many processes, which on the UI thread was a pause of the buttons every half second.
 * CPU: whole machine (GetSystemTimes) and MyOBS itself (libobs os_cpu_usage_info).
 * GPU: 3D engine utilization of the render GPU, from the Windows "GPU Engine" counters (PDH,
 *      the same numbers Task Manager shows), summed over all processes; video encoder (NVENC) apart.
 *      Every graphics card also apart, with its name (3D, video encoder, video decoder): «Аналитика».
 * pdh.dll is loaded at run time: no extra link libraries. */
#pragma once

#include <util/platform.h>
#include <util/threading.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "hwadapter.hpp" /* the graphics cards by name (DXGI), to name the PDH counters' adapters */

#ifdef _WIN32
#include <windows.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <vector>
#endif

class SysLoad {
public:
	SysLoad()
	{
		thread_ = std::thread([this]() {
			os_set_thread_name("myobs-sysload");
			Init();
			std::unique_lock<std::mutex> lock(m_);
			while (!quit_) {
				lock.unlock();
				Measure();
				lock.lock();
				wake_.wait_for(lock, std::chrono::milliseconds(500), [this]() { return quit_; });
			}
			lock.unlock();
			Done();
		});
	}
	~SysLoad()
	{
		{
			std::lock_guard<std::mutex> lock(m_);
			quit_ = true;
		}
		wake_.notify_all();
		if (thread_.joinable())
			thread_.join();
	}
	SysLoad(const SysLoad &) = delete;
	SysLoad &operator=(const SysLoad &) = delete;

	/* UI thread, about twice a second: the latest values of the measuring thread; percent, -1 if unknown */
	void Sample()
	{
		cpu = cpu_.load();
		myobsCpu = myobsCpu_.load();
		gpu = gpu_.load();
		encoder = encoder_.load();
		std::lock_guard<std::mutex> lock(gpusMutex_);
		gpus = gpus_;
	}

	/* one graphics card: its name and its engines' load, percent (-1 unknown) */
	struct Gpu {
		std::string name;
		double d3 = -1.0, encode = -1.0, decode = -1.0;
	};

	double cpu = -1.0, myobsCpu = -1.0, gpu = -1.0, encoder = -1.0;
	std::vector<Gpu> gpus;

private:
	std::thread thread_;
	std::mutex m_;
	std::condition_variable wake_;
	bool quit_ = false;
	std::atomic<double> cpu_{-1.0}, myobsCpu_{-1.0}, gpu_{-1.0}, encoder_{-1.0};
	std::mutex gpusMutex_;
	std::vector<Gpu> gpus_;

	/* the measuring thread */
	void Init()
	{
		proc_ = os_cpu_usage_info_start();
#ifdef _WIN32
		pdh_ = LoadLibraryW(L"pdh.dll");
		if (pdh_) {
			open_ = (OpenFn)GetProcAddress(pdh_, "PdhOpenQueryW");
			add_ = (AddFn)GetProcAddress(pdh_, "PdhAddEnglishCounterW");
			collect_ = (CollectFn)GetProcAddress(pdh_, "PdhCollectQueryData");
			array_ = (ArrayFn)GetProcAddress(pdh_, "PdhGetFormattedCounterArrayW");
			close_ = (CloseFn)GetProcAddress(pdh_, "PdhCloseQuery");
			if (open_ && add_ && collect_ && array_ && close_ && open_(nullptr, 0, &query_) == ERROR_SUCCESS) {
				add_(query_, L"\\GPU Engine(*engtype_3D)\\Utilization Percentage", 0, &gpu3d_);
				add_(query_, L"\\GPU Engine(*engtype_VideoEncode)\\Utilization Percentage", 0, &gpuEnc_);
				add_(query_, L"\\GPU Engine(*engtype_VideoDecode)\\Utilization Percentage", 0, &gpuDec_);
				collect_(query_);
			}
		}
		FILETIME i, k, u;
		if (GetSystemTimes(&i, &k, &u)) {
			lastIdle_ = Ticks(i);
			lastTotal_ = Ticks(k) + Ticks(u);
		}
#endif
	}
	void Done()
	{
		os_cpu_usage_info_destroy(proc_);
#ifdef _WIN32
		if (query_ && close_)
			close_(query_);
		if (pdh_)
			FreeLibrary(pdh_);
#endif
	}

	void Measure()
	{
		myobsCpu_ = proc_ ? os_cpu_usage_info_query(proc_) : -1.0;
#ifdef _WIN32
		FILETIME i, k, u;
		if (GetSystemTimes(&i, &k, &u)) {
			const ULONGLONG idle = Ticks(i), total = Ticks(k) + Ticks(u);
			const ULONGLONG dt = total - lastTotal_;
			cpu_ = dt ? 100.0 * (double)(dt - (idle - lastIdle_)) / (double)dt : -1.0;
			lastIdle_ = idle;
			lastTotal_ = total;
		}
		if (query_ && collect_(query_) == ERROR_SUCCESS) {
			std::vector<std::pair<std::wstring, double>> d3, enc, dec;
			gpu_ = MaxPerAdapter(gpu3d_, &d3);
			encoder_ = MaxPerAdapter(gpuEnc_, &enc);
			MaxPerAdapter(gpuDec_, &dec);
			if (adapters_.empty())
				adapters_ = myobs::hw::Adapters();
			std::vector<Gpu> list;
			for (const myobs::hw::Adapter &a : adapters_) {
				wchar_t key[64];
				swprintf(key, 64, L"luid_0x%08X_0x%08X", (unsigned)a.luidHigh, (unsigned)a.luidLow);
				auto find = [&key](const std::vector<std::pair<std::wstring, double>> &v) {
					for (const auto &x : v)
						if (_wcsicmp(x.first.c_str(), key) == 0)
							return std::min(100.0, x.second);
					return 0.0;
				};
				list.push_back({a.name, find(d3), find(enc), find(dec)});
			}
			std::lock_guard<std::mutex> lock(gpusMutex_);
			gpus_ = std::move(list);
		}
#endif
	}

	os_cpu_usage_info_t *proc_ = nullptr;
#ifdef _WIN32
	using OpenFn = PDH_STATUS(WINAPI *)(LPCWSTR, DWORD_PTR, PDH_HQUERY *);
	using AddFn = PDH_STATUS(WINAPI *)(PDH_HQUERY, LPCWSTR, DWORD_PTR, PDH_HCOUNTER *);
	using CollectFn = PDH_STATUS(WINAPI *)(PDH_HQUERY);
	using ArrayFn = PDH_STATUS(WINAPI *)(PDH_HCOUNTER, DWORD, LPDWORD, LPDWORD, PPDH_FMT_COUNTERVALUE_ITEM_W);
	using CloseFn = PDH_STATUS(WINAPI *)(PDH_HQUERY);

	static ULONGLONG Ticks(const FILETIME &f) { return ((ULONGLONG)f.dwHighDateTime << 32) | f.dwLowDateTime; }

	/* instances are "pid_N_luid_0x..._0x..._phys_0_eng_M_engtype_3D": sum per adapter (luid), take the
	 * busiest adapter (the render GPU) */
	double MaxPerAdapter(PDH_HCOUNTER c, std::vector<std::pair<std::wstring, double>> *perAdapter = nullptr)
	{
		if (!c)
			return -1.0;
		DWORD bytes = 0, count = 0;
		if (array_(c, PDH_FMT_DOUBLE, &bytes, &count, nullptr) != PDH_MORE_DATA || !bytes)
			return 0.0;
		std::vector<BYTE> buf(bytes);
		auto *items = reinterpret_cast<PPDH_FMT_COUNTERVALUE_ITEM_W>(buf.data());
		if (array_(c, PDH_FMT_DOUBLE, &bytes, &count, items) != ERROR_SUCCESS)
			return -1.0;
		std::vector<std::pair<std::wstring, double>> sums;
		for (DWORD n = 0; n < count; n++) {
			if (items[n].FmtValue.CStatus != PDH_CSTATUS_VALID_DATA && items[n].FmtValue.CStatus != PDH_CSTATUS_NEW_DATA)
				continue;
			std::wstring name = items[n].szName ? items[n].szName : L"";
			const size_t a = name.find(L"luid_");
			const size_t b = name.find(L"_phys", a == std::wstring::npos ? 0 : a);
			const std::wstring luid = a == std::wstring::npos ? L"" : name.substr(a, b == std::wstring::npos ? std::wstring::npos : b - a);
			bool found = false;
			for (auto &s : sums)
				if (s.first == luid) {
					s.second += items[n].FmtValue.doubleValue;
					found = true;
					break;
				}
			if (!found)
				sums.push_back({luid, items[n].FmtValue.doubleValue});
		}
		double best = 0.0;
		for (auto &s : sums)
			best = std::max(best, s.second);
		if (perAdapter)
			*perAdapter = sums;
		return std::min(100.0, best);
	}

	HMODULE pdh_ = nullptr;
	OpenFn open_ = nullptr;
	AddFn add_ = nullptr;
	CollectFn collect_ = nullptr;
	ArrayFn array_ = nullptr;
	CloseFn close_ = nullptr;
	PDH_HQUERY query_ = nullptr;
	PDH_HCOUNTER gpu3d_ = nullptr, gpuEnc_ = nullptr, gpuDec_ = nullptr;
	std::vector<myobs::hw::Adapter> adapters_;
	ULONGLONG lastIdle_ = 0, lastTotal_ = 0;
#endif
};
