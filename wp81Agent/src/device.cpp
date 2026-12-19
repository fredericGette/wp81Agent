// Device data for the report: battery charge (Windows.Phone.Devices.Power.Battery, from wp81powertool battery.cpp), battery
// temperature, light and proximity sensors, and the IPv4 address of the interface that routes to the Internet.

#include <winsock2.h>
#include <ws2tcpip.h>
#include "common.h"
#include <roapi.h>
#include <winstring.h>
#include <windows.phone.devices.power.h>
#include <stdio.h>

// Opens the first device that has this interface.
static HANDLE OpenInterface(const GUID& guid, DWORD flags)
{
	typedef DWORD(WINAPI * ListSizeFn)(PULONG, LPGUID, PWSTR, ULONG);
	typedef DWORD(WINAPI * ListFn)(LPGUID, PWSTR, PWCHAR, ULONG, ULONG);
	static HMODULE dll = nullptr;
	if (!dll) dll = LoadLibraryExW(L"api-ms-win-devices-config-l1-1-0.dll", nullptr, 0);
	ListSizeFn listSize = dll ? (ListSizeFn)GetProcAddress(dll, "CM_Get_Device_Interface_List_SizeW") : nullptr;
	ListFn list = dll ? (ListFn)GetProcAddress(dll, "CM_Get_Device_Interface_ListW") : nullptr;
	ULONG length = 0;
	if (!listSize || !list || listSize(&length, (LPGUID)&guid, nullptr, 0) != 0 || length <= 1) return INVALID_HANDLE_VALUE;
	std::wstring path(length, L'\0');
	if (list((LPGUID)&guid, nullptr, &path[0], length, 0) != 0) return INVALID_HANDLE_VALUE;
	HANDLE h = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, flags, nullptr);
	if (h == INVALID_HANDLE_VALUE && GetLastError() == ERROR_ACCESS_DENIED)
		h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, flags, nullptr);
	return h;
}

// ─── Battery class driver (from wp81powertool battery.cpp) ────────────────────
static HANDLE OpenBattery(ULONG* tag)
{
	static const GUID GUID_BATTERY = { 0x72631E54, 0x78A4, 0x11D0, { 0xBC, 0xF7, 0x00, 0xAA, 0x00, 0xB7, 0xB3, 0x2A } };
	static const DWORD QUERY_TAG = 0x294040;
	HANDLE h = OpenInterface(GUID_BATTERY, 0);
	if (h == INVALID_HANDLE_VALUE) return h;
	ULONG timeout = 1000;
	DWORD returned = 0;
	if (DeviceIoControl(h, QUERY_TAG, &timeout, sizeof(timeout), tag, sizeof(*tag), &returned, nullptr)) return h;
	CloseHandle(h);
	return INVALID_HANDLE_VALUE;
}

// True when an external supply is connected.
bool DeviceOnCharger()
{
	static const DWORD QUERY_STATUS = 0x29404C;
	static const ULONG POWER_ON_LINE = 1;
	ULONG wait[5] = {};		// BATTERY_WAIT_STATUS: tag, timeout 0 (current status at once), ...
	ULONG status[4] = {};	// BATTERY_STATUS: power state, capacity, voltage, rate
	HANDLE h = OpenBattery(&wait[0]);
	if (h == INVALID_HANDLE_VALUE) return false;
	DWORD returned = 0;
	bool ok = DeviceIoControl(h, QUERY_STATUS, wait, sizeof(wait), status, sizeof(status), &returned, nullptr);
	CloseHandle(h);
	return ok && (status[0] & POWER_ON_LINE) != 0;
}

bool DeviceBatteryTemperature(double* celsius)
{
	static const DWORD QUERY_INFORMATION = 0x294044;
	static const ULONG TEMPERATURE_LEVEL = 2;
	ULONG query[3] = { 0, TEMPERATURE_LEVEL, 0 };	// BATTERY_QUERY_INFORMATION: tag, level, rate
	HANDLE h = OpenBattery(&query[0]);
	if (h == INVALID_HANDLE_VALUE) return false;
	ULONG value = 0;	// tenths of kelvin
	DWORD returned = 0;
	bool ok = DeviceIoControl(h, QUERY_INFORMATION, query, sizeof(query), &value, sizeof(value), &returned, nullptr) && returned == sizeof(value);
	CloseHandle(h);
	if (!ok || value == 0) return false;
	*celsius = ((LONG)value - 2732) / 10.0;	// NokiaEnergyDriver adds 2732, not 2731.5
	return true;
}

