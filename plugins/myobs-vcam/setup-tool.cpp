/* myobs-vcam-setup.exe - registers and removes «MyOBS Camera» (run by the installer / uninstaller as
 * administrator; also by the CI test).
 *
 *   install [--dshow]  Windows 11 (build 22000+): the Media Foundation virtual camera (MFCreateVirtualCamera,
 *                      for every user, kept over reboots). Browsers, Store apps and Media Foundation programs see
 *                      it directly, DirectShow programs through the Frame Server - one entry everywhere. If it
 *                      cannot be made (Frame Server off, an old build) or with --dshow: the DirectShow filter too.
 *                      Windows 10: the DirectShow filter, 64- and 32-bit.
 *   uninstall          removes all of it.
 *   status             what is registered and which devices Windows lists with «MyOBS» (DirectShow, MF).
 * HKLM\Software\MyOBS\VirtualCamera: Kind ("mf", "dshow", "mf+dshow"), Error - shown in MyOBS's outputs page. */
#include <windows.h>
#include <dshow.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfvirtualcamera.h>

#define MYOBS_VCAM_DEFINE_GUIDS /* the CLSIDs are defined here */
#include "common/vcam-protocol.h"

#include <cstdio>
#include <string>
#include <vector>

namespace {

typedef HRESULT(WINAPI *DllInstallFn)(BOOL, LPCWSTR);
typedef HRESULT(WINAPI *DllRegFn)();
typedef HRESULT(WINAPI *CreateVcamFn)(MFVirtualCameraType, MFVirtualCameraLifetime, MFVirtualCameraAccess, LPCWSTR, LPCWSTR,
				       const GUID *, ULONG, IMFVirtualCamera **);
typedef LONG(WINAPI *RtlGetVersionFn)(OSVERSIONINFOW *);

std::wstring Dir()
{
	wchar_t p[MAX_PATH];
	GetModuleFileNameW(nullptr, p, MAX_PATH);
	std::wstring s = p;
	return s.substr(0, s.find_last_of(L"\\/"));
}

std::wstring Dll64()
{
	return Dir() + L"\\myobs-vcam64.dll";
}

std::wstring Dll32()
{
	return Dir() + L"\\..\\32bit\\myobs-vcam32.dll";
}

DWORD Build()
{
	OSVERSIONINFOW v = {};
	v.dwOSVersionInfoSize = sizeof(v);
	auto fn = (RtlGetVersionFn)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion");
	return fn && fn(&v) == 0 ? v.dwBuildNumber : 0;
}

std::wstring ClsidText()
{
	wchar_t g[64];
	StringFromGUID2(CLSID_MyobsVcamMF, g, 64);
	return g;
}

HRESULT CallDll(const std::wstring &path, bool install, const wchar_t *cmd)
{
	HMODULE m = LoadLibraryExW(path.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
	if (!m)
		return HRESULT_FROM_WIN32(GetLastError());
	HRESULT hr = E_FAIL;
	if (auto fn = (DllInstallFn)GetProcAddress(m, "DllInstall"))
		hr = fn(install ? TRUE : FALSE, cmd);
	FreeLibrary(m);
	return hr;
}

/* the 32-bit module: through the 32-bit regsvr32 (a 64-bit process cannot load it) */
DWORD Regsvr32(bool install)
{
	const std::wstring dll = Dll32();
	if (GetFileAttributesW(dll.c_str()) == INVALID_FILE_ATTRIBUTES)
		return ERROR_FILE_NOT_FOUND;
	wchar_t win[MAX_PATH];
	GetWindowsDirectoryW(win, MAX_PATH);
	std::wstring cmd = L"\"" + std::wstring(win) + L"\\SysWOW64\\regsvr32.exe\" /s " + (install ? L"" : L"/u ") + L"\"" + dll + L"\"";
	STARTUPINFOW si = {sizeof(si)};
	PROCESS_INFORMATION pi = {};
	std::vector<wchar_t> buf(cmd.begin(), cmd.end());
	buf.push_back(0);
	if (!CreateProcessW(nullptr, buf.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi))
		return GetLastError();
	WaitForSingleObject(pi.hProcess, 60000);
	DWORD code = 1;
	GetExitCodeProcess(pi.hProcess, &code);
	CloseHandle(pi.hProcess);
	CloseHandle(pi.hThread);
	return code;
}

HRESULT MfCamera(bool create, bool remove)
{
	HMODULE m = LoadLibraryExW(L"mfsensorgroup.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
	if (!m)
		return HRESULT_FROM_WIN32(GetLastError());
	auto fn = (CreateVcamFn)GetProcAddress(m, "MFCreateVirtualCamera");
	if (!fn)
		return E_NOTIMPL;
	if (FAILED(MFStartup(MF_VERSION, MFSTARTUP_LITE)))
		return E_FAIL;
	IMFVirtualCamera *cam = nullptr;
	const std::wstring cls = ClsidText();
	HRESULT hr = fn(MFVirtualCameraType_SoftwareCameraSource, MFVirtualCameraLifetime_System, MFVirtualCameraAccess_AllUsers,
			MYOBS_VCAM_NAME_W, cls.c_str(), nullptr, 0, &cam);
	if (SUCCEEDED(hr) && cam) {
		if (remove)
			hr = cam->Remove();
		else if (create)
			hr = cam->Start(nullptr);
		cam->Release();
	}
	MFShutdown();
	return hr;
}

void SaveState(const wchar_t *kind, const std::wstring &error)
{
	HKEY k = nullptr;
	if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, MYOBS_VCAM_REG_KEY_W, 0, nullptr, 0, KEY_WRITE | KEY_WOW64_64KEY, nullptr, &k, nullptr) != ERROR_SUCCESS)
		return;
	RegSetValueExW(k, L"Kind", 0, REG_SZ, (const BYTE *)kind, (DWORD)((wcslen(kind) + 1) * 2));
	RegSetValueExW(k, L"Error", 0, REG_SZ, (const BYTE *)error.c_str(), (DWORD)((error.size() + 1) * 2));
	RegCloseKey(k);
}

std::wstring Hex(HRESULT hr)
{
	wchar_t b[32];
	swprintf(b, 32, L"0x%08lX", (unsigned long)hr);
	return b;
}

int Install(bool forceDshow)
{
	const DWORD build = Build();
	std::wstring error;
	bool mf = false, dshow = false;
	if (build >= 22000 && !forceDshow) {
		HRESULT hr = CallDll(Dll64(), true, L"mf");
		if (SUCCEEDED(hr))
			hr = MfCamera(true, false);
		mf = SUCCEEDED(hr);
		std::printf("Media Foundation camera (Windows 11, build %lu): %s\n", (unsigned long)build, mf ? "made" : "FAILED");
		if (!mf)
			error = L"Media Foundation camera: " + Hex(hr) + L"; DirectShow filter instead. ";
	}
	if (!mf) {
		const HRESULT hr = CallDll(Dll64(), true, nullptr);
		const DWORD r32 = Regsvr32(true);
		dshow = SUCCEEDED(hr);
		std::printf("DirectShow filter: 64-bit %s, 32-bit %s\n", dshow ? "registered" : "FAILED", r32 == 0 ? "registered" : "not registered");
		if (!dshow)
			error += L"DirectShow filter: " + Hex(hr);
		else if (r32)
			error += L"32-bit DirectShow filter: " + std::to_wstring(r32);
	} else if (forceDshow) {
		dshow = SUCCEEDED(CallDll(Dll64(), true, nullptr));
		Regsvr32(true);
	}
	SaveState(mf && dshow ? L"mf+dshow" : mf ? L"mf" : dshow ? L"dshow" : L"", error);
	return mf || dshow ? 0 : 1;
}

int Uninstall()
{
	const HRESULT mf = Build() >= 22000 ? MfCamera(false, true) : S_OK;
	const HRESULT d = CallDll(Dll64(), false, nullptr);
	Regsvr32(false);
	RegDeleteKeyExW(HKEY_LOCAL_MACHINE, MYOBS_VCAM_REG_KEY_W, KEY_WOW64_64KEY, 0);
	std::printf("removed: Media Foundation camera %s, DirectShow filter %s\n", SUCCEEDED(mf) ? "ok" : "none / failed",
		    SUCCEEDED(d) ? "ok" : "failed");
	return 0;
}

std::string Utf8(const wchar_t *w)
{
	const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
	std::string s(n > 0 ? n - 1 : 0, '\0');
	if (n > 1)
		WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
	return s;
}

int Status()
{
	int found = 0;
	CoInitializeEx(nullptr, COINIT_MULTITHREADED);
	ICreateDevEnum *de = nullptr;
	IEnumMoniker *em = nullptr;
	if (SUCCEEDED(CoCreateInstance(CLSID_SystemDeviceEnum, nullptr, CLSCTX_INPROC_SERVER, IID_ICreateDevEnum, (void **)&de)) &&
	    de->CreateClassEnumerator(CLSID_VideoInputDeviceCategory, &em, 0) == S_OK) {
		IMoniker *m = nullptr;
		while (em->Next(1, &m, nullptr) == S_OK) {
			IPropertyBag *bag = nullptr;
			if (SUCCEEDED(m->BindToStorage(nullptr, nullptr, IID_IPropertyBag, (void **)&bag))) {
				VARIANT v;
				VariantInit(&v);
				if (SUCCEEDED(bag->Read(L"FriendlyName", &v, nullptr)) && v.vt == VT_BSTR) {
					std::printf("DirectShow camera: %s\n", Utf8(v.bstrVal).c_str());
					if (wcsstr(v.bstrVal, L"MyOBS"))
						found |= 1;
				}
				VariantClear(&v);
				bag->Release();
			}
			m->Release();
		}
		em->Release();
	}
	if (de)
		de->Release();
	if (SUCCEEDED(MFStartup(MF_VERSION, MFSTARTUP_LITE))) {
		IMFAttributes *a = nullptr;
		MFCreateAttributes(&a, 1);
		a->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
		IMFActivate **devs = nullptr;
		UINT32 n = 0;
		if (SUCCEEDED(MFEnumDeviceSources(a, &devs, &n))) {
			for (UINT32 i = 0; i < n; i++) {
				WCHAR *name = nullptr;
				UINT32 len = 0;
				if (SUCCEEDED(devs[i]->GetAllocatedString(MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME, &name, &len))) {
					std::printf("Media Foundation camera: %s\n", Utf8(name).c_str());
					if (wcsstr(name, L"MyOBS"))
						found |= 2;
					CoTaskMemFree(name);
				}
				devs[i]->Release();
			}
			CoTaskMemFree(devs);
		}
		a->Release();
		MFShutdown();
	}
	CoUninitialize();
	std::printf("MyOBS Camera: %s%s\n", found & 1 ? "DirectShow " : "", found & 2 ? "Media Foundation" : found ? "" : "not found");
	return found ? 0 : 2;
}

} // namespace

int wmain(int argc, wchar_t **argv)
{
	const std::wstring cmd = argc > 1 ? argv[1] : L"status";
	bool dshow = false;
	for (int i = 2; i < argc; i++)
		dshow = dshow || std::wstring(argv[i]) == L"--dshow";
	if (cmd == L"install")
		return Install(dshow);
	if (cmd == L"uninstall")
		return Uninstall();
	if (cmd == L"status")
		return Status();
	std::printf("myobs-vcam-setup install [--dshow] | uninstall | status\n");
	return 64;
}
