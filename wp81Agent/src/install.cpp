// "install" command: download apps/<name>/<file> from the bucket, check its SHA-256, then deploy it as
//   exe:     C:\Data\wp81Agent\bin\<name>.exe (previous file kept as .exe.old)
//   service: C:\Data\wp81Agent\services\<name>\<name>.exe, created or updated (stop, replace, start), rolled back to .old
//            if it doesn't reach SERVICE_RUNNING within 30 s
//   appx:    TH.exe <file> -di (PackageManager refuses unsigned packages, see phase 0). The package version must be higher
//            than the installed one (tools/send-install.sh bumps it); the app is closed first ("identity" field).
//            An app installed from the PC (WindowsApps folder) is updated with -usload: -di fails with 0x80073CF9.

#include "agent.h"
#include "gcs.h"
#include "crypto_api.h"
#include <stdio.h>

static const wchar_t* DOWNLOAD_DIR = AGENT_DIR L"\\download";
static const wchar_t* BIN_DIR = AGENT_DIR L"\\bin";
static const wchar_t* SERVICES_DIR = AGENT_DIR L"\\services";
static const DWORD SERVICE_WAIT_MS = 30000;

static std::wstring Wide(const std::string& s) { return std::wstring(s.begin(), s.end()); }

static bool ValidName(const char* s)
{
	if (!s || !*s || strlen(s) > 64) return false;
	for (const char* p = s; *p; p++)
		if (!((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') || *p == '_' || *p == '-')) return false;
	return true;
}

static bool ValidSha256(const char* s)
{
	if (!s || strlen(s) != 64) return false;
	for (const char* p = s; *p; p++)
		if (!((*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'f') || (*p >= 'A' && *p <= 'F'))) return false;
	return true;
}

static bool FileSha256(const wchar_t* path, std::string& hex)
{
	HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
	if (f == INVALID_HANDLE_VALUE) return false;
	BCRYPT_ALG_HANDLE alg = nullptr;
	BCRYPT_HASH_HANDLE hash = nullptr;
	UCHAR digest[32];
	bool ok = BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0)) &&
		BCRYPT_SUCCESS(BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0));
	static char chunk[65536];
	DWORD read;
	while (ok && ReadFile(f, chunk, sizeof(chunk), &read, nullptr) && read > 0)
		ok = BCRYPT_SUCCESS(BCryptHashData(hash, (PUCHAR)chunk, read, 0));
	ok = ok && BCRYPT_SUCCESS(BCryptFinishHash(hash, digest, sizeof(digest), 0));
	if (hash) BCryptDestroyHash(hash);
	if (alg) BCryptCloseAlgorithmProvider(alg, 0);
	CloseHandle(f);
	hex.clear();
	for (int i = 0; ok && i < 32; i++) hex += Fmt("%02x", digest[i]);
	return ok;
}

static bool SameHex(const std::string& a, const char* b)
{
	return _stricmp(a.c_str(), b) == 0;
}

