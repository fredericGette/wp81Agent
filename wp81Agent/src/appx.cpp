// AppX: launch and execution state (AppXExecutionClient.dll, from wp81LaunchApp), deployment with
// Windows.Management.Deployment.PackageManager (raw ABI: the phone SDK has only its enums), child processes.

#include "common.h"
#include <objbase.h>
#include <roapi.h>
#include <winstring.h>
#include <windows.foundation.h>
#include <stdio.h>
#include <vector>

// ─── AppXExecutionClient.dll ──────────────────────────────────────────────────
static const CLSID CLSID_ApplicationActivationClient = { 0x79CEEEBE, 0xBDE0, 0x4C05, { 0x9D, 0x92, 0x15, 0x5F, 0x78, 0xBB, 0x7D, 0x2B } };
static const IID IID_IApplicationActivationManager_ = { 0x2E941141, 0x7F97, 0x4756, { 0xBA, 0x1D, 0x9D, 0xEC, 0xDE, 0x89, 0x4A, 0x3D } };
static const CLSID CLSID_PackageDebugSettings_ = { 0xB1AEC16F, 0x2383, 0x4852, { 0xB0, 0xE9, 0x8F, 0x0B, 0x1D, 0xC6, 0x6B, 0x4D } };
static const IID IID_IPackageDebugSettings_ = { 0xF27C3930, 0x8029, 0x4AD1, { 0x94, 0xE3, 0x3D, 0xBA, 0x41, 0x78, 0x10, 0xC1 } };

struct IApplicationActivationManager_ : public IUnknown
{
	virtual HRESULT STDMETHODCALLTYPE ActivateApplication(LPCWSTR appUserModelId, LPCWSTR arguments, int options, DWORD* processId) = 0;
};

struct IPackageDebugSettings_ : public IUnknown
{
	virtual HRESULT STDMETHODCALLTYPE EnableDebugging(LPCWSTR, LPCWSTR, LPWSTR) = 0;
	virtual HRESULT STDMETHODCALLTYPE DisableDebugging(LPCWSTR) = 0;
	virtual HRESULT STDMETHODCALLTYPE Suspend(LPCWSTR) = 0;
	virtual HRESULT STDMETHODCALLTYPE Resume(LPCWSTR) = 0;
	virtual HRESULT STDMETHODCALLTYPE TerminateAllProcesses(LPCWSTR) = 0;
	virtual HRESULT STDMETHODCALLTYPE SetTargetSessionId(ULONG) = 0;
	virtual HRESULT STDMETHODCALLTYPE EnumerateBackgroundTasks(LPCWSTR, ULONG*, const GUID**, LPCWSTR**) = 0;
	virtual HRESULT STDMETHODCALLTYPE ActivateBackgroundTask(const GUID*) = 0;
	virtual HRESULT STDMETHODCALLTYPE StartServicing(LPCWSTR) = 0;
	virtual HRESULT STDMETHODCALLTYPE StopServicing(LPCWSTR) = 0;
	virtual HRESULT STDMETHODCALLTYPE StartSessionRedirection(LPCWSTR, ULONG) = 0;
	virtual HRESULT STDMETHODCALLTYPE StopSessionRedirection(LPCWSTR) = 0;
	virtual HRESULT STDMETHODCALLTYPE GetPackageExecutionState(LPCWSTR, int*) = 0;
	virtual HRESULT STDMETHODCALLTYPE RegisterForPackageStateChanges(LPCWSTR, IUnknown*, DWORD*) = 0;
	virtual HRESULT STDMETHODCALLTYPE UnregisterForPackageStateChanges(DWORD) = 0;
};

// From LocalSystem, CoCreateInstance fails with 0x80040154: use the DLL's class factory directly.
static HRESULT CreateAppxExecutionObject(REFCLSID clsid, REFIID iid, void** object)
{
	*object = nullptr;
	HRESULT hr = CoCreateInstance(clsid, nullptr, CLSCTX_INPROC_SERVER, iid, object);
	if (SUCCEEDED(hr)) return hr;
	HMODULE dll = LoadLibraryExW(L"C:\\Windows\\System32\\AppXExecutionClient.dll", nullptr, 0);
	if (dll == nullptr) return HRESULT_FROM_WIN32(GetLastError());
	typedef HRESULT(STDAPICALLTYPE * DllGetClassObjectFn)(REFCLSID, REFIID, void**);
	DllGetClassObjectFn getClassObject = (DllGetClassObjectFn)GetProcAddress(dll, "DllGetClassObject");
	if (getClassObject == nullptr) return HRESULT_FROM_WIN32(GetLastError());
	IClassFactory* factory = nullptr;
	hr = getClassObject(clsid, IID_IClassFactory, (void**)&factory);
	if (SUCCEEDED(hr))
	{
		hr = factory->CreateInstance(nullptr, iid, object);
		factory->Release();
	}
	return hr;
}

