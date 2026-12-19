// camera command: continuous recording by bin\wp81CamAgent.exe ("run"), in segments of a minute, uploaded to cameras/<id>/.
//
//   {"cmd":"camera"}        until another command replaces it. The parameters of the agents before 0.13 (mode, interval, duration) are refused
//
// wp81CamAgent runs as the child process for the whole command: it owns the camera and the port of the live stream, and tells what it does
// with events on its output (see wp81CamAgent/src/main.cpp). The polls go on, except during a stream. It stops by itself when its stdin is closed.
//
// The segments wait on the microSD card, <CAMERA_DIR>\YYYYMMDD\YYYYMMDD-HHMMSS.mp4, with a .jpg of the same name once per quarter of an hour.
// A worker thread uploads them (also the ones left by a previous command or boot), oldest first, each thumbnail after its segment, so
// that a thumbnail in the bucket always has its segment. When the card is nearly full it deletes the oldest ones.

#include "agent.h"
#include "gcs.h"
#include <stdio.h>
#include <algorithm>
#include <vector>

static const wchar_t* CAMERA_EXE = AGENT_DIR L"\\bin\\wp81CamAgent.exe";
static const wchar_t* CAMERA_CARD = L"D:\\";
static const wchar_t* CAMERA_DIR = L"D:\\Documents\\wp81Agent\\camera";
static const wchar_t* OLD_DIR = AGENT_DIR L"\\camera";	// before 0.13
static const DWORD RETRY_SEC = 60;
static const DWORD FIRST_RETRY_SEC = 5;
static const DWORD STUCK_SEC = 300;						// without a new segment
static const ULONGLONG MIN_FREE_BYTES = 100ULL * 1024 * 1024;
static const DWORD SUMMARY_MS = 3600 * 1000;			// one line in the log, not one per segment

// ─── Uploads (worker thread) ──────────────────────────────────────────────────
static HANDLE g_uploadWake = nullptr;		// a new file
static HANDLE g_uploadNews = nullptr;		// the error changed: wakes the main loop
static SRWLOCK g_uploadLock = SRWLOCK_INIT;
static struct Uploads						// under the lock
{
	std::string error;						// of the last upload, empty when it succeeded
	DWORD waiting = 0;						// segments
	ULONGLONG waitingBytes = 0;
	DWORD dropped = 0;						// segments, since the start of the service
} g_uploads;

struct QueuedFile { std::wstring name; DWORD size; };	// name without folder
static std::vector<QueuedFile> g_queue;		// oldest last (upload thread only)

static void SetUploadError(const std::string& error)
{
	AcquireSRWLockExclusive(&g_uploadLock);
	bool changed = g_uploads.error != error;
	g_uploads.error = error;
	ReleaseSRWLockExclusive(&g_uploadLock);
	if (!changed) return;
	Log("Camera: %s", error.empty() ? "uploads OK again" : error.c_str());
	SetEvent(g_uploadNews);
}

static Uploads GetUploads()
{
	AcquireSRWLockExclusive(&g_uploadLock);
	Uploads copy = g_uploads;
	ReleaseSRWLockExclusive(&g_uploadLock);
	return copy;
}

static bool IsVideo(const std::wstring& name) { return name.back() == L'4'; }

// YYYYMMDD-HHMMSS.mp4 or .jpg: 19 characters
static bool IsCameraFile(const wchar_t* name)
{
	return wcslen(name) == 19 && name[8] == L'-' && (!_wcsicmp(name + 15, L".mp4") || !_wcsicmp(name + 15, L".jpg"));
}

static std::wstring PathOf(const std::wstring& name) { return std::wstring(CAMERA_DIR) + L"\\" + name.substr(0, 8) + L"\\" + name; }

// By date; for the same date the segment is older than its thumbnail
static bool Newer(const QueuedFile& a, const QueuedFile& b)
{
	int order = a.name.compare(0, 15, b.name, 0, 15);
	return order ? order > 0 : IsVideo(b.name) && !IsVideo(a.name);
}

