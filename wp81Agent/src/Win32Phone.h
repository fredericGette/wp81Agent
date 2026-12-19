#pragma once

// Win32 declarations hidden by the WINAPI_FAMILY_PHONE_APP partition of the Windows Phone 8.1 SDK headers.
// All the functions are exported by mincore.lib (api-ms-win-* sets), so they're declared as plain imports.
// Types and constants copied from the desktop headers (winsvc.h, winreg.h, sddl.h, processthreadsapi.h...).

#include <windows.h>

// ─── Services (winsvc.h) ──────────────────────────────────────────────────────
typedef struct _SERVICE_STATUS {
	DWORD dwServiceType;
	DWORD dwCurrentState;
	DWORD dwControlsAccepted;
	DWORD dwWin32ExitCode;
	DWORD dwServiceSpecificExitCode;
	DWORD dwCheckPoint;
	DWORD dwWaitHint;
} SERVICE_STATUS, *LPSERVICE_STATUS;
DECLARE_HANDLE(SERVICE_STATUS_HANDLE);
typedef struct _SERVICE_STATUS_PROCESS {
	DWORD dwServiceType;
	DWORD dwCurrentState;
	DWORD dwControlsAccepted;
	DWORD dwWin32ExitCode;
	DWORD dwServiceSpecificExitCode;
	DWORD dwCheckPoint;
	DWORD dwWaitHint;
	DWORD dwProcessId;
	DWORD dwServiceFlags;
} SERVICE_STATUS_PROCESS;
#define SC_STATUS_PROCESS_INFO         0
#define SERVICE_NO_CHANGE              0xFFFFFFFF
#define SERVICE_QUERY_CONFIG           0x0001
#define SERVICE_CHANGE_CONFIG          0x0002
DECLARE_HANDLE(SC_HANDLE);

typedef VOID (WINAPI *LPSERVICE_MAIN_FUNCTIONW)(DWORD dwNumServicesArgs, LPWSTR* lpServiceArgVectors);
typedef DWORD (WINAPI *LPHANDLER_FUNCTION_EX)(DWORD dwControl, DWORD dwEventType, LPVOID lpEventData, LPVOID lpContext);
typedef struct _SERVICE_TABLE_ENTRYW {
	LPWSTR lpServiceName;
	LPSERVICE_MAIN_FUNCTIONW lpServiceProc;
} SERVICE_TABLE_ENTRYW;
typedef struct _SERVICE_DESCRIPTIONW {
	LPWSTR lpDescription;
} SERVICE_DESCRIPTIONW;

#define SERVICE_WIN32_OWN_PROCESS      0x00000010
#define SERVICE_AUTO_START             0x00000002
#define SERVICE_ERROR_NORMAL           0x00000001
#define SERVICE_STOPPED                0x00000001
#define SERVICE_START_PENDING          0x00000002
#define SERVICE_STOP_PENDING           0x00000003
#define SERVICE_RUNNING                0x00000004
#define SERVICE_CONTROL_STOP           0x00000001
#define SERVICE_CONTROL_SHUTDOWN       0x00000005
#define SERVICE_ACCEPT_STOP            0x00000001
#define SERVICE_ACCEPT_SHUTDOWN        0x00000004
#define SERVICE_CONFIG_DESCRIPTION     1
#define SC_MANAGER_CONNECT             0x0001
#define SC_MANAGER_CREATE_SERVICE      0x0002
#define SERVICE_STOP                   0x0020
#define SERVICE_QUERY_STATUS           0x0004
#define SERVICE_START                  0x0010
#define SERVICE_DEMAND_START           0x00000003
#define SERVICE_ALL_ACCESS             (STANDARD_RIGHTS_REQUIRED | 0x01FF)

// ─── Registry (winreg.h) ──────────────────────────────────────────────────────
typedef LONG LSTATUS;
typedef ACCESS_MASK REGSAM;
#ifndef HKEY_LOCAL_MACHINE
#define HKEY_LOCAL_MACHINE ((HKEY)(ULONG_PTR)((LONG)0x80000002))
#endif

