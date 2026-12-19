// Child process of the active command: started in a job object, output to the log, exit code, timeout, kill.

#include "agent.h"
#include <stdio.h>
#include <vector>

// Job objects aren't in mincore.lib: taken from kernel32legacy.dll at run time. Without them only the child itself is killed.
typedef HANDLE(WINAPI* CreateJobObjectWFn)(LPSECURITY_ATTRIBUTES, LPCWSTR);
typedef BOOL(WINAPI* AssignProcessToJobObjectFn)(HANDLE, HANDLE);
typedef BOOL(WINAPI* SetInformationJobObjectFn)(HANDLE, JOBOBJECTINFOCLASS, LPVOID, DWORD);
typedef BOOL(WINAPI* TerminateJobObjectFn)(HANDLE, UINT);
static CreateJobObjectWFn g_createJob;
static AssignProcessToJobObjectFn g_assignJob;
static SetInformationJobObjectFn g_setJob;
static TerminateJobObjectFn g_terminateJob;

static struct Child
{
	bool active = false;
	bool replaced = false;
	std::wstring exe;
	HANDLE process = nullptr;
	HANDLE job = nullptr;
	HANDLE pipe = nullptr;		// read end of its stdout + stderr
	HANDLE input = nullptr;		// interactive: write end of its stdin
	bool interactive = false;
	HANDLE reader = nullptr;	// thread that logs the output
	ULONGLONG start = 0;
	DWORD timeoutMs = 0;
	std::string lastLine;		// written by the reader thread, read once it has ended
} g_child;

// Lines of an interactive child (reader thread -> main thread)
static SRWLOCK g_linesLock = SRWLOCK_INIT;
static std::vector<std::string> g_lines;
static HANDLE g_lineEvent = nullptr;

HANDLE ChildLineEvent()
{
	if (!g_lineEvent) g_lineEvent = CreateEventExW(nullptr, nullptr, 0, EVENT_ALL_ACCESS);
	return g_lineEvent;
}

bool ChildLine(std::string& line)
{
	AcquireSRWLockExclusive(&g_linesLock);
	bool any = !g_lines.empty();
	if (any)
	{
		line = g_lines.front();
		g_lines.erase(g_lines.begin());
	}
	ReleaseSRWLockExclusive(&g_linesLock);
	return any;
}

static void LoadJobApi()
{
	static bool done = false;
	if (done) return;
	done = true;
	const wchar_t* dlls[] = { L"kernel32legacy.dll", L"kernelbase.dll", L"kernel32.dll" };
	for (const wchar_t* name : dlls)
	{
		HMODULE dll = LoadLibraryExW(name, nullptr, 0);
		if (!dll) continue;
		g_createJob = (CreateJobObjectWFn)GetProcAddress(dll, "CreateJobObjectW");
		g_assignJob = (AssignProcessToJobObjectFn)GetProcAddress(dll, "AssignProcessToJobObject");
		g_setJob = (SetInformationJobObjectFn)GetProcAddress(dll, "SetInformationJobObject");
		g_terminateJob = (TerminateJobObjectFn)GetProcAddress(dll, "TerminateJobObject");
		if (g_createJob && g_assignJob && g_setJob && g_terminateJob) return;
	}
	g_createJob = nullptr;
	Log("Child: no job object API");
}

static HANDLE CreateKillJob()
{
	LoadJobApi();
	HANDLE job = g_createJob ? g_createJob(nullptr, nullptr) : nullptr;
	if (!job) return nullptr;
	// The agent's end (even a crash) closes the job and kills the child.
	JOBOBJECT_EXTENDED_LIMIT_INFORMATION info = {};
	info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
	if (!g_setJob(job, JobObjectExtendedLimitInformation, &info, sizeof(info))) Log("Child: SetInformationJobObject error %lu", GetLastError());
	return job;
}

