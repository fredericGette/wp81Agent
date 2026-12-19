// wp81CamAgent: continuous recording of the back camera in segments of a minute, and a live stream for a client on a TCP port.
// Started by the wp81Agent service for the "camera" command; also usable from a console.
//
// "run", agent 0.13 and later. Events, one line each on stdout (the rest of the output is for people):
//   FILE <path>              a finished segment (renamed into place: it is complete), with its .jpg next to it once per quarter of an hour
//   STATE <us> <iso>         after each FILE: the exposure
//   STREAM_START <ip>, STREAM_END
//   ERROR <text>             before an exit with the code 1
// A recorder process (this exe, "record") makes the segments; it ends when a client of the stream arrives, and at the end of its stdin.
//
// "photo" and "video", agents up to 0.12 (pictures or recordings at an interval; to be removed once every phone has 0.13):
//   FILE <path>              a finished picture or recording (renamed into place: it is complete). Its thumbnail is already next
//                            to it, <name>-thumb.jpg (missing if it could not be made: not an error)
//   NEXT <seconds>           until the next capture
//   REC_WAIT                 with -c: ready to record, waits for a "GO" line on stdin (90 s at most)
//   REC_START, REC_END       around a recording
//   STREAM_START <ip>, STREAM_END
//   ERROR <text>             before an exit with the code 1: a capture failed
//
// Each picture, recording or stream runs in a worker process (this exe, "worker ..."): a camera session leaks ~10 MB, and the
// worker's watchdog can kill it when the camera driver is stuck. This process only has the schedule and the port.
// A failed capture ends it: the service starts it again.

#include "stdafx.h"
#include "Camera.h"
#include "TcpServer.h"
#include "RawCapture.h"
#include "Recorder.h"
#include <stdarg.h>

BOOL verbose = FALSE;
volatile LONG stopRequested = 0;
static volatile LONG goReceived = 0;
static volatile LONGLONG beatDeadline = 0;
static BOOL controlled = FALSE;		// -c

static const DWORD GO_TIMEOUT_MS = 90000;

// ---------------------------------------------------------------------------------------------------
// Output, input, watchdog

// One write per line: never mixed with the output of another thread
static void Event(const char *format, ...)
{
	char line[600];
	va_list args;
	va_start(args, format);
	_vsnprintf_s(line, sizeof(line) - 1, _TRUNCATE, format, args);
	va_end(args);
	strcat_s(line, sizeof(line), "\n");
	DWORD written;
	WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), line, (DWORD)strlen(line), &written, NULL);
}

void Beat(DWORD ms) { InterlockedExchange64(&beatDeadline, (LONGLONG)(GetTickCount64() + ms)); }

static DWORD WINAPI WatchdogThread(LPVOID)
{
	for (;;)
	{
		Sleep(1000);
		if ((LONGLONG)GetTickCount64() < InterlockedCompareExchange64(&beatDeadline, 0, 0)) continue;
		printf("Camera stuck, killed by the watchdog\n");
		TerminateProcess(GetCurrentProcess(), (UINT)HRESULT_FROM_WIN32(ERROR_TIMEOUT));
	}
}

// With -c: "GO" starts a recording, the end of stdin stops (the service closed it, or died).
// Otherwise any line stops (the end of stdin is ignored: there is no console input).
static DWORD WINAPI StdinThread(LPVOID)
{
	char line[16];
	int length = 0;
	char c;
	DWORD read;
	while (ReadFile(GetStdHandle(STD_INPUT_HANDLE), &c, 1, &read, NULL) && read == 1)
	{
		if (c != '\n' && c != '\r' && c != 0x03)
		{
			if (length < (int)sizeof(line) - 1) line[length++] = c;
			continue;
		}
		line[length] = 0;
		length = 0;
		if (!controlled) InterlockedExchange(&stopRequested, 1);
		else if (strcmp(line, "GO") == 0) InterlockedExchange(&goReceived, 1);
	}
	if (controlled) InterlockedExchange(&stopRequested, 1);
	return 0;
}

static BOOL WINAPI CtrlHandler(DWORD ctrlType)
{
	// Second Ctrl+C: default handler (exit)
	return InterlockedExchange(&stopRequested, 1) == 0;
}

struct MemoryCounters { DWORD cb, pageFaults; SIZE_T peakWorkingSet, workingSet, q1, q2, q3, q4, pagefile, peakPagefile; };

