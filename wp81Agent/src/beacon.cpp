// beacon command: {"cmd":"beacon","at":"2026-12-02T09:00"}
//
// Powers off until "at", then signals for 10 min with the wp81Beacon app (white screen, siren and vibration at the start of
// every minute), powers off until the same time of the next day, and so on. Every remote command is rejected meanwhile
// (HandleCommand). Only the user ends it, by closing the app in the task switcher.
//
// The due time is kept in RTC seconds: the window starts without the network and whatever the phone clock says. It is
// computed again from the server clock when it is known (clock change in spring and autumn, drift of the RTC).
//
// The window runs in its own thread, because a poll without network can block the main loop for a long time:
//   app running                                       nothing to do
//   app gone within 30 s of being suspended           the user closed it: end of beacon (the task switcher suspends it first)
//   app suspended for more than 30 s                  the user switched to something else: activated again
//   app gone otherwise (crash, closed by the system)  launched again
// The app state 0 is "unknown": no process.

#include "agent.h"
#include "gcs.h"
#include <objbase.h>

static const wchar_t* BEACON_IDENTITY = L"bbde7f34-9d27-4c2e-a5b2-44887ea436c3";

static const DWORD DAY_SEC = 86400;
static const DWORD MIN_DELAY_SEC = 120;
static const DWORD MAX_DELAY_SEC = 366 * DAY_SEC;
static const DWORD WAKE_LEAD_SEC = 60;		// the phone is unlocked ~30 s after the alarm
static const DWORD NEAR_SEC = 300;			// closer than that: the window thread waits for the time, the phone stays on
static const DWORD STOP_AFTER_SUSPEND_MS = 30000;
static const DWORD LAUNCH_MS = 10000;		// time given to the app to run after an activation

enum WindowResult { WINDOW_NONE, WINDOW_END, WINDOW_USER_STOP, WINDOW_CANCELLED };

static HANDLE g_thread = nullptr;
static HANDLE g_cancel = nullptr;
static HANDLE g_event = nullptr;			// the thread has something to report
static volatile LONG g_windowResult = WINDOW_NONE;
static volatile LONG g_launchError = 0;		// last HRESULT of the activation, 0 = the app runs
static LONG g_reportedError = 0;
static bool g_windowOver = false;			// the window thread has ended, beaconRtc not moved yet
static bool g_sleepNow = false;				// off as soon as the report is sent (just accepted, or end of the window)

static DWORD WindowSec() { return WakeWindowSec(); }
static DWORD PeriodSec() { return Scaled(DAY_SEC); }

static DWORD RtcSeconds()
{
	DWORD rtc = 0;
	return RtcQuery(&rtc, nullptr, nullptr) ? rtc : 0;
}

bool BeaconActive()
{
	const char* cmd = g_state.command ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(g_state.command, "cmd")) : nullptr;
	return cmd && strcmp(cmd, "beacon") == 0;
}

bool BeaconWindow() { return g_thread != nullptr; }

HANDLE BeaconEvent()
{
	if (!g_event) g_event = CreateEventExW(nullptr, nullptr, 0, EVENT_ALL_ACCESS);
	return g_event;
}

// "<name>_<version>_<arch>_<resourceId>_<hash>" to "<name>_<hash>!App". False if the app isn't installed.
static bool FindBeaconApp(std::wstring& fullName, std::wstring& aumid)
{
	if (!AppFindByIdentity(BEACON_IDENTITY, fullName)) return false;
	aumid = std::wstring(BEACON_IDENTITY) + fullName.substr(fullName.rfind(L'_')) + L"!App";
	return true;
}

// ─── Window thread ────────────────────────────────────────────────────────────
static bool EnsureUnlocked()
{
	bool locked = true;
	if (IsScreenLocked(&locked) && !locked) return true;
	ScreenOn();
	return UnlockScreen();
}

