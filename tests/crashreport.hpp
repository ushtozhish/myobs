/* Tests: a crash prints where it happened (exception code, module + offset, symbolic stack with file:line from
 * the PDBs of the RelWithDebInfo build) straight into the CI log - also for abort / std::terminate / invalid
 * parameter / pure call, which otherwise end as a bare 0xC0000409. Heap corruption (0xC0000374) and integer
 * division by zero (0xC0000094) are reported when they are raised (vectored handler, before any SEH frame
 * can swallow them). Windows only; elsewhere Install() does nothing. */
#pragma once

#ifdef _WIN32
#include <windows.h>
#include <dbghelp.h>
#include <tlhelp32.h>

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>

#pragma comment(lib, "dbghelp.lib")

namespace crashreport {

inline volatile LONG g_reported = 0;
inline CRITICAL_SECTION g_lock;

inline void PrintStack(const CONTEXT *start, HANDLE thread = GetCurrentThread())
{
	CONTEXT ctx = *start;
	HANDLE proc = GetCurrentProcess();
	STACKFRAME64 sf = {};
	sf.AddrPC.Offset = ctx.Rip;
	sf.AddrPC.Mode = AddrModeFlat;
	sf.AddrFrame.Offset = ctx.Rbp;
	sf.AddrFrame.Mode = AddrModeFlat;
	sf.AddrStack.Offset = ctx.Rsp;
	sf.AddrStack.Mode = AddrModeFlat;
	alignas(SYMBOL_INFO) char symBuf[sizeof(SYMBOL_INFO) + 512];
	for (int i = 0; i < 48; i++) {
		if (!StackWalk64(IMAGE_FILE_MACHINE_AMD64, proc, thread, &sf, &ctx, nullptr, SymFunctionTableAccess64,
				 SymGetModuleBase64, nullptr) ||
		    !sf.AddrPC.Offset)
			break;
		const DWORD64 pc = sf.AddrPC.Offset;
		char mod[MAX_PATH] = "?";
		HMODULE hm = nullptr;
		if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
				       (LPCSTR)pc, &hm)) {
			char full[MAX_PATH];
			if (GetModuleFileNameA(hm, full, MAX_PATH)) {
				const char *s = strrchr(full, '\\');
				strncpy_s(mod, s ? s + 1 : full, _TRUNCATE);
			}
		}
		auto *sym = reinterpret_cast<SYMBOL_INFO *>(symBuf);
		sym->SizeOfStruct = sizeof(SYMBOL_INFO);
		sym->MaxNameLen = 511;
		DWORD64 disp = 0;
		const bool hasSym = SymFromAddr(proc, pc, &disp, sym);
		IMAGEHLP_LINE64 line = {};
		line.SizeOfStruct = sizeof(line);
		DWORD ldisp = 0;
		const bool hasLine = SymGetLineFromAddr64(proc, pc, &ldisp, &line);
		std::printf("  #%02d %s!%s+0x%llx", i, mod, hasSym ? sym->Name : "?",
			    (unsigned long long)(hasSym ? disp : (hm ? pc - (DWORD64)hm : pc)));
		if (hasLine) {
			const char *f = strrchr(line.FileName, '\\');
			std::printf("  (%s:%lu)", f ? f + 1 : line.FileName, line.LineNumber);
		}
		std::printf("\n");
	}
	std::fflush(stdout);
}

inline void Report(const char *what, EXCEPTION_POINTERS *ep)
{
	EnterCriticalSection(&g_lock);
	InterlockedIncrement(&g_reported);
	SymRefreshModuleList(GetCurrentProcess()); /* plugins loaded after the start */
	std::printf("\n!!!! CRASH: %s, thread %lu\n", what, GetCurrentThreadId());
	CONTEXT ctx;
	if (ep && ep->ExceptionRecord) {
		const EXCEPTION_RECORD *r = ep->ExceptionRecord;
		std::printf("!!!! exception 0x%08lX at %p", (unsigned long)r->ExceptionCode, r->ExceptionAddress);
		if (r->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && r->NumberParameters >= 2)
			std::printf(" (%s address %p)", r->ExceptionInformation[0] ? "writing" : "reading",
				    (void *)r->ExceptionInformation[1]);
		std::printf("\n");
		ctx = *ep->ContextRecord;
	} else {
		RtlCaptureContext(&ctx);
	}
	PrintStack(&ctx);
	LeaveCriticalSection(&g_lock);
}

