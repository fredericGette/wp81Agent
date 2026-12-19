#pragma once

// Shared by the agent sources: configuration and state (state.cpp), child process (supervisor.cpp), commands (tasks.cpp).

#include "common.h"
#include "cJSON/cJSON.h"

// ─── Configuration: registry Parameters (state.cpp) ───────────────────────────
struct Config
{
	std::string id;
	std::wstring bucket = L"gettefr.firebasestorage.app";
	std::wstring keyPath = AGENT_DIR L"\\key.json";
	std::wstring powertool = AGENT_DIR L"\\bin\\wp81powertool.exe";
	DWORD pollSec = 60;
	DWORD marketMinute = 17 * 60 + 30;	// MarketTime "17:30", in minutes
	bool marketWeekend = false;			// DebugMarketWeekend: scan on Saturday and Sunday too
	DWORD cameraPort = 5000;			// CameraPort: live stream of the camera command, 0 = none
	DWORD cameraMinBattery = 20;		// CameraMinBattery: below this level and without a charger, the camera command stops recording
	DWORD timeScale = 1;				// DebugTimeScale: divides the offline durations and the wake window
};
extern Config g_cfg;

void ReadConfig();
DWORD Scaled(DWORD seconds);	// seconds / timeScale, at least 30
DWORD WakeWindowSec();			// 10 min awake after a wake or a command, before powering off again

// ─── State: state.json (state.cpp) ────────────────────────────────────────────
struct State
{
	cJSON* command = nullptr;		// active command (owned), null = idle
	cJSON* lastExit = nullptr;		// last process of the active command: {"exe","code","time"} (owned)
	cJSON* lastInstall = nullptr;	// result of the last install command (owned)
	DWORD offlineStep = 0;			// 0 online; n: the last power off was the n-th offline sleep
	DWORD lastSuccessRtc = 0;		// RTC seconds of the last successful poll (0 = never)
	DWORD beaconRtc = 0;			// RTC seconds of the next beacon window, or of the current one
	std::string marketDone;			// "YYYY-MM-DD": the market scan of that day is done
	std::string status = "idle";
	std::string error;				// empty = null
};
extern State g_state;

void LoadState();
void SaveState();
void SetStatus(const char* status, const std::string& error = std::string());	// not saved
void SetActiveCommand(cJSON* command);	// takes ownership; null = idle. Not saved

// ─── Child process of the active command (supervisor.cpp) ─────────────────────
// One at a time, in a job object (killed with its own children); its output goes to the log, line by line.
struct ChildResult
{
	int code = -1;
	bool timedOut = false;
	bool replaced = false;		// stopped by ChildStopExe: run it again
	std::string lastLine;		// last line printed
};
// timeoutMs 0: none. interactive: its lines are also queued (ChildLine), ChildWrite goes to its stdin, and it is stopped by
// closing its stdin (killed if it goes on for more than 15 s).
// shownArgs: what the log shows of the arguments (no password). Null: args.
bool ChildStart(const std::wstring& exe, const std::wstring& args, const wchar_t* shownArgs, DWORD timeoutMs, std::string& error,
	bool interactive = false);
bool ChildActive();							// started, result not taken yet
HANDLE ChildHandle();						// to wait on, null if none
bool ChildFinished(ChildResult& result);	// true once, when the process has ended (or timed out, then it is killed)
void ChildStop(const char* reason);
// Stops the child if it runs this file, before it is replaced.
void ChildStopExe(const std::wstring& exe);
bool ChildLine(std::string& line);			// next line of an interactive child
HANDLE ChildLineEvent();					// set when a line is queued
bool ChildWrite(const char* text);
std::wstring QuoteArg(const std::wstring& arg);

// ─── Commands (tasks.cpp) ─────────────────────────────────────────────────────
// Validates a command and makes it the active one. Sets the status in any case.
void TaskAccept(const cJSON* cmd);
// Runs the active command. waitMs: max time before the next call; pollNow: something to report.
// True when a power off was requested.
bool TaskTick(DWORD& waitMs, bool& pollNow);
DWORD TaskPollSec();	// poll interval of the active command
bool TaskPollPaused();	// no poll now (stream)
void TaskWindowRestart();	// stay awake for WakeWindowSec from now
DWORD TaskWindowAwakeSec();
bool ClockUsable();		// the phone clock is right (the tools use it)
void SetLastExit(const char* exe, int code);
std::string ExitError(const char* exe, const ChildResult& result);
__int64 LocalToUnix(const SYSTEMTIME& local);	// 0 for an impossible date
void UnixToLocal(__int64 t, SYSTEMTIME& local);
__int64 ParseLocalIso(const char* s);			// "YYYY-MM-DDTHH:MM[:SS]", 0 if invalid

// ─── camera command (camera.cpp) ──────────────────────────────────────────────
void CameraInit();		// starts the upload thread
HANDLE CameraEvent();	// set when the result of the uploads changes
bool CameraAccept(const cJSON* cmd, std::string& error);
bool CameraActive();		// camera is the active command: the LCD is off
bool CameraRecording();		// and it isn't stopped by a low battery: no offline backoff, the segments wait on the card
void CameraReset();		// the active command changed
bool CameraTick(DWORD& waitMs, bool& pollNow);	// as TaskTick
bool CameraPollPaused();
void CameraReport(cJSON* json);	// adds the "camera" block to the device report

// ─── beacon command (beacon.cpp) ──────────────────────────────────────────────
bool BeaconAccept(const cJSON* cmd, const char*& status, std::string& error);
bool BeaconActive();		// beacon is the active command: the other commands are rejected, no offline backoff
bool BeaconWindow();		// the window thread runs: it handles the screen
void BeaconBeforePoll();	// starts the window
bool BeaconTick(DWORD& waitMs, bool& pollNow);	// as TaskTick
HANDLE BeaconEvent();		// set when the window thread has something to report
void BeaconStop();			// closes the app

// ─── agent.cpp ────────────────────────────────────────────────────────────────
bool SleepFor(DWORD seconds, const char* reason);	// RTC alarm + power off
// To call before SleepFor: true on a charger, the phone must stay on (checked again within a minute: waitMs, may be null).
bool StayOnCharger(DWORD* waitMs);
std::string Fmt(const char* format, ...);			// 512 characters max
std::wstring Utf16(const std::string& utf8);
