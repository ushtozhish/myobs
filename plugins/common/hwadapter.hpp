/* «Decode video on»: which graphics card decodes a video stream (header-only, shared by the plugins
 * myobs-net (SRT / URL), myobs-clip (clips), obs-vdoninja (calls) and the program).
 *
 * Setting "decode_on" (int) of a source:
 *   -1 = Auto: the graphics card that draws the program (libobs' adapter, obs_video_info.adapter);
 *   -2 = the processor (no hardware decoding);
 *   0… = DXGI adapter number (IDXGIFactory1::EnumAdapters1 order, the number FFmpeg's D3D11VA device
 *        takes as its device string).
 * Older settings: "hw_decode" = false means the processor.
 *
 * Every hardware-decoded frame is copied to system memory (av_hwframe_transfer_data) before libobs gets it,
 * so a decoder on another card than the one that draws is correct: the picture goes card -> memory -> the
 * drawing card. The extra cost is that copy over the bus; the window says so in one line.
 * dxgi.dll is loaded at run time: no link library. */
#pragma once

#include <obs.h>

#include <string>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <dxgi.h>
#endif

#ifndef QT_TRANSLATE_NOOP
#define QT_TRANSLATE_NOOP(scope, x) x
#endif

namespace myobs::hw {

constexpr int kAuto = -1;
constexpr int kCpu = -2;
constexpr const char *kSetting = "decode_on";

struct Adapter {
	int index = 0;     // DXGI number
	std::string name;  // «NVIDIA GeForce RTX 2080 SUPER»
	unsigned vendor = 0;
	unsigned long long dedicatedMb = 0;
	unsigned long luidLow = 0;
	long luidHigh = 0;
};

/* the graphics cards of this computer (software renderers left out unless asked: a machine without a GPU, CI,
 * has only «Microsoft Basic Render Driver»); empty off Windows */
inline std::vector<Adapter> Adapters(bool withSoftware = false)
{
	std::vector<Adapter> list;
#ifdef _WIN32
	HMODULE dxgi = LoadLibraryW(L"dxgi.dll");
	if (!dxgi)
		return list;
	using CreateFactory1 = HRESULT(WINAPI *)(REFIID, void **);
	auto create = reinterpret_cast<CreateFactory1>(GetProcAddress(dxgi, "CreateDXGIFactory1"));
	IDXGIFactory1 *factory = nullptr;
	if (create && SUCCEEDED(create(__uuidof(IDXGIFactory1), reinterpret_cast<void **>(&factory))) && factory) {
		for (UINT i = 0;; i++) {
			IDXGIAdapter1 *a = nullptr;
			if (factory->EnumAdapters1(i, &a) == DXGI_ERROR_NOT_FOUND || !a)
				break;
			DXGI_ADAPTER_DESC1 d = {};
			if (SUCCEEDED(a->GetDesc1(&d)) && (withSoftware || (!(d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) && d.VendorId != 0x1414))) {
				Adapter x;
				x.index = (int)i;
				const int n = WideCharToMultiByte(CP_UTF8, 0, d.Description, -1, nullptr, 0, nullptr, nullptr);
				if (n > 1) {
					x.name.resize((size_t)n - 1);
					WideCharToMultiByte(CP_UTF8, 0, d.Description, -1, x.name.data(), n, nullptr, nullptr);
				}
				x.vendor = d.VendorId;
				x.dedicatedMb = (unsigned long long)(d.DedicatedVideoMemory / (1024 * 1024));
				x.luidLow = d.AdapterLuid.LowPart;
				x.luidHigh = d.AdapterLuid.HighPart;
				list.push_back(x);
			}
			a->Release();
		}
		factory->Release();
	}
	FreeLibrary(dxgi);
#else
	(void)withSoftware;
#endif
	return list;
}

/* the DXGI number libobs draws on */
inline int RenderAdapter()
{
	obs_video_info ovi = {};
	return obs_get_video_info(&ovi) ? (int)ovi.adapter : 0;
}

inline std::string AdapterName(int index)
{
	for (const Adapter &a : Adapters(true))
		if (a.index == index)
			return a.name;
	return std::string();
}

/* the choice of a source; older "hw_decode" = false is the processor */
inline int Choice(obs_data_t *s)
{
	if (obs_data_has_user_value(s, kSetting))
		return (int)obs_data_get_int(s, kSetting);
	if (obs_data_has_user_value(s, "hw_decode") && !obs_data_get_bool(s, "hw_decode"))
		return kCpu;
	return kAuto;
}

/* the adapter a choice decodes on: -1 for the processor */
inline int Resolve(int choice)
{
	if (choice == kCpu)
		return -1;
	if (choice == kAuto)
		return RenderAdapter();
	return choice;
}

/* FFmpeg's D3D11VA device string for a choice ("" = FFmpeg's default device; the processor: not asked) */
inline std::string DeviceString(int choice)
{
	const int a = Resolve(choice);
	return a < 0 ? std::string() : std::to_string(a);
}

/* decoded on another card than the one that draws: the frame crosses the bus through system memory */
inline bool CrossesCards(int choice)
{
	const int a = Resolve(choice);
	return a >= 0 && a != RenderAdapter();
}

/* the property «Decode video on: Auto / the processor / <card>…» (the program adds the drawing card's name to
 * «Auto»); the old check box "hw_decode" is not shown any more */
inline obs_property_t *AddProperty(obs_properties_t *props)
{
	obs_property_t *p = obs_properties_add_list(props, kSetting, QT_TRANSLATE_NOOP("Plugins", "Decode video on"), OBS_COMBO_TYPE_LIST,
						    OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, QT_TRANSLATE_NOOP("Plugins", "Auto — the graphics card that draws the program"), kAuto);
	obs_property_list_add_int(p, QT_TRANSLATE_NOOP("Plugins", "Processor (CPU)"), kCpu);
	for (const Adapter &a : Adapters())
		obs_property_list_add_int(p, a.name.c_str(), a.index);
	obs_property_set_long_description(
		p, QT_TRANSLATE_NOOP("Plugins", "Hardware decoding (D3D11VA) on the chosen graphics card: less load on the processor. Another card than the one that draws the program copies every frame through memory."));
	return p;
}

} // namespace myobs::hw