template <class F> static void ForEachEntry(const std::wstring& pattern, F each)
{
	WIN32_FIND_DATAW data;
	HANDLE find = FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &data, FindExSearchNameMatch, nullptr, 0);
	if (find == INVALID_HANDLE_VALUE) return;
	do
		if (data.cFileName[0] != L'.') each(data);
	while (FindNextFileW(find, &data));
	FindClose(find);
}

static std::vector<std::wstring> DayFolders()
{
	std::vector<std::wstring> days;
	ForEachEntry(std::wstring(CAMERA_DIR) + L"\\20*", [&](const WIN32_FIND_DATAW& data)
	{
		if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && wcslen(data.cFileName) == 8) days.push_back(data.cFileName);
	});
	return days;
}

static void CountQueue()
{
	DWORD waiting = 0;
	ULONGLONG bytes = 0;
	for (const QueuedFile& f : g_queue)
	{
		waiting += IsVideo(f.name);
		bytes += f.size;
	}
	AcquireSRWLockExclusive(&g_uploadLock);
	g_uploads.waiting = waiting;
	g_uploads.waitingBytes = bytes;
	ReleaseSRWLockExclusive(&g_uploadLock);
}

static void ScanQueue()
{
	g_queue.clear();
	// The folder of yesterday stays until 2:00: its last segment may not be there yet
	SYSTEMTIME st;
	UnixToLocal(ClockNowUnix() - 2 * 3600, st);
	std::wstring keep = Utf16(Fmt("%04u%02u%02u", st.wYear, st.wMonth, st.wDay));
	for (const std::wstring& day : DayFolders())
	{
		bool any = false;
		ForEachEntry(std::wstring(CAMERA_DIR) + L"\\" + day + L"\\*", [&](const WIN32_FIND_DATAW& data)
		{
			any = true;
			if (IsCameraFile(data.cFileName) && day.compare(0, 8, data.cFileName, 8) == 0) g_queue.push_back({ data.cFileName, data.nFileSizeLow });
		});
		if (!any && ClockKnown() && day < keep) RemoveDirectoryW((std::wstring(CAMERA_DIR) + L"\\" + day).c_str());
	}
	std::sort(g_queue.begin(), g_queue.end(), Newer);
	CountQueue();
}

// Deletes the oldest files while the card is nearly full
static void KeepFreeSpace()
{
	DWORD dropped = 0;
	std::wstring last;
	ULARGE_INTEGER freeBytes;
	while (!g_queue.empty() && GetDiskFreeSpaceExW(CAMERA_CARD, &freeBytes, nullptr, nullptr) && freeBytes.QuadPart < MIN_FREE_BYTES)
	{
		const QueuedFile& f = g_queue.back();
		if (!DeleteFileW(PathOf(f.name).c_str()) && GetLastError() != ERROR_FILE_NOT_FOUND)
		{
			Log("Camera: cannot delete %S (error %lu)", f.name.c_str(), GetLastError());
			break;
		}
		if (IsVideo(f.name)) { dropped++; last = f.name; }
		g_queue.pop_back();
	}
	if (!dropped) return;
	// A thumbnail without its segment would be useless
	if (!g_queue.empty() && !IsVideo(g_queue.back().name) && g_queue.back().name.compare(0, 15, last, 0, 15) == 0)
	{
		DeleteFileW(PathOf(g_queue.back().name).c_str());
		g_queue.pop_back();
	}
	Log("Camera: card nearly full, %lu segment(s) dropped, up to %S", dropped, last.c_str());
	AcquireSRWLockExclusive(&g_uploadLock);
	g_uploads.dropped += dropped;
	ReleaseSRWLockExclusive(&g_uploadLock);
	CountQueue();
}

