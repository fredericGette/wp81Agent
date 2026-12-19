// Commands that become the active command: validation (TaskAccept) and execution (TaskTick, called by the main loop).
//
//   stop    alarm at "at", power off; idle on wake. On a charger: stays on and active until "at", then idle
//   limit   bin\wp81daylimit.exe in every 5-minute slot, SSH credentials from the registry (LimitUser, LimitPassword)
//   market  bin\wp81Equities.exe Monday to Friday at MarketTime (17:30), upload to public/market/<date>.json, 10 min awake,
//           then alarm for the next one and power off. Optional action (buy, sell, add, delete): edits the storage first.
//   camera  see camera.cpp
//   beacon  see beacon.cpp
//
// Local dates are computed from the server clock (ClockNowUnix). The tools use the phone clock: they only run once it is
// known to be right (NTP after the first successful poll).

#include "agent.h"
#include "gcs.h"
#include <stdio.h>

static const wchar_t* DAYLIMIT_EXE = AGENT_DIR L"\\bin\\wp81daylimit.exe";
static const wchar_t* DAYLIMIT_LOG_DIR = L"D:\\Documents\\wp81dailylimit";	// fixed in wp81daylimit, which doesn't create it
static const wchar_t* EQUITIES_EXE = AGENT_DIR L"\\bin\\wp81Equities.exe";
static const wchar_t* MARKET_DIR = AGENT_DIR L"\\market";
static const wchar_t* MARKET_STORAGE = AGENT_DIR L"\\market\\euronext_storage.json";
static const wchar_t* MARKET_SCAN = AGENT_DIR L"\\market\\scan.json";

static const DWORD LIMIT_SLOT_SEC = 300;		// wp81daylimit -s 5
static const DWORD LIMIT_SLOT_OFFSET_SEC = 20;	// after the slot boundary, so that a small clock offset doesn't shift the slot
static const DWORD MARKET_ATTEMPTS = 3;
static const DWORD MIN_SLEEP_SEC = 300;			// closer than that: stay on instead of powering off
static const DWORD MIN_STOP_SEC = 120;
static const DWORD MAX_STOP_SEC = 366 * 86400;

static ULONGLONG g_windowStart = 0;		// tick: start of the current awake window
static __int64 g_limitSlot = -1;		// last slot run
static DWORD g_scanAttempts = 0;
static std::string g_scanDate;			// day of the running scan
static ULONGLONG g_nextScanTick = 0;	// retry after a failure
static ULONGLONG g_nextUploadTick = 0;

static const char* Text(const cJSON* json, const char* name)
{
	return cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(json, name));
}

static const char* ActiveName()
{
	const char* cmd = g_state.command ? Text(g_state.command, "cmd") : nullptr;
	return cmd ? cmd : "";
}

bool ClockUsable() { return ClockKnown() && _abs64(ClockOffsetSeconds()) <= 60; }

void TaskWindowRestart() { g_windowStart = GetTickCount64(); }
DWORD TaskWindowAwakeSec() { return (DWORD)((GetTickCount64() - g_windowStart) / 1000); }

void SetLastExit(const char* exe, int code)
{
	cJSON_Delete(g_state.lastExit);
	g_state.lastExit = cJSON_CreateObject();
	cJSON_AddStringToObject(g_state.lastExit, "exe", exe);
	cJSON_AddNumberToObject(g_state.lastExit, "code", code);
	cJSON_AddStringToObject(g_state.lastExit, "time", ClockLocalIso().c_str());
}

std::string ExitError(const char* exe, const ChildResult& result)
{
	if (result.timedOut) return Fmt("%s: timeout, killed", exe);
	return Fmt("%s: exit code %d%s%.300s", exe, result.code, result.lastLine.empty() ? "" : ": ", result.lastLine.c_str());
}

// ─── Local dates ──────────────────────────────────────────────────────────────
__int64 LocalToUnix(const SYSTEMTIME& local)
{
	SYSTEMTIME utc;
	FILETIME ft;
	if (!TzSpecificLocalTimeToSystemTime(nullptr, &local, &utc) || !SystemTimeToFileTime(&utc, &ft)) return 0;
	ULARGE_INTEGER u;
	u.LowPart = ft.dwLowDateTime;
	u.HighPart = ft.dwHighDateTime;
	return (__int64)(u.QuadPart / 10000000ULL) - 11644473600LL;
}

