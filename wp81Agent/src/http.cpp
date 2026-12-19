// HTTPS requests with WinHTTP (loaded at run time, see winhttp_api.h, from wp81GoogleToken / wp81Curl).

#include "common.h"
#include "http.h"
#include "winhttp_api.h"
#include <time.h>
#include <stdio.h>

static WinHttpApi g_api = {};
static bool g_loaded = false;
static HINTERNET g_session = nullptr;
static SRWLOCK g_initLock = SRWLOCK_INIT;
static volatile LONG g_clockKnown = 0;
static volatile __int64 g_clockOffset = 0;

static bool Init()
{
	AcquireSRWLockExclusive(&g_initLock);
	if (!g_loaded)
	{
		const char* missing = nullptr;
		if (!LoadWinHttp(&g_api, &missing))
			Log("WinHTTP: cannot load (%s missing, error %lu)", missing, GetLastError());
		else
		{
			g_session = g_api.Open(L"wp81Agent/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, nullptr, nullptr, 0);
			if (!g_session)
				Log("WinHTTP: WinHttpOpen error %lu", GetLastError());
			else
			{
				DWORD protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
				g_api.SetOption(g_session, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof(protocols));
				g_loaded = true;
			}
		}
	}
	ReleaseSRWLockExclusive(&g_initLock);
	return g_loaded;
}

const char* HttpErrorText(DWORD error)
{
	switch (error)
	{
	case ERROR_WINHTTP_NAME_NOT_RESOLVED: return "name not resolved (no network?)";
	case ERROR_WINHTTP_CANNOT_CONNECT: return "cannot connect";
	case ERROR_WINHTTP_TIMEOUT: return "timeout";
	case ERROR_WINHTTP_CONNECTION_ERROR: return "connection reset";
	case ERROR_WINHTTP_SECURE_FAILURE: return "TLS failure";
	case ERROR_WINHTTP_SECURE_CERT_DATE_INVALID: return "certificate date invalid (clock?)";
	case ERROR_WINHTTP_SECURE_INVALID_CA: return "unknown certificate authority";
	default: return "WinHTTP error";
	}
}

static __int64 SystemTimeToUnix(const SYSTEMTIME& st)
{
	FILETIME ft;
	if (!SystemTimeToFileTime(&st, &ft)) return 0;
	ULARGE_INTEGER u;
	u.LowPart = ft.dwLowDateTime;
	u.HighPart = ft.dwHighDateTime;
	return (__int64)(u.QuadPart / 10000000ULL) - 11644473600LL;
}

static void UpdateClock(HINTERNET request)
{
	SYSTEMTIME date = {};
	DWORD size = sizeof(date);
	if (!g_api.QueryHeaders(request, WINHTTP_QUERY_DATE | WINHTTP_QUERY_FLAG_SYSTEMTIME, nullptr, &date, &size, nullptr)) return;
	__int64 server = SystemTimeToUnix(date);
	if (server < 1700000000LL) return;	// not a plausible date
	__int64 offset = server - _time64(nullptr);
	if (!g_clockKnown || offset != g_clockOffset)
	{
		if (!g_clockKnown || _abs64(offset - g_clockOffset) > 2) Log("Clock: server - phone = %lld s", offset);
		g_clockOffset = offset;
		InterlockedExchange(&g_clockKnown, 1);
	}
}

bool ClockKnown() { return g_clockKnown != 0; }
__int64 ClockOffsetSeconds() { return g_clockOffset; }
__int64 ClockNowUnix() { return _time64(nullptr) + g_clockOffset; }

std::string ClockLocalIso()
{
	ULARGE_INTEGER u;
	u.QuadPart = (ULONGLONG)(ClockNowUnix() + 11644473600LL) * 10000000ULL;
	FILETIME utc = { u.LowPart, u.HighPart }, local;
	SYSTEMTIME st = {};
	if (!FileTimeToLocalFileTime(&utc, &local) || !FileTimeToSystemTime(&local, &st)) GetLocalTime(&st);
	char text[32];
	_snprintf_s(text, _TRUNCATE, "%04u-%02u-%02uT%02u:%02u:%02u", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
	return text;
}

bool HttpSend(const HttpRequestInfo& r, HttpResult* result)
{
	result->status = 0;
	result->error = 0;
	result->generation.clear();
	if (!Init())
	{
		result->error = ERROR_NOT_READY;
		return false;
	}
	HINTERNET connection = g_api.Connect(g_session, r.host, 443, 0);
	HINTERNET request = connection ? g_api.OpenRequest(connection, r.method, r.path.c_str(), nullptr, nullptr, nullptr, WINHTTP_FLAG_SECURE) : nullptr;
	bool ok = request != nullptr;
	if (ok)
	{
		g_api.SetTimeouts(request, (int)r.timeoutMs, (int)r.timeoutMs, (int)r.timeoutMs, (int)r.timeoutMs);
		DWORD features = WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_REDIRECTS;
		g_api.SetOption(request, WINHTTP_OPTION_DISABLE_FEATURE, &features, sizeof(features));
		if (!r.headers.empty())
			g_api.AddRequestHeaders(request, r.headers.c_str(), (DWORD)-1, WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
		if (r.bodyFile)
		{
			ok = g_api.SendRequest(request, nullptr, 0, nullptr, 0, r.bodySize, 0) != 0;
			char chunk[16384];
			DWORD left = r.bodySize;
			while (ok && left > 0)
			{
				DWORD read = 0, written = 0;
				if (!ReadFile(r.bodyFile, chunk, left < sizeof(chunk) ? left : sizeof(chunk), &read, nullptr) || read == 0)
				{
					ok = false;
					SetLastError(ERROR_READ_FAULT);
					break;
				}
				ok = g_api.WriteData(request, chunk, read, &written) != 0;
				left -= read;
			}
		}
		else
			ok = g_api.SendRequest(request, nullptr, 0, (LPVOID)r.body, r.bodySize, r.bodySize, 0) != 0;
		ok = ok && g_api.ReceiveResponse(request, nullptr);
	}
	if (ok)
	{
		DWORD size = sizeof(result->status);
		g_api.QueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &result->status, &size, nullptr);
		UpdateClock(request);
		wchar_t generation[64];
		size = sizeof(generation);
		if (g_api.QueryHeaders(request, WINHTTP_QUERY_CUSTOM, L"x-goog-generation", generation, &size, nullptr))
			for (const wchar_t* p = generation; *p; p++) result->generation += (char)*p;

		bool toFile = r.outFile && result->status >= 200 && result->status < 300;
		char chunk[16384];
		for (;;)
		{
			DWORD read = 0;
			if (!g_api.ReadData(request, chunk, sizeof(chunk), &read))
			{
				ok = false;
				break;
			}
			if (read == 0) break;
			if (toFile)
			{
				DWORD written = 0;
				if (!WriteFile(r.outFile, chunk, read, &written, nullptr) || written != read)
				{
					ok = false;
					SetLastError(ERROR_WRITE_FAULT);
					break;
				}
			}
			else if (result->body.size < 1024 * 1024)
				result->body.Append(chunk, read);
		}
	}
	if (!ok)
	{
		result->error = GetLastError();
		result->status = 0;
	}
	if (request) g_api.CloseHandle(request);
	if (connection) g_api.CloseHandle(connection);
	return ok;
}
