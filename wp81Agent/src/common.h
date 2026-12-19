#pragma once

#include <windows.h>
#include "Win32Phone.h"
#include <string>

// ─── Paths and names ──────────────────────────────────────────────────────────
#define AGENT_SERVICE_NAME L"wp81Agent"
#define AGENT_DIR          L"C:\\Data\\wp81Agent"
#define AGENT_PARAMS_KEY   L"SYSTEM\\CurrentControlSet\\Services\\wp81Agent\\Parameters"

// ─── log.cpp ──────────────────────────────────────────────────────────────────
void LogInit(bool console);
void Log(const char* format, ...);

// ─── registry (log.cpp) ───────────────────────────────────────────────────────
bool RegGetString(const wchar_t* name, std::wstring& value);
bool RegGetDword(const wchar_t* name, DWORD& value);
bool RegSetString(const wchar_t* name, const wchar_t* value);
bool RegDeleteParam(const wchar_t* name);

// ─── power.cpp ────────────────────────────────────────────────────────────────
bool RtcSetAlarm(DWORD delaySeconds);
bool RtcDisableAlarm();
// Any value may be null. Missing alarm: *alarmTime = 0xFFFFFFFF.
bool RtcQuery(DWORD* rtcTime, DWORD* alarmTime, BYTE* alarmStatus);
void RtcLogState(const char* label);
bool EnablePrivilege(const wchar_t* name);
// method: "initiate" (InitiateSystemShutdownExW), "nt" (NtShutdownSystem(ShutdownPowerOff)), "exitwin" (ExitWindowsEx)
bool PowerOff(const char* method, bool reboot);
bool IsScreenLocked(bool* locked);
bool UnlockScreen();
bool ScreenOn();
bool PanelIsOn(bool* on);	// asks the panel driver
bool PanelPower(bool on, bool* changed);	// the LCD alone, without lock nor standby. changed may be null
bool BrightnessMinimum();
bool BrightnessKeepMinimum();
bool BrightnessMaximum();

// ─── volume.cpp ───────────────────────────────────────────────────────────────
#define VOLUME_MAX 1.0f
struct VolumeSaved
{
	bool valid = false;
	float volume[2] = {};
	BOOL muted = FALSE;
};
bool VolumeGet(DWORD type, float& volume);	// 0 ringer and notifications, 1 media, 2 call
bool VolumeSet(DWORD type, float volume);
bool VolumeMute(BOOL mute, BOOL* previous);
void VolumeMaximum(VolumeSaved& saved);		// also unmutes
void VolumeRestore(const VolumeSaved& saved);

// ─── device.cpp ───────────────────────────────────────────────────────────────
bool DeviceOnCharger();           // false if unknown
int DeviceBatteryPercent();      // -1 if unknown
bool DeviceBatteryTemperature(double* celsius);
bool DeviceLight(double* lux, bool* saturated);	// about 0.5 s
bool DeviceProximity(bool* detected);
std::string DeviceIpAddress();   // "" if no route

// ─── appx.cpp ─────────────────────────────────────────────────────────────────
HRESULT AppActivate(const wchar_t* aumid, DWORD* pid);
// Returns the PackageExecutionState (0 unknown, 1 running, 2 suspending, 3 suspended, 4 terminated) or -1.
int AppState(const wchar_t* aumidOrFullName, HRESULT* hrOut);
const char* AppStateName(int state);
HRESULT AppResolveFullName(const wchar_t* aumidOrFullName, std::wstring& fullName);
// Windows.Management.Deployment.PackageManager.AddPackageAsync (update = UpdatePackageAsync).
HRESULT AppDeployPackageManager(const wchar_t* appxPath, bool update, DWORD options);
HRESULT AppRemovePackageManager(const wchar_t* packageFullName);
bool AppFindByIdentity(const std::wstring& identity, std::wstring& fullName);
bool AppClose(const std::wstring& fullName);

// ─── agent.cpp ────────────────────────────────────────────────────────────────
void AgentRun(HANDLE stopEvent);         // service main loop
int AgentConsole(const wchar_t* what);   // "poll": one poll from the console

// ─── process (appx.cpp) ───────────────────────────────────────────────────────
// Runs a command line, logs its output (stdout + stderr), returns the exit code (or -1).
int RunLogged(const std::wstring& commandLine, DWORD timeoutMs, std::string* lastLine = nullptr);
