#include "DirectXHelper.h"

#include <stdarg.h>
#include <stdio.h>

using namespace Microsoft::WRL;
using namespace Microsoft::WRL::Wrappers;
using namespace ABI::Windows::ApplicationModel;
using namespace ABI::Windows::Storage;

// Exported by kernel32 (mincore.lib) but hidden by the WINAPI_FAMILY_PHONE_APP partition.
extern "C" __declspec(dllimport) DECLSPEC_NORETURN void WINAPI ExitProcess(UINT exitCode);

namespace
{
	std::wstring StorageFolderPath(IStorageFolder* folder)
	{
		ComPtr<IStorageItem> item;
		if (folder == nullptr || FAILED(folder->QueryInterface(IID_PPV_ARGS(&item))))
		{
			return std::wstring();
		}

		HString path;
		if (FAILED(item->get_Path(path.GetAddressOf())))
		{
			return std::wstring();
		}

		UINT32 length = 0;
		const wchar_t* buffer = WindowsGetStringRawBuffer(path.Get(), &length);
		return std::wstring(buffer, length);
	}

	// Windows.ApplicationModel.Package.Current.InstalledLocation.Path
	std::wstring InstalledFolderPath()
	{
		ComPtr<IPackageStatics> statics;
		ComPtr<IPackage> package;
		ComPtr<IStorageFolder> folder;
		if (FAILED(ABI::Windows::Foundation::GetActivationFactory(HStringReference(RuntimeClass_Windows_ApplicationModel_Package).Get(), &statics)) ||
			FAILED(statics->get_Current(&package)) ||
			FAILED(package->get_InstalledLocation(&folder)))
		{
			return std::wstring();
		}
		return StorageFolderPath(folder.Get());
	}

	// Windows.Storage.ApplicationData.Current.LocalFolder.Path
	std::wstring LocalFolderPath()
	{
		ComPtr<IApplicationDataStatics> statics;
		ComPtr<IApplicationData> data;
		ComPtr<IStorageFolder> folder;
		if (FAILED(ABI::Windows::Foundation::GetActivationFactory(HStringReference(RuntimeClass_Windows_Storage_ApplicationData).Get(), &statics)) ||
			FAILED(statics->get_Current(&data)) ||
			FAILED(data->get_LocalFolder(&folder)))
		{
			return std::wstring();
		}
		return StorageFolderPath(folder.Get());
	}
}

void DX::Log(const char* format, ...)
{
	char line[512];
	va_list args;
	va_start(args, format);
	int n = _vsnprintf_s(line, sizeof(line), _TRUNCATE, format, args);
	va_end(args);
	if (n < 0)
	{
		n = (int)strlen(line);
	}
	if (n < (int)sizeof(line) - 2)
	{
		line[n++] = '\r';
		line[n++] = '\n';
		line[n] = '\0';
	}

	OutputDebugStringA(line);

	static std::wstring logPath;
	if (logPath.empty())
	{
		std::wstring folder = LocalFolderPath();
		if (folder.empty())
		{
			return;
		}
		logPath = folder + L"\\log.txt";
	}

	HANDLE file = CreateFile2(logPath.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, OPEN_ALWAYS, nullptr);
	if (file != INVALID_HANDLE_VALUE)
	{
		DWORD written = 0;
		WriteFile(file, line, (DWORD)strlen(line), &written, nullptr);
		CloseHandle(file);
	}
}

void DX::FailFast(HRESULT hr, const char* file, int line)
{
	Log("FATAL: HRESULT 0x%08X at %s:%d", (unsigned)hr, file, line);
	ExitProcess((UINT)hr);
}

std::vector<uint8_t> DX::ReadData(const wchar_t* filename)
{
	std::wstring path = InstalledFolderPath() + L"\\" + filename;

	HANDLE file = CreateFile2(path.c_str(), GENERIC_READ, FILE_SHARE_READ, OPEN_EXISTING, nullptr);
	if (file == INVALID_HANDLE_VALUE)
	{
		Log("Cannot open %ls", path.c_str());
		FailFast(HRESULT_FROM_WIN32(GetLastError()));
	}

	FILE_STANDARD_INFO info = {};
	if (!GetFileInformationByHandleEx(file, FileStandardInfo, &info, sizeof(info)))
	{
		FailFast(HRESULT_FROM_WIN32(GetLastError()));
	}

	std::vector<uint8_t> data((size_t)info.EndOfFile.QuadPart);
	DWORD read = 0;
	if (!data.empty() && (!ReadFile(file, data.data(), (DWORD)data.size(), &read, nullptr) || read != data.size()))
	{
		FailFast(HRESULT_FROM_WIN32(GetLastError()));
	}

	CloseHandle(file);
	return data;
}
