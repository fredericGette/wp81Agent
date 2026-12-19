// Power: PMIC RTC alarm (from wp81powertool rtc.cpp), power off, lock screen (from wp81powertool screenlock.cpp).

#include "common.h"
#include <roapi.h>
#include <winstring.h>
#include <stdio.h>

// ─── RTC alarm: Qualcomm PMIC driver qcpmic8930.sys (\\.\QCOMPMIC) ─────────────
// The driver checks both buffer lengths for an exact match; every output buffer ends with the PMIC library error (0 = OK).
// The RTC counts seconds from an arbitrary origin (not a calendar epoch), so alarms are always relative delays.
#define IOCTL_PM_RTC_GET_TIME         0x800A0FA8 // in: pmic                      out: time, error
#define IOCTL_PM_RTC_ENABLE_ALARM     0x800A0FB4 // in: pmic, alarm id, delay (s) out: error
#define IOCTL_PM_RTC_DISABLE_ALARM    0x800A0FB8 // in: pmic, alarm id            out: error
#define IOCTL_PM_RTC_GET_ALARM_TIME   0x800A0FBC // in: pmic, alarm id            out: alarm time, error
#define IOCTL_PM_RTC_GET_ALARM_STATUS 0x800A0FC0 // in: pmic                      out: status (u8), error
#define PMIC_INDEX 0
#define ALARM_ID   0

static HANDLE OpenPmic()
{
	HANDLE h = CreateFileW(L"\\\\.\\QCOMPMIC", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
	if (h == INVALID_HANDLE_VALUE && GetLastError() == ERROR_ACCESS_DENIED)
		h = CreateFileW(L"\\\\.\\QCOMPMIC", 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
	if (h == INVALID_HANDLE_VALUE) Log("PMIC: open error %lu", GetLastError());
	return h;
}

static bool PmicIoctl(HANDLE h, const char* name, DWORD ioctl, DWORD* in, DWORD inSize, DWORD* out, DWORD outSize)
{
	DWORD returned = 0;
	if (!DeviceIoControl(h, ioctl, in, inSize, out, outSize, &returned, nullptr))
	{
		Log("PMIC: %s error %lu", name, GetLastError());
		return false;
	}
	DWORD pmicError = out[outSize / sizeof(DWORD) - 1];
	if (pmicError != 0)
	{
		Log("PMIC: %s PMIC error %lu", name, pmicError);
		return false;
	}
	return true;
}

bool RtcSetAlarm(DWORD delaySeconds)
{
	HANDLE h = OpenPmic();
	if (h == INVALID_HANDLE_VALUE) return false;
	DWORD in[3] = { PMIC_INDEX, ALARM_ID, delaySeconds };
	DWORD out[1] = {};
	bool ok = PmicIoctl(h, "ENABLE_ALARM", IOCTL_PM_RTC_ENABLE_ALARM, in, sizeof(in), out, sizeof(out));
	CloseHandle(h);
	Log("RTC alarm in %lu s: %s", delaySeconds, ok ? "set" : "FAILED");
	return ok;
}

bool RtcDisableAlarm()
{
	HANDLE h = OpenPmic();
	if (h == INVALID_HANDLE_VALUE) return false;
	DWORD in[2] = { PMIC_INDEX, ALARM_ID };
	DWORD out[1] = {};
	bool ok = PmicIoctl(h, "DISABLE_ALARM", IOCTL_PM_RTC_DISABLE_ALARM, in, sizeof(in), out, sizeof(out));
	CloseHandle(h);
	return ok;
}

bool RtcQuery(DWORD* rtcTime, DWORD* alarmTime, BYTE* alarmStatus)
{
	HANDLE h = OpenPmic();
	if (h == INVALID_HANDLE_VALUE) return false;
	bool ok = true;
	if (rtcTime)
	{
		DWORD in[1] = { PMIC_INDEX };
		DWORD out[2] = {};
		ok = PmicIoctl(h, "GET_TIME", IOCTL_PM_RTC_GET_TIME, in, sizeof(in), out, sizeof(out)) && ok;
		*rtcTime = out[0];
	}
	if (alarmTime)
	{
		DWORD in[2] = { PMIC_INDEX, ALARM_ID };
		DWORD out[2] = {};
		ok = PmicIoctl(h, "GET_ALARM_TIME", IOCTL_PM_RTC_GET_ALARM_TIME, in, sizeof(in), out, sizeof(out)) && ok;
		*alarmTime = out[0];
	}
	if (alarmStatus)
	{
		DWORD in[1] = { PMIC_INDEX };
		DWORD out[2] = {};
		ok = PmicIoctl(h, "GET_ALARM_STATUS", IOCTL_PM_RTC_GET_ALARM_STATUS, in, sizeof(in), out, sizeof(out)) && ok;
		*alarmStatus = (BYTE)out[0];
	}
	CloseHandle(h);
	return ok;
}

void RtcLogState(const char* label)
{
	DWORD rtc = 0, alarm = 0;
	BYTE status = 0;
	if (!RtcQuery(&rtc, &alarm, &status))
	{
		Log("%s: RTC query failed", label);
		return;
	}
	if (alarm == 0xFFFFFFFF)
		Log("%s: RTC %lu s, no alarm, alarm status %u", label, rtc, status);
	else
		Log("%s: RTC %lu s, alarm at %lu s (%ld s from now), alarm status %u", label, rtc, alarm, (long)(alarm - rtc), status);
}

// ─── Power off ────────────────────────────────────────────────────────────────
bool EnablePrivilege(const wchar_t* name)
{
	HANDLE token;
	if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token)) return false;
	TOKEN_PRIVILEGES tp = {};
	tp.PrivilegeCount = 1;
	tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
	bool ok = LookupPrivilegeValueW(nullptr, name, &tp.Privileges[0].Luid) &&
		AdjustTokenPrivileges(token, FALSE, &tp, 0, nullptr, nullptr) && GetLastError() == ERROR_SUCCESS;
	CloseHandle(token);
	return ok;
}