static MemoryCounters GetMemory(DWORD *handles)
{
	MemoryCounters m = { sizeof(m) };
	typedef BOOL(WINAPI *GetProcessMemoryInfoFn)(HANDLE, void *, DWORD);
	typedef BOOL(WINAPI *GetProcessHandleCountFn)(HANDLE, PDWORD);
	static const wchar_t *dlls[] = { L"kernelbase.dll", L"kernel32legacy.dll" };
	for (const wchar_t *name : dlls)
	{
		HMODULE dll = NULL;
		if (!GetModuleHandleExW(2 /* UNCHANGED_REFCOUNT */, name, &dll)) continue;
		GetProcessMemoryInfoFn memory = (GetProcessMemoryInfoFn)GetProcAddress(dll, "K32GetProcessMemoryInfo");
		GetProcessHandleCountFn count = (GetProcessHandleCountFn)GetProcAddress(dll, "GetProcessHandleCount");
		if (memory) memory(GetCurrentProcess(), &m, sizeof(m));
		if (count && handles) count(GetCurrentProcess(), handles);
	}
	return m;
}

unsigned long PrivateKb() { return (unsigned long)(GetMemory(NULL).pagefile / 1024); }

// -v: the memory and handles of the process after each capture, to see a leak
static void PrintMemory()
{
	DWORD handles = 0;
	MemoryCounters m = GetMemory(&handles);
	printf("MEM %lu KB private, %lu KB working set, %lu handles\n", (unsigned long)(m.pagefile / 1024), (unsigned long)(m.workingSet / 1024), handles);
}

// ---------------------------------------------------------------------------------------------------

struct Options
{
	BOOL video = FALSE;
	DWORD intervalMs = 0;
	DWORD durationMs = 60000;
	DWORD firstMs = 0;
	USHORT port = 0;
	wchar_t dir[MAX_PATH - 32] = {};
};

// Waits for the "GO" of the service. FALSE: a stop or a network client comes first.
static BOOL WaitForGo()
{
	InterlockedExchange(&goReceived, 0);
	Event("REC_WAIT");
	ULONGLONG start = GetTickCount64();
	while (!goReceived && GetTickCount64() - start < GO_TIMEOUT_MS)
	{
		if (stopRequested || TcpServer::Pending(50)) return FALSE;
	}
	return TRUE;
}

// Starts this exe with other arguments. input: the write end of its stdin, to close to make it finish.
static HRESULT StartProcess(const wchar_t *args, HANDLE *process, HANDLE *input)
{
	wchar_t exe[MAX_PATH], command[2 * MAX_PATH + 80];
	GetModuleFileNameW(NULL, exe, MAX_PATH);
	swprintf_s(command, ARRAYSIZE(command), L"\"%s\" %s%s", exe, args, verbose ? L" -v" : L"");
	SECURITY_ATTRIBUTES sa = { sizeof(sa), nullptr, TRUE };
	HANDLE inputRead;
	if (!CreatePipe(&inputRead, input, &sa, 0)) return HRESULT_FROM_WIN32(GetLastError());
	SetHandleInformation(*input, 1 /* INHERIT */, 0);
	STARTUPINFOW si = { sizeof(si) };
	si.dwFlags = 0x100; // STARTF_USESTDHANDLES
	si.hStdInput = inputRead;
	si.hStdOutput = si.hStdError = GetStdHandle(STD_OUTPUT_HANDLE);
	PROCESS_INFORMATION pi = {};
	BOOL ok = CreateProcessW(nullptr, command, nullptr, nullptr, TRUE, 0x08000000 /* CREATE_NO_WINDOW */, nullptr, nullptr, &si, &pi);
	DWORD err = GetLastError();
	CloseHandle(inputRead);
	if (!ok)
	{
		printf("Cannot start the worker 0x%08lX\n", err);
		CloseHandle(*input);
		return HRESULT_FROM_WIN32(err);
	}
	CloseHandle(pi.hThread);
	*process = pi.hProcess;
	return S_OK;
}