// Uploads a file, then deletes it.
static bool UploadFile(const std::wstring& path, const std::wstring& name, DWORD size)
{
	HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
	if (f == INVALID_HANDLE_VALUE)
	{
		DWORD error = GetLastError();
		if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) return true;	// the card was removed, or somebody deleted it
		SetUploadError(Fmt("cannot read %S (error %lu)", name.c_str(), error));
		return false;
	}
	std::string object = "cameras/" + g_cfg.id + (IsVideo(name) ? "/" : "/thumbs/") + Fmt("%S", name.c_str());
	HttpResult put;
	DWORD status = GcsPutFile(object, f, size, IsVideo(name) ? "video/mp4" : "image/jpeg", &put);
	CloseHandle(f);
	if (status != 200)
	{
		// (without the name: the same error for the next segments isn't a news)
		SetUploadError(Fmt("camera: upload failed, HTTP %lu %s", status, status ? "" : HttpErrorText(put.error)));
		return false;
	}
	if (!DeleteFileW(path.c_str()))
	{
		SetUploadError(Fmt("camera: cannot delete %S (error %lu)", name.c_str(), GetLastError()));	// not again at once
		return false;
	}
	SetUploadError(std::string());
	return true;
}

// The files of the agents before 0.13: the videos are uploaded, the pictures are deleted.
static bool UploadOld()
{
	std::wstring name;
	DWORD size = 0;
	ForEachEntry(std::wstring(OLD_DIR) + L"\\*", [&](const WIN32_FIND_DATAW& data)
	{
		if (IsCameraFile(data.cFileName) && IsVideo(data.cFileName)) { name = data.cFileName; size = data.nFileSizeLow; }
		else if (!(data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) DeleteFileW((std::wstring(OLD_DIR) + L"\\" + data.cFileName).c_str());
	});
	return !name.empty() && UploadFile(std::wstring(OLD_DIR) + L"\\" + name, name, size);
}

static DWORD WINAPI UploadThread(void*)
{
	DWORD uploaded = 0;
	ULONGLONG kb = 0, uploadMs = 0, summary = GetTickCount64(), scanned = 0;
	for (;;)
	{
		for (;;)
		{
			if (g_queue.empty() || GetTickCount64() - scanned > RETRY_SEC * 1000)
			{
				ScanQueue();
				scanned = GetTickCount64();
				KeepFreeSpace();
			}
			if (g_queue.empty()) break;
			QueuedFile file = g_queue.back();
			ULONGLONG start = GetTickCount64();
			if (!UploadFile(PathOf(file.name), file.name, file.size)) break;
			g_queue.pop_back();
			CountQueue();
			uploaded += IsVideo(file.name);
			kb += file.size / 1024;
			uploadMs += GetTickCount64() - start;
		}
		if (g_queue.empty()) while (UploadOld()) {}
		if (GetTickCount64() - summary > SUMMARY_MS)
		{
			if (uploaded) Log("Camera: %lu segments uploaded in the last hour (%llu KB, %llu s), %lu waiting", uploaded, kb, uploadMs / 1000, GetUploads().waiting);
			summary = GetTickCount64();
			uploaded = 0;
			kb = uploadMs = 0;
		}
		WaitForSingleObject(g_uploadWake, RETRY_SEC * 1000);	// a new file, or a retry
		scanned = 0;
	}
}

void CameraInit()
{
	g_uploadWake = CreateEventExW(nullptr, nullptr, 0, EVENT_ALL_ACCESS);
	g_uploadNews = CreateEventExW(nullptr, nullptr, 0, EVENT_ALL_ACCESS);
	HANDLE thread = CreateThread(nullptr, 0, UploadThread, nullptr, 0, nullptr);
	if (thread) CloseHandle(thread);
}

HANDLE CameraEvent() { return g_uploadNews; }

// ─── Command ──────────────────────────────────────────────────────────────────
static struct Camera
{
	bool streaming = false;
	bool lowBattery = false;	// stopped until the phone is on a charger
	ULONGLONG lastNews = 0;		// tick: start of the process, or last segment, or end of a stream
	ULONGLONG nextStart = 0;	// tick: no start of the process before
	DWORD failures = 0;			// in a row
	std::string error;			// of the recorder, empty once it has made a segment
	std::string lastSegment;	// "YYYY-MM-DDTHH:MM:SS"
	int exposureUs = 0, iso = 0;
} g_camera;

bool CameraAccept(const cJSON* cmd, std::string& error)
{
	// An old command must not silently become a continuous recording
	static const char* OLD[] = { "mode", "interval", "duration" };
	for (const char* name : OLD)
		if (cJSON_GetObjectItemCaseSensitive(cmd, name))
		{
			error = Fmt("%s: no parameter since agent 0.13 (continuous recording)", name);
			return false;
		}
	return true;
}

bool CameraActive()
{
	const char* cmd = g_state.command ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(g_state.command, "cmd")) : nullptr;
	return cmd && strcmp(cmd, "camera") == 0;
}

