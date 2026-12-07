#include "slides.hpp"

#include <util/base.h>
#include <util/platform.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <string>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <sys/stat.h>
#endif

namespace myobs::slides {

namespace {

std::string Lower(std::string s)
{
	for (char &c : s)
		c = (char)((c >= 'A' && c <= 'Z') ? c - 'A' + 'a' : c);
	return s;
}

std::string Ext(const std::string &path)
{
	const auto dot = path.find_last_of('.');
	const auto slash = path.find_last_of("/\\");
	if (dot == std::string::npos || (slash != std::string::npos && dot < slash))
		return {};
	return Lower(path.substr(dot + 1));
}

std::string Stem(const std::string &path)
{
	const auto slash = path.find_last_of("/\\");
	std::string name = slash == std::string::npos ? path : path.substr(slash + 1);
	const auto dot = name.find_last_of('.');
	return dot == std::string::npos ? name : name.substr(0, dot);
}

#ifdef _WIN32
std::wstring W(const std::string &s)
{
	if (s.empty())
		return {};
	const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
	std::wstring w((size_t)n, L'\0');
	MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
	return w;
}

std::string U8(const std::wstring &w)
{
	if (w.empty())
		return {};
	const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
	std::string s((size_t)n, '\0');
	WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
	return s;
}

bool FileExists(const std::wstring &p)
{
	const DWORD a = GetFileAttributesW(p.c_str());
	return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

std::wstring TempDir()
{
	wchar_t buf[MAX_PATH + 1] = {};
	const DWORD n = GetTempPathW(MAX_PATH, buf);
	return std::wstring(buf, n);
}

/* a program run hidden, waited for at most `timeoutMs`; its exit code, -1 not started, -2 timed out */
int Run(std::wstring cmd, int timeoutMs)
{
	STARTUPINFOW si = {};
	si.cb = sizeof(si);
	si.dwFlags = STARTF_USESHOWWINDOW;
	si.wShowWindow = SW_HIDE;
	PROCESS_INFORMATION pi = {};
	if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi))
		return -1;
	int code = -2;
	if (WaitForSingleObject(pi.hProcess, (DWORD)timeoutMs) == WAIT_OBJECT_0) {
		DWORD c = 0;
		GetExitCodeProcess(pi.hProcess, &c);
		code = (int)c;
	} else {
		TerminateProcess(pi.hProcess, 1);
	}
	CloseHandle(pi.hThread);
	CloseHandle(pi.hProcess);
	return code;
}

std::wstring RegString(HKEY root, const wchar_t *key, const wchar_t *value)
{
	wchar_t buf[2048] = {};
	DWORD size = sizeof(buf);
	if (RegGetValueW(root, key, value, RRF_RT_REG_SZ, nullptr, buf, &size) != ERROR_SUCCESS)
		return {};
	return buf;
}

/* a file URL for LibreOffice's -env:UserInstallation (UTF-8, percent-encoded) */
std::string FileUrl(const std::wstring &path)
{
	std::string u8 = U8(path), url = "file:///";
	for (unsigned char c : u8) {
		if (c == '\\')
			c = '/';
		if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '/' || c == ':' || c == '-' ||
		    c == '_' || c == '.' || c == '~') {
			url += (char)c;
		} else {
			char hex[4];
			std::snprintf(hex, sizeof(hex), "%%%02X", c);
			url += hex;
		}
	}
	return url;
}

std::atomic<unsigned> g_runs{0};

Result ByPowerPoint(const std::string &input, const std::string &pdf, int timeoutMs)
{
	Result r;
	r.used = Converter::PowerPoint;
	/* the paths go as arguments of a script file (no quoting inside the command); PowerPoint is left running
	 * when the person has a presentation of their own open in it */
	const std::wstring script = TempDir() + L"myobs-pptx-to-pdf-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
				    std::to_wstring(++g_runs) + L".ps1";
	const char *body = "param([string]$In, [string]$Out)\r\n"
			   "$ErrorActionPreference = 'Stop'\r\n"
			   "$pp = New-Object -ComObject PowerPoint.Application\r\n"
			   "try {\r\n"
			   "  $d = $pp.Presentations.Open($In, $true, $false, $false)\r\n"
			   "  try { $d.SaveAs($Out, 32) } finally { $d.Close() }\r\n"
			   "} finally {\r\n"
			   "  if ($pp.Presentations.Count -eq 0) { $pp.Quit() }\r\n"
			   "  [void][System.Runtime.InteropServices.Marshal]::ReleaseComObject($pp)\r\n"
			   "}\r\n";
	FILE *f = _wfopen(script.c_str(), L"wb");
	if (!f) {
		r.error = "the script could not be written";
		return r;
	}
	fputs(body, f);
	fclose(f);
	wchar_t sys[MAX_PATH] = {};
	GetSystemDirectoryW(sys, MAX_PATH);
	const std::wstring ps = std::wstring(sys) + L"\\WindowsPowerShell\\v1.0\\powershell.exe";
	const std::wstring cmd = L"\"" + ps + L"\" -NoProfile -NonInteractive -ExecutionPolicy Bypass -File \"" + script + L"\" -In \"" +
				 W(input) + L"\" -Out \"" + W(pdf) + L"\"";
	const int code = Run(cmd, timeoutMs);
	DeleteFileW(script.c_str());
	r.ok = code == 0 && FileExists(W(pdf));
	if (!r.ok)
		r.error = code == -2 ? "timeout" : code == -1 ? "PowerShell did not start" : "PowerPoint could not save it as PDF";
	return r;
}