std::wstring QuoteArg(const std::wstring& arg)
{
	if (!arg.empty() && arg.find_first_of(L" \t\"") == std::wstring::npos) return arg;
	// Rules of the C runtime: backslashes are doubled only before a quote.
	std::wstring quoted = L"\"";
	size_t backslashes = 0;
	for (wchar_t c : arg)
	{
		if (c == L'\\')
		{
			backslashes++;
			continue;
		}
		quoted.append(c == L'"' ? backslashes * 2 + 1 : backslashes, L'\\');
		backslashes = 0;
		quoted += c;
	}
	quoted.append(backslashes * 2, L'\\');
	return quoted + L"\"";
}

static void LogLine(std::string& line)
{
	while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) line.pop_back();
	if (!line.empty())
	{
		// (a segment of the camera every minute: not in the log)
		if (!g_child.interactive || (line.compare(0, 5, "FILE ") && line.compare(0, 6, "STATE "))) Log("  | %s", line.c_str());
		g_child.lastLine = line;
		if (g_child.interactive)
		{
			AcquireSRWLockExclusive(&g_linesLock);
			g_lines.push_back(line);
			ReleaseSRWLockExclusive(&g_linesLock);
			SetEvent(g_lineEvent);
		}
	}
	line.clear();
}

static DWORD WINAPI ReaderThread(void*)
{
	char chunk[1024];
	DWORD read;
	std::string line;
	while (ReadFile(g_child.pipe, chunk, sizeof(chunk), &read, nullptr) && read > 0)
		for (DWORD i = 0; i < read; i++)
		{
			if (chunk[i] == '\n' || line.size() > 900) LogLine(line);
			if (chunk[i] != '\n') line += chunk[i];
		}
	LogLine(line);
	return 0;
}

bool ChildStart(const std::wstring& exe, const std::wstring& args, const wchar_t* shownArgs, DWORD timeoutMs, std::string& error, bool interactive)
{
	if (g_child.active) ChildStop("another one starts");
	if (GetFileAttributesW(exe.c_str()) == INVALID_FILE_ATTRIBUTES)
	{
		error = Fmt("%S is not installed", exe.c_str());
		return false;
	}
	SECURITY_ATTRIBUTES sa = { sizeof(sa), nullptr, TRUE };
	HANDLE readEnd, writeEnd;
	if (!CreatePipe(&readEnd, &writeEnd, &sa, 0))
	{
		error = Fmt("CreatePipe error %lu", GetLastError());
		return false;
	}
	SetHandleInformation(readEnd, HANDLE_FLAG_INHERIT, 0);
	HANDLE inputRead = nullptr, inputWrite = nullptr;
	if (interactive)
	{
		if (!CreatePipe(&inputRead, &inputWrite, &sa, 0))
		{
			error = Fmt("CreatePipe error %lu", GetLastError());
			CloseHandle(readEnd);
			CloseHandle(writeEnd);
			return false;
		}
		SetHandleInformation(inputWrite, HANDLE_FLAG_INHERIT, 0);
		ChildLineEvent();
	}

	std::wstring command = L"\"" + exe + L"\" " + args;
	Log("Child: %S %S", exe.c_str(), shownArgs ? shownArgs : args.c_str());
	STARTUPINFOW si = { sizeof(si) };
	si.dwFlags = STARTF_USESTDHANDLES;
	si.hStdInput = inputRead;
	si.hStdOutput = writeEnd;
	si.hStdError = writeEnd;
	PROCESS_INFORMATION pi = {};
	BOOL ok = CreateProcessW(nullptr, &command[0], nullptr, nullptr, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, nullptr, &si, &pi);
	DWORD createError = GetLastError();
	SecureZeroMemory(&command[0], command.size() * sizeof(wchar_t));
	CloseHandle(writeEnd);
	if (inputRead) CloseHandle(inputRead);
	if (!ok)
	{
		if (inputWrite) CloseHandle(inputWrite);
		CloseHandle(readEnd);
		error = Fmt("cannot start %S (error %lu)", exe.c_str(), createError);
		return false;
	}

	g_child.job = CreateKillJob();
	if (g_child.job && !g_assignJob(g_child.job, pi.hProcess))
	{
		Log("Child: AssignProcessToJobObject error %lu", GetLastError());
		CloseHandle(g_child.job);
		g_child.job = nullptr;
	}
	g_child.active = true;
	g_child.replaced = false;
	g_child.exe = exe;
	g_child.process = pi.hProcess;
	g_child.pipe = readEnd;
	g_child.start = GetTickCount64();
	g_child.timeoutMs = timeoutMs;
	g_child.lastLine.clear();
	g_child.interactive = interactive;
	g_child.input = inputWrite;
	AcquireSRWLockExclusive(&g_linesLock);
	g_lines.clear();
	ReleaseSRWLockExclusive(&g_linesLock);
	g_child.reader = CreateThread(nullptr, 0, ReaderThread, nullptr, 0, nullptr);
	ResumeThread(pi.hThread);
	CloseHandle(pi.hThread);
	return true;
}