void UnixToLocal(__int64 t, SYSTEMTIME& local)
{
	ULARGE_INTEGER u;
	u.QuadPart = (ULONGLONG)(t + 11644473600LL) * 10000000ULL;
	FILETIME ft = { u.LowPart, u.HighPart };
	SYSTEMTIME utc;
	FileTimeToSystemTime(&ft, &utc);
	if (!SystemTimeToTzSpecificLocalTime(nullptr, &utc, &local)) local = utc;
}

// "YYYY-MM-DDTHH:MM" or "YYYY-MM-DDTHH:MM:SS", local time. 0 if invalid.
__int64 ParseLocalIso(const char* s)
{
	unsigned y, mo, d, h, mi, sec = 0;
	int n = 0;
	if (!s || sscanf_s(s, "%4u-%2u-%2uT%2u:%2u%n", &y, &mo, &d, &h, &mi, &n) != 5) return 0;
	if (s[n] == ':')
	{
		int n2 = 0;
		if (sscanf_s(s + n, ":%2u%n", &sec, &n2) != 1) return 0;
		n += n2;
	}
	if (s[n] != 0) return 0;
	SYSTEMTIME st = {};
	st.wYear = (WORD)y; st.wMonth = (WORD)mo; st.wDay = (WORD)d; st.wHour = (WORD)h; st.wMinute = (WORD)mi; st.wSecond = (WORD)sec;
	return LocalToUnix(st);	// 0 for an impossible date
}

static std::string DateText(const SYSTEMTIME& st) { return Fmt("%04u-%02u-%02u", st.wYear, st.wMonth, st.wDay); }

// ─── stop ─────────────────────────────────────────────────────────────────────
static bool AcceptStop(const cJSON* cmd, std::string& error)
{
	__int64 at = ParseLocalIso(Text(cmd, "at"));
	if (!at) { error = "at must be a local date \"YYYY-MM-DDTHH:MM\""; return false; }
	__int64 delay = at - ClockNowUnix();
	if (delay < MIN_STOP_SEC) { error = Fmt("at must be at least %lu s in the future", MIN_STOP_SEC); return false; }
	if (delay > MAX_STOP_SEC) { error = "at is more than a year away"; return false; }
	return true;
}

static bool TickStop(DWORD& waitMs, bool& pollNow)
{
	if (!ClockKnown()) return false;	// (power lost between the acceptance and the power off: wait for the date)
	__int64 delay = ParseLocalIso(Text(g_state.command, "at")) - ClockNowUnix();
	if (delay > 0 && StayOnCharger(&waitMs))
	{
		if (g_state.status == "accepted")
		{
			SetStatus("running");
			SaveState();
		}
		if ((DWORD)delay * 1000ULL < waitMs) waitMs = (DWORD)delay * 1000;
		return false;
	}
	// Idle on wake, whatever woke the phone.
	SetActiveCommand(nullptr);
	SetStatus("idle");
	SaveState();
	if (delay < 30)
	{
		pollNow = true;
		return false;
	}
	if (SleepFor((DWORD)delay, "stop")) return true;
	SetStatus("execution_error", "stop: the alarm could not be set or the power off failed");
	SaveState();
	pollNow = true;
	return false;
}

// ─── limit ────────────────────────────────────────────────────────────────────
static bool ValidHost(const char* s)
{
	if (!s || !*s || *s == '-' || strlen(s) > 253) return false;
	for (; *s; s++)
		if (!((*s >= 'A' && *s <= 'Z') || (*s >= 'a' && *s <= 'z') || (*s >= '0' && *s <= '9') || *s == '.' || *s == '-')) return false;
	return true;
}

// The message ends up between double quotes in a command line of the PC's shell (shutdown /c "..."): nothing that cmd or
// PowerShell interprets there.
static bool ValidMessage(const char* s)
{
	if (strlen(s) > 200) return false;
	for (; *s; s++)
		if ((unsigned char)*s < 0x20 || strchr("\"%$`\\", *s)) return false;
	return true;
}

