/* Crash report: an unhandled exception (access violation, abort, std::terminate, invalid parameter,
 * pure call) writes to %LOCALAPPDATA%\MyOBS\crashes a minidump (myobs-crash-<time>.dmp: threads,
 * stacks, the memory they point at - opens in Visual Studio / WinDbg with the release's PDBs) and a
 * text file next to it: the exception code and address, the module it happened in, and a copy of the
 * log of this start. The operator sends both files. Everything the handler needs is prepared at start
 * (paths), the handler itself only calls Windows. */
#pragma once

#ifdef _WIN32
#include <windows.h>
#include <dbghelp.h>

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <exception>
#include <string>

namespace crashdump {

inline wchar_t g_dir[MAX_PATH] = L"";     /* ...\MyOBS\crashes */
inline wchar_t g_logPath[MAX_PATH] = L""; /* this start's log */
inline volatile LONG g_inHandler = 0;

/* kind: L"crash" (once: a crash inside the report gives up quietly) or L"hang" (hangwatch.hpp: the program
 * froze - the stacks of every thread show where, the program itself goes on) */
inline void WriteReport(EXCEPTION_POINTERS *ep, const char *what, const wchar_t *kind = L"crash")
{
	const bool crash = std::wcscmp(kind, L"crash") == 0;
	if (crash && InterlockedExchange(&g_inHandler, 1))
		return;
	CreateDirectoryW(g_dir, nullptr);
	SYSTEMTIME t;
	GetLocalTime(&t);
	wchar_t base[MAX_PATH], dmp[MAX_PATH], txt[MAX_PATH];
	swprintf(base, MAX_PATH, L"%ls\\myobs-%ls-%04d-%02d-%02d_%02d-%02d-%02d", g_dir, kind, t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute,
		 t.wSecond);
	swprintf(dmp, MAX_PATH, L"%ls.dmp", base);
	swprintf(txt, MAX_PATH, L"%ls.txt", base);
	HANDLE f = CreateFileW(dmp, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (f != INVALID_HANDLE_VALUE) {
		MINIDUMP_EXCEPTION_INFORMATION mei = {};
		mei.ThreadId = GetCurrentThreadId();
		mei.ExceptionPointers = ep;
		mei.ClientPointers = FALSE;
		const auto type = (MINIDUMP_TYPE)(MiniDumpWithIndirectlyReferencedMemory | MiniDumpWithDataSegs | MiniDumpWithThreadInfo |
						 MiniDumpWithUnloadedModules | MiniDumpWithHandleData);
		MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), f, type, ep ? &mei : nullptr, nullptr, nullptr);
		CloseHandle(f);
	}
	FILE *o = _wfopen(txt, L"w");
	if (o) {
		std::fprintf(o, "MyOBS %ls: %s\n", kind, what);
		if (ep && ep->ExceptionRecord) {
			const EXCEPTION_RECORD *r = ep->ExceptionRecord;
			std::fprintf(o, "exception 0x%08lX at %p", (unsigned long)r->ExceptionCode, r->ExceptionAddress);
			HMODULE mod = nullptr;
			wchar_t name[MAX_PATH] = L"";
			if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
					       (LPCWSTR)r->ExceptionAddress, &mod) &&
			    GetModuleFileNameW(mod, name, MAX_PATH))
				std::fprintf(o, " in %ls+0x%llX", name, (unsigned long long)((const char *)r->ExceptionAddress - (const char *)mod));
			if (r->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && r->NumberParameters >= 2)
				std::fprintf(o, " (%s address %p)", r->ExceptionInformation[0] ? "writing" : "reading", (void *)r->ExceptionInformation[1]);
			std::fprintf(o, "\nthread %lu\n", GetCurrentThreadId());
		}
		std::fprintf(o, "minidump: %ls\n\n---- log of this start ----\n", dmp);
		FILE *lg = g_logPath[0] ? _wfopen(g_logPath, L"rb") : nullptr;
		if (lg) {
			char buf[16384];
			size_t n;
			while ((n = std::fread(buf, 1, sizeof(buf), lg)) > 0)
				std::fwrite(buf, 1, n, o);
			std::fclose(lg);
		}
		std::fclose(o);
	}
}

/* the program froze: a dump of every thread now, from the watching thread (no exception) */
inline void WriteHang(const char *what)
{
	WriteReport(nullptr, what, L"hang");
}

inline LONG WINAPI OnException(EXCEPTION_POINTERS *ep)
{
	WriteReport(ep, "unhandled exception");
	return EXCEPTION_CONTINUE_SEARCH; /* Windows Error Reporting goes on as before */
}

/* abort / terminate / invalid parameter / pure call: a report with the current stacks */
inline void ReportHere(const char *what)
{
	__try {
		RaiseException(0xE0000001, EXCEPTION_NONCONTINUABLE, 0, nullptr);
	} __except (WriteReport(GetExceptionInformation(), what), EXCEPTION_EXECUTE_HANDLER) {
	}
}

/* at start (after the log is open); again after the engine and its modules loaded (one of them may
 * have put its own filter in place) */
inline void Install(const std::wstring &crashDir, const std::wstring &logPath)
{
	if (!crashDir.empty())
		wcsncpy_s(g_dir, crashDir.c_str(), _TRUNCATE);
	if (!logPath.empty())
		wcsncpy_s(g_logPath, logPath.c_str(), _TRUNCATE);
	SetUnhandledExceptionFilter(OnException);
	std::set_terminate([]() {
		ReportHere("std::terminate (an exception nobody caught)");
		std::_Exit(3);
	});
	_set_invalid_parameter_handler([](const wchar_t *, const wchar_t *, const wchar_t *, unsigned, uintptr_t) {
		ReportHere("invalid parameter to a C runtime function");
		std::_Exit(3);
	});
	_set_purecall_handler([]() {
		ReportHere("pure virtual function call");
		std::_Exit(3);
	});
	signal(SIGABRT, [](int) {
		ReportHere("abort()");
		std::_Exit(3);
	});
}

} // namespace crashdump
#endif
