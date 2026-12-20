// Agent main loop: poll the bucket every PollSec (command check + device report), run the active command (tasks.cpp), keep
// the screen unlocked and dim (LCD off during the camera command), offline backoff (power off with the RTC alarm).
//
// Bucket objects: commands/<id>.json (GET, DELETE of that generation, then acted on), devices/<id>.json (PUT every poll).
// Times between boots are measured with the PMIC RTC: it keeps counting while the phone is off, the system clock may not.

#include "agent.h"
#include "gcs.h"
#include <stdio.h>

static const char* AGENT_VERSION = "0.13";

void InstallRun(const cJSON* cmd, std::string& status, std::string& error, cJSON* lastInstall);
static bool g_commandHandled = false;	// by the last Poll()

static DWORD OfflineTriggerSec() { return Scaled(3600); }
static DWORD OfflineSleepSec(DWORD step) { return Scaled(step <= 1 ? 6 * 3600 : step == 2 ? 12 * 3600 : 24 * 3600); }

std::string Fmt(const char* format, ...)
{
	char text[512];
	va_list args;
	va_start(args, format);
	_vsnprintf_s(text, _TRUNCATE, format, args);
	va_end(args);
	return text;
}

std::wstring Utf16(const std::string& utf8)
{
	int n = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), (int)utf8.size(), nullptr, 0);
	std::wstring wide(n, L'\0');
	if (n) MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), (int)utf8.size(), &wide[0], n);
	return wide;
}

static DWORD RtcNow()
{
	DWORD rtc = 0;
	return RtcQuery(&rtc, nullptr, nullptr) ? rtc : 0;
}

// ─── Commands ─────────────────────────────────────────────────────────────────
static void HandleCommand(const std::string& text)
{
	Log("Command: %.400s", text.c_str());
	g_commandHandled = true;
	if (!BeaconActive()) TaskWindowRestart();
	cJSON* json = cJSON_Parse(text.c_str());
	const char* cmd = json ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(json, "cmd")) : nullptr;
	static const char* TASKS[] = { "beacon", "camera", "market", "limit", "stop" };
	bool task = false;
	for (const char* t : TASKS) task = task || (cmd && strcmp(cmd, t) == 0);
	if (BeaconActive())
	{
		// Whatever it is. Only the user ends beacon, on the phone.
		g_state.status = "rejected_beacon_active";
		g_state.error = cmd ? Fmt("cmd \"%.64s\" rejected", cmd) : std::string("command rejected");
	}
	else if (!cJSON_IsObject(json) || !cmd)
	{
		g_state.status = "bad_parameters";
		g_state.error = "not a JSON object with a \"cmd\" string";
	}
	else if (strcmp(cmd, "install") == 0)
	{
		// One shot: the active command stays as it is.
		cJSON* lastInstall = cJSON_CreateObject();
		InstallRun(json, g_state.status, g_state.error, lastInstall);
		if (cJSON_GetObjectItemCaseSensitive(lastInstall, "result"))
		{
			cJSON_Delete(g_state.lastInstall);
			g_state.lastInstall = lastInstall;
		}
		else
			cJSON_Delete(lastInstall);	// rejected before it started (bad_parameters)
	}
	else if (task)
		TaskAccept(json);
	else
	{
		g_state.status = "unknown_command";
		g_state.error = Fmt("unknown cmd \"%.64s\"", cmd);
	}
	Log("Command: status %s (%s)", g_state.status.c_str(), g_state.error.c_str());
	cJSON_Delete(json);
	SaveState();
}