bool CameraRecording() { return CameraActive() && !g_camera.lowBattery; }

void CameraReset()
{
	// The last events of the previous process (the segment that ended while it was stopped) aren't for the new command
	std::string line;
	while (ChildLine(line)) {}
	SetEvent(g_uploadWake);
	g_camera = Camera();
}

bool CameraPollPaused() { return g_camera.streaming; }

void CameraReport(cJSON* json)
{
	Uploads uploads = GetUploads();
	if (!CameraActive() && !uploads.waiting) return;
	cJSON* camera = cJSON_AddObjectToObject(json, "camera");
	cJSON_AddNumberToObject(camera, "waiting", uploads.waiting);
	cJSON_AddNumberToObject(camera, "waitingMB", (double)(uploads.waitingBytes * 10 / (1024 * 1024)) / 10);
	if (uploads.dropped) cJSON_AddNumberToObject(camera, "dropped", uploads.dropped);
	ULARGE_INTEGER freeBytes;
	if (GetDiskFreeSpaceExW(CAMERA_CARD, &freeBytes, nullptr, nullptr)) cJSON_AddNumberToObject(camera, "freeMB", (double)(freeBytes.QuadPart / (1024 * 1024)));
	else cJSON_AddNullToObject(camera, "freeMB");
	if (!CameraActive() || g_camera.lastSegment.empty()) return;
	cJSON_AddStringToObject(camera, "lastSegment", g_camera.lastSegment.c_str());
	cJSON_AddNumberToObject(camera, "exposureMs", g_camera.exposureUs / 1000.0);
	cJSON_AddNumberToObject(camera, "iso", g_camera.iso);
}

static bool StartsWith(const std::string& line, const char* prefix) { return line.compare(0, strlen(prefix), prefix) == 0; }

static void HandleEvent(const std::string& line, bool& pollNow)
{
	if (StartsWith(line, "FILE "))
	{
		size_t slash = line.rfind('\\');
		unsigned y, mo, d, h, mi, s;
		if (slash != std::string::npos && sscanf_s(line.c_str() + slash + 1, "%4u%2u%2u-%2u%2u%2u", &y, &mo, &d, &h, &mi, &s) == 6)
			g_camera.lastSegment = Fmt("%04u-%02u-%02uT%02u:%02u:%02u", y, mo, d, h, mi, s);
		if (g_camera.failures) Log("Camera: recording again");
		g_camera.failures = 0;
		g_camera.error.clear();
		g_camera.lastNews = GetTickCount64();
		SetEvent(g_uploadWake);
	}
	else if (StartsWith(line, "STATE "))
		sscanf_s(line.c_str() + 6, "%d %d", &g_camera.exposureUs, &g_camera.iso);
	else if (StartsWith(line, "STREAM_START"))
		g_camera.streaming = true;
	else if (line == "STREAM_END")
	{
		g_camera.streaming = false;
		g_camera.lastNews = GetTickCount64();
		// The network worked meanwhile: a long stream without polls doesn't count as offline
		DWORD rtc = 0;
		if (RtcQuery(&rtc, nullptr, nullptr) && rtc) g_state.lastSuccessRtc = rtc;
		pollNow = true;
	}
	else if (StartsWith(line, "ERROR "))
		g_camera.error = "camera: " + line.substr(6);
}