static bool ValidTarget(const char* s)
{
	if (!s || !*s || *s == '-' || strlen(s) > 64) return false;
	for (; *s; s++)
		if ((unsigned char)*s < 0x20 || *s == '"') return false;
	return true;
}

static bool AcceptLimit(const cJSON* cmd, std::string& error)
{
	if (!ValidHost(Text(cmd, "host"))) { error = "host must be a host name or an IPv4 address"; return false; }
	if (!ValidTarget(Text(cmd, "target"))) { error = "target must be a user name"; return false; }
	const cJSON* slots = cJSON_GetObjectItemCaseSensitive(cmd, "max_slots");
	if (slots && (!cJSON_IsNumber(slots) || slots->valuedouble != slots->valueint || slots->valueint < 1 || slots->valueint > 288))
	{
		error = "max_slots must be an integer from 1 to 288";
		return false;
	}
	const cJSON* message = cJSON_GetObjectItemCaseSensitive(cmd, "message");
	if (message && (!cJSON_IsString(message) || !ValidMessage(message->valuestring)))
	{
		error = "message: 200 bytes max, without \" % $ ` \\";
		return false;
	}
	return true;
}

static bool StartLimit(std::string& error)
{
	std::wstring user, password;
	if (!RegGetString(L"LimitUser", user) || !RegGetString(L"LimitPassword", password) || user.empty() || password.empty())
	{
		error = "LimitUser / LimitPassword are not set in the registry";
		return false;
	}
	// wp81daylimit counts the slots in this folder, and silently never reaches the limit without it.
	CreateDirectoryW(L"D:\\Documents", nullptr);
	CreateDirectoryW(DAYLIMIT_LOG_DIR, nullptr);
	if (GetFileAttributesW(DAYLIMIT_LOG_DIR) == INVALID_FILE_ATTRIBUTES)
	{
		error = Fmt("cannot create %S (no SD card?)", DAYLIMIT_LOG_DIR);
		return false;
	}
	const cJSON* slots = cJSON_GetObjectItemCaseSensitive(g_state.command, "max_slots");
	const char* message = Text(g_state.command, "message");
	std::wstring rest = L" -t " + QuoteArg(Utf16(Text(g_state.command, "target"))) + Utf16(Fmt(" -s 5 -x %d", slots ? slots->valueint : 72));
	if (message && *message) rest += L" -m " + QuoteArg(Utf16(message));
	rest += L" " + Utf16(Text(g_state.command, "host"));
	std::wstring args = L"-u " + QuoteArg(user) + L" -w " + QuoteArg(password) + rest;
	bool ok = ChildStart(DAYLIMIT_EXE, args, (L"-u " + user + L" -w ***" + rest).c_str(), 120000, error);
	SecureZeroMemory(&args[0], args.size() * sizeof(wchar_t));
	SecureZeroMemory(&password[0], password.size() * sizeof(wchar_t));
	return ok;
}

static void TickLimit(DWORD& waitMs, bool& pollNow)
{
	ChildResult result;
	if (ChildFinished(result))
	{
		if (result.replaced)
			g_limitSlot = -1;	// run again with the new file
		else
		{
			SetLastExit("wp81daylimit", result.code);
			if (result.code == 0) SetStatus("running");
			else SetStatus("execution_error", ExitError("wp81daylimit", result));
			SaveState();
			pollNow = true;
		}
	}
	if (ChildActive() || !ClockUsable()) return;
	__int64 now = ClockNowUnix() - LIMIT_SLOT_OFFSET_SEC;
	__int64 slot = now / LIMIT_SLOT_SEC;
	if (slot != g_limitSlot)
	{
		g_limitSlot = slot;
		std::string error;
		if (!StartLimit(error))
		{
			SetStatus("execution_error", error);
			SaveState();
			pollNow = true;
		}
	}
	DWORD next = (DWORD)((slot + 1) * LIMIT_SLOT_SEC - now) * 1000;
	if (next < waitMs) waitMs = next;
}