// Runs "wp81CamAgent worker <what> <target> <number>" to its end. A stop request, or a network client with untilClient, makes
// it finish early: the end of its stdin.
static HRESULT RunWorker(const wchar_t *what, const wchar_t *target, DWORD number, BOOL untilClient)
{
	wchar_t args[MAX_PATH + 60];
	swprintf_s(args, ARRAYSIZE(args), L"worker %s \"%s\" %lu", what, target, number);
	HANDLE process, inputWrite;
	HRESULT hr = StartProcess(args, &process, &inputWrite);
	if (TcpServer::ClientHandle() != (UINT_PTR)INVALID_SOCKET) TcpServer::ReleaseClient();
	if (FAILED(hr)) return hr;
	while (WaitForSingleObject(process, 100) != WAIT_OBJECT_0)
	{
		if (inputWrite && (stopRequested || (untilClient && TcpServer::Pending(0))))
		{
			CloseHandle(inputWrite);
			inputWrite = NULL;
		}
	}
	if (inputWrite) CloseHandle(inputWrite);
	DWORD code = (DWORD)E_FAIL;
	GetExitCodeProcess(process, &code);
	CloseHandle(process);
	return (HRESULT)code; // S_OK, or the error
}

// The thumbnail is put in place before the file, and its name sorts before it: wp81Agent uploads it first. Without it the
// capture is still good.
static void MakeThumbnail(const Options &o, const wchar_t *file, const wchar_t *name)
{
	wchar_t temp[MAX_PATH], path[MAX_PATH];
	swprintf_s(temp, MAX_PATH, L"%s.thumb", file); // the worker derives it the same way
	swprintf_s(path, MAX_PATH, L"%s\\%s-thumb.jpg", o.dir, name);
	HRESULT hr = RunWorker(L"thumb", file, o.video, FALSE);
	if (SUCCEEDED(hr) && !MoveFileExW(temp, path, MOVEFILE_REPLACE_EXISTING)) hr = HRESULT_FROM_WIN32(GetLastError());
	if (SUCCEEDED(hr)) return;
	printf("Warning: no thumbnail for %ls 0x%08lX\n", name, (unsigned long)hr);
	DeleteFileW(temp);
}

