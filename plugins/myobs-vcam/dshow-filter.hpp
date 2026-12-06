/* The DirectShow source filter «MyOBS Camera»: a capture source for applications that use DirectShow
 * (Windows 10, and Windows 11 when the Media Foundation camera cannot be made). Built on libdshowcapture's
 * output filter (third_party/libdshowcapture-output, LGPL-2.1+) like the OBS Studio virtual camera; the
 * frame loop follows OBS's plugins/win-dshow/virtualcam-module/virtualcam-filter.cpp (GPL-2.0+), with
 * MyOBS's own shared memory and placeholder. */
#pragma once

#include <windows.h>

#include <source/output-filter.hpp>

#include "common/vcam-shm.hpp"

#include <thread>
#include <vector>

class VCamFilter : public DShow::OutputFilter {
public:
	VCamFilter();
	~VCamFilter() override;

	STDMETHODIMP Pause() override;
	STDMETHODIMP Run(REFERENCE_TIME tStart) override;
	STDMETHODIMP Stop() override;

protected:
	const wchar_t *FilterName() const override;

private:
	void Thread();
	void Frame(uint64_t ts, uint64_t interval);
	uint64_t GetTime();

	std::thread th_;
	HANDLE start_ = nullptr, stop_ = nullptr;
	volatile LONG active_ = 0;
	volatile LONGLONG streamStart_ = 0; /* the graph's start time: sample times are counted from it */
	myobs_vcam::Reader reader_;
	std::vector<uint8_t> nv12_;
};
