/* myobs-vcam64.dll / myobs-vcam32.dll: the COM module of «MyOBS Camera».
 *   CLSID_MyobsVcamDShow - the DirectShow filter (VCamFilter), listed under «video capture sources»;
 *   CLSID_MyobsVcamMF    - the activator of the Media Foundation source (Windows 11 virtual camera).
 * Registration (HKLM, administrator; myobs-vcam-setup.exe or regsvr32 call these):
 *   DllRegisterServer        both classes and the DirectShow camera entry (like the OBS virtual camera)
 *   DllInstall(TRUE, L"mf")  both classes only: Windows 11, the Media Foundation camera is the one camera
 *                            and DirectShow applications reach it through the Frame Server (no double entry)
 *   DllUnregisterServer      everything. */
#include <windows.h>
#include <dshow.h>

#include "dshow-filter.hpp" /* vcam-protocol.h: the CLSIDs are defined in mf-source.cpp (initguid) */

#include <string>

volatile long g_vcamLocks = 0;
static HINSTANCE g_inst = nullptr;

HRESULT CreateMfActivator(REFIID riid, void **ppv);

namespace {

class Factory : public IClassFactory {
public:
	explicit Factory(const CLSID &c) : cls_(c) { InterlockedIncrement(&g_vcamLocks); }
	virtual ~Factory() { InterlockedDecrement(&g_vcamLocks); }

	STDMETHODIMP QueryInterface(REFIID riid, void **ppv) override
	{
		if (!ppv)
			return E_POINTER;
		if (riid == IID_IUnknown || riid == IID_IClassFactory) {
			*ppv = static_cast<IClassFactory *>(this);
			AddRef();
			return S_OK;
		}
		*ppv = nullptr;
		return E_NOINTERFACE;
	}
	STDMETHODIMP_(ULONG) AddRef() override { return (ULONG)InterlockedIncrement(&refs_); }
	STDMETHODIMP_(ULONG) Release() override
	{
		const LONG n = InterlockedDecrement(&refs_);
		if (!n)
			delete this;
		return (ULONG)n;
	}

	STDMETHODIMP CreateInstance(IUnknown *outer, REFIID riid, void **ppv) override
	{
		if (!ppv)
			return E_POINTER;
		*ppv = nullptr;
		if (outer)
			return CLASS_E_NOAGGREGATION;
		if (IsEqualCLSID(cls_, CLSID_MyobsVcamDShow)) {
			VCamFilter *f = new VCamFilter(); /* one reference */
			const HRESULT hr = f->QueryInterface(riid, ppv);
			f->Release();
			return hr;
		}
		if (IsEqualCLSID(cls_, CLSID_MyobsVcamMF))
			return CreateMfActivator(riid, ppv);
		return CLASS_E_CLASSNOTAVAILABLE;
	}
	STDMETHODIMP LockServer(BOOL lock) override
	{
		if (lock)
			InterlockedIncrement(&g_vcamLocks);
		else
			InterlockedDecrement(&g_vcamLocks);
		return S_OK;
	}

private:
	volatile LONG refs_ = 1;
	CLSID cls_;
};

DWORD Bytes(const wchar_t *s)
{
	return (DWORD)((wcslen(s) + 1) * sizeof(wchar_t));
}

std::wstring KeyOf(const CLSID &cls)
{
	wchar_t g[64];
	StringFromGUID2(cls, g, 64);
	return std::wstring(L"Software\\Classes\\CLSID\\") + g;
}

bool RegClass(const CLSID &cls, const wchar_t *desc)
{
	wchar_t file[MAX_PATH];
	if (!GetModuleFileNameW(g_inst, file, MAX_PATH))
		return false;
	const std::wstring key = KeyOf(cls);
	HKEY k = nullptr, sub = nullptr;
	if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, key.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &k, nullptr) != ERROR_SUCCESS)
		return false;
	RegSetValueExW(k, nullptr, 0, REG_SZ, (const BYTE *)desc, Bytes(desc));
	bool ok = RegCreateKeyExW(k, L"InprocServer32", 0, nullptr, 0, KEY_WRITE, nullptr, &sub, nullptr) == ERROR_SUCCESS;
	if (ok) {
		ok = RegSetValueExW(sub, nullptr, 0, REG_SZ, (const BYTE *)file, Bytes(file)) == ERROR_SUCCESS;
		RegSetValueExW(sub, L"ThreadingModel", 0, REG_SZ, (const BYTE *)L"Both", Bytes(L"Both"));
		RegCloseKey(sub);
	}
	RegCloseKey(k);
	return ok;
}