HRESULT AppActivate(const wchar_t* aumid, DWORD* pid)
{
	*pid = 0;
	IApplicationActivationManager_* manager = nullptr;
	HRESULT hr = CreateAppxExecutionObject(CLSID_ApplicationActivationClient, IID_IApplicationActivationManager_, (void**)&manager);
	if (FAILED(hr)) return hr;
	hr = manager->ActivateApplication(aumid, L"", 0, pid);
	manager->Release();
	return hr;
}

// appmodel.h is desktop only and has no import library in the phone SDK: loaded from the API set.
typedef LONG(WINAPI * FindPackagesByPackageFamilyFn)(PCWSTR, UINT32, UINT32*, PWSTR*, UINT32*, WCHAR*, UINT32*);

// Package folders "<name>_<version>_<arch>_<resourceId>_<publisherHash>": every installed version leaves its folder, so the
// one with the highest version is the installed package.
static unsigned long long FolderVersion(const wchar_t* folder)
{
	const wchar_t* p = wcschr(folder, L'_');
	unsigned long long v = 0;
	for (int i = 0; i < 4 && p; i++)
	{
		v = (v << 16) | (wcstoul(p + 1, nullptr, 10) & 0xFFFF);
		p = wcschr(p + 1, i < 3 ? L'.' : L'_');
	}
	return v;
}

static bool FindNewestPackageFolder(const std::wstring& namePattern, std::wstring& fullName)
{
	const wchar_t* roots[] = { L"C:\\Data\\Programs\\WindowsApps\\", L"C:\\Data\\SharedData\\PhoneTools\\" };
	unsigned long long best = 0;
	bool found = false;
	for (const wchar_t* root : roots)
	{
		std::wstring pattern = std::wstring(root) + namePattern;
		WIN32_FIND_DATAW data;
		HANDLE h = FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &data, FindExSearchLimitToDirectories, nullptr, 0);
		if (h == INVALID_HANDLE_VALUE) continue;
		do
		{
			unsigned long long v = FolderVersion(data.cFileName);
			if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && (!found || v > best))
			{
				fullName = data.cFileName;
				best = v;
				found = true;
			}
		} while (FindNextFileW(h, &data));
		FindClose(h);
	}
	return found;
}

HRESULT AppResolveFullName(const wchar_t* aumidOrFullName, std::wstring& fullName)
{
	const wchar_t* bang = wcschr(aumidOrFullName, L'!');
	if (bang == nullptr)
	{
		fullName = aumidOrFullName;
		return S_OK;
	}
	std::wstring family(aumidOrFullName, bang - aumidOrFullName);
	HMODULE appmodel = LoadLibraryExW(L"api-ms-win-appmodel-runtime-l1-1-1.dll", nullptr, 0);
	FindPackagesByPackageFamilyFn find = appmodel ? (FindPackagesByPackageFamilyFn)GetProcAddress(appmodel, "FindPackagesByPackageFamily") : nullptr;
	if (find != nullptr)
	{
		const UINT32 filter = 0x10 /* HEAD */ | 0x20 /* DIRECT */;
		UINT32 count = 0, length = 0;
		LONG rc = find(family.c_str(), filter, &count, nullptr, &length, nullptr, nullptr);
		if (rc == ERROR_INSUFFICIENT_BUFFER && count > 0)
		{
			std::vector<PWSTR> names(count);
			std::vector<WCHAR> buffer(length);
			rc = find(family.c_str(), filter, &count, names.data(), &length, buffer.data(), nullptr);
			if (rc == ERROR_SUCCESS && count > 0)
			{
				fullName = names[0];
				return S_OK;
			}
		}
	}

	// Sideloaded packages aren't returned by FindPackagesByPackageFamily on the phone: look for the package folder.
	size_t underscore = family.rfind(L'_');
	if (underscore == std::wstring::npos) return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
	if (FindNewestPackageFolder(family.substr(0, underscore) + L"_*__" + family.substr(underscore + 1), fullName)) return S_OK;
	return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
}