bool PowerOff(const char* method, bool reboot)
{
	bool privilege = EnablePrivilege(L"SeShutdownPrivilege");
	Log("Power %s via %s (SeShutdownPrivilege %s)", reboot ? "reboot" : "off", method, privilege ? "enabled" : "NOT enabled");
	if (strcmp(method, "initiate") == 0)
	{
		BOOL ok = InitiateSystemShutdownExW(nullptr, nullptr, 0, TRUE, reboot ? TRUE : FALSE, 0x80000000 /* SHTDN_REASON_FLAG_PLANNED */);
		Log("InitiateSystemShutdownExW: %s (error %lu)", ok ? "OK" : "failed", ok ? 0 : GetLastError());
		return ok != 0;
	}
	if (strcmp(method, "nt") == 0)
	{
		// Kernel shutdown without the service/app notifications (drivers are still shut down and the caches flushed).
		HMODULE ntdll = LoadLibraryExW(L"ntdll.dll", nullptr, 0);
		typedef LONG(NTAPI * RtlAdjustPrivilegeFn)(ULONG, BOOLEAN, BOOLEAN, PBOOLEAN);
		typedef LONG(NTAPI * NtShutdownSystemFn)(int);
		RtlAdjustPrivilegeFn adjust = ntdll ? (RtlAdjustPrivilegeFn)GetProcAddress(ntdll, "RtlAdjustPrivilege") : nullptr;
		NtShutdownSystemFn shutdown = ntdll ? (NtShutdownSystemFn)GetProcAddress(ntdll, "NtShutdownSystem") : nullptr;
		if (!adjust || !shutdown) { Log("ntdll: functions not found"); return false; }
		BOOLEAN old;
		LONG st = adjust(19 /* SE_SHUTDOWN_PRIVILEGE */, TRUE, FALSE, &old);
		Log("RtlAdjustPrivilege: 0x%08lX", st);
		st = shutdown(reboot ? 1 /* ShutdownReboot */ : 2 /* ShutdownPowerOff */);
		Log("NtShutdownSystem: 0x%08lX", st);
		return st >= 0;
	}
	if (strcmp(method, "exitwin") == 0)
	{
		typedef BOOL(WINAPI * ExitWindowsExFn)(UINT, DWORD);
		const wchar_t* dlls[] = { L"user32.dll", L"ext-ms-win-ntuser-misc-l1-1-0.dll", L"ext-ms-win-rtcore-ntuser-window-ext-l1-1-0.dll" };
		for (const wchar_t* dll : dlls)
		{
			HMODULE m = LoadLibraryExW(dll, nullptr, 0);
			ExitWindowsExFn fn = m ? (ExitWindowsExFn)GetProcAddress(m, "ExitWindowsEx") : nullptr;
			if (!fn) continue;
			BOOL ok = fn((reboot ? 0x2 /* EWX_REBOOT */ : 0x8 /* EWX_POWEROFF */) | 0x4 /* EWX_FORCE */, 0x80000000);
			Log("ExitWindowsEx (%S): %s (error %lu)", dll, ok ? "OK" : "failed", ok ? 0 : GetLastError());
			return ok != 0;
		}
		Log("ExitWindowsEx not found");
		return false;
	}
	Log("Unknown power off method %s", method);
	return false;
}