// ─── Poll ─────────────────────────────────────────────────────────────────────
static std::string DeviceReport()
{
	cJSON* json = cJSON_CreateObject();
	cJSON_AddStringToObject(json, "id", g_cfg.id.c_str());
	cJSON_AddStringToObject(json, "time", ClockLocalIso().c_str());
	cJSON_AddStringToObject(json, "ip", DeviceIpAddress().c_str());
	int battery = DeviceBatteryPercent();
	if (battery >= 0) cJSON_AddNumberToObject(json, "battery", battery);
	else cJSON_AddNullToObject(json, "battery");
	double celsius = 0;
	if (DeviceBatteryTemperature(&celsius)) cJSON_AddNumberToObject(json, "batteryTemperature", celsius);
	else cJSON_AddNullToObject(json, "batteryTemperature");
	double lux = 0;
	bool saturated = false, detected = false;
	if (!DeviceLight(&lux, &saturated)) cJSON_AddNullToObject(json, "light");
	else if (saturated) cJSON_AddStringToObject(json, "light", "saturated");
	else cJSON_AddNumberToObject(json, "light", lux);
	if (DeviceProximity(&detected)) cJSON_AddBoolToObject(json, "proximity", detected);
	else cJSON_AddNullToObject(json, "proximity");
	cJSON_AddItemToObject(json, "command", g_state.command ? cJSON_Duplicate(g_state.command, true) : cJSON_CreateNull());
	cJSON_AddStringToObject(json, "status", g_state.status.c_str());
	if (g_state.lastExit) cJSON_AddItemToObject(json, "lastExit", cJSON_Duplicate(g_state.lastExit, true));
	else cJSON_AddNullToObject(json, "lastExit");
	if (g_state.lastInstall) cJSON_AddItemToObject(json, "lastInstall", cJSON_Duplicate(g_state.lastInstall, true));
	if (g_state.error.empty()) cJSON_AddNullToObject(json, "error");
	else cJSON_AddStringToObject(json, "error", g_state.error.c_str());
	CameraReport(json);
	cJSON_AddStringToObject(json, "agent", AGENT_VERSION);
	cJSON_AddNumberToObject(json, "uptime", (double)(GetTickCount64() / 1000));
	char* text = cJSON_PrintUnformatted(json);
	std::string report = text;
	cJSON_free(text);
	cJSON_Delete(json);
	return report;
}

// One poll: command check, then device report. True if the bucket answered both.
static bool Poll()
{
	g_commandHandled = false;
	DWORD debugOffline = 0;
	if (RegGetDword(L"DebugOffline", debugOffline) && debugOffline)
	{
		Log("Poll: DebugOffline set, simulated network failure");
		return false;
	}
	std::string commandObject = "commands/" + g_cfg.id + ".json";
	HttpResult get;
	DWORD status = GcsGet(commandObject, &get);
	if (status == 200)
	{
		std::string text(get.body.data ? get.body.data : "", get.body.size);
		HttpResult del;
		DWORD delStatus = GcsDelete(commandObject, get.generation, &del);
		if (delStatus == 204 || delStatus == 200)
			HandleCommand(text);
		else if (delStatus == 412)
			Log("Command: replaced while it was read (generation %s), taken at the next poll", get.generation.c_str());
		else
		{
			Log("Command: DELETE failed, HTTP %lu %s", delStatus, delStatus ? "" : HttpErrorText(del.error));
			return false;
		}
	}
	else if (status != 404)
	{
		Log("Poll: GET %s failed, HTTP %lu %s", commandObject.c_str(), status, status ? "" : HttpErrorText(get.error));
		return false;
	}

	std::string report = DeviceReport();
	HttpResult put;
	status = GcsPut("devices/" + g_cfg.id + ".json", report.data(), (DWORD)report.size(), "application/json", &put);
	if (status != 200)
	{
		Log("Poll: PUT device report failed, HTTP %lu %s", status, status ? "" : HttpErrorText(put.error));
		return false;
	}
	return true;
}

// ─── Screen: unlocked, lit, dim; LCD off during the camera command ────────────
static int g_panelOff = -1;	// last state asked for, -1 unknown (a previous run of the agent may have left the LCD off)

static void KeepPanel(bool off)
{
	static bool failed = false;
	bool changed = false;
	const bool ok = PanelPower(!off, &changed);
	if (ok ? (changed || failed || g_panelOff != (int)off) : !failed) Log("Screen: LCD %s %s", off ? "off" : "on", ok ? "OK" : "failed");
	failed = !ok;
	g_panelOff = ok ? (int)off : -1;	// tried again
}

static void KeepScreen()
{
	if (BeaconWindow()) return;	// maximum brightness, and it unlocks the screen itself
	const bool off = CameraActive();
	if (!off && g_panelOff != 0) KeepPanel(false);	// once: then the power button does what it wants
	bool locked = false;
	if (IsScreenLocked(&locked) && locked)
	{
		ScreenOn();
		UnlockScreen();
	}
	if (off)
	{
		KeepPanel(true);	// at every check: the power button, or the unlock above, lights it again
		return;
	}
	// At every check, not only after an unlock by the agent: the user can lock and unlock between two checks.
	static bool failed = false;
	const bool ok = BrightnessKeepMinimum();
	if (ok == failed) Log("Brightness: minimum %s", ok ? "set again" : "could not be set");
	failed = !ok;
}

