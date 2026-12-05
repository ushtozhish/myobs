// VB-CABLE for the virtual camera's sound: finding its two ends and giving them one format (48 kHz stereo).
//
// The format is the endpoint's shared-mode format, the one the Sound control panel sets («Дополнительно →
// Формат по умолчанию»). Windows has no documented call for it; the Sound control panel itself and many
// audio tools use the PolicyConfig interface of the audio service, as here. It needs no administrator.
// Where it fails, the sound still works (MyOBS plays 48 kHz float and Windows converts to whatever the cable
// is set to); the outputs page says what happened.
#include "vcam.hpp"

#ifdef _WIN32
#include <windows.h>
#include <mmdeviceapi.h>
#include <mmreg.h>
#include <ks.h>
#include <ksmedia.h>
#include <functiondiscoverykeys_devpkey.h>
#endif

#include <cstdio>
#include <string>

namespace myobs {

#ifdef _WIN32

namespace {

std::string Utf8(const wchar_t *w)
{
	if (!w)
		return {};
	const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
	std::string s(n > 0 ? n - 1 : 0, '\0');
	if (n > 1)
		WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
	return s;
}

std::wstring Wide(const std::string &s)
{
	const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
	std::wstring w(n > 0 ? n - 1 : 0, L'\0');
	if (n > 1)
		MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
	return w;
}

struct Com {
	HRESULT hr;
	Com() : hr(CoInitializeEx(nullptr, COINIT_MULTITHREADED)) {}
	~Com()
	{
		if (SUCCEEDED(hr))
			CoUninitialize();
	}
};

/* the audio service's policy interface (undocumented; the same since Windows 7) */
struct DECLSPEC_UUID("f8679f50-850a-41cf-9c72-430f290290c8") IPolicyConfig : public IUnknown {
	virtual HRESULT STDMETHODCALLTYPE GetMixFormat(PCWSTR, WAVEFORMATEX **) = 0;
	virtual HRESULT STDMETHODCALLTYPE GetDeviceFormat(PCWSTR, INT, WAVEFORMATEX **) = 0;
	virtual HRESULT STDMETHODCALLTYPE ResetDeviceFormat(PCWSTR) = 0;
	virtual HRESULT STDMETHODCALLTYPE SetDeviceFormat(PCWSTR, WAVEFORMATEX *, WAVEFORMATEX *) = 0;
	virtual HRESULT STDMETHODCALLTYPE GetProcessingPeriod(PCWSTR, INT, PINT64, PINT64) = 0;
	virtual HRESULT STDMETHODCALLTYPE SetProcessingPeriod(PCWSTR, PINT64) = 0;
	virtual HRESULT STDMETHODCALLTYPE GetShareMode(PCWSTR, void *) = 0;
	virtual HRESULT STDMETHODCALLTYPE SetShareMode(PCWSTR, void *) = 0;
	virtual HRESULT STDMETHODCALLTYPE GetPropertyValue(PCWSTR, const PROPERTYKEY &, PROPVARIANT *) = 0;
	virtual HRESULT STDMETHODCALLTYPE SetPropertyValue(PCWSTR, const PROPERTYKEY &, PROPVARIANT *) = 0;
	virtual HRESULT STDMETHODCALLTYPE SetDefaultEndpoint(PCWSTR, ERole) = 0;
	virtual HRESULT STDMETHODCALLTYPE SetEndpointVisibility(PCWSTR, INT) = 0;
};
const CLSID kPolicyConfigClient = {0x870af99c, 0x171d, 0x4f9e, {0xaf, 0x0d, 0xe6, 0x3d, 0xf4, 0x0c, 0x2b, 0xc9}};

/* a device whose name has all the words; the exact VB-Audio name first */
void Find(IMMDeviceEnumerator *en, EDataFlow flow, const wchar_t *exact, const wchar_t *a, const wchar_t *b, std::string &id,
	  std::string &name)
{
	IMMDeviceCollection *list = nullptr;
	if (FAILED(en->EnumAudioEndpoints(flow, DEVICE_STATE_ACTIVE, &list)))
		return;
	UINT count = 0;
	list->GetCount(&count);
	int best = 0;
	for (UINT i = 0; i < count; i++) {
		IMMDevice *dev = nullptr;
		if (FAILED(list->Item(i, &dev)))
			continue;
		IPropertyStore *ps = nullptr;
		std::wstring fn;
		if (SUCCEEDED(dev->OpenPropertyStore(STGM_READ, &ps))) {
			PROPVARIANT pv;
			PropVariantInit(&pv);
			if (SUCCEEDED(ps->GetValue(PKEY_Device_FriendlyName, &pv)) && pv.vt == VT_LPWSTR)
				fn = pv.pwszVal;
			PropVariantClear(&pv);
			ps->Release();
		}
		int score = 0;
		if (fn.find(exact) == 0)
			score = 2;
		else if (fn.find(a) != std::wstring::npos && fn.find(b) != std::wstring::npos)
			score = 1;
		if (score > best) {
			LPWSTR wid = nullptr;
			if (SUCCEEDED(dev->GetId(&wid))) {
				id = Utf8(wid);
				name = Utf8(fn.c_str());
				best = score;
				CoTaskMemFree(wid);
			}
		}
		dev->Release();
	}
	list->Release();
}

/* 48 kHz stereo; the bit depth stays what it was (16 / 24 / 32) */
bool Is48Stereo(const WAVEFORMATEX *f)
{
	return f && f->nSamplesPerSec == 48000 && f->nChannels == 2;
}

std::string SetOne(IPolicyConfig *pc, const std::string &id, const char *what)
{
	const std::wstring wid = Wide(id);
	WAVEFORMATEX *cur = nullptr;
	if (FAILED(pc->GetDeviceFormat(wid.c_str(), 0, &cur)) || !cur)
		return std::string(what) + ": format unknown";
	if (Is48Stereo(cur)) {
		CoTaskMemFree(cur);
		return "";
	}
	WAVEFORMATEXTENSIBLE f = {};
	const WORD bits = cur->wBitsPerSample == 32 || cur->wBitsPerSample == 24 ? cur->wBitsPerSample : 16;
	const bool isFloat = cur->wFormatTag == WAVE_FORMAT_IEEE_FLOAT ||
			     (cur->wFormatTag == WAVE_FORMAT_EXTENSIBLE && cur->cbSize >= 22 &&
			      IsEqualGUID(reinterpret_cast<WAVEFORMATEXTENSIBLE *>(cur)->SubFormat, KSDATAFORMAT_SUBTYPE_IEEE_FLOAT));
	CoTaskMemFree(cur);
	f.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
	f.Format.nChannels = 2;
	f.Format.nSamplesPerSec = 48000;
	f.Format.wBitsPerSample = bits;
	f.Format.nBlockAlign = (WORD)(2 * bits / 8);
	f.Format.nAvgBytesPerSec = 48000 * f.Format.nBlockAlign;
	f.Format.cbSize = 22;
	f.Samples.wValidBitsPerSample = bits;
	f.dwChannelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
	f.SubFormat = isFloat && bits == 32 ? KSDATAFORMAT_SUBTYPE_IEEE_FLOAT : KSDATAFORMAT_SUBTYPE_PCM;
	const HRESULT hr = pc->SetDeviceFormat(wid.c_str(), &f.Format, &f.Format);
	if (FAILED(hr)) {
		char b[96];
		std::snprintf(b, sizeof b, "%s: 0x%08lx", what, (unsigned long)hr);
		return b;
	}
	return "set";
}

} // namespace

CableInfo FindCable()
{
	CableInfo c;
	Com com;
	IMMDeviceEnumerator *en = nullptr;
	if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), (void **)&en)))
		return c;
	Find(en, eRender, L"CABLE Input (VB-Audio", L"CABLE", L"Input", c.renderId, c.renderName);
	Find(en, eCapture, L"CABLE Output (VB-Audio", L"CABLE", L"Output", c.captureId, c.captureName);
	en->Release();
	c.found = !c.renderId.empty();
	return c;
}

std::string EnsureCableFormat(const CableInfo &c)
{
	if (!c.found)
		return "failed: no cable";
	Com com;
	IPolicyConfig *pc = nullptr;
	if (FAILED(CoCreateInstance(kPolicyConfigClient, nullptr, CLSCTX_ALL, __uuidof(IPolicyConfig), (void **)&pc)) || !pc)
		return "failed: the audio service's settings are not reachable";
	std::string r1 = SetOne(pc, c.renderId, "CABLE Input");
	std::string r2 = c.captureId.empty() ? std::string() : SetOne(pc, c.captureId, "CABLE Output");
	pc->Release();
	const bool f1 = !r1.empty() && r1 != "set", f2 = !r2.empty() && r2 != "set";
	if (f1 || f2)
		return "failed: " + (f1 ? r1 : std::string()) + (f1 && f2 ? "; " : "") + (f2 ? r2 : std::string());
	return r1 == "set" || r2 == "set" ? "set" : "ok";
}

#else

CableInfo FindCable()
{
	return {};
}

std::string EnsureCableFormat(const CableInfo &)
{
	return "failed: Windows only";
}

#endif

} // namespace myobs