// ─── Lock screen: Windows.Phone.System.SystemProtection ───────────────────────
MIDL_INTERFACE("49C36560-97E1-4D99-8BFB-BEFEAA6ACE6D")
ISystemProtectionStatics_ : public IInspectable
{
	virtual HRESULT STDMETHODCALLTYPE get_ScreenLocked(boolean* value) = 0;
};
MIDL_INTERFACE("0692FA3F-8F11-4C4B-AA0D-87D7AF7B1779")
ISystemProtectionUnlockStatics_ : public IInspectable
{
	virtual HRESULT STDMETHODCALLTYPE RequestScreenUnlock() = 0;
};

static HRESULT GetFactory(REFIID iid, void** factory)
{
	static const wchar_t className[] = L"Windows.Phone.System.SystemProtection";
	HSTRING name = nullptr;
	HRESULT hr = WindowsCreateString(className, (UINT32)wcslen(className), &name);
	if (FAILED(hr)) return hr;
	hr = RoGetActivationFactory(name, iid, factory);
	WindowsDeleteString(name);
	return hr;
}

bool IsScreenLocked(bool* locked)
{
	ISystemProtectionStatics_* statics = nullptr;
	HRESULT hr = GetFactory(__uuidof(ISystemProtectionStatics_), (void**)&statics);
	boolean value = false;
	if (SUCCEEDED(hr)) hr = statics->get_ScreenLocked(&value);
	if (statics) statics->Release();
	if (FAILED(hr)) { Log("Lock screen: query hr=0x%08X", (unsigned)hr); return false; }
	*locked = value != 0;
	return true;
}

bool UnlockScreen()
{
	bool locked = true;
	if (!IsScreenLocked(&locked)) return false;
	if (!locked) return true;
	ISystemProtectionUnlockStatics_* unlock = nullptr;
	HRESULT hr = GetFactory(__uuidof(ISystemProtectionUnlockStatics_), (void**)&unlock);
	if (SUCCEEDED(hr)) hr = unlock->RequestScreenUnlock();
	if (unlock) unlock->Release();
	for (int i = 0; i < 20 && SUCCEEDED(hr); i++)
	{
		Sleep(250);
		if (IsScreenLocked(&locked) && !locked) break;
	}
	Log("Lock screen: RequestScreenUnlock hr=0x%08X, %s", (unsigned)hr, locked ? "still locked" : "unlocked");
	return !locked;
}

// ─── Screen on + brightness (from wp81SyncWallSvc) ────────────────────
// Shell_TurnScreenOn (ShellChromeAPI.dll, shell RPC 59) lights the screen like the power button.
bool ScreenOn()
{
	static HMODULE dll = nullptr;
	if (dll == nullptr) dll = LoadLibraryExW(L"C:\\Windows\\System32\\ShellChromeAPI.dll", nullptr, 0);
	typedef HRESULT(WINAPI * ShellTurnScreenOnFn)(DWORD);
	ShellTurnScreenOnFn on = dll ? (ShellTurnScreenOnFn)GetProcAddress(dll, "Shell_TurnScreenOn") : nullptr;
	HRESULT hr = on ? on(1) : E_NOTIMPL;
	if (FAILED(hr)) Log("Screen: Shell_TurnScreenOn hr=0x%08X", (unsigned)hr);
	return SUCCEEDED(hr);
}