bool ChildActive() { return g_child.active; }
HANDLE ChildHandle() { return g_child.active ? g_child.process : nullptr; }

bool ChildWrite(const char* text)
{
	DWORD written;
	return g_child.active && g_child.input && WriteFile(g_child.input, text, (DWORD)strlen(text), &written, nullptr);
}

static void Kill()
{
	if (g_child.input)
	{
		// It finishes its file and releases the camera: the raw camera driver must not be left in the middle of its sequence.
		CloseHandle(g_child.input);
		g_child.input = nullptr;
		if (WaitForSingleObject(g_child.process, 15000) == WAIT_OBJECT_0) return;
		Log("Child: still running, killed");
	}
	if (g_child.job) g_terminateJob(g_child.job, 1);
	else TerminateProcess(g_child.process, 1);
	WaitForSingleObject(g_child.process, 5000);
}

static void Cleanup()
{
	// Closing the job kills what the child left running, so that the pipe ends and the reader too.
	if (g_child.job) CloseHandle(g_child.job);
	if (g_child.reader)
	{
		if (WaitForSingleObject(g_child.reader, 5000) != WAIT_OBJECT_0) Log("Child: output still open");
		CloseHandle(g_child.reader);
	}
	if (g_child.input) CloseHandle(g_child.input);
	CloseHandle(g_child.pipe);
	CloseHandle(g_child.process);
	g_child.job = g_child.input = g_child.reader = g_child.pipe = g_child.process = nullptr;
	g_child.active = false;
}

bool ChildFinished(ChildResult& result)
{
	if (!g_child.active) return false;
	bool ended = WaitForSingleObject(g_child.process, 0) == WAIT_OBJECT_0;
	ULONGLONG elapsed = GetTickCount64() - g_child.start;
	if (!ended && (!g_child.timeoutMs || elapsed < g_child.timeoutMs)) return false;
	result.timedOut = !ended;
	if (!ended) Kill();
	DWORD code = (DWORD)-1;
	GetExitCodeProcess(g_child.process, &code);
	result.code = result.timedOut ? -1 : (int)code;
	result.replaced = g_child.replaced;
	Cleanup();
	result.lastLine = g_child.lastLine;
	Log("Child: %s after %llu ms, exit code %d", result.timedOut ? "TIMEOUT (killed)" : result.replaced ? "stopped" : "done", elapsed, result.code);
	return true;
}

void ChildStop(const char* reason)
{
	if (!g_child.active) return;
	Log("Child: stopped (%s)", reason);
	Kill();
	Cleanup();
}

void ChildStopExe(const std::wstring& exe)
{
	if (!g_child.active || _wcsicmp(exe.c_str(), g_child.exe.c_str()) != 0) return;
	Log("Child: stopped, its file is being replaced");
	g_child.replaced = true;	// ChildFinished tells the task to run it again
	Kill();
}