static HRESULT Capture(const Options &o)
{
	SYSTEMTIME t;
	GetLocalTime(&t);
	wchar_t temp[MAX_PATH], path[MAX_PATH], name[40];
	swprintf_s(temp, MAX_PATH, L"%s\\capture.tmp", o.dir);
	swprintf_s(name, ARRAYSIZE(name), L"%04u%02u%02u-%02u%02u%02u", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
	swprintf_s(path, MAX_PATH, L"%s\\%s.%s", o.dir, name, o.video ? L"mp4" : L"jpg");
	HRESULT hr;
	if (o.video)
	{
		Event("REC_START");
		// Shorter when a network client arrives
		hr = RunWorker(L"record", temp, o.durationMs, TRUE);
	}
	else
		hr = RunWorker(L"photo", temp, 0, FALSE);
	if (SUCCEEDED(hr)) MakeThumbnail(o, temp, name);
	if (SUCCEEDED(hr) && !MoveFileExW(temp, path, MOVEFILE_REPLACE_EXISTING))
	{
		hr = HRESULT_FROM_WIN32(GetLastError());
		printf("Cannot rename %ls to %ls 0x%08lX\n", temp, path, (unsigned long)hr);
	}
	if (SUCCEEDED(hr)) Event("FILE %ls", path);
	else DeleteFileW(temp);
	if (o.video) Event("REC_END");
	return hr;
}

static int Run(const Options &o)
{
	ULONGLONG due = GetTickCount64() + o.firstMs;
	ULONGLONG nextListen = 0;
	BOOL listening = FALSE;
	while (!stopRequested)
	{
		if (o.port != 0 && !listening && GetTickCount64() >= nextListen)
		{
			listening = SUCCEEDED(TcpServer::Listen(o.port));
			nextListen = GetTickCount64() + 60000;
		}
		// A client suspends the schedule
		if (TcpServer::Pending(GetTickCount64() >= due ? 0 : 200))
		{
			char peer[32];
			if (!TcpServer::Accept(peer, sizeof(peer))) continue;
			Event("STREAM_START %s", peer);
			wchar_t socket[24];
			swprintf_s(socket, ARRAYSIZE(socket), L"%llu", (unsigned long long)TcpServer::ClientHandle());
			HRESULT hr = RunWorker(L"stream", socket, TcpServer::IsHttp(), FALSE);
			Event("STREAM_END");
			if (FAILED(hr))
			{
				Event("ERROR stream failed 0x%08lX", (unsigned long)hr);
				return 1;
			}
			continue;
		}
		if (GetTickCount64() < due) continue;

		if (o.video && controlled && !WaitForGo()) continue;
		ULONGLONG start = GetTickCount64();
		HRESULT hr = Capture(o);
		if (FAILED(hr))
		{
			Event("ERROR %s failed 0x%08lX", o.video ? "recording" : "picture", (unsigned long)hr);
			return 1;
		}
		if (verbose) PrintMemory();
		// From one start to the next, on a fixed grid as long as the captures keep up with it
		due = (start - due > o.intervalMs / 10 ? start : due) + o.intervalMs;
		ULONGLONG now = GetTickCount64();
		Event("NEXT %llu", due > now ? (due - now) / 1000 : 0ULL);
	}
	return 0;
}

// Prints the exceptions that usually kill the process (code, address, module + offset), to find a crash in IDA.
static LONG CALLBACK CrashReporter(EXCEPTION_POINTERS *info)
{
	DWORD code = info->ExceptionRecord->ExceptionCode;
	if (code != EXCEPTION_ACCESS_VIOLATION && code != 0xC0000374 /* heap */ && code != 0xC000001D /* illegal instruction */ &&
		code != 0xC00000FD /* stack overflow */)
	{
		return EXCEPTION_CONTINUE_SEARCH;
	}
	void *address = info->ExceptionRecord->ExceptionAddress;
	HMODULE module = NULL;
	char name[MAX_PATH] = "?";
	if (GetModuleHandleExW(4 /* FROM_ADDRESS */ | 2 /* UNCHANGED_REFCOUNT */, (LPCWSTR)address, &module))
	{
		GetModuleFileNameA(module, name, MAX_PATH);
	}
	printf("Exception 0x%08lX at %p (%s+0x%lX)\n", code, address, name, (unsigned long)((BYTE *)address - (BYTE *)module));
	return EXCEPTION_CONTINUE_SEARCH;
}

static void OnSegment(const wchar_t *path, int us, int iso)
{
	Event("FILE %ls", path);
	Event("STATE %d %d", us, iso);
}

// record -o <dir> [-t <sec>] [-e <us> [-s <iso>]] [-stage 1|2] [-nostandby] [-die <ms>] [-c] [-v]: the recorder of "run", also for tests from a console.
// -die: killed after that time, as the watchdog does.
// -c: stops at the end of stdin, and prints less. Exit code: the HRESULT, S_FALSE when it must be started again
static HRESULT Record(int argc, char *argv[])
{
	wchar_t dir[MAX_PATH - 64] = {};
	DWORD seconds = 0, dieMs = 0;
	int us = 0, iso = 100;
	for (int i = 2; i < argc; i++)
	{
		if (strcmp(argv[i], "-v") == 0) verbose = TRUE;
		else if (strcmp(argv[i], "-c") == 0) controlled = recordQuiet = TRUE;
		else if (strcmp(argv[i], "-nostandby") == 0) rawStandby = FALSE;
		else if (i + 1 >= argc) return E_INVALIDARG;
		else if (strcmp(argv[i], "-o") == 0) MultiByteToWideChar(CP_ACP, 0, argv[++i], -1, dir, ARRAYSIZE(dir));
		else if (strcmp(argv[i], "-t") == 0) seconds = strtoul(argv[++i], NULL, 10);
		else if (strcmp(argv[i], "-stage") == 0) recordStage = atoi(argv[++i]);
		else if (strcmp(argv[i], "-die") == 0) dieMs = strtoul(argv[++i], NULL, 10);
		else if (strcmp(argv[i], "-e") == 0) us = atoi(argv[++i]);
		else if (strcmp(argv[i], "-s") == 0) iso = atoi(argv[++i]);
		else return E_INVALIDARG;
	}
	if (!dir[0]) return E_INVALIDARG;
	SetConsoleCtrlHandler(CtrlHandler, TRUE);
	Beat(60000);
	HANDLE threads[] = { CreateThread(nullptr, 0, WatchdogThread, nullptr, 0, nullptr), CreateThread(nullptr, 0, StdinThread, nullptr, 0, nullptr) };
	for (HANDLE thread : threads) if (thread) CloseHandle(thread);
	if (dieMs) CloseHandle(CreateThread(nullptr, 0, [](LPVOID ms) -> DWORD { Sleep((DWORD)(ULONG_PTR)ms); TerminateProcess(GetCurrentProcess(), 99); return 0; }, (LPVOID)(ULONG_PTR)dieMs, 0, nullptr));
	HRESULT hr = RecordSegments(dir, seconds, us, iso, OnSegment);
	if (!recordQuiet) PrintMemory();
	if (FAILED(hr) && !controlled) Event("ERROR recording failed 0x%08lX", (unsigned long)hr);
	return hr;
}

// run -o <dir> [-p <port>] [-c] [-v]
static int RunContinuous(const Options &o)
{
	wchar_t args[MAX_PATH + 40];
	swprintf_s(args, ARRAYSIZE(args), L"record -o \"%s\" -c", o.dir);
	HANDLE recorder = NULL, input = NULL;
	ULONGLONG nextListen = 0;
	BOOL listening = FALSE;
	HRESULT hr = S_OK;
	// Waits for the end of the recorder, after having asked for it with finish
	auto collect = [&](BOOL finish) -> HRESULT
	{
		if (!recorder) return S_OK;
		if (finish) { CloseHandle(input); input = NULL; }
		WaitForSingleObject(recorder, INFINITE);	// (its watchdog ends it if the camera is stuck)
		DWORD code = (DWORD)E_FAIL;
		GetExitCodeProcess(recorder, &code);
		CloseHandle(recorder);
		if (input) CloseHandle(input);
		recorder = input = NULL;
		return (HRESULT)code;
	};
	while (!stopRequested)
	{
		if (o.port != 0 && !listening && GetTickCount64() >= nextListen)
		{
			listening = SUCCEEDED(TcpServer::Listen(o.port));
			nextListen = GetTickCount64() + 60000;
		}
		if (!recorder && FAILED(hr = StartProcess(args, &recorder, &input))) break;
		if (WaitForSingleObject(recorder, 0) == WAIT_OBJECT_0)
		{
			if (FAILED(hr = collect(FALSE))) break;
			continue;	// it had grown too much
		}
		if (!TcpServer::Pending(200)) continue;
		// A client suspends the recording. It is answered first: the end of a long exposure can take seconds
		char peer[32];
		if (!TcpServer::Accept(peer, sizeof(peer))) continue;
		Event("STREAM_START %s", peer);
		hr = collect(TRUE);
		if (FAILED(hr)) printf("The recorder ended with 0x%08lX\n", (unsigned long)hr);
		wchar_t socket[24];
		swprintf_s(socket, ARRAYSIZE(socket), L"%llu", (unsigned long long)TcpServer::ClientHandle());
		hr = RunWorker(L"stream", socket, TcpServer::IsHttp(), FALSE);
		Event("STREAM_END");
		if (FAILED(hr))
		{
			Event("ERROR stream failed 0x%08lX", (unsigned long)hr);
			return 1;
		}
	}
	if (recorder) hr = collect(TRUE);
	if (FAILED(hr)) Event("ERROR recording failed 0x%08lX", (unsigned long)hr);
	return FAILED(hr);
}

static int Usage()
{
	printf("Records the back camera in segments of a minute, and streams it to a network client.\n");
	printf("Usage: wp81CamAgent run -o <dir> [-p <port>] [-c] [-v]\n");
	printf("       wp81CamAgent record -o <dir> [-t <sec>] [-e <us> [-s <iso>]] [-stage 1|2] [-nostandby] [-v]   (tests, no stream)\n");
	printf("Before wp81Agent 0.13:\n");
	printf("       wp81CamAgent photo|video -i <min> [-d <min>] -o <dir> [-p <port>] [-f <sec>] [-c] [-v]\n");
	printf("  -i <min>   Interval, from one start to the next (at least 0.25)\n");
	printf("  -d <min>   video: duration (default 1), at most the interval\n");
	printf("  -o <dir>   Folder of the files, YYYYMMDD-HHMMSS.jpg or .mp4, and -thumb.jpg\n");
	printf("  -p <port>  Live stream: a client suspends the schedule (and ends the current recording).\n");
	printf("             MPEG-TS for VLC: http://<phone>:<port>/, raw H.264 for a client sending nothing\n");
	printf("  -f <sec>   Delay before the first capture (default 0)\n");
	printf("  -c         Controlled by wp81Agent: prints REC_WAIT and waits for GO on stdin before each recording,\n");
	printf("             stops at the end of stdin. Without it: Enter or Ctrl+C to stop\n");
	printf("  -v         Verbose\n");
	return 2;
}

// worker photo <file> 0 | record <file> <ms> | thumb <file> <video 0/1> | stream <socket> <http 0/1>. Exit code: the HRESULT
static HRESULT Worker(int argc, char *argv[])
{
	if (argc < 5) return E_INVALIDARG;
	controlled = TRUE;
	if (argc > 5 && strcmp(argv[5], "-v") == 0) verbose = TRUE;
	DWORD number = strtoul(argv[4], NULL, 10);
	Beat(60000);
	HANDLE threads[] = { CreateThread(nullptr, 0, WatchdogThread, nullptr, 0, nullptr), CreateThread(nullptr, 0, StdinThread, nullptr, 0, nullptr) };
	for (HANDLE thread : threads) if (thread) CloseHandle(thread);

	wchar_t path[MAX_PATH];
	MultiByteToWideChar(CP_ACP, 0, argv[3], -1, path, MAX_PATH);
	if (strcmp(argv[2], "thumb") == 0)
	{
		wchar_t thumb[MAX_PATH];
		swprintf_s(thumb, MAX_PATH, L"%s.thumb", path);
		return CreateThumbnail(path, number != 0, thumb);
	}
	HRESULT hr = CameraInit();
	if (FAILED(hr)) {}
	else if (strcmp(argv[2], "photo") == 0) hr = CameraPhoto(path);
	else if (strcmp(argv[2], "record") == 0) hr = CameraRecord(path, number);
	else
	{
		hr = TcpServer::Attach((UINT_PTR)_strtoui64(argv[3], NULL, 10), number != 0);
		if (SUCCEEDED(hr)) hr = CameraStream();
		printf("Sent %llu KB\n", TcpServer::BytesSent() / 1024);
		TcpServer::Close();
	}
	if (verbose) PrintMemory();
	return hr;
}

int main(int argc, char *argv[])
{
	AddVectoredExceptionHandler(1, CrashReporter);
	// Unbuffered: nothing lost when the output is a pipe and the process dies
	setvbuf(stdout, NULL, _IONBF, 0);

	if (argc > 1 && strcmp(argv[1], "worker") == 0)
	{
		// Not a return: the CRT and Media Foundation clean-ups could wait for the thread blocked on stdin, or crash
		TerminateProcess(GetCurrentProcess(), (UINT)Worker(argc, argv));
	}

	if (argc > 1 && strcmp(argv[1], "record") == 0) TerminateProcess(GetCurrentProcess(), (UINT)Record(argc, argv));

	Options o;
	const BOOL continuous = argc > 1 && strcmp(argv[1], "run") == 0;
	if (argc < 2 || (!continuous && strcmp(argv[1], "photo") != 0 && strcmp(argv[1], "video") != 0)) return Usage();
	o.video = strcmp(argv[1], "video") == 0;
	for (int i = 2; i < argc; i++)
	{
		if (strcmp(argv[i], "-v") == 0) verbose = TRUE;
		else if (strcmp(argv[i], "-c") == 0) controlled = TRUE;
		else if (i + 1 >= argc) return Usage();
		else if (strcmp(argv[i], "-i") == 0) o.intervalMs = (DWORD)(atof(argv[++i]) * 60000);
		else if (strcmp(argv[i], "-d") == 0) o.durationMs = (DWORD)(atof(argv[++i]) * 60000);
		else if (strcmp(argv[i], "-f") == 0) o.firstMs = strtoul(argv[++i], NULL, 10) * 1000;
		else if (strcmp(argv[i], "-p") == 0) o.port = (USHORT)strtoul(argv[++i], NULL, 10);
		else if (strcmp(argv[i], "-o") == 0) MultiByteToWideChar(CP_ACP, 0, argv[++i], -1, o.dir, ARRAYSIZE(o.dir));
		else return Usage();
	}
	if (!o.dir[0]) return Usage();
	if (!continuous && (o.intervalMs < 15000 || (o.video && (o.durationMs < 1000 || o.durationMs > o.intervalMs)))) return Usage();
	CreateDirectoryW(o.dir, NULL);

	SetConsoleCtrlHandler(CtrlHandler, TRUE);
	HANDLE thread = CreateThread(nullptr, 0, StdinThread, nullptr, 0, nullptr);
	if (thread) CloseHandle(thread);
	int code = continuous ? RunContinuous(o) : Run(o);
	TcpServer::Close();
	// Not a return: the CRT clean-up could wait for the thread blocked on stdin
	TerminateProcess(GetCurrentProcess(), (UINT)code);
	return code;
}