static bool StartCamera(std::string& error)
{
	// All the segments are on the card: nothing in the memory of the phone, whose wear can't be repaired
	CreateDirectoryW(L"D:\\Documents", nullptr);
	CreateDirectoryW(L"D:\\Documents\\wp81Agent", nullptr);
	CreateDirectoryW(CAMERA_DIR, nullptr);
	if (GetFileAttributesW(CAMERA_DIR) == INVALID_FILE_ATTRIBUTES)
	{
		error = "camera: no microSD card";
		return false;
	}
	// Half files left by a power cut
	for (const std::wstring& day : DayFolders())
	{
		std::wstring folder = std::wstring(CAMERA_DIR) + L"\\" + day + L"\\";
		ForEachEntry(folder + L"*.tmp*", [&](const WIN32_FIND_DATAW& data) { DeleteFileW((folder + data.cFileName).c_str()); });
	}
	std::wstring args = L"run -o " + QuoteArg(CAMERA_DIR);
	if (g_cfg.cameraPort) args += Utf16(Fmt(" -p %lu", g_cfg.cameraPort));
	return ChildStart(CAMERA_EXE, args + L" -c", nullptr, 0, error, true);
}

static void RecorderFailed(const std::string& error)
{
	g_camera.streaming = false;
	g_camera.error = error;
	g_camera.nextStart = GetTickCount64() + (g_camera.failures++ ? RETRY_SEC : FIRST_RETRY_SEC) * 1000;
}

bool CameraTick(DWORD& waitMs, bool& pollNow)
{
	ChildResult result;
	bool finished = ChildFinished(result);	// (then all its lines are in the queue)
	std::string line;
	while (ChildLine(line)) HandleEvent(line, pollNow);
	if (finished)
	{
		if (result.replaced)
		{
			g_camera.streaming = false;
			g_camera.nextStart = 0;	// goes on with the new file
		}
		else
		{
			SetLastExit("wp81CamAgent", result.code);
			RecorderFailed(g_camera.error.empty() ? ExitError("wp81CamAgent", result) : g_camera.error);
		}
	}
	if (ChildActive() && !g_camera.streaming && GetTickCount64() - g_camera.lastNews > STUCK_SEC * 1000ULL)
	{
		ChildStop("no segment");
		RecorderFailed(Fmt("camera: no segment for %lu s", STUCK_SEC));
	}

	// On battery, down to CameraMinBattery; then not before a charger is connected
	bool charger = DeviceOnCharger();
	int battery = DeviceBatteryPercent();
	if (charger && g_camera.lowBattery)
	{
		Log("Camera: on a charger again");
		g_camera.lowBattery = false;
	}
	else if (!charger && !g_camera.lowBattery && battery >= 0 && battery < (int)g_cfg.cameraMinBattery)
	{
		g_camera.lowBattery = true;
		g_camera.streaming = false;
		ChildStop("low battery");
		while (ChildLine(line)) HandleEvent(line, pollNow);
		g_camera.streaming = false;
		g_camera.error.clear();
	}

	ULONGLONG tick = GetTickCount64();
	if (!ChildActive() && !g_camera.lowBattery && ClockUsable())	// (the names of the files need the right date)
	{
		if (tick >= g_camera.nextStart)
		{
			std::string error;
			if (StartCamera(error)) g_camera.lastNews = tick;
			else
			{
				g_camera.error = error;
				g_camera.nextStart = tick + RETRY_SEC * 1000;	// the card or the tool may come back
			}
		}
		if (g_camera.nextStart > tick && g_camera.nextStart - tick < waitMs) waitMs = (DWORD)(g_camera.nextStart - tick);
	}

	std::string error = g_camera.error.empty() ? GetUploads().error : g_camera.error;
	std::string previous = g_state.status + g_state.error;
	if (g_camera.lowBattery) SetStatus("camera_low_battery", Fmt("battery %d%%, waits for a charger", battery < 0 ? 0 : battery));
	else if (!error.empty()) SetStatus("execution_error", error);
	else if (g_state.status == "execution_error" || g_state.status == "camera_low_battery") SetStatus("running");
	if (previous != g_state.status + g_state.error)
	{
		SaveState();
		pollNow = true;
	}
	return false;
}