// Nokia panel driver: IOCTL_SET_USECASES_0 with the level (1 = 3 %, 3 = 21 %, 5 = 100 %). Manual brightness in the registry, then the
// "low" use case followed by the extra-low one, as the shell's screen saver dim does.
#define IOCTL_SET_USECASES_0 0x83212008
#define IOCTL_LCD_STATUS_QUERY 0x83212084	// out: 1 on, 0 off; 0 (2 bytes)
#define IOCTL_LCD_POWER_ON_OFF 0x83212020	// in: 1 on, 0 off (4 bytes)   out: 1 if the state changed (4 bytes)

static HANDLE OpenPanel()
{
	return CreateFileW(L"\\\\?\\ACPI#NOKIA_PANEL#0#{0d4a3f63-0d08-49a1-b91c-c60576894174}", GENERIC_WRITE, FILE_SHARE_WRITE,
		nullptr, OPEN_EXISTING, 0, nullptr);
}

// Only the LCD: the shell still sees a lit and unlocked screen, so the phone doesn't go to connected standby (Shell_Lock does,
// and that slows down or suspends the rest).
bool PanelPower(bool on, bool* changed)
{
	HANDLE device = OpenPanel();
	if (device == INVALID_HANDLE_VALUE) return false;
	BYTE input[4] = { (BYTE)(on ? 1 : 0), 0, 0, 0 }, output[4] = {};
	DWORD returned = 0;
	BOOL ok = DeviceIoControl(device, IOCTL_LCD_POWER_ON_OFF, input, 4, output, 4, &returned, nullptr);
	CloseHandle(device);
	if (changed) *changed = ok && output[0] != 0;
	return ok != 0;
}

bool PanelIsOn(bool* on)
{
	HANDLE device = OpenPanel();
	if (device == INVALID_HANDLE_VALUE) return false;
	BYTE output[2] = {};
	DWORD returned = 0;
	BOOL ok = DeviceIoControl(device, IOCTL_LCD_STATUS_QUERY, nullptr, 0, output, 2, &returned, nullptr);
	CloseHandle(device);
	*on = output[0] != 0;
	return ok && returned > 0;
}

static bool PanelUseCase(DWORD level)
{
	HANDLE device = OpenPanel();
	if (device == INVALID_HANDLE_VALUE) return false;
	BYTE input[4] = { (BYTE)level, 0, 0, 0 };
	DWORD returned = 0;
	BOOL ok = DeviceIoControl(device, IOCTL_SET_USECASES_0, input, 4, nullptr, 0, &returned, nullptr);
	CloseHandle(device);
	return ok != 0;
}

static bool ManualBrightness(DWORD level)
{
	HKEY key;
	bool ok = RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Autobrightness", 0, KEY_ALL_ACCESS, &key) == ERROR_SUCCESS;
	if (ok)
	{
		DWORD zero = 0;
		ok = RegSetValueExW(key, L"ABSMonitorControl", 0, REG_DWORD, (BYTE*)&zero, 4) == ERROR_SUCCESS &&
			RegSetValueExW(key, L"ABSManualBrightness", 0, REG_DWORD, (BYTE*)&level, 4) == ERROR_SUCCESS;
		RegCloseKey(key);
	}
	return ok;
}

bool BrightnessMinimum()
{
	bool ok = ManualBrightness(3) && PanelUseCase(3) && PanelUseCase(1);
	Log("Brightness minimum: %s", ok ? "OK" : "failed");
	return ok;
}

// The extra-low use case is a bit of the panel driver that is lost when the screen locks and unlocks: the panel goes back to
// "low" (21 %). Setting it again is harmless. The whole sequence, which shows "low" first, only if the registry was changed.
bool BrightnessKeepMinimum()
{
	DWORD automatic = 1, level = 0;
	HKEY key;
	if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Autobrightness", 0, KEY_READ, &key) == ERROR_SUCCESS)
	{
		DWORD size = 4;
		RegQueryValueExW(key, L"ABSMonitorControl", nullptr, nullptr, (BYTE*)&automatic, &size);
		size = 4;
		RegQueryValueExW(key, L"ABSManualBrightness", nullptr, nullptr, (BYTE*)&level, &size);
		RegCloseKey(key);
	}
	if (automatic == 0 && level == 3) return PanelUseCase(1);
	Log("Brightness changed (automatic %lu, level %lu)", automatic, level);
	return BrightnessMinimum();
}

bool BrightnessMaximum()
{
	bool ok = ManualBrightness(5) && PanelUseCase(5);
	Log("Brightness maximum: %s", ok ? "OK" : "failed");
	return ok;
}