// Moves src to dst, keeping a previous dst as dst.old. On failure dst is put back.
static bool ReplaceKeepOld(const std::wstring& src, const std::wstring& dst, std::string& error)
{
	std::wstring old = dst + L".old";
	bool hadOld = GetFileAttributesW(dst.c_str()) != INVALID_FILE_ATTRIBUTES;
	if (hadOld && !MoveFileExW(dst.c_str(), old.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
	{
		error = Fmt("cannot rename the previous file to .old (error %lu)", GetLastError());
		return false;
	}
	if (!MoveFileExW(src.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
	{
		error = Fmt("cannot move the new file in place (error %lu)", GetLastError());
		if (hadOld) MoveFileExW(old.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
		return false;
	}
	return true;
}

// ─── Services ─────────────────────────────────────────────────────────────────
static DWORD ServiceState(SC_HANDLE svc, DWORD* pid = nullptr, DWORD* exitCode = nullptr)
{
	SERVICE_STATUS_PROCESS status = {};
	DWORD needed = 0;
	if (!QueryServiceStatusEx(svc, SC_STATUS_PROCESS_INFO, (LPBYTE)&status, sizeof(status), &needed)) return 0;
	if (pid) *pid = status.dwProcessId;
	if (exitCode) *exitCode = status.dwWin32ExitCode == 1066 /* ERROR_SERVICE_SPECIFIC_ERROR */ ? status.dwServiceSpecificExitCode : status.dwWin32ExitCode;
	return status.dwCurrentState;
}

static DWORD WaitServiceState(SC_HANDLE svc, DWORD wanted, DWORD timeoutMs)
{
	ULONGLONG end = GetTickCount64() + timeoutMs;
	DWORD state;
	while ((state = ServiceState(svc)) != wanted && GetTickCount64() < end)
	{
		if (wanted == SERVICE_RUNNING && state == SERVICE_STOPPED) break;	// it started and stopped already
		Sleep(250);
	}
	return state;
}

// Stops a service: SERVICE_CONTROL_STOP, wait up to 30 s, then kill its process.
static void StopServiceHard(SC_HANDLE svc, const char* name)
{
	DWORD pid = 0;
	if (ServiceState(svc, &pid) == SERVICE_STOPPED) return;
	SERVICE_STATUS status;
	ControlService(svc, SERVICE_CONTROL_STOP, &status);
	if (WaitServiceState(svc, SERVICE_STOPPED, SERVICE_WAIT_MS) == SERVICE_STOPPED)
	{
		Log("Install: service %s stopped", name);
		return;
	}
	HANDLE process = pid ? OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pid) : nullptr;
	if (process)
	{
		TerminateProcess(process, 1);
		WaitForSingleObject(process, 5000);
		CloseHandle(process);
	}
	Log("Install: service %s didn't stop within 30 s, process %lu killed", name, pid);
	WaitServiceState(svc, SERVICE_STOPPED, 5000);
}

// Starts a service and waits for SERVICE_RUNNING (30 s). Fills error otherwise.
static bool StartAndWait(SC_HANDLE svc, std::string& error)
{
	if (!StartServiceW(svc, 0, nullptr) && GetLastError() != ERROR_SERVICE_ALREADY_RUNNING)
	{
		error = Fmt("StartService error %lu", GetLastError());
		return false;
	}
	DWORD state = WaitServiceState(svc, SERVICE_RUNNING, SERVICE_WAIT_MS);
	if (state == SERVICE_RUNNING) return true;
	DWORD code = 0;
	ServiceState(svc, nullptr, &code);
	error = state == SERVICE_STOPPED ? Fmt("the service stopped at start (exit code %lu)", code)
		: Fmt("the service didn't reach SERVICE_RUNNING within 30 s (state %lu)", state);
	return false;
}

static bool DeployService(const std::string& name, const std::wstring& file, const char* start, const char* args, std::string& error)
{
	std::wstring dir = std::wstring(SERVICES_DIR) + L"\\" + Wide(name);
	std::wstring target = dir + L"\\" + Wide(name) + L".exe";
	CreateDirectoryW(SERVICES_DIR, nullptr);
	CreateDirectoryW(dir.c_str(), nullptr);
	std::wstring binPath = L"\"" + target + L"\"";
	if (args && *args) binPath += L" " + Wide(args);
	DWORD startType = strcmp(start, "demand") == 0 ? SERVICE_DEMAND_START : SERVICE_AUTO_START;

	SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT | SC_MANAGER_CREATE_SERVICE);
	if (!scm)
	{
		error = Fmt("OpenSCManager error %lu", GetLastError());
		return false;
	}
	bool ok = false;
	SC_HANDLE svc = OpenServiceW(scm, Wide(name).c_str(), SERVICE_ALL_ACCESS);
	if (svc)
	{
		// Update: stop, replace, reconfigure, start; back to the previous binary if the new one doesn't run.
		StopServiceHard(svc, name.c_str());
		Sleep(500);	// the image file may stay locked a moment after the process exits
		ok = ReplaceKeepOld(file, target, error);
		if (ok && !ChangeServiceConfigW(svc, SERVICE_NO_CHANGE, startType, SERVICE_NO_CHANGE, binPath.c_str(), nullptr, nullptr, nullptr,
			nullptr, nullptr, nullptr))
			Log("Install: ChangeServiceConfig error %lu (kept the previous configuration)", GetLastError());
		if (ok && !StartAndWait(svc, error))
		{
			ok = false;
			Log("Install: service %s: %s, rollback to the previous version", name.c_str(), error.c_str());
			StopServiceHard(svc, name.c_str());
			Sleep(500);
			std::wstring old = target + L".old";
			std::string rollbackError;
			if (MoveFileExW(old.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) && StartAndWait(svc, rollbackError))
				error += "; rolled back to the previous version";
			else
				error += Fmt("; rollback failed (%s, error %lu)", rollbackError.c_str(), GetLastError());
		}
		else if (!ok && GetFileAttributesW(target.c_str()) != INVALID_FILE_ATTRIBUTES)
		{
			std::string ignored;
			StartAndWait(svc, ignored);	// the replacement failed: restart the unchanged service
		}
	}
	else if (GetLastError() == ERROR_SERVICE_DOES_NOT_EXIST)
	{
		ok = ReplaceKeepOld(file, target, error);
		if (ok)
		{
			svc = CreateServiceW(scm, Wide(name).c_str(), Wide(name).c_str(), SERVICE_ALL_ACCESS, SERVICE_WIN32_OWN_PROCESS, startType,
				SERVICE_ERROR_NORMAL, binPath.c_str(), nullptr, nullptr, nullptr, nullptr, nullptr);
			if (!svc)
			{
				ok = false;
				error = Fmt("CreateService error %lu", GetLastError());
				DeleteFileW(target.c_str());
			}
			else if (!StartAndWait(svc, error))
			{
				// A new service that doesn't run is removed: the phone stays as it was.
				ok = false;
				StopServiceHard(svc, name.c_str());
				DeleteService(svc);
				Sleep(500);
				DeleteFileW(target.c_str());
				error += "; the new service was removed";
			}
		}
	}
	else
		error = Fmt("OpenService error %lu", GetLastError());
	if (svc) CloseServiceHandle(svc);
	CloseServiceHandle(scm);
	if (ok) Log("Install: service %s running (%S)", name.c_str(), binPath.c_str());
	return ok;
}

// ─── Command ──────────────────────────────────────────────────────────────────
void InstallRun(const cJSON* cmd, std::string& status, std::string& error, cJSON* lastInstall)
{
	const char* type = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cmd, "type"));
	const char* name = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cmd, "name"));
	const char* object = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cmd, "object"));
	const char* sha256 = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cmd, "sha256"));
	const char* start = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cmd, "start"));
	const char* args = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cmd, "args"));
	const char* identity = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cmd, "identity"));
	if (!start) start = "auto";

	status = "bad_parameters";
	if (!type || (strcmp(type, "exe") && strcmp(type, "service") && strcmp(type, "appx"))) { error = "type must be exe, service or appx"; return; }
	if (!ValidName(name)) { error = "name must match [A-Za-z0-9_-]+"; return; }
	if (!object || strncmp(object, "apps/", 5) != 0 || strstr(object, "..")) { error = "object must start with apps/"; return; }
	if (!ValidSha256(sha256)) { error = "sha256 must be 64 hex digits"; return; }
	if (strcmp(start, "auto") && strcmp(start, "demand")) { error = "start must be auto or demand"; return; }
	if (!strcmp(type, "service") && !_stricmp(name, "wp81Agent")) { error = "the service can't install itself"; return; }
	if (identity && !ValidName(identity) && !strchr(identity, '.')) { error = "invalid identity"; return; }

	cJSON_AddStringToObject(lastInstall, "name", name);
	cJSON_AddStringToObject(lastInstall, "type", type);
	cJSON_AddStringToObject(lastInstall, "sha256", sha256);
	status = "install_error";
	error.clear();
	Log("Install: %s %s from %s", type, name, object);

	// 1. Download, streamed to disk.
	CreateDirectoryW(DOWNLOAD_DIR, nullptr);
	std::wstring part = std::wstring(DOWNLOAD_DIR) + L"\\" + Wide(name) + L".part";
	HANDLE f = CreateFileW(part.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (f == INVALID_HANDLE_VALUE)
		error = Fmt("cannot create %S (error %lu)", part.c_str(), GetLastError());
	else
	{
		HttpResult result;
		ULONGLONG t0 = GetTickCount64();
		DWORD http = GcsGetToFile(object, f, &result);
		LARGE_INTEGER size = {};
		GetFileSizeEx(f, &size);
		CloseHandle(f);
		if (http != 200)
			error = http ? Fmt("download: HTTP %lu", http) : Fmt("download: %s (%lu)", HttpErrorText(result.error), result.error);
		else
			Log("Install: downloaded %lld bytes in %llu ms", size.QuadPart, GetTickCount64() - t0);
	}

	// 2. SHA-256.
	std::string hex;
	if (error.empty())
	{
		if (!FileSha256(part.c_str(), hex)) error = "SHA-256 computation failed";
		else if (!SameHex(hex, sha256)) error = "SHA-256 mismatch: got " + hex;
	}

	// 3. Deploy.
	if (error.empty())
	{
		if (!strcmp(type, "exe"))
		{
			CreateDirectoryW(BIN_DIR, nullptr);
			std::wstring target = std::wstring(BIN_DIR) + L"\\" + Wide(name) + L".exe";
			ChildStopExe(target);	// the active command runs it again
			if (ReplaceKeepOld(part, target, error)) Log("Install: %S updated", target.c_str());
		}
		else if (!strcmp(type, "service"))
			DeployService(name, part, start, args, error);
		else
		{
			// TH.exe wants an .appx name; a new name each time (a file held by a previous TH.exe can't be replaced).
			wchar_t appx[MAX_PATH];
			_snwprintf_s(appx, _TRUNCATE, L"%s\\%S_%llu.appx", DOWNLOAD_DIR, name, GetTickCount64());
			if (!MoveFileExW(part.c_str(), appx, MOVEFILE_REPLACE_EXISTING))
				error = Fmt("cannot rename the download (error %lu)", GetLastError());
			else
			{
				std::wstring fullName;
				if (identity && AppFindByIdentity(Wide(identity), fullName) && !AppClose(fullName))
					Log("Install: %S still running, TH.exe may fail", fullName.c_str());
				// Sideloaded from the PC: in WindowsApps. Deployed by TH.exe -di: in PhoneTools. An update must use the same kind.
				// The folder may be a leftover of a removed app, or be missing (no identity): the other option is then tried.
				bool sideloaded = !fullName.empty() &&
					GetFileAttributesW((L"C:\\Data\\Programs\\WindowsApps\\" + fullName).c_str()) != INVALID_FILE_ATTRIBUTES;
				std::wstring th = L"C:\\Windows\\System32\\TH.exe " + std::wstring(appx);
				int code = RunLogged(th + (sideloaded ? L" -usload" : L" -di"), 300000);
				if (code != 0 && (sideloaded || (unsigned)code == 0x80073CF9) && (unsigned)code != 0x81030137 && (unsigned)code != 0x80070005)
				{
					Log("Install: TH.exe failed (0x%08X), trying %s", (unsigned)code, sideloaded ? "-di" : "-usload");
					if (RunLogged(th + (sideloaded ? L" -di" : L" -usload"), 300000) == 0) code = 0;	// otherwise report the first error
				}
				if (code != 0)
				{
					error = Fmt("TH.exe failed: 0x%08X", (unsigned)code);
					if ((unsigned)code == 0x81030137) error += " (package version not higher than the installed one)";
					if ((unsigned)code == 0x80070005) error += " (app still running?)";
				}
				DeleteFileW(appx);
			}
		}
	}
	DeleteFileW(part.c_str());

	if (error.empty()) status = "installed";
	cJSON_AddStringToObject(lastInstall, "time", ClockLocalIso().c_str());
	cJSON_AddStringToObject(lastInstall, "result", status.c_str());
	Log("Install: %s %s: %s %s", type, name, status.c_str(), error.c_str());
}