// ─── Processes (processthreadsapi.h) ──────────────────────────────────────────
#ifndef STARTF_USESHOWWINDOW
typedef struct _STARTUPINFOW {
	DWORD cb;
	LPWSTR lpReserved;
	LPWSTR lpDesktop;
	LPWSTR lpTitle;
	DWORD dwX, dwY, dwXSize, dwYSize, dwXCountChars, dwYCountChars, dwFillAttribute, dwFlags;
	WORD wShowWindow;
	WORD cbReserved2;
	LPBYTE lpReserved2;
	HANDLE hStdInput, hStdOutput, hStdError;
} STARTUPINFOW, *LPSTARTUPINFOW;
typedef struct _PROCESS_INFORMATION {
	HANDLE hProcess;
	HANDLE hThread;
	DWORD dwProcessId;
	DWORD dwThreadId;
} PROCESS_INFORMATION, *LPPROCESS_INFORMATION;
#define STARTF_USESHOWWINDOW 0x00000001
#endif
#ifndef STARTF_USESTDHANDLES
#define STARTF_USESTDHANDLES 0x00000100
#endif
#ifndef HANDLE_FLAG_INHERIT
#define HANDLE_FLAG_INHERIT 0x00000001
#endif
#ifndef CREATE_NO_WINDOW
#define CREATE_NO_WINDOW 0x08000000
#endif

// ─── Security descriptors (sddl.h) ────────────────────────────────────────────
#define SDDL_REVISION_1 1