// parameter: seconds until the start, negative if the window has begun.
static DWORD WINAPI WindowThread(void* parameter)
{
	CoInitializeEx(nullptr, COINIT_MULTITHREADED);

	// Ticks of the start and of the end of the window.
	const LONGLONG untilStart = (LONG)(LONG_PTR)parameter;
	const LONGLONG start = (LONGLONG)GetTickCount64() + untilStart * 1000;
	const LONGLONG end = start + (LONGLONG)WindowSec() * 1000;
	Log("Beacon: window in %lld s, %lu s long", untilStart, WindowSec());

	LONG result = WINDOW_END;
	std::wstring fullName, aumid;
	VolumeSaved volume;
	bool prepared = false;
	ULONGLONG launched = 0;			// last activation
	ULONGLONG suspendedSince = 0;	// 0: not suspended
	ULONGLONG nextUnlock = 0;
	int lastState = -2;
	for (;;)
	{
		LONGLONG now = (LONGLONG)GetTickCount64();
		if (now >= end) break;
		DWORD waitMs = now < start ? (DWORD)(start - now) : 500;
		if (WaitForSingleObject(g_cancel, waitMs) == WAIT_OBJECT_0) { result = WINDOW_CANCELLED; break; }
		if ((LONGLONG)GetTickCount64() < start) continue;

		ULONGLONG tick = GetTickCount64();
		if (!prepared)
		{
			prepared = true;
			EnsureUnlocked();
			BrightnessMaximum();
			VolumeMaximum(volume);
			if (FindBeaconApp(fullName, aumid)) AppClose(fullName);	// left by a previous run of the agent
		}
		if (tick >= nextUnlock)
		{
			EnsureUnlocked();	// the power button locks the screen, which suspends the app
			nextUnlock = GetTickCount64() + 5000;
		}

		HRESULT hr = S_OK;
		int state = fullName.empty() ? -1 : AppState(fullName.c_str(), &hr);
		tick = GetTickCount64();
		if (state != lastState) Log("Beacon: app %s", AppStateName(state));
		lastState = state;

		bool launch = false;
		if (state == 1)
		{
			suspendedSince = 0;
			if (InterlockedExchange(&g_launchError, 0) != 0) SetEvent(g_event);
		}
		else if (state == 2 || state == 3)
		{
			if (!suspendedSince) suspendedSince = tick;
			launch = tick - suspendedSince > STOP_AFTER_SUSPEND_MS;
		}
		else if (suspendedSince && state != -1 && tick - suspendedSince <= STOP_AFTER_SUSPEND_MS)
		{
			Log("Beacon: closed %llu ms after being suspended: stopped by the user", tick - suspendedSince);
			result = WINDOW_USER_STOP;
			break;
		}
		else
		{
			suspendedSince = 0;
			launch = true;
		}
		if (launch && (!launched || tick - launched >= LAUNCH_MS))
		{
			DWORD pid = 0;
			hr = FindBeaconApp(fullName, aumid) ? AppActivate(aumid.c_str(), &pid) : HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
			launched = GetTickCount64();
			Log("Beacon: activation hr=0x%08X, pid %lu", (unsigned)hr, pid);
			if (FAILED(hr) && InterlockedExchange(&g_launchError, hr) != hr) SetEvent(g_event);
		}
	}

	if (prepared)
	{
		if (result != WINDOW_USER_STOP && !fullName.empty()) AppClose(fullName);
		VolumeRestore(volume);
		BrightnessMinimum();
	}
	InterlockedExchange(&g_windowResult, result);
	SetEvent(g_event);
	CoUninitialize();
	return 0;
}

static void StartWindow(DWORD rtcNow)
{
	if (g_thread || (LONG)(g_state.beaconRtc - rtcNow) > (LONG)NEAR_SEC || (LONG)(rtcNow - g_state.beaconRtc) >= (LONG)WindowSec()) return;
	if (!g_cancel) g_cancel = CreateEventExW(nullptr, nullptr, CREATE_EVENT_MANUAL_RESET, EVENT_ALL_ACCESS);
	BeaconEvent();
	ResetEvent(g_cancel);
	g_windowResult = WINDOW_NONE;
	g_launchError = g_reportedError = 0;
	g_thread = CreateThread(nullptr, 0, WindowThread, (void*)(LONG_PTR)(LONG)(g_state.beaconRtc - rtcNow), 0, nullptr);
	if (!g_thread) Log("Beacon: CreateThread error %lu", GetLastError());
}

// The agent stops: closes the app.
void BeaconStop()
{
	if (!g_thread) return;
	SetEvent(g_cancel);
	WaitForSingleObject(g_thread, 11000);
	CloseHandle(g_thread);
	g_thread = nullptr;
}

// ─── Schedule ─────────────────────────────────────────────────────────────────
// Next window after now: "at" if it is in the future, otherwise the next occurrence of its time of the day.
static __int64 NextDue(__int64 now)
{
	const char* text = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(g_state.command, "at"));
	__int64 at = ParseLocalIso(text);
	if (!at || at > now) return at;
	SYSTEMTIME first, today;
	UnixToLocal(at, first);
	UnixToLocal(now, today);
	today.wHour = 12;	// from noon to noon: adding 24 h always gives the next date, even when the clock changes
	today.wMinute = today.wSecond = today.wMilliseconds = 0;
	const __int64 noon = LocalToUnix(today);
	for (int day = 0; day <= 2; day++)
	{
		SYSTEMTIME st;
		UnixToLocal(noon + day * (__int64)DAY_SEC, st);
		st.wHour = first.wHour;
		st.wMinute = first.wMinute;
		st.wSecond = first.wSecond;
		__int64 due = LocalToUnix(st);
		if (due > now) return due;
	}
	return 0;
}