// ─── Light and proximity sensors (SensorsClx, from wp81powertool sensors.cpp) ─
// Waits for an overlapped request, cancels it after the timeout: in the low power mode of the phone the sensors may send nothing,
// and a read would then block the service.
static bool Complete(HANDLE h, OVERLAPPED* o, BOOL started, DWORD timeoutMs, DWORD* returned)
{
	if (!started && GetLastError() != ERROR_IO_PENDING) return false;
	const bool timedOut = WaitForSingleObject(o->hEvent, timeoutMs) != WAIT_OBJECT_0;
	if (timedOut) CancelIoEx(h, o);
	const bool ok = GetOverlappedResult(h, o, returned, TRUE) != FALSE;	// the buffers are in use until then
	if (!ok && timedOut) SetLastError(ERROR_TIMEOUT);
	return ok;
}

static bool SensorIoctl(HANDLE h, HANDLE event, DWORD code, void* in, DWORD inSize, void* out, DWORD outSize, DWORD timeoutMs)
{
	OVERLAPPED o = {};
	o.hEvent = event;
	DWORD returned = 0;
	BOOL started = DeviceIoControl(h, code, in, inSize, out, outSize, nullptr, &o);
	return Complete(h, &o, started, timeoutMs, &returned) && returned >= outSize;
}

// Value of the last of "reads" samples.
static bool SensorRead(const GUID& guid, ULONG type, ULONG minIntervalUs, int reads, ULONG* value)
{
	static const DWORD GET_CAPS = 0x220004, NOTIF_CONFIGURE = 0x220014, NOTIF_START = 0x220018, NOTIF_STOP = 0x22001C;
	struct Sample { ULONG size, reserved1; ULONGLONG time; ULONG type, reserved2, value, reserved3; };
	static_assert(sizeof(Sample) == 32, "Sample");

	HANDLE h = OpenInterface(guid, FILE_FLAG_OVERLAPPED);
	if (h == INVALID_HANDLE_VALUE) return false;
	HANDLE event = CreateEventExW(nullptr, nullptr, CREATE_EVENT_MANUAL_RESET, EVENT_ALL_ACCESS);
	if (!event)
	{
		CloseHandle(h);
		return false;
	}
	ULONG caps[5] = {};		// size, capabilities, sensor type, minimum interval (us), ranges
	bool ok = SensorIoctl(h, event, GET_CAPS, nullptr, 0, caps, sizeof(caps), 2000) && caps[2] == type;
	if (ok)
	{
		// size, flags (0 = periodic), interval (us), no threshold
		ULONG config[6] = { sizeof(config), 0, caps[3] > minIntervalUs ? caps[3] : minIntervalUs, 0, 0, 0 };
		ok = SensorIoctl(h, event, NOTIF_CONFIGURE, config, sizeof(config), nullptr, 0, 2000) &&
			SensorIoctl(h, event, NOTIF_START, nullptr, 0, nullptr, 0, 11000);	// the driver waits up to 10 s for the first sample
		if (ok)
		{
			for (int i = 0; i < reads && ok; i++)
			{
				Sample sample = {};
				OVERLAPPED o = {};
				o.hEvent = event;
				DWORD returned = 0;
				BOOL started = ReadFile(h, &sample, sizeof(sample), nullptr, &o);
				ok = Complete(h, &o, started, 2000, &returned) && returned >= sizeof(sample);
				if (ok) *value = sample.value;
			}
			const DWORD error = GetLastError();
			SensorIoctl(h, event, NOTIF_STOP, nullptr, 0, nullptr, 0, 2000);
			SetLastError(error);
		}
	}
	const DWORD error = GetLastError();
	CloseHandle(event);
	CloseHandle(h);
	SetLastError(error);
	return ok;
}

// Logs the changes only: the report is sent every minute.
static void LogSensor(const char* name, bool ok, bool& failed)
{
	if (!ok && !failed) Log("Sensor: %s not readable (%lu)", name, GetLastError());
	if (ok && failed) Log("Sensor: %s readable again", name);
	failed = !ok;
}