void UnregClass(const CLSID &cls)
{
	RegDeleteTreeW(HKEY_LOCAL_MACHINE, KeyOf(cls).c_str());
}

const REGPINTYPES kPinTypes[] = {{&MEDIATYPE_Video, &MEDIASUBTYPE_NV12}};
const REGFILTERPINS kPins = {nullptr, FALSE, TRUE, FALSE, FALSE, &CLSID_NULL, nullptr, 1, kPinTypes};

HRESULT DShowEntry(bool reg)
{
	const HRESULT co = CoInitialize(nullptr);
	IFilterMapper2 *fm = nullptr;
	HRESULT hr = CoCreateInstance(CLSID_FilterMapper2, nullptr, CLSCTX_INPROC_SERVER, IID_IFilterMapper2, (void **)&fm);
	if (SUCCEEDED(hr)) {
		if (reg) {
			REGFILTER2 rf2 = {};
			rf2.dwVersion = 1;
			rf2.dwMerit = MERIT_DO_NOT_USE;
			rf2.cPins = 1;
			rf2.rgPins = &kPins;
			IMoniker *mon = nullptr;
			hr = fm->RegisterFilter(CLSID_MyobsVcamDShow, MYOBS_VCAM_NAME_W, &mon, &CLSID_VideoInputDeviceCategory, nullptr, &rf2);
			if (mon)
				mon->Release();
		} else {
			hr = fm->UnregisterFilter(&CLSID_VideoInputDeviceCategory, nullptr, CLSID_MyobsVcamDShow);
		}
		fm->Release();
	}
	if (SUCCEEDED(co))
		CoUninitialize();
	return hr;
}

HRESULT Register(bool dshowEntry)
{
	if (!RegClass(CLSID_MyobsVcamDShow, MYOBS_VCAM_NAME_W) || !RegClass(CLSID_MyobsVcamMF, MYOBS_VCAM_NAME_W L" (Media Foundation)")) {
		UnregClass(CLSID_MyobsVcamDShow);
		UnregClass(CLSID_MyobsVcamMF);
		return SELFREG_E_CLASS;
	}
	if (dshowEntry) {
		const HRESULT hr = DShowEntry(true);
		if (FAILED(hr))
			return hr;
	} else {
		DShowEntry(false); /* a DirectShow entry of an earlier install goes */
	}
	return S_OK;
}

} // namespace

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID)
{
	if (reason == DLL_PROCESS_ATTACH) {
		g_inst = inst;
		DisableThreadLibraryCalls(inst);
	}
	return TRUE;
}

STDAPI DllGetClassObject(REFCLSID cls, REFIID riid, void **ppv)
{
	if (!ppv)
		return E_POINTER;
	*ppv = nullptr;
	if (!IsEqualCLSID(cls, CLSID_MyobsVcamDShow) && !IsEqualCLSID(cls, CLSID_MyobsVcamMF))
		return CLASS_E_CLASSNOTAVAILABLE;
	Factory *f = new Factory(cls);
	const HRESULT hr = f->QueryInterface(riid, ppv);
	f->Release();
	return hr;
}

STDAPI DllCanUnloadNow()
{
	return g_vcamLocks ? S_FALSE : S_OK;
}

STDAPI DllRegisterServer()
{
	return Register(true);
}

STDAPI DllUnregisterServer()
{
	DShowEntry(false);
	UnregClass(CLSID_MyobsVcamDShow);
	UnregClass(CLSID_MyobsVcamMF);
	return S_OK;
}

STDAPI DllInstall(BOOL install, LPCWSTR cmd)
{
	if (!install)
		return DllUnregisterServer();
	const bool mfOnly = cmd && _wcsicmp(cmd, L"mf") == 0;
	return Register(!mfOnly);
}
