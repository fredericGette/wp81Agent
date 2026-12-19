/*
 * wp81Agent: fleet agent service of the Lumia 520 phones (Windows Phone 8.1, LocalSystem). Plan: ..\..\wp81Agent-plan.md
 *
 * Service: agent.cpp (poll the bucket, report, commands, offline backoff). Phase 0 probes stay available from the console.
 *
 * Command line: install | uninstall | probe <probe...>
 * Probes:  poll | token | report | rtc | alarm <sec>|off | poweroff <alarmSec> <initiate|nt|exitwin> [delaySec] | reboot <method>
 *          charger | unlock | brightness min|max | volume [<type> <0..1>] | launch <aumid> | appstate <aumid|fullname> <seconds>
 *          deploy-pm <appx> [update] [options] | remove-pm <aumid|fullname> | deploy-th <appx> | run <command line>
 * Parameters (HKLM\SYSTEM\CurrentControlSet\Services\wp81Agent\Parameters): Id (REG_SZ, required), Bucket, KeyPath,
 *          Powertool (REG_SZ), PollSec (DWORD 60), LimitUser, LimitPassword, MarketTime (REG_SZ "17:30"),
 *          CameraPort (DWORD 5000), CameraMinBattery (DWORD 20),
 *          DebugTimeScale (DWORD 1: divides the offline durations and the awake window), DebugMarketWeekend (DWORD)
 * Log: D:\Documents\wp81Agent\wp81Agent.log (microSD card), or C:\Data\wp81Agent\wp81Agent.log without a card
 */

#include "common.h"
#include <objbase.h>
#include <roapi.h>
#include <stdio.h>
#include <vector>

static const wchar_t* SERVICE_DISPLAY = L"wp81Agent fleet agent";
static const wchar_t* SERVICE_DESC = L"Reports to the gette.fr bucket and runs its commands.";

static SERVICE_STATUS g_status = {};
static SERVICE_STATUS_HANDLE g_statusHandle = nullptr;
static HANDLE g_stopEvent = nullptr;

// ─── Probes ───────────────────────────────────────────────────────────────────
static std::string Narrow(const std::wstring& w)
{
	std::string s;
	for (wchar_t c : w) s += (c < 128) ? (char)c : '?';
	return s;
}