bool DeviceLight(double* lux, bool* saturated)
{
	static const GUID GUID_ALS = { 0x97F115C8, 0x599A, 0x4153, { 0x88, 0x94, 0xD2, 0xD1, 0x28, 0x99, 0x91, 0x8A } };
	static bool failed = false;
	ULONG milliLux = 0;
	// Sample time of the sensor: 225 ms. Two reads: the driver chooses the gain with the first sample.
	const bool ok = SensorRead(GUID_ALS, 2, 225000, 2, &milliLux);
	LogSensor("light", ok, failed);
	if (!ok) return false;
	*saturated = milliLux == 0xFFFFFFFF;
	*lux = *saturated ? 0 : milliLux / 1000.0;
	return true;
}

bool DeviceProximity(bool* detected)
{
	static const GUID GUID_PROXIMITY = { 0x5220DAE9, 0x3179, 0x4430, { 0x9F, 0x90, 0x06, 0x26, 0x6D, 0x2A, 0x34, 0xDE } };
	static bool failed = false;
	ULONG value = 0;
	// One read: after the first sample the driver only sends the changes.
	const bool ok = SensorRead(GUID_PROXIMITY, 1, 0, 1, &value);
	LogSensor("proximity", ok, failed);
	if (ok) *detected = value != 0;
	return ok;
}

int DeviceBatteryPercent()
{
	static ABI::Windows::Phone::Devices::Power::IBattery* battery = nullptr;
	if (battery == nullptr)
	{
		HMODULE dll = LoadLibraryExW(L"C:\\Windows\\System32\\Windows.Phone.Devices.dll", nullptr, 0);
		typedef HRESULT(WINAPI * DllGetActivationFactoryFn)(HSTRING, IActivationFactory**);
		DllGetActivationFactoryFn getFactory = dll ? (DllGetActivationFactoryFn)GetProcAddress(dll, "DllGetActivationFactory") : nullptr;
		if (getFactory == nullptr)
		{
			Log("Battery: Windows.Phone.Devices.dll not usable (%lu)", GetLastError());
			return -1;
		}
		static const wchar_t name[] = L"Windows.Phone.Devices.Power.Battery";
		HSTRING className = nullptr;
		WindowsCreateString(name, (UINT32)wcslen(name), &className);
		IActivationFactory* factory = nullptr;
		HRESULT hr = getFactory(className, &factory);
		WindowsDeleteString(className);
		ABI::Windows::Phone::Devices::Power::IBatteryStatics* statics = nullptr;
		if (SUCCEEDED(hr)) hr = factory->QueryInterface(__uuidof(ABI::Windows::Phone::Devices::Power::IBatteryStatics), (void**)&statics);
		if (SUCCEEDED(hr)) hr = statics->GetDefault(&battery);
		if (statics) statics->Release();
		if (factory) factory->Release();
		if (FAILED(hr))
		{
			Log("Battery: hr=0x%08X", (unsigned)hr);
			battery = nullptr;
			return -1;
		}
	}
	INT32 percent = -1;
	if (FAILED(battery->get_RemainingChargePercent(&percent))) return -1;
	return percent;
}

std::string DeviceIpAddress()
{
	static bool started = false;
	if (!started)
	{
		WSADATA data;
		started = WSAStartup(MAKEWORD(2, 2), &data) == 0;
		if (!started) return "";
	}
	// A connected UDP socket sends nothing: it only selects the route (and so the local address).
	SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
	if (s == INVALID_SOCKET) return "";
	sockaddr_in remote = {};
	remote.sin_family = AF_INET;
	remote.sin_port = htons(53);
	remote.sin_addr.s_addr = htonl(0x08080808);
	std::string ip;
	sockaddr_in local = {};
	int size = sizeof(local);
	if (connect(s, (sockaddr*)&remote, sizeof(remote)) == 0 && getsockname(s, (sockaddr*)&local, &size) == 0)
	{
		unsigned a = ntohl(local.sin_addr.s_addr);
		char text[20];
		_snprintf_s(text, _TRUNCATE, "%u.%u.%u.%u", a >> 24, (a >> 16) & 255, (a >> 8) & 255, a & 255);
		if (a != 0) ip = text;
	}
	closesocket(s);
	return ip;
}