int AppState(const wchar_t* aumidOrFullName, HRESULT* hrOut)
{
	std::wstring fullName;
	HRESULT hr = AppResolveFullName(aumidOrFullName, fullName);
	int state = -1;
	IPackageDebugSettings_* settings = nullptr;
	if (SUCCEEDED(hr)) hr = CreateAppxExecutionObject(CLSID_PackageDebugSettings_, IID_IPackageDebugSettings_, (void**)&settings);
	if (SUCCEEDED(hr)) hr = settings->GetPackageExecutionState(fullName.c_str(), &state);
	if (settings) settings->Release();
	if (hrOut) *hrOut = hr;
	return SUCCEEDED(hr) ? state : -1;
}

const char* AppStateName(int state)
{
	switch (state)
	{
	case 0: return "unknown";
	case 1: return "running";
	case 2: return "suspending";
	case 3: return "suspended";
	case 4: return "terminated";
	default: return "error";
	}
}

// ─── PackageManager (desktop ABI layout of Windows 8.1) ───────────────────────
struct IAsyncInfo_ : public IInspectable
{
	virtual HRESULT STDMETHODCALLTYPE get_Id(UINT32*) = 0;
	virtual HRESULT STDMETHODCALLTYPE get_Status(int*) = 0;	// 0 started, 1 completed, 2 canceled, 3 error
	virtual HRESULT STDMETHODCALLTYPE get_ErrorCode(HRESULT*) = 0;
	virtual HRESULT STDMETHODCALLTYPE Cancel() = 0;
	virtual HRESULT STDMETHODCALLTYPE Close() = 0;
};
static const IID IID_IAsyncInfo_ = { 0x00000036, 0x0000, 0x0000, { 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46 } };

// IAsyncOperationWithProgress<DeploymentResult, DeploymentProgress>
struct IDeploymentOperation_ : public IInspectable
{
	virtual HRESULT STDMETHODCALLTYPE put_Progress(void*) = 0;
	virtual HRESULT STDMETHODCALLTYPE get_Progress(void**) = 0;
	virtual HRESULT STDMETHODCALLTYPE put_Completed(void*) = 0;
	virtual HRESULT STDMETHODCALLTYPE get_Completed(void**) = 0;
	virtual HRESULT STDMETHODCALLTYPE GetResults(IInspectable** result) = 0;
};

struct IDeploymentResult_ : public IInspectable
{
	virtual HRESULT STDMETHODCALLTYPE get_ErrorText(HSTRING*) = 0;
	virtual HRESULT STDMETHODCALLTYPE get_ActivityId(GUID*) = 0;
	virtual HRESULT STDMETHODCALLTYPE get_ExtendedErrorCode(HRESULT*) = 0;
};
static const IID IID_IDeploymentResult_ = { 0x2563B9AE, 0xB77D, 0x4C1F, { 0x8A, 0x7B, 0x20, 0xE6, 0xAD, 0x51, 0x5E, 0xF3 } };

struct IPackageManager_ : public IInspectable
{
	virtual HRESULT STDMETHODCALLTYPE AddPackageAsync(ABI::Windows::Foundation::IUriRuntimeClass* uri, IInspectable* dependencies, int options,
		IDeploymentOperation_** operation) = 0;
	virtual HRESULT STDMETHODCALLTYPE UpdatePackageAsync(ABI::Windows::Foundation::IUriRuntimeClass* uri, IInspectable* dependencies, int options,
		IDeploymentOperation_** operation) = 0;
	virtual HRESULT STDMETHODCALLTYPE RemovePackageAsync(HSTRING packageFullName, IDeploymentOperation_** operation) = 0;
};
static const IID IID_IPackageManager_ = { 0x9A7D4B65, 0x5E8F, 0x4FC7, { 0xA2, 0xE5, 0x7F, 0x69, 0x25, 0xCB, 0x8B, 0x53 } };

class HStr
{
public:
	explicit HStr(const wchar_t* s) { WindowsCreateString(s, (UINT32)wcslen(s), &h); }
	~HStr() { WindowsDeleteString(h); }
	HSTRING h = nullptr;
};

static HRESULT CreatePackageManager(IPackageManager_** manager)
{
	*manager = nullptr;
	HStr name(L"Windows.Management.Deployment.PackageManager");
	IInspectable* instance = nullptr;
	HRESULT hr = RoActivateInstance(name.h, &instance);
	Log("PackageManager: RoActivateInstance hr=0x%08X", (unsigned)hr);
	if (FAILED(hr)) return hr;
	hr = instance->QueryInterface(IID_IPackageManager_, (void**)manager);
	instance->Release();
	Log("PackageManager: QueryInterface(IPackageManager) hr=0x%08X", (unsigned)hr);
	return hr;
}