// Moves beaconRtc to the next window (the current one is over, even if the RTC is a second behind the window thread).
static void Advance(DWORD rtc)
{
	g_state.beaconRtc += PeriodSec();
	while ((LONG)(g_state.beaconRtc + WindowSec() - rtc) <= 0) g_state.beaconRtc += PeriodSec();
	// From the server clock. Not when the durations are scaled for a test: the period isn't a day.
	if (g_cfg.timeScale == 1 && ClockKnown())
	{
		__int64 now = ClockNowUnix();
		__int64 due = NextDue(now);
		if (due)
		{
			DWORD corrected = rtc + (DWORD)(due - now);
			if (corrected != g_state.beaconRtc) Log("Beacon: due time corrected by %ld s", (long)(corrected - g_state.beaconRtc));
			g_state.beaconRtc = corrected;
		}
	}
	SaveState();
	Log("Beacon: next window in %ld s", (long)(g_state.beaconRtc - rtc));
}

bool BeaconAccept(const cJSON* cmd, const char*& status, std::string& error)
{
	__int64 at = ParseLocalIso(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cmd, "at")));
	if (!at) { error = "at must be a local date \"YYYY-MM-DDTHH:MM\""; return false; }
	__int64 delay = at - ClockNowUnix();
	if (delay < MIN_DELAY_SEC) { error = Fmt("at must be at least %lu s in the future", MIN_DELAY_SEC); return false; }
	if (delay > MAX_DELAY_SEC) { error = "at is more than a year away"; return false; }
	// Checked now: no command can install it once beacon is active.
	status = "execution_error";
	std::wstring fullName, aumid;
	if (!FindBeaconApp(fullName, aumid)) { error = "wp81Beacon is not installed"; return false; }
	DWORD rtc = RtcSeconds();
	if (!rtc) { error = "beacon: the RTC is unreadable"; return false; }
	g_state.beaconRtc = rtc + (DWORD)delay;
	g_sleepNow = true;
	return true;
}

// Called before a poll: the window must not wait for the network.
void BeaconBeforePoll()
{
	if (!BeaconActive() || !g_state.beaconRtc) return;
	DWORD rtc = RtcSeconds();
	if (rtc) StartWindow(rtc);
}

bool BeaconTick(DWORD& waitMs, bool& pollNow)
{
	if (g_thread)
	{
		LONG launchError = g_launchError;
		if (launchError != g_reportedError)
		{
			g_reportedError = launchError;
			if (launchError) SetStatus("execution_error", Fmt("wp81Beacon: activation failed 0x%08X", (unsigned)launchError));
			else SetStatus("running");
			SaveState();
			pollNow = true;
		}
		if (g_windowResult == WINDOW_NONE) return false;
		WaitForSingleObject(g_thread, INFINITE);
		CloseHandle(g_thread);
		g_thread = nullptr;
		if (g_windowResult == WINDOW_USER_STOP)
		{
			SetActiveCommand(nullptr);
			g_state.beaconRtc = 0;
			DWORD rtc = RtcSeconds();
			if (rtc) g_state.lastSuccessRtc = rtc;	// the offline rules apply again from now
			SetStatus("idle");
			SaveState();
			TaskWindowRestart();
			pollNow = true;
			return false;
		}
		Log("Beacon: end of the window");
		g_sleepNow = g_windowOver = true;
	}

	DWORD rtc = RtcSeconds();
	if (!rtc) return false;
	if (g_windowOver || (LONG)(rtc - g_state.beaconRtc) >= (LONG)WindowSec()) Advance(rtc);
	g_windowOver = false;
	LONG delay = (LONG)(g_state.beaconRtc - rtc);
	if (delay <= (LONG)NEAR_SEC)
	{
		g_sleepNow = false;
		StartWindow(rtc);
		return false;
	}

	// Turned on by hand, or the agent was restarted: awake for a while (time to reach the phone over SSH), then off.
	DWORD awake = TaskWindowAwakeSec();
	if (!g_sleepNow && awake < WakeWindowSec())
	{
		DWORD next = (WakeWindowSec() - awake) * 1000;
		DWORD untilNear = (DWORD)(delay - (LONG)NEAR_SEC) * 1000;
		if (next < waitMs) waitMs = next;
		if (untilNear < waitMs) waitMs = untilNear;
		return false;
	}
	if (StayOnCharger(&waitMs))
	{
		g_sleepNow = true;	// as soon as it is unplugged
		DWORD untilNear = (DWORD)(delay - (LONG)NEAR_SEC) * 1000;
		if (untilNear < waitMs) waitMs = untilNear;
		return false;
	}
	g_sleepNow = false;
	if (SleepFor((DWORD)delay - WAKE_LEAD_SEC, "beacon")) return true;
	SetStatus("execution_error", "beacon: the alarm could not be set or the power off failed");
	SaveState();
	TaskWindowRestart();	// try again later
	pollNow = true;
	return false;
}
