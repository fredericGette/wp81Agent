#pragma once

#include <windows.h>
#include <string>
#include "byte_buffer.h"

struct HttpResult
{
	DWORD status = 0;          // HTTP status, 0 when the request failed
	DWORD error = 0;           // WinHTTP error when status == 0
	std::string generation;    // x-goog-generation header (GCS)
	ByteBuffer body;           // response body (unless written to a file)
};

struct HttpRequestInfo
{
	const wchar_t* method = L"GET";
	const wchar_t* host = nullptr;
	std::wstring path;         // path + query, already escaped
	std::wstring headers;      // "Name: value\r\n..." (may be empty)
	const void* body = nullptr;
	DWORD bodySize = 0;
	HANDLE bodyFile = nullptr; // streamed upload (bodySize bytes from the current position) instead of body
	HANDLE outFile = nullptr;  // streamed download of a 2xx body instead of HttpResult::body
	DWORD timeoutMs = 30000;
};

// Sends one HTTPS request (TLS 1.2, no redirects, no cookies). Returns true when a response was received.
bool HttpSend(const HttpRequestInfo& request, HttpResult* result);
const char* HttpErrorText(DWORD error);

// ─── Clock from the server Date headers ─────────────────────────────────────
// The phone clock may be wrong after a power off (it boots in 2015): every response's Date header gives the offset.
bool ClockKnown();
__int64 ClockOffsetSeconds();   // server - system
__int64 ClockNowUnix();         // system UTC + offset
// "YYYY-MM-DDTHH:MM:SS" local time of ClockNowUnix() (time zone of the phone)
std::string ClockLocalIso();