// ─── market ───────────────────────────────────────────────────────────────────
static bool ValidTicker(const char* s)
{
	if (!s || !*s || *s == '-' || strlen(s) > 31) return false;
	for (; *s; s++)
		if (!((*s >= 'A' && *s <= 'Z') || (*s >= 'a' && *s <= 'z') || (*s >= '0' && *s <= '9') || strchr(".-^=", *s))) return false;
	return true;
}

// Edits the storage with wp81Equities. status: what to report when it returns false.
static bool MarketAction(const cJSON* cmd, const char*& status, std::string& error)
{
	const cJSON* item = cJSON_GetObjectItemCaseSensitive(cmd, "action");
	if (!item) return true;	// {"cmd":"market"} only activates market
	status = "bad_parameters";
	const char* action = cJSON_GetStringValue(item);
	if (!action || (strcmp(action, "buy") && strcmp(action, "sell") && strcmp(action, "add") && strcmp(action, "delete")))
	{
		error = "action must be buy, sell, add or delete";
		return false;
	}
	const char* ticker = Text(cmd, "ticker");
	if (!ValidTicker(ticker)) { error = "ticker must be a Yahoo symbol (AIR.PA)"; return false; }
	std::wstring args = L"-s " + QuoteArg(MARKET_STORAGE) + L" --" + Utf16(action) + L" " + Utf16(ticker);
	if (!strcmp(action, "buy"))
	{
		const cJSON* app = cJSON_GetObjectItemCaseSensitive(cmd, "app");
		if (!cJSON_IsNumber(app) || !(app->valuedouble > 0) || app->valuedouble > 1e9) { error = "app must be a number > 0"; return false; }
		args += L" " + Utf16(Fmt("%.6f", app->valuedouble));
	}
	if (!strcmp(action, "add"))
	{
		const cJSON* categories = cJSON_GetObjectItemCaseSensitive(cmd, "categories");
		if (categories && (!cJSON_IsArray(categories) || cJSON_GetArraySize(categories) > 8)) { error = "categories must be an array of 8 strings max"; return false; }
		const cJSON* category;
		cJSON_ArrayForEach(category, categories)
		{
			const char* s = cJSON_GetStringValue(category);
			if (!s || !*s || strlen(s) > 47) { error = "categories: strings of 1 to 47 bytes"; return false; }
			args += L" " + QuoteArg(Utf16(s));
		}
	}

	if (GetFileAttributesW(EQUITIES_EXE) == INVALID_FILE_ATTRIBUTES)
	{
		status = "execution_error";
		error = "wp81Equities.exe is not installed";
		return false;
	}
	// A running scan saves the storage when it ends and would undo the edit: stopped here, it runs again afterwards.
	ChildStopExe(EQUITIES_EXE);
	std::string lastLine;
	int code = RunLogged(L"\"" + std::wstring(EQUITIES_EXE) + L"\" " + args, 30000, &lastLine);
	if (code == 0) return true;
	if (code != 2) status = "execution_error";
	error = Fmt("market %s: %.300s (exit code %d)", action, lastLine.c_str(), code);
	return false;
}

// Is there a scan on that local day?
static bool MarketDay(const SYSTEMTIME& st) { return g_cfg.marketWeekend || (st.wDayOfWeek >= 1 && st.wDayOfWeek <= 5); }

// Next scan time (unix). Today's one, even if it is in the past, as long as it isn't done.
static __int64 MarketDue(__int64 now)
{
	SYSTEMTIME today;
	UnixToLocal(now, today);
	for (int day = 0; day <= 7; day++)
	{
		// From noon to noon: adding 24 h always gives the next date, even when the clock changes.
		SYSTEMTIME noon = today;
		noon.wHour = 12;
		noon.wMinute = noon.wSecond = noon.wMilliseconds = 0;
		SYSTEMTIME st;
		UnixToLocal(LocalToUnix(noon) + day * 86400LL, st);
		if (!MarketDay(st) || DateText(st) == g_state.marketDone) continue;
		st.wHour = (WORD)(g_cfg.marketMinute / 60);
		st.wMinute = (WORD)(g_cfg.marketMinute % 60);
		return LocalToUnix(st);
	}
	return 0;
}