// ─── Power off with the RTC alarm ─────────────────────────────────────────────
// On a charger the phone starts again by itself ~20 s after a power off, and the boot clears the alarm.
bool StayOnCharger(DWORD* waitMs)
{
	static bool staying = false;
	const bool charger = DeviceOnCharger();
	if (charger != staying) Log("Charger %s", charger ? "connected: the phone stays on instead of powering off" : "disconnected");
	staying = charger;
	if (charger && waitMs && *waitMs > 60000) *waitMs = 60000;
	return charger;
}

bool SleepFor(DWORD seconds, const char* reason)
{
	ChildStop("power off");
	Log("Power off for %lu s (%s)", seconds, reason);
	if (!RtcSetAlarm(seconds))
	{
		Log("Power off cancelled: the alarm could not be set");
		return false;
	}
	RtcLogState("Before power off");
	return PowerOff("initiate", false);
}

// ─── Main loop ────────────────────────────────────────────────────────────────
// One poll, then the clock and the offline backoff. True when a power off was requested.
static bool PollAndOffline(bool& ok, bool& ntpDone, ULONGLONG firstPollTick)
{
	ok = Poll();
	DWORD rtc = RtcNow();
	if (ok)
	{
		g_state.lastSuccessRtc = rtc;
		if (g_state.offlineStep > 0)
		{
			Log("Offline: connection back after offline step %lu", g_state.offlineStep);
			g_state.offlineStep = 0;
			TaskWindowRestart();
			if (!g_commandHandled)
			{
				SetStatus("offline_recovered");
				Poll();	// report the recovery now
			}
		}
		SaveState();
		if (!ntpDone || _abs64(ClockOffsetSeconds()) > 60)
		{
			if (_abs64(ClockOffsetSeconds()) > 2 && GetFileAttributesW(g_cfg.powertool.c_str()) != INVALID_FILE_ATTRIBUTES)
			{
				RunLogged(L"\"" + g_cfg.powertool + L"\" --ntp", 90000);
				Poll();	// the offset to the server was measured with the previous clock
			}
			ntpDone = true;
		}
	}
	else if (BeaconActive())
		Log("Poll failed (beacon active: no offline backoff)");
	else if (CameraRecording())
		Log("Poll failed (recording: no offline backoff)");
	else if (rtc == 0)
		Log("Poll failed (RTC unreadable: no offline decision)");
	else if (g_state.offlineStep == 0)
	{
		DWORD offline = rtc - g_state.lastSuccessRtc;
		Log("Poll failed, offline for %lu s (trigger %lu s)", offline, OfflineTriggerSec());
		if (offline >= OfflineTriggerSec() && !StayOnCharger(nullptr))
		{
			g_state.offlineStep = 1;
			SaveState();
			return SleepFor(OfflineSleepSec(1), "offline 1");
		}
	}
	else
	{
		// Woken from an offline sleep: try for WakeWindowSec, then sleep longer.
		ULONGLONG awake = (GetTickCount64() - firstPollTick) / 1000;
		Log("Poll failed, offline step %lu, awake %llu s of %lu s", g_state.offlineStep, awake, WakeWindowSec());
		if (awake >= WakeWindowSec() && !StayOnCharger(nullptr))
		{
			g_state.offlineStep++;
			SaveState();
			return SleepFor(OfflineSleepSec(g_state.offlineStep), Fmt("offline %lu", g_state.offlineStep).c_str());
		}
	}
	return false;
}

