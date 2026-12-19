// wp81CamProbe: measurements for the rewrite of the camera command (Phase 0 of wp81Agent-camera-plan.md). Not used by the fleet.

#include "stdafx.h"
#include <vector>
#include "Encoder.h"
#include "Probe.h"

BOOL verbose = FALSE;
volatile LONG stopRequested = 0;
static volatile LONGLONG beatDeadline = 0x7FFFFFFFFFFFFFFFLL;

void Beat(DWORD ms) { InterlockedExchange64(&beatDeadline, (LONGLONG)(GetTickCount64() + ms)); }

static DWORD WINAPI WatchdogThread(LPVOID)
{
	for (;;)
	{
		Sleep(1000);
		if ((LONGLONG)GetTickCount64() < InterlockedCompareExchange64(&beatDeadline, 0, 0)) continue;
		printf("STUCK: killed by the watchdog\n");
		TerminateProcess(GetCurrentProcess(), 99);
	}
}

double NowMs()
{
	static LARGE_INTEGER frequency = {};
	LARGE_INTEGER t;
	if (!frequency.QuadPart) QueryPerformanceFrequency(&frequency);
	QueryPerformanceCounter(&t);
	return t.QuadPart * 1000.0 / frequency.QuadPart;
}

void GetMemory(DWORD *privateKb, DWORD *handles)
{
	struct { DWORD cb, pageFaults; SIZE_T peakWorkingSet, workingSet, q1, q2, q3, q4, pagefile, peakPagefile; } m = { sizeof(m) };
	typedef BOOL(WINAPI *GetProcessMemoryInfoFn)(HANDLE, void *, DWORD);
	typedef BOOL(WINAPI *GetProcessHandleCountFn)(HANDLE, PDWORD);
	static const wchar_t *dlls[] = { L"kernelbase.dll", L"kernel32legacy.dll" };
	*handles = 0;
	for (const wchar_t *name : dlls)
	{
		HMODULE dll = NULL;
		if (!GetModuleHandleExW(2, name, &dll)) continue;
		GetProcessMemoryInfoFn memory = (GetProcessMemoryInfoFn)GetProcAddress(dll, "K32GetProcessMemoryInfo");
		GetProcessHandleCountFn count = (GetProcessHandleCountFn)GetProcAddress(dll, "GetProcessHandleCount");
		if (memory) memory(GetCurrentProcess(), &m, sizeof(m));
		if (count) count(GetCurrentProcess(), handles);
	}
	*privateKb = (DWORD)(m.pagefile / 1024);
}

// Ends the other test programs (the phone has no taskkill): only those of C:\Data\wp81Agent\probe
static HRESULT KillProbe()
{
	typedef BOOL(WINAPI *EnumFn)(DWORD *, DWORD, DWORD *);
	typedef BOOL(WINAPI *NameFn)(HANDLE, DWORD, LPWSTR, PDWORD);
	typedef HANDLE(WINAPI *OpenFn)(DWORD, BOOL, DWORD);
	HMODULE dll = NULL;
	GetModuleHandleExW(2, L"kernelbase.dll", &dll);
	EnumFn enumerate = (EnumFn)GetProcAddress(dll, "K32EnumProcesses");
	NameFn getName = (NameFn)GetProcAddress(dll, "QueryFullProcessImageNameW");
	OpenFn open = (OpenFn)GetProcAddress(dll, "OpenProcess");
	if (!enumerate || !getName || !open) return E_NOINTERFACE;
	static DWORD ids[1024];
	DWORD bytes = 0;
	enumerate(ids, sizeof(ids), &bytes);
	for (DWORD i = 0; i < bytes / 4; i++)
	{
		HANDLE process = open(0x1001, FALSE, ids[i]);	// QUERY_LIMITED_INFORMATION | TERMINATE
		if (!process) continue;
		wchar_t name[MAX_PATH] = L"";
		DWORD size = MAX_PATH;
		if (getName(process, 0, name, &size) && wcsstr(name, L"\\wp81Agent\\probe\\") && ids[i] != GetCurrentProcessId())
			printf("%ls (%lu): %s\n", name, ids[i], TerminateProcess(process, 1) ? "ended" : "cannot end it");
		CloseHandle(process);
	}
	return S_OK;
}

static LONG CALLBACK CrashReporter(EXCEPTION_POINTERS *info)
{
	DWORD code = info->ExceptionRecord->ExceptionCode;
	if (code != EXCEPTION_ACCESS_VIOLATION && code != 0xC0000374 && code != 0xC000001D && code != 0xC00000FD) return EXCEPTION_CONTINUE_SEARCH;
	HMODULE module = NULL;
	char name[MAX_PATH] = "?";
	if (GetModuleHandleExW(4 | 2, (LPCWSTR)info->ExceptionRecord->ExceptionAddress, &module)) GetModuleFileNameA(module, name, MAX_PATH);
	printf("Exception 0x%08lX at %p (%s+0x%lX)\n", code, info->ExceptionRecord->ExceptionAddress, name,
		(unsigned long)((BYTE *)info->ExceptionRecord->ExceptionAddress - (BYTE *)module));
	return EXCEPTION_CONTINUE_SEARCH;
}

static BOOL WINAPI CtrlHandler(DWORD) { return InterlockedExchange(&stopRequested, 1) == 0; }

const char *Arg(int argc, char *argv[], const char *name, const char *fallback)
{
	for (int i = 2; i + 1 < argc; i++) if (strcmp(argv[i], name) == 0) return argv[i + 1];
	return fallback;
}
int ArgInt(int argc, char *argv[], const char *name, int fallback)
{
	const char *s = Arg(argc, argv, name, nullptr);
	return s ? (int)strtol(s, NULL, 0) : fallback;
}
BOOL ArgFlag(int argc, char *argv[], const char *name)
{
	for (int i = 2; i < argc; i++) if (strcmp(argv[i], name) == 0) return TRUE;
	return FALSE;
}

int main(int argc, char *argv[])
{
	AddVectoredExceptionHandler(1, CrashReporter);
	setvbuf(stdout, NULL, _IONBF, 0);
	SetConsoleCtrlHandler(CtrlHandler, TRUE);
	verbose = ArgFlag(argc, argv, "-v");
	Beat(60000);
	HANDLE thread = CreateThread(nullptr, 0, WatchdogThread, nullptr, 0, nullptr);
	if (thread) CloseHandle(thread);
	HRESULT hr = E_INVALIDARG;
	if (argc > 1 && strcmp(argv[1], "encode") == 0) hr = ProbeEncode(argc, argv);
	else if (argc > 1 && strcmp(argv[1], "photo") == 0) hr = ProbePhoto(argc, argv);
	else if (argc > 1 && strcmp(argv[1], "preview") == 0) hr = ProbePreview(argc, argv);
	else if (argc > 1 && strcmp(argv[1], "raw") == 0) hr = ProbeRaw(argc, argv);
	else if (argc > 1 && strcmp(argv[1], "rawstream") == 0) hr = ProbeRawStream(argc, argv);
	else if (argc > 1 && strcmp(argv[1], "kill") == 0) hr = KillProbe();
	else printf("wp81CamProbe encode | photo | preview ... (options: see ProbeEncode.cpp, ProbePhoto.cpp)\n");
	printf("Exit 0x%08lX\n", (unsigned long)hr);
	TerminateProcess(GetCurrentProcess(), (UINT)hr);
	return 0;
}