// A scan is usable if it has at least one stock (wp81Equities returns 1 as soon as one ticker failed).
static bool ScanUsable(int& failed)
{
	failed = 0;
	HANDLE f = CreateFileW(MARKET_SCAN, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
	if (f == INVALID_HANDLE_VALUE) return false;
	std::string text;
	char chunk[4096];
	DWORD read;
	while (ReadFile(f, chunk, sizeof(chunk), &read, nullptr) && read > 0) text.append(chunk, read);
	CloseHandle(f);
	cJSON* json = cJSON_Parse(text.c_str());
	int stocks = cJSON_GetArraySize(cJSON_GetObjectItemCaseSensitive(json, "held")) +
		cJSON_GetArraySize(cJSON_GetObjectItemCaseSensitive(json, "ranked"));
	cJSON* n = cJSON_GetObjectItemCaseSensitive(json, "failed");
	if (cJSON_IsNumber(n)) failed = n->valueint;
	cJSON_Delete(json);
	return stocks > 0;
}

static void ScanFinished(const ChildResult& result)
{
	SetLastExit("wp81Equities", result.code);
	int failed = 0;
	bool usable = !result.timedOut && ScanUsable(failed);
	if (usable)
	{
		// Kept under its date until it is uploaded (also after a power off).
		std::wstring file = std::wstring(MARKET_DIR) + L"\\" + Utf16(g_scanDate) + L".json";
		usable = MoveFileExW(MARKET_SCAN, file.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
		if (usable) SetStatus("running", failed ? Fmt("market: %d ticker(s) not scored", failed) : std::string());
		else SetStatus("execution_error", Fmt("market: cannot rename the scan (error %lu)", GetLastError()));
	}
	else
		SetStatus("execution_error", result.code == 0 ? std::string("wp81Equities: no stock in the scan") : ExitError("wp81Equities", result));
	g_scanAttempts++;
	if (usable || g_scanAttempts >= MARKET_ATTEMPTS)
	{
		if (!usable) Log("Market: %lu failed scans, given up for %s", g_scanAttempts, g_scanDate.c_str());
		g_state.marketDone = g_scanDate;
		g_scanAttempts = 0;
	}
	else
		g_nextScanTick = GetTickCount64() + 60000;
	g_nextUploadTick = 0;
	TaskWindowRestart();
	SaveState();
}

// Uploads the dated scans. True if something changed in the report.
static bool UploadScans()
{
	if (GetTickCount64() < g_nextUploadTick) return false;
	WIN32_FIND_DATAW data;
	HANDLE find = FindFirstFileExW((std::wstring(MARKET_DIR) + L"\\20*.json").c_str(), FindExInfoBasic, &data, FindExSearchNameMatch, nullptr, 0);
	if (find == INVALID_HANDLE_VALUE) return false;
	bool changed = false;
	do
	{
		std::wstring path = std::wstring(MARKET_DIR) + L"\\" + data.cFileName;
		std::string object = "public/market/" + Fmt("%S", data.cFileName);
		HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
		if (f == INVALID_HANDLE_VALUE) continue;
		HttpResult put;
		DWORD status = GcsPutFile(object, f, data.nFileSizeLow, "application/json", &put);
		CloseHandle(f);
		changed = true;
		if (status == 200)
		{
			Log("Market: %s uploaded (%lu bytes)", object.c_str(), data.nFileSizeLow);
			DeleteFileW(path.c_str());
			if (g_state.status == "execution_error") SetStatus("running");
		}
		else
		{
			SetStatus("execution_error", Fmt("upload %s: HTTP %lu %s", object.c_str(), status, status ? "" : HttpErrorText(put.error)));
			g_nextUploadTick = GetTickCount64() + 60000;
			break;
		}
	} while (FindNextFileW(find, &data));
	FindClose(find);
	if (changed) SaveState();
	return changed;
}

static bool TickMarket(DWORD& waitMs, bool& pollNow)
{
	ChildResult result;
	if (ChildFinished(result) && !result.replaced)
	{
		ScanFinished(result);
		pollNow = true;
	}
	if (ChildActive() || !ClockUsable()) return false;
	if (UploadScans()) pollNow = true;

	__int64 now = ClockNowUnix();
	__int64 due = MarketDue(now);
	ULONGLONG tick = GetTickCount64();
	if (!due) return false;
	if (now >= due)
	{
		if (tick < g_nextScanTick)
		{
			if (g_nextScanTick - tick < waitMs) waitMs = (DWORD)(g_nextScanTick - tick);
			return false;
		}
		SYSTEMTIME st;
		UnixToLocal(due, st);
		g_scanDate = DateText(st);
		DeleteFileW(MARKET_SCAN);
		std::string error;
		if (!ChildStart(EQUITIES_EXE, L"-s " + QuoteArg(MARKET_STORAGE) + L" -j " + QuoteArg(MARKET_SCAN), nullptr, 15 * 60000, error))
		{
			SetStatus("execution_error", error);
			SaveState();
			g_nextScanTick = tick + 60000;	// it may get installed meanwhile
			pollNow = true;
		}
		return false;
	}

	// Awake for the window (polls every minute), then off until the next scan.
	if (pollNow) return false;	// report first
	ULONGLONG awake = (tick - g_windowStart) / 1000;
	DWORD next = waitMs;
	if (due - now <= MIN_SLEEP_SEC)
		next = (DWORD)(due - now) * 1000;
	else if (awake < WakeWindowSec())
		next = (DWORD)(WakeWindowSec() - awake) * 1000;
	else if (StayOnCharger(&next))
	{
		if ((ULONGLONG)(due - now) * 1000 < next) next = (DWORD)(due - now) * 1000;
	}
	else
	{
		if (SleepFor((DWORD)(due - now), "market")) return true;
		SetStatus("execution_error", "market: the alarm could not be set or the power off failed");
		SaveState();
		TaskWindowRestart();	// try again later
	}
	if (next < waitMs) waitMs = next;
	return false;
}

// ─── Entry points ─────────────────────────────────────────────────────────────
void TaskAccept(const cJSON* cmd)
{
	const char* name = Text(cmd, "cmd");
	const char* status = "bad_parameters";
	std::string error;
	bool ok = false;
	cJSON* active = cJSON_Duplicate(cmd, true);
	if (!strcmp(name, "stop")) ok = AcceptStop(cmd, error);
	else if (!strcmp(name, "limit")) ok = AcceptLimit(cmd, error);
	else if (!strcmp(name, "camera")) ok = CameraAccept(cmd, error);
	else if (!strcmp(name, "beacon")) ok = BeaconAccept(cmd, status, error);
	else if (!strcmp(name, "market"))
	{
		CreateDirectoryW(MARKET_DIR, nullptr);
		ok = MarketAction(cmd, status, error);
		// The action is done: the active command must not repeat it after a reboot.
		cJSON_Delete(active);
		active = cJSON_CreateObject();
		cJSON_AddStringToObject(active, "cmd", "market");
	}
	if (!ok)
	{
		cJSON_Delete(active);
		SetStatus(status, error);	// the active command goes on
		return;
	}
	ChildStop("new command");
	SetActiveCommand(active);
	SetStatus("accepted");
	CameraReset();
	g_limitSlot = -1;
	g_scanAttempts = 0;
	g_nextScanTick = g_nextUploadTick = 0;
}

DWORD TaskPollSec()
{
	return strcmp(ActiveName(), "limit") == 0 && g_cfg.pollSec < LIMIT_SLOT_SEC ? LIMIT_SLOT_SEC : g_cfg.pollSec;
}

bool TaskPollPaused() { return !strcmp(ActiveName(), "camera") && CameraPollPaused(); }

bool TaskTick(DWORD& waitMs, bool& pollNow)
{
	const char* name = ActiveName();
	if (!*name) return false;
	if (!strcmp(name, "stop")) return TickStop(waitMs, pollNow);
	// "accepted" and "offline_recovered" have been reported.
	if (g_state.status == "accepted" || g_state.status == "offline_recovered")
	{
		SetStatus("running");
		SaveState();
	}
	if (!strcmp(name, "limit")) TickLimit(waitMs, pollNow);
	if (!strcmp(name, "market")) return TickMarket(waitMs, pollNow);
	if (!strcmp(name, "camera")) return CameraTick(waitMs, pollNow);
	if (!strcmp(name, "beacon")) return BeaconTick(waitMs, pollNow);
	return false;
}