extern "C" {
	// Services (sechost)
	__declspec(dllimport) BOOL WINAPI SetServiceStatus(SERVICE_STATUS_HANDLE, LPSERVICE_STATUS);
	__declspec(dllimport) SERVICE_STATUS_HANDLE WINAPI RegisterServiceCtrlHandlerExW(LPCWSTR, LPHANDLER_FUNCTION_EX, LPVOID);
	__declspec(dllimport) BOOL WINAPI StartServiceCtrlDispatcherW(const SERVICE_TABLE_ENTRYW*);
	__declspec(dllimport) SC_HANDLE WINAPI OpenSCManagerW(LPCWSTR, LPCWSTR, DWORD);
	__declspec(dllimport) SC_HANDLE WINAPI CreateServiceW(SC_HANDLE, LPCWSTR, LPCWSTR, DWORD, DWORD, DWORD, DWORD, LPCWSTR, LPCWSTR, LPDWORD,
		LPCWSTR, LPCWSTR, LPCWSTR);
	__declspec(dllimport) SC_HANDLE WINAPI OpenServiceW(SC_HANDLE, LPCWSTR, DWORD);
	__declspec(dllimport) BOOL WINAPI ChangeServiceConfig2W(SC_HANDLE, DWORD, LPVOID);
	__declspec(dllimport) BOOL WINAPI ControlService(SC_HANDLE, DWORD, LPSERVICE_STATUS);
	__declspec(dllimport) BOOL WINAPI DeleteService(SC_HANDLE);
	__declspec(dllimport) BOOL WINAPI StartServiceW(SC_HANDLE, DWORD, LPCWSTR*);
	__declspec(dllimport) BOOL WINAPI QueryServiceStatusEx(SC_HANDLE, int, LPBYTE, DWORD, LPDWORD);
	__declspec(dllimport) BOOL WINAPI ChangeServiceConfigW(SC_HANDLE, DWORD, DWORD, DWORD, LPCWSTR, LPCWSTR, LPDWORD, LPCWSTR, LPCWSTR,
		LPCWSTR, LPCWSTR);
	__declspec(dllimport) BOOL WINAPI CloseServiceHandle(SC_HANDLE);

	// Registry
	__declspec(dllimport) LSTATUS WINAPI RegOpenKeyExW(HKEY, LPCWSTR, DWORD, REGSAM, PHKEY);
	__declspec(dllimport) LSTATUS WINAPI RegQueryValueExW(HKEY, LPCWSTR, LPDWORD, LPDWORD, LPBYTE, LPDWORD);
	__declspec(dllimport) LSTATUS WINAPI RegSetValueExW(HKEY, LPCWSTR, DWORD, DWORD, const BYTE*, DWORD);
	__declspec(dllimport) LSTATUS WINAPI RegCloseKey(HKEY);
	__declspec(dllimport) LSTATUS WINAPI RegCreateKeyExW(HKEY, LPCWSTR, DWORD, LPWSTR, DWORD, REGSAM, LPSECURITY_ATTRIBUTES, PHKEY, LPDWORD);
	__declspec(dllimport) LSTATUS WINAPI RegDeleteValueW(HKEY, LPCWSTR);

	// Files, devices, pipes
	__declspec(dllimport) HANDLE WINAPI CreateFileW(LPCWSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
	__declspec(dllimport) BOOL WINAPI GetFileSizeEx(HANDLE, PLARGE_INTEGER);
	__declspec(dllimport) BOOL WINAPI DeviceIoControl(HANDLE, DWORD, LPVOID, DWORD, LPVOID, DWORD, LPDWORD, LPOVERLAPPED);
	__declspec(dllimport) BOOL WINAPI GetOverlappedResult(HANDLE, LPOVERLAPPED, LPDWORD, BOOL);
	__declspec(dllimport) BOOL WINAPI CancelIoEx(HANDLE, LPOVERLAPPED);
	__declspec(dllimport) BOOL WINAPI ConvertStringSecurityDescriptorToSecurityDescriptorW(LPCWSTR, DWORD, PSECURITY_DESCRIPTOR*, PULONG);

	// Processes, modules, tokens, shutdown
	__declspec(dllimport) BOOL WINAPI CreateProcessW(LPCWSTR, LPWSTR, LPSECURITY_ATTRIBUTES, LPSECURITY_ATTRIBUTES, BOOL, DWORD, LPVOID, LPCWSTR,
		LPSTARTUPINFOW, LPPROCESS_INFORMATION);
	__declspec(dllimport) HMODULE WINAPI LoadLibraryExW(LPCWSTR, HANDLE, DWORD);
	__declspec(dllimport) DWORD WINAPI GetModuleFileNameW(HMODULE, LPWSTR, DWORD);
	__declspec(dllimport) BOOL WINAPI OpenProcessToken(HANDLE, DWORD, PHANDLE);
	__declspec(dllimport) BOOL WINAPI LookupPrivilegeValueW(LPCWSTR, LPCWSTR, PLUID);
	__declspec(dllimport) BOOL WINAPI InitiateSystemShutdownExW(LPWSTR, LPWSTR, DWORD, BOOL, BOOL, DWORD);
	__declspec(dllimport) BOOL WINAPI AdjustTokenPrivileges(HANDLE, BOOL, PTOKEN_PRIVILEGES, DWORD, PTOKEN_PRIVILEGES, PDWORD);
	__declspec(dllimport) HANDLE WINAPI OpenProcess(DWORD, BOOL, DWORD);
	__declspec(dllimport) BOOL WINAPI TerminateProcess(HANDLE, UINT);
	__declspec(dllimport) BOOL WINAPI GetExitCodeProcess(HANDLE, LPDWORD);
	__declspec(dllimport) DWORD WINAPI WaitForSingleObject(HANDLE, DWORD);
	__declspec(dllimport) HANDLE WINAPI CreateNamedPipeW(LPCWSTR, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD, LPSECURITY_ATTRIBUTES);
	__declspec(dllimport) BOOL WINAPI ConnectNamedPipe(HANDLE, LPOVERLAPPED);
	__declspec(dllimport) BOOL WINAPI DisconnectNamedPipe(HANDLE);
	__declspec(dllimport) BOOL WINAPI CreatePipe(PHANDLE, PHANDLE, LPSECURITY_ATTRIBUTES, DWORD);
	__declspec(dllimport) BOOL WINAPI SetHandleInformation(HANDLE, DWORD, DWORD);

	// Files and time
	__declspec(dllimport) DWORD WINAPI GetFileAttributesW(LPCWSTR);
	__declspec(dllimport) BOOL WINAPI MoveFileExW(LPCWSTR, LPCWSTR, DWORD);
	__declspec(dllimport) DWORD WINAPI SetFilePointer(HANDLE, LONG, PLONG, DWORD);
	__declspec(dllimport) BOOL WINAPI FileTimeToLocalFileTime(const FILETIME*, LPFILETIME);

	// Waitable timer that wakes the phone from connected standby (fResume)
	__declspec(dllimport) HANDLE WINAPI CreateWaitableTimerExW(LPSECURITY_ATTRIBUTES, LPCWSTR, DWORD, DWORD);
	__declspec(dllimport) BOOL WINAPI SetWaitableTimer(HANDLE, const LARGE_INTEGER*, LONG, void* completionRoutine, LPVOID, BOOL fResume);
}

#ifndef PIPE_ACCESS_DUPLEX
#define PIPE_ACCESS_DUPLEX 0x00000003
#endif
#ifndef PIPE_TYPE_BYTE
#define PIPE_TYPE_BYTE 0x00000000
#define PIPE_READMODE_BYTE 0x00000000
#define PIPE_WAIT 0x00000000
#define PIPE_UNLIMITED_INSTANCES 255
#endif