void AgentRun(HANDLE stopEvent)
{
	ReadConfig();
	LoadState();
	std::string oldCommand;
	if (CameraActive() && !CameraAccept(g_state.command, oldCommand))
	{
		// Of an agent before 0.13
		SetActiveCommand(nullptr);
		SetStatus("bad_parameters", oldCommand);
		SaveState();
	}
	Log("Agent %s: id \"%s\", poll %lu s, time scale %lu, state %s, offline step %lu", AGENT_VERSION, g_cfg.id.c_str(), g_cfg.pollSec,
		g_cfg.timeScale, g_state.status.c_str(), g_state.offlineStep);
	if (g_cfg.id.empty())
	{
		Log("Agent: no Id in the registry, nothing to do");
		WaitForSingleObject(stopEvent, INFINITE);
		return;
	}
	if (g_cfg.bucket.empty())
	{
		Log("Agent: no Bucket in the registry, nothing to do");
		WaitForSingleObject(stopEvent, INFINITE);
		return;
	}
	if (!GcsInit(g_cfg.bucket, g_cfg.keyPath))
	{
		WaitForSingleObject(stopEvent, INFINITE);
		return;
	}

	// The shell refuses the unlock until ~30 s after boot.
	for (int i = 0; i < 24; i++)
	{
		bool locked = true;
		if (IsScreenLocked(&locked) && !locked) break;
		ScreenOn();
		if (UnlockScreen())
		{
			Log("Boot: unlocked at uptime %llu s", GetTickCount64() / 1000);
			break;
		}
		if (WaitForSingleObject(stopEvent, 5000) == WAIT_OBJECT_0) return;
	}
	BrightnessMinimum();

	// An alarm still pending here is one of a sleep that the user cut short.
	DWORD alarm = 0xFFFFFFFF;
	if (RtcQuery(nullptr, &alarm, nullptr) && alarm != 0xFFFFFFFF && RtcDisableAlarm()) Log("Boot: pending alarm disabled");

	DWORD rtc = RtcNow();
	if (g_state.lastSuccessRtc == 0 || rtc < g_state.lastSuccessRtc) g_state.lastSuccessRtc = rtc;	// first run, or RTC reset
	// The time spent powered off doesn't count as offline: at least 1 h of tries after a boot.
	DWORD bootRtc = rtc - (DWORD)(GetTickCount64() / 1000);
	if (rtc && (int)(bootRtc - g_state.lastSuccessRtc) > 0) g_state.lastSuccessRtc = bootRtc;
	CameraInit();
	bool ntpDone = false;
	ULONGLONG firstPollTick = GetTickCount64();	// start of the offline wake window
	ULONGLONG nextPoll = 0, nextScreen = 0;
	TaskWindowRestart();

	for (;;)
	{
		if (GetTickCount64() >= nextScreen)
		{
			KeepScreen();
			nextScreen = GetTickCount64() + g_cfg.pollSec * 1000;
		}
		BeaconBeforePoll();
		if (GetTickCount64() >= nextPoll && !TaskPollPaused())
		{
			bool ok = false;
			if (PollAndOffline(ok, ntpDone, firstPollTick)) break;
			nextPoll = GetTickCount64() + (ok ? TaskPollSec() : g_cfg.pollSec) * 1000;
		}

		// The active command (suspended while the phone is in an offline wake window, except the recording).
		DWORD waitMs = g_cfg.pollSec * 1000;
		bool pollNow = false;
		if ((g_state.offlineStep == 0 || CameraActive()) && TaskTick(waitMs, pollNow)) break;

		if (g_panelOff != (int)CameraActive()) KeepScreen();	// the command has just changed

		ULONGLONG now = GetTickCount64();
		if (pollNow) nextPoll = now;
		ULONGLONG next = nextPoll < nextScreen && !TaskPollPaused() ? nextPoll : nextScreen;
		if (next <= now) waitMs = 0;
		else if (next - now < waitMs) waitMs = (DWORD)(next - now);
		HANDLE handles[5] = { stopEvent, ChildLineEvent(), CameraEvent(), BeaconEvent(), ChildHandle() };
		if (WaitForMultipleObjectsEx(handles[4] ? 5 : 4, handles, FALSE, waitMs, FALSE) == WAIT_OBJECT_0) break;
	}
	ChildStop("agent stopped");
	BeaconStop();
	if (g_panelOff == 1) KeepPanel(false);	// nobody would light it again
	// After a power off request, wait for the system to stop the service.
	WaitForSingleObject(stopEvent, INFINITE);
}

int AgentConsole(const wchar_t* what)
{
	ReadConfig();
	LoadState();
	if (g_cfg.id.empty()) { Log("No Id in the registry"); return 1; }
	if (g_cfg.bucket.empty()) { Log("No Bucket in the registry"); return 1; }
	if (!GcsInit(g_cfg.bucket, g_cfg.keyPath)) return 1;
	if (_wcsicmp(what, L"token") == 0)
	{
		std::string token;
		bool ok = GcsToken(&token);
		Log("Token: %s (%u chars)", ok ? "OK" : "FAILED", (unsigned)token.size());
		return ok ? 0 : 1;
	}
	if (_wcsicmp(what, L"report") == 0)
	{
		Log("Report: %s", DeviceReport().c_str());
		return 0;
	}
	bool ok = Poll();
	Log("Poll: %s", ok ? "OK" : "FAILED");
	return ok ? 0 : 1;
}