// Waits for the operation (polls IAsyncInfo: no completion handler to implement) and logs the DeploymentResult.
static HRESULT WaitDeployment(IDeploymentOperation_* operation, DWORD timeoutMs)
{
	IAsyncInfo_* info = nullptr;
	HRESULT hr = operation->QueryInterface(IID_IAsyncInfo_, (void**)&info);
	if (FAILED(hr)) return hr;
	int status = 0;
	ULONGLONG start = GetTickCount64();
	while (SUCCEEDED(info->get_Status(&status)) && status == 0 && GetTickCount64() - start < timeoutMs) Sleep(200);
	HRESULT error = S_OK;
	info->get_ErrorCode(&error);
	Log("Deployment: status %d (1 completed, 3 error), error 0x%08X, %llu ms", status, (unsigned)error, GetTickCount64() - start);
	IInspectable* resultInspectable = nullptr;
	if (status == 1 || status == 3)
	{
		HRESULT rhr = operation->GetResults(&resultInspectable);
		IDeploymentResult_* result = nullptr;
		if (SUCCEEDED(rhr) && resultInspectable) rhr = resultInspectable->QueryInterface(IID_IDeploymentResult_, (void**)&result);
		if (SUCCEEDED(rhr) && result)
		{
			HSTRING text = nullptr;
			HRESULT extended = S_OK;
			result->get_ErrorText(&text);
			result->get_ExtendedErrorCode(&extended);
			UINT32 len = 0;
			const wchar_t* raw = text ? WindowsGetStringRawBuffer(text, &len) : L"";
			Log("Deployment: extended error 0x%08X, text \"%S\"", (unsigned)extended, raw);
			if (text) WindowsDeleteString(text);
			result->Release();
		}
		else
			Log("Deployment: GetResults hr=0x%08X", (unsigned)rhr);
		if (resultInspectable) resultInspectable->Release();
	}
	if (status == 0)
	{
		info->Cancel();
		error = HRESULT_FROM_WIN32(ERROR_TIMEOUT);
	}
	info->Close();
	info->Release();
	return status == 1 ? S_OK : (FAILED(error) ? error : E_FAIL);
}

HRESULT AppDeployPackageManager(const wchar_t* appxPath, bool update, DWORD options)
{
	IPackageManager_* manager = nullptr;
	HRESULT hr = CreatePackageManager(&manager);
	if (FAILED(hr)) return hr;

	// file:///C:/... URI
	std::wstring uriText = L"file:///";
	for (const wchar_t* p = appxPath; *p; p++) uriText += (*p == L'\\') ? L'/' : *p;
	ABI::Windows::Foundation::IUriRuntimeClassFactory* uriFactory = nullptr;
	ABI::Windows::Foundation::IUriRuntimeClass* uri = nullptr;
	HStr uriClass(L"Windows.Foundation.Uri");
	hr = RoGetActivationFactory(uriClass.h, __uuidof(ABI::Windows::Foundation::IUriRuntimeClassFactory), (void**)&uriFactory);
	if (SUCCEEDED(hr))
	{
		HStr uriString(uriText.c_str());
		hr = uriFactory->CreateUri(uriString.h, &uri);
		uriFactory->Release();
	}
	Log("PackageManager: Uri %S hr=0x%08X", uriText.c_str(), (unsigned)hr);

	IDeploymentOperation_* operation = nullptr;
	if (SUCCEEDED(hr))
	{
		hr = update ? manager->UpdatePackageAsync(uri, nullptr, (int)options, &operation)
			: manager->AddPackageAsync(uri, nullptr, (int)options, &operation);
		Log("PackageManager: %s(options %lu) hr=0x%08X", update ? "UpdatePackageAsync" : "AddPackageAsync", options, (unsigned)hr);
	}
	if (SUCCEEDED(hr)) hr = WaitDeployment(operation, 300000);
	if (operation) operation->Release();
	if (uri) uri->Release();
	manager->Release();
	return hr;
}

HRESULT AppRemovePackageManager(const wchar_t* packageFullName)
{
	IPackageManager_* manager = nullptr;
	HRESULT hr = CreatePackageManager(&manager);
	if (FAILED(hr)) return hr;
	IDeploymentOperation_* operation = nullptr;
	HStr name(packageFullName);
	hr = manager->RemovePackageAsync(name.h, &operation);
	Log("PackageManager: RemovePackageAsync(%S) hr=0x%08X", packageFullName, (unsigned)hr);
	if (SUCCEEDED(hr)) hr = WaitDeployment(operation, 120000);
	if (operation) operation->Release();
	manager->Release();
	return hr;
}