Result ByLibreOffice(const std::string &soffice, const std::string &input, const std::string &pdf, int timeoutMs)
{
	Result r;
	r.used = Converter::LibreOffice;
	/* its own profile (a LibreOffice open on the desktop does not catch the job) and its own folder: the PDF
	 * comes out as <name>.pdf there and is moved into place */
	const std::wstring profile = TempDir() + L"myobs-libreoffice-profile";
	const std::wstring outDir = TempDir() + L"myobs-slides-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(++g_runs);
	CreateDirectoryW(outDir.c_str(), nullptr);
	const std::wstring cmd = L"\"" + W(soffice) + L"\" --headless --norestore --nolockcheck --nodefault --nologo \"-env:UserInstallation=" +
				 W(FileUrl(profile)) + L"\" --convert-to pdf --outdir \"" + outDir + L"\" \"" + W(input) + L"\"";
	const int code = Run(cmd, timeoutMs);
	const std::wstring made = outDir + L"\\" + W(Stem(input)) + L".pdf";
	if (FileExists(made) && MoveFileExW(made.c_str(), W(pdf).c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED))
		r.ok = true;
	else
		r.error = code == -2 ? "timeout" : code == -1 ? "LibreOffice did not start" : "LibreOffice could not convert it";
	DeleteFileW(made.c_str());
	RemoveDirectoryW(outDir.c_str());
	return r;
}
#endif

} // namespace

bool IsPresentation(const std::string &path)
{
	static const char *exts[] = {"pptx", "ppt", "pptm", "ppsx", "pps", "potx", "odp"};
	const std::string e = Ext(path);
	return std::any_of(std::begin(exts), std::end(exts), [&](const char *x) { return e == x; });
}

Converters Find()
{
	Converters c;
#ifdef _WIN32
	c.powerPoint = !RegString(HKEY_CLASSES_ROOT, L"PowerPoint.Application\\CLSID", nullptr).empty();
	std::wstring dir = RegString(HKEY_LOCAL_MACHINE, L"SOFTWARE\\LibreOffice\\UNO\\InstallPath", nullptr);
	std::vector<std::wstring> tries;
	if (!dir.empty())
		tries.push_back(dir + L"\\soffice.exe");
	for (const wchar_t *env : {L"ProgramFiles", L"ProgramFiles(x86)", L"ProgramW6432"}) {
		wchar_t buf[MAX_PATH] = {};
		if (GetEnvironmentVariableW(env, buf, MAX_PATH))
			tries.push_back(std::wstring(buf) + L"\\LibreOffice\\program\\soffice.exe");
	}
	for (const std::wstring &t : tries)
		if (FileExists(t)) {
			c.libreOffice = U8(t);
			break;
		}
#endif
	return c;
}

Result Convert(const std::string &input, const std::string &pdf, int timeoutMs, bool preferLibreOffice)
{
	Result r;
#ifdef _WIN32
	const Converters c = Find();
	if (c.powerPoint && !preferLibreOffice) {
		r = ByPowerPoint(input, pdf, timeoutMs);
		if (r.ok || c.libreOffice.empty())
			return r;
		blog(LOG_WARNING, "[MyOBS slides] PowerPoint: %s - trying LibreOffice", r.error.c_str());
	}
	if (!c.libreOffice.empty())
		return ByLibreOffice(c.libreOffice, input, pdf, timeoutMs);
	r.error = "no converter";
#else
	(void)input;
	(void)pdf;
	(void)timeoutMs;
	(void)preferLibreOffice;
	r.error = "no converter";
#endif
	return r;
}

int64_t Stamp(const std::string &path)
{
#ifdef _WIN32
	WIN32_FILE_ATTRIBUTE_DATA d = {};
	if (!GetFileAttributesExW(W(path).c_str(), GetFileExInfoStandard, &d))
		return 0;
	return ((int64_t)d.ftLastWriteTime.dwHighDateTime << 32) | d.ftLastWriteTime.dwLowDateTime;
#else
	struct stat st = {};
	return os_stat(path.c_str(), &st) == 0 ? (int64_t)st.st_mtime : 0;
#endif
}

std::string CachedPdf(const std::string &cacheDir, const std::string &input)
{
	uint64_t h = 1469598103934665603ULL; /* FNV-1a of the path and its change time */
	auto mix = [&h](const void *p, size_t n) {
		for (size_t i = 0; i < n; i++) {
			h ^= ((const unsigned char *)p)[i];
			h *= 1099511628211ULL;
		}
	};
	const std::string lower = Lower(input);
	mix(lower.data(), lower.size());
	const int64_t stamp = Stamp(input);
	mix(&stamp, sizeof(stamp));
	char hex[20];
	std::snprintf(hex, sizeof(hex), "%016llx", (unsigned long long)h);
	std::string dir = cacheDir;
	if (!dir.empty() && dir.back() != '/' && dir.back() != '\\')
		dir += '/';
	return dir + Stem(input) + "-" + hex + ".pdf";
}

} // namespace myobs::slides