static int Probe(const std::vector<std::wstring>& a)
{
	if (a.empty()) return 2;
	const std::wstring& p = a[0];
	if (p == L"poll" || p == L"token" || p == L"report") return AgentConsole(p.c_str());
	if (p == L"rtc")
	{
		RtcLogState("RTC");
		return 0;
	}
	if (p == L"alarm" && a.size() > 1)
	{
		if (a[1] == L"off") return RtcDisableAlarm() ? 0 : 1;
		bool ok = RtcSetAlarm((DWORD)_wtoi(a[1].c_str()));
		RtcLogState("RTC");
		return ok ? 0 : 1;
	}
	if (p == L"poweroff" && a.size() > 2)
	{
		DWORD alarm = (DWORD)_wtoi(a[1].c_str());
		DWORD delay = a.size() > 3 ? (DWORD)_wtoi(a[3].c_str()) : 0;
		if (delay)
		{
			Log("Power off in %lu s", delay);
			Sleep(delay * 1000);
		}
		if (alarm && !RtcSetAlarm(alarm + 0)) return 1;
		RtcLogState("Before power off");
		return PowerOff(Narrow(a[2]).c_str(), false) ? 0 : 1;
	}
	if (p == L"reboot" && a.size() > 1) return PowerOff(Narrow(a[1]).c_str(), true) ? 0 : 1;
	if (p == L"unlock") return UnlockScreen() ? 0 : 1;
	if (p == L"panel" && a.size() == 1)
	{
		bool on = false, ok = PanelIsOn(&on);
		Log("Panel: %s", !ok ? "query failed" : on ? "on" : "off");
		return ok ? 0 : 1;
	}
	if (p == L"panel" && a.size() > 1)
	{
		bool changed = false, ok = PanelPower(a[1] != L"off", &changed);
		Log("Panel %s: %s%s", a[1] != L"off" ? "on" : "off", ok ? "OK" : "failed", changed ? ", changed" : "");
		return ok ? 0 : 1;
	}
	if (p == L"charger") { Log("On charger: %s", DeviceOnCharger() ? "yes" : "no or unknown"); return 0; }
	if (p == L"brightness" && a.size() > 1) return (a[1] == L"max" ? BrightnessMaximum() : BrightnessMinimum()) ? 0 : 1;
	if (p == L"volume")
	{
		bool ok = a.size() < 3 || VolumeSet((DWORD)_wtoi(a[1].c_str()), (float)_wtof(a[2].c_str()));
		float volume;
		for (DWORD type = 0; type < 3; type++) ok = VolumeGet(type, volume) && ok;
		return ok ? 0 : 1;
	}
	if (p == L"close" && a.size() > 1)
	{
		std::wstring fullName;
		HRESULT hr = AppResolveFullName(a[1].c_str(), fullName);
		if (FAILED(hr)) { Log("close: package not found 0x%08X", (unsigned)hr); return 1; }
		bool ok = AppClose(fullName);
		for (int i = 0; i < 20; i++)
		{
			HRESULT shr;
			int state = AppState(fullName.c_str(), &shr);
			Log("close: state %s hr=0x%08X", AppStateName(state), (unsigned)shr);
			if (state != 3) break;
			Sleep(500);
		}
		return ok ? 0 : 1;
	}
	if (p == L"launch" && a.size() > 1)
	{
		DWORD pid = 0;
		HRESULT hr = AppActivate(a[1].c_str(), &pid);
		Log("Launch %S: hr=0x%08X pid=%lu", a[1].c_str(), (unsigned)hr, pid);
		return FAILED(hr);
	}
	if (p == L"appstate" && a.size() > 2)
	{
		// Logs every change of the execution state (poll every 250 ms).
		ULONGLONG end = GetTickCount64() + (ULONGLONG)_wtoi(a[2].c_str()) * 1000;
		int last = -2;
		HRESULT lastHr = S_OK;
		while (GetTickCount64() < end)
		{
			HRESULT hr = S_OK;
			int state = AppState(a[1].c_str(), &hr);
			if (state != last || hr != lastHr)
			{
				Log("App state: %s (%d) hr=0x%08X", AppStateName(state), state, (unsigned)hr);
				last = state;
				lastHr = hr;
			}
			Sleep(250);
		}
		return 0;
	}
	if (p == L"deploy-pm" && a.size() > 1)
	{
		bool update = a.size() > 2 && a[2] == L"update";
		DWORD options = a.size() > 3 ? (DWORD)_wtoi(a[3].c_str()) : 0;
		HRESULT hr = AppDeployPackageManager(a[1].c_str(), update, options);
		Log("deploy-pm: hr=0x%08X", (unsigned)hr);
		return FAILED(hr);
	}
	if (p == L"remove-pm" && a.size() > 1)
	{
		std::wstring fullName;
		HRESULT hr = AppResolveFullName(a[1].c_str(), fullName);
		if (SUCCEEDED(hr)) hr = AppRemovePackageManager(fullName.c_str());
		Log("remove-pm: hr=0x%08X", (unsigned)hr);
		return FAILED(hr);
	}
	if (p == L"deploy-th" && a.size() > 1)
	{
		return RunLogged(L"C:\\Windows\\System32\\TH.exe " + a[1] + L" -di", 300000) == 0 ? 0 : 1;
	}
	if (p == L"run" && a.size() > 1)
	{
		std::wstring command;
		for (size_t i = 1; i < a.size(); i++) command += (i > 1 ? L" " : L"") + a[i];
		return RunLogged(command, 300000) == 0 ? 0 : 1;
	}
	Log("Unknown probe %S", p.c_str());
	return 2;
}

static std::vector<std::wstring> Split(const std::wstring& s)
{
	std::vector<std::wstring> parts;
	size_t i = 0;
	while (i < s.size())
	{
		while (i < s.size() && s[i] == L' ') i++;
		size_t j = i;
		while (j < s.size() && s[j] != L' ') j++;
		if (j > i) parts.push_back(s.substr(i, j - i));
		i = j;
	}
	return parts;
}

// ─── Service ──────────────────────────────────────────────────────────────────
static void LogBootState()
{
	SYSTEMTIME st;
	GetSystemTime(&st);
	Log("Service started, uptime %llu s, UTC %04d-%02d-%02d %02d:%02d:%02d", GetTickCount64() / 1000, st.wYear, st.wMonth, st.wDay,
		st.wHour, st.wMinute, st.wSecond);
	RtcLogState("Boot");
}

static DWORD WINAPI AgentThread(void*)
{
	CoInitializeEx(nullptr, COINIT_MULTITHREADED);
	AgentRun(g_stopEvent);
	CoUninitialize();
	return 0;
}

static void ReportStatus(DWORD state, DWORD waitHint = 0)
{
	static DWORD checkPoint = 1;
	g_status.dwCurrentState = state;
	g_status.dwWaitHint = waitHint;
	g_status.dwCheckPoint = (state == SERVICE_RUNNING || state == SERVICE_STOPPED) ? 0 : checkPoint++;
	if (g_statusHandle) SetServiceStatus(g_statusHandle, &g_status);
}