// ─── Child process with logged output ─────────────────────────────────────────
int RunLogged(const std::wstring& commandLine, DWORD timeoutMs, std::string* lastLine)
{
	wchar_t outPath[MAX_PATH];
	_snwprintf_s(outPath, _TRUNCATE, L"%s\\run_%lu.txt", AGENT_DIR, GetCurrentThreadId());
	SECURITY_ATTRIBUTES sa = { sizeof(sa), nullptr, TRUE };
	HANDLE out = CreateFileW(outPath, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (out == INVALID_HANDLE_VALUE) { Log("Run: output file error %lu", GetLastError()); return -1; }

	std::wstring command = commandLine;
	STARTUPINFOW si = { sizeof(si) };
	si.dwFlags = STARTF_USESTDHANDLES;
	si.hStdOutput = out;
	si.hStdError = out;
	PROCESS_INFORMATION pi = {};
	Log("Run: %S", commandLine.c_str());
	BOOL ok = CreateProcessW(nullptr, &command[0], nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
	CloseHandle(out);
	if (!ok)
	{
		Log("Run: CreateProcess error %lu", GetLastError());
		DeleteFileW(outPath);
		return -1;
	}
	DWORD wait = WaitForSingleObject(pi.hProcess, timeoutMs);
	if (wait == WAIT_TIMEOUT) TerminateProcess(pi.hProcess, 1);
	DWORD code = 0;
	GetExitCodeProcess(pi.hProcess, &code);
	CloseHandle(pi.hProcess);
	CloseHandle(pi.hThread);

	HANDLE in = CreateFileW(outPath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
	if (in != INVALID_HANDLE_VALUE)
	{
		std::string text;
		char buffer[4096];
		DWORD read;
		while (ReadFile(in, buffer, sizeof(buffer), &read, nullptr) && read > 0) text.append(buffer, read);
		CloseHandle(in);
		size_t pos = 0;
		while (pos < text.size())
		{
			size_t end = text.find('\n', pos);
			if (end == std::string::npos) end = text.size();
			std::string line = text.substr(pos, end - pos);
			while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) line.pop_back();
			if (!line.empty()) Log("  | %s", line.c_str());
			if (!line.empty() && lastLine) *lastLine = line;
			pos = end + 1;
		}
	}
	DeleteFileW(outPath);
	Log("Run: %s, exit code %lu", wait == WAIT_TIMEOUT ? "TIMEOUT (killed)" : "done", code);
	return wait == WAIT_TIMEOUT ? -1 : (int)code;
}

// ─── Close an installed package found by its identity name (before TH.exe updates it) ───
// The package folder is "<identity>_<version>_<arch>_<resourceId>_<publisherHash>".
bool AppFindByIdentity(const std::wstring& identity, std::wstring& fullName)
{
	return FindNewestPackageFolder(identity + L"_*", fullName);
}

// Suspend (the app saves its state), then terminate, as wp81LaunchApp /close. Returns true if it isn't running any more.
bool AppClose(const std::wstring& fullName)
{
	IPackageDebugSettings_* settings = nullptr;
	HRESULT hr = CreateAppxExecutionObject(CLSID_PackageDebugSettings_, IID_IPackageDebugSettings_, (void**)&settings);
	if (FAILED(hr)) return false;
	int state = 0;
	settings->GetPackageExecutionState(fullName.c_str(), &state);
	bool running = state == 1 || state == 2 || state == 3;
	if (running)
	{
		if (state != 3)
		{
			settings->Suspend(fullName.c_str());
			for (int i = 0; i < 50 && SUCCEEDED(settings->GetPackageExecutionState(fullName.c_str(), &state)) && state != 3 && state != 4 && state != 0; i++)
				Sleep(100);
		}
		hr = settings->TerminateAllProcesses(fullName.c_str());
		for (int i = 0; i < 50 && SUCCEEDED(settings->GetPackageExecutionState(fullName.c_str(), &state)) && (state == 1 || state == 2 || state == 3); i++)
			Sleep(100);
		Log("App close %S: hr=0x%08X, state %s", fullName.c_str(), (unsigned)hr, AppStateName(state));
	}
	settings->Release();
	return !(state == 1 || state == 2 || state == 3);
}