/* every other thread of this process: its stack (a hang shows who waits for what) */
inline void DumpAllThreads(const char *why)
{
	EnterCriticalSection(&g_lock);
	SymRefreshModuleList(GetCurrentProcess()); /* plugins loaded after the start */
	std::printf("\n!!!! %s - the stacks of all threads:\n", why);
	const DWORD self = GetCurrentThreadId(), pid = GetCurrentProcessId();
	HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
	if (snap != INVALID_HANDLE_VALUE) {
		THREADENTRY32 te = {};
		te.dwSize = sizeof(te);
		for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te)) {
			if (te.th32OwnerProcessID != pid || te.th32ThreadID == self)
				continue;
			HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, te.th32ThreadID);
			if (!h)
				continue;
			std::printf("!!!! thread %lu\n", te.th32ThreadID);
			if (SuspendThread(h) != (DWORD)-1) {
				CONTEXT ctx = {};
				ctx.ContextFlags = CONTEXT_FULL;
				if (GetThreadContext(h, &ctx))
					PrintStack(&ctx, h);
				ResumeThread(h);
			}
			CloseHandle(h);
		}
		CloseHandle(snap);
	}
	std::fflush(stdout);
	LeaveCriticalSection(&g_lock);
}

inline bool Fatal(DWORD code)
{
	switch (code) {
	case 0xC0000374: /* heap corruption */
	case EXCEPTION_INT_DIVIDE_BY_ZERO:
	case EXCEPTION_STACK_OVERFLOW:
	case EXCEPTION_ILLEGAL_INSTRUCTION:
	case EXCEPTION_PRIV_INSTRUCTION:
	case 0xC0000409: /* stack buffer overrun / fail fast raised as an exception */
		return true;
	default:
		return false;
	}
}

inline LONG WINAPI OnVectored(EXCEPTION_POINTERS *ep)
{
	if (ep && ep->ExceptionRecord && Fatal(ep->ExceptionRecord->ExceptionCode))
		Report("fatal exception (first chance)", ep);
	return EXCEPTION_CONTINUE_SEARCH;
}

inline LONG WINAPI OnUnhandled(EXCEPTION_POINTERS *ep)
{
	Report("unhandled exception", ep);
	return EXCEPTION_CONTINUE_SEARCH;
}

inline void Install()
{
	InitializeCriticalSection(&g_lock);
	SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS | SYMOPT_LOAD_LINES | SYMOPT_FAIL_CRITICAL_ERRORS);
	SymInitialize(GetCurrentProcess(), nullptr, TRUE);
	AddVectoredExceptionHandler(1, OnVectored);
	SetUnhandledExceptionFilter(OnUnhandled);
	/* abort(): no Windows Error Reporting fail fast (that would be a bare 0xC0000409), our report instead */
	_set_abort_behavior(0, _CALL_REPORTFAULT | _WRITE_ABORT_MSG);
	std::signal(SIGABRT, [](int) {
		Report("abort()", nullptr);
		std::_Exit(3);
	});
	std::set_terminate([]() {
		const char *what = "std::terminate";
		try {
			if (auto e = std::current_exception())
				std::rethrow_exception(e);
		} catch (const std::exception &x) {
			std::printf("!!!! uncaught exception: %s\n", x.what());
		} catch (...) {
		}
		Report(what, nullptr);
		std::_Exit(3);
	});
	_set_invalid_parameter_handler([](const wchar_t *expr, const wchar_t *func, const wchar_t *file, unsigned line, uintptr_t) {
		std::printf("!!!! invalid parameter: %ls in %ls (%ls:%u)\n", expr ? expr : L"?", func ? func : L"?",
			    file ? file : L"?", line);
		Report("invalid parameter to a C runtime function", nullptr);
		std::_Exit(3);
	});
	_set_purecall_handler([]() {
		Report("pure virtual call", nullptr);
		std::_Exit(3);
	});
}

} // namespace crashreport
#else
namespace crashreport {
inline void Install() {}
inline void DumpAllThreads(const char *) {}
} // namespace crashreport
#endif