static DWORD WINAPI ControlHandler(DWORD control, DWORD, LPVOID, LPVOID)
{
	if (control == SERVICE_CONTROL_STOP || control == SERVICE_CONTROL_SHUTDOWN)
	{
		Log(control == SERVICE_CONTROL_STOP ? "Stop requested" : "System shutdown");
		ReportStatus(SERVICE_STOP_PENDING, 25000);
		SetEvent(g_stopEvent);
	}
	return NO_ERROR;
}

static VOID WINAPI ServiceMain(DWORD, LPWSTR*)
{
	g_statusHandle = RegisterServiceCtrlHandlerExW(AGENT_SERVICE_NAME, ControlHandler, nullptr);
	if (!g_statusHandle) return;
	g_status.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
	g_status.dwControlsAccepted = SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN;
	ReportStatus(SERVICE_START_PENDING, 3000);
	g_stopEvent = CreateEventExW(nullptr, nullptr, CREATE_EVENT_MANUAL_RESET, EVENT_ALL_ACCESS);
	ReportStatus(SERVICE_RUNNING);
	LogBootState();
	HANDLE agent = CreateThread(nullptr, 0, AgentThread, nullptr, 0, nullptr);
	WaitForSingleObject(g_stopEvent, INFINITE);
	WaitForSingleObject(agent, 20000);	// (the camera finishes its file)
	Log("Service stopped");
	ReportStatus(SERVICE_STOPPED);
}

static int Install()
{
	wchar_t path[MAX_PATH];
	GetModuleFileNameW(nullptr, path, MAX_PATH);
	SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CREATE_SERVICE);
	if (!scm) { wprintf(L"OpenSCManager failed: %lu\n", GetLastError()); return 1; }
	SC_HANDLE svc = CreateServiceW(scm, AGENT_SERVICE_NAME, SERVICE_DISPLAY, SERVICE_ALL_ACCESS, SERVICE_WIN32_OWN_PROCESS,
		SERVICE_AUTO_START, SERVICE_ERROR_NORMAL, path, nullptr, nullptr, nullptr, nullptr, nullptr);
	if (!svc) { wprintf(L"CreateService failed: %lu\n", GetLastError()); CloseServiceHandle(scm); return 1; }
	SERVICE_DESCRIPTIONW description = { const_cast<wchar_t*>(SERVICE_DESC) };
	ChangeServiceConfig2W(svc, SERVICE_CONFIG_DESCRIPTION, &description);
	wprintf(L"Service installed (%s). Start it with: sc start %s\n", path, AGENT_SERVICE_NAME);
	CloseServiceHandle(svc);
	CloseServiceHandle(scm);
	return 0;
}

static int Uninstall()
{
	SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
	if (!scm) { wprintf(L"OpenSCManager failed: %lu\n", GetLastError()); return 1; }
	SC_HANDLE svc = OpenServiceW(scm, AGENT_SERVICE_NAME, SERVICE_STOP | DELETE);
	if (!svc) { wprintf(L"OpenService failed: %lu\n", GetLastError()); CloseServiceHandle(scm); return 1; }
	SERVICE_STATUS status;
	ControlService(svc, SERVICE_CONTROL_STOP, &status);
	Sleep(1000);
	BOOL ok = DeleteService(svc);
	wprintf(ok ? L"Service uninstalled.\n" : L"DeleteService failed: %lu\n", GetLastError());
	CloseServiceHandle(svc);
	CloseServiceHandle(scm);
	return ok ? 0 : 1;
}

int wmain(int argc, wchar_t* argv[])
{
	if (argc > 1)
	{
		LogInit(true);
		if (_wcsicmp(argv[1], L"install") == 0) return Install();
		if (_wcsicmp(argv[1], L"uninstall") == 0) return Uninstall();
		if (_wcsicmp(argv[1], L"probe") == 0 && argc > 2)
		{
			CoInitializeEx(nullptr, COINIT_MULTITHREADED);
			std::vector<std::wstring> a;
			for (int i = 2; i < argc; i++) a.push_back(argv[i]);
			return Probe(a);
		}
		wprintf(L"Usage: %s install | uninstall | probe <poll | token | report | rtc | alarm <sec>|off | poweroff <alarmSec> <initiate|nt|exitwin> [delaySec] |\n"
			L"  reboot <method> | charger | unlock | brightness min|max | volume [<type> <0..1>] | launch <aumid> | appstate <aumid> <sec> | deploy-pm <appx> [update] [options] |\n"
			L"  remove-pm <aumid> | deploy-th <appx> | run <command line>>\n", argv[0]);
		return 1;
	}
	LogInit(false);
	SERVICE_TABLE_ENTRYW table[] = { { const_cast<wchar_t*>(AGENT_SERVICE_NAME), ServiceMain }, { nullptr, nullptr } };
	StartServiceCtrlDispatcherW(table);
	return 0;
}
