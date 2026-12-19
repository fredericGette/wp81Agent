// Log file (wp81Agent.log, 1 MiB then restarted, previous one kept as .log.old) and registry parameters.
// The log is in D:\Documents\wp81Agent\ when the phone has a usable microSD card, otherwise in C:\Data\wp81Agent\.

#include "common.h"
#include <stdio.h>

static CRITICAL_SECTION g_logLock;
static bool g_console = false;
static const wchar_t* LOG_DIR_SD = L"D:\\Documents\\wp81Agent";

void LogInit(bool console)
{
	g_console = console;
	InitializeCriticalSectionEx(&g_logLock, 0, 0);
	CreateDirectoryW(AGENT_DIR, nullptr);
}

static HANDLE OpenLog(const std::wstring& path)
{
	// The service and a console probe can write at the same time: wait for the other one.
	for (int i = 0; ; i++)
	{
		HANDLE file = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (file != INVALID_HANDLE_VALUE || GetLastError() != ERROR_SHARING_VIOLATION || i == 20) return file;
		Sleep(10);
	}
}

// Appends a line to the log of a folder. Returns false if it can't be written there.
static bool AppendLine(const wchar_t* dir, const char* line)
{
	std::wstring path = std::wstring(dir) + L"\\wp81Agent.log";
	HANDLE file = OpenLog(path);
	if (file == INVALID_HANDLE_VALUE && GetLastError() == ERROR_PATH_NOT_FOUND)
	{
		std::wstring parent(dir, wcsrchr(dir, L'\\') - dir);
		CreateDirectoryW(parent.c_str(), nullptr);
		if (CreateDirectoryW(dir, nullptr)) file = OpenLog(path);
	}
	if (file == INVALID_HANDLE_VALUE) return false;
	LARGE_INTEGER size = {};
	GetFileSizeEx(file, &size);
	if (size.QuadPart > 1024 * 1024)
	{
		CloseHandle(file);
		MoveFileExW(path.c_str(), (path + L".old").c_str(), MOVEFILE_REPLACE_EXISTING);
		file = OpenLog(path);
		if (file == INVALID_HANDLE_VALUE) return false;
	}
	DWORD length = (DWORD)strlen(line), written = 0;
	// The phone may be powered off right after a log line: write through.
	bool ok = WriteFile(file, line, length, &written, nullptr) && written == length && FlushFileBuffers(file);
	CloseHandle(file);
	return ok;
}

void Log(const char* format, ...)
{
	char line[1200];
	SYSTEMTIME st;
	GetLocalTime(&st);
	int n = _snprintf_s(line, sizeof(line), _TRUNCATE, "%04d-%02d-%02d %02d:%02d:%02d.%03d ", st.wYear, st.wMonth, st.wDay,
		st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
	va_list args;
	va_start(args, format);
	_vsnprintf_s(line + n, sizeof(line) - n - 3, _TRUNCATE, format, args);
	va_end(args);
	strcat_s(line, "\r\n");
	if (g_console)
	{
		fputs(line, stdout);
		fflush(stdout);
	}

	EnterCriticalSection(&g_logLock);
	// Chosen for each line: the card may be mounted after the start of the service, removed or full.
	if (!AppendLine(LOG_DIR_SD, line)) AppendLine(AGENT_DIR, line);
	LeaveCriticalSection(&g_logLock);
}

// ─── Registry parameters (HKLM\SYSTEM\CurrentControlSet\Services\wp81Agent\Parameters) ───
bool RegGetString(const wchar_t* name, std::wstring& value)
{
	HKEY key;
	if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, AGENT_PARAMS_KEY, 0, KEY_READ, &key) != ERROR_SUCCESS) return false;
	wchar_t text[1024];
	DWORD size = sizeof(text) - sizeof(wchar_t), type = 0;
	LSTATUS r = RegQueryValueExW(key, name, nullptr, &type, (LPBYTE)text, &size);
	RegCloseKey(key);
	if (r != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ)) return false;
	text[size / sizeof(wchar_t)] = 0;
	value = text;
	return true;
}

bool RegGetDword(const wchar_t* name, DWORD& value)
{
	HKEY key;
	if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, AGENT_PARAMS_KEY, 0, KEY_READ, &key) != ERROR_SUCCESS) return false;
	DWORD v = 0, size = sizeof(v), type = 0;
	LSTATUS r = RegQueryValueExW(key, name, nullptr, &type, (LPBYTE)&v, &size);
	RegCloseKey(key);
	if (r != ERROR_SUCCESS || type != REG_DWORD) return false;
	value = v;
	return true;
}

bool RegSetString(const wchar_t* name, const wchar_t* value)
{
	HKEY key;
	if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, AGENT_PARAMS_KEY, 0, nullptr, 0, KEY_ALL_ACCESS, nullptr, &key, nullptr) != ERROR_SUCCESS) return false;
	LSTATUS r = RegSetValueExW(key, name, 0, REG_SZ, (const BYTE*)value, (DWORD)((wcslen(value) + 1) * sizeof(wchar_t)));
	RegCloseKey(key);
	return r == ERROR_SUCCESS;
}

bool RegDeleteParam(const wchar_t* name)
{
	HKEY key;
	if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, AGENT_PARAMS_KEY, 0, KEY_ALL_ACCESS, &key) != ERROR_SUCCESS) return false;
	LSTATUS r = RegDeleteValueW(key, name);
	RegCloseKey(key);
	return r == ERROR_SUCCESS;
}
