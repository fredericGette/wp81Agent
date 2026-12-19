#pragma once

#include <SDKDDKVer.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <math.h>

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <roapi.h>
#include <winstring.h>
#include <wrl/client.h>
#include <shcore.h>
#include <mfapi.h>
#include <mfobjects.h>
#include <mferror.h>
#include <mfidl.h>

#include <windows.foundation.h>
#include <windows.foundation.collections.h>
#include <windows.storage.streams.h>
#include <windows.media.h>
#include <windows.media.capture.h>
#include <windows.media.devices.h>
#include <windows.media.mediaproperties.h>

#include "Win32Api.h"

// Functions hidden by WINAPI_FAMILY_PHONE_APP but exported by the phone (mincore.lib)
extern "C" {
	ROAPI HRESULT WINAPI RoInitialize(RO_INIT_TYPE initType);
	WINBASEAPI VOID WINAPI Sleep(DWORD dwMilliseconds);
	WINBASEAPI DWORD WINAPI GetTickCount(VOID);
	WINBASEAPI BOOL WINAPI VirtualProtect(LPVOID lpAddress, SIZE_T dwSize, DWORD flNewProtect, PDWORD lpflOldProtect);
	WINBASEAPI PVOID WINAPI AddVectoredExceptionHandler(ULONG First, PVECTORED_EXCEPTION_HANDLER Handler);
	WINBASEAPI BOOL WINAPI GetModuleHandleExW(DWORD dwFlags, LPCWSTR lpModuleName, HMODULE *phModule);
	WINBASEAPI DWORD WINAPI GetModuleFileNameA(HMODULE hModule, LPSTR lpFilename, DWORD nSize);
	typedef BOOL(WINAPI *CtrlHandlerRoutine)(DWORD ctrlType);
	WINBASEAPI BOOL WINAPI SetConsoleCtrlHandler(CtrlHandlerRoutine HandlerRoutine, BOOL Add);
	WINBASEAPI HANDLE WINAPI GetStdHandle(DWORD nStdHandle);
	WINBASEAPI BOOL WINAPI TerminateProcess(HANDLE hProcess, UINT uExitCode);
	WINBASEAPI BOOL WINAPI MoveFileExW(LPCWSTR lpExistingFileName, LPCWSTR lpNewFileName, DWORD dwFlags);

	WINBASEAPI BOOL WINAPI CreatePipe(PHANDLE hReadPipe, PHANDLE hWritePipe, LPSECURITY_ATTRIBUTES lpPipeAttributes, DWORD nSize);
	WINBASEAPI BOOL WINAPI SetHandleInformation(HANDLE hObject, DWORD dwMask, DWORD dwFlags);
	WINBASEAPI DWORD WINAPI GetModuleFileNameW(HMODULE hModule, LPWSTR lpFilename, DWORD nSize);
	WINBASEAPI DWORD WINAPI WaitForSingleObject(HANDLE hHandle, DWORD dwMilliseconds);
	WINBASEAPI BOOL WINAPI GetExitCodeProcess(HANDLE hProcess, LPDWORD lpExitCode);
	typedef struct _STARTUPINFOW {
		DWORD cb;
		LPWSTR lpReserved, lpDesktop, lpTitle;
		DWORD dwX, dwY, dwXSize, dwYSize, dwXCountChars, dwYCountChars, dwFillAttribute, dwFlags;
		WORD wShowWindow, cbReserved2;
		LPBYTE lpReserved2;
		HANDLE hStdInput, hStdOutput, hStdError;
	} STARTUPINFOW, *LPSTARTUPINFOW;
	typedef struct _PROCESS_INFORMATION {
		HANDLE hProcess, hThread;
		DWORD dwProcessId, dwThreadId;
	} PROCESS_INFORMATION, *LPPROCESS_INFORMATION;
	WINBASEAPI BOOL WINAPI CreateProcessW(LPCWSTR lpApplicationName, LPWSTR lpCommandLine, LPSECURITY_ATTRIBUTES lpProcessAttributes,
		LPSECURITY_ATTRIBUTES lpThreadAttributes, BOOL bInheritHandles, DWORD dwCreationFlags, LPVOID lpEnvironment,
		LPCWSTR lpCurrentDirectory, LPSTARTUPINFOW lpStartupInfo, LPPROCESS_INFORMATION lpProcessInformation);

	WINBASEAPI BOOL WINAPI FlushFileBuffers(HANDLE hFile);
	WINBASEAPI BOOL WINAPI GetProcessTimes(HANDLE, LPFILETIME, LPFILETIME, LPFILETIME, LPFILETIME);
	// Services (winsvc.h isn't in the Windows Phone 8.1 SDK)
	typedef struct SC_HANDLE__ *SC_HANDLE;
	DECLSPEC_IMPORT SC_HANDLE WINAPI OpenSCManagerW(LPCWSTR, LPCWSTR, DWORD);
	DECLSPEC_IMPORT SC_HANDLE WINAPI OpenServiceW(SC_HANDLE, LPCWSTR, DWORD);
	DECLSPEC_IMPORT BOOL WINAPI StartServiceW(SC_HANDLE, DWORD, LPCWSTR *);
	DECLSPEC_IMPORT BOOL WINAPI CloseServiceHandle(SC_HANDLE);

	// Registry (winreg.h isn't in the Windows Phone 8.1 SDK; exported by api-ms-win-core-registry, in mincore.lib)
	typedef ACCESS_MASK REGSAM;
	DECLSPEC_IMPORT LONG WINAPI RegOpenKeyExW(HKEY hKey, LPCWSTR lpSubKey, DWORD ulOptions, REGSAM samDesired, HKEY *phkResult);
	DECLSPEC_IMPORT LONG WINAPI RegQueryValueExW(HKEY hKey, LPCWSTR lpValueName, LPDWORD lpReserved, LPDWORD lpType,
		LPBYTE lpData, LPDWORD lpcbData);
	DECLSPEC_IMPORT LONG WINAPI RegCloseKey(HKEY hKey);
}
#ifndef HKEY_LOCAL_MACHINE
#define HKEY_LOCAL_MACHINE ((HKEY)(ULONG_PTR)((LONG)0x80000002))
#endif
#ifndef STD_INPUT_HANDLE
#define STD_INPUT_HANDLE ((DWORD)-10)
#define STD_OUTPUT_HANDLE ((DWORD)-11)
#endif

// Set by Ctrl+C, a line or the end of stdin (see main)
extern volatile LONG stopRequested;
extern BOOL verbose;
