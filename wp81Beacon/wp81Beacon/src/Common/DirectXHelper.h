#pragma once

#include "../pch.h"

namespace DX
{
	// Appends a line to <LocalState>\log.txt and to the debugger output.
	// LocalState is C:\Data\Users\DefApps\APPDATA\Local\Packages\<PackageFamilyName>\LocalState on the phone.
	void Log(const char* format, ...);

	// Logs the error and terminates the process.
	// This project is built without C++ exceptions (clang does not support them for ARM32 Windows),
	// so the "throw" of the Visual Studio template is replaced by a fail-fast.
	[[noreturn]] void FailFast(HRESULT hr, const char* file = __builtin_FILE(), int line = __builtin_LINE());

	inline void ThrowIfFailed(HRESULT hr, const char* file = __builtin_FILE(), int line = __builtin_LINE())
	{
		if (FAILED(hr))
		{
			FailFast(hr, file, line);
		}
	}

	// Reads a file of the package installation folder (synchronous replacement of ReadDataAsync).
	std::vector<uint8_t> ReadData(const wchar_t* filename);

	// Converts a length in device-independent pixels (DIPs) to a length in physical pixels.
	inline float ConvertDipsToPixels(float dips, float dpi)
	{
		static const float dipsPerInch = 96.0f;
		return floorf(dips * dpi / dipsPerInch + 0.5f); // Round to nearest integer.
	}

#if defined(_DEBUG)
	// Check for SDK Layer support.
	inline bool SdkLayersAvailable()
	{
		HRESULT hr = D3D11CreateDevice(
			nullptr,
			D3D_DRIVER_TYPE_NULL,       // There is no need to create a real hardware device.
			0,
			D3D11_CREATE_DEVICE_DEBUG,  // Check for the SDK layers.
			nullptr,                    // Any feature level will do.
			0,
			D3D11_SDK_VERSION,          // Always set this to D3D11_SDK_VERSION for Windows Store apps.
			nullptr,                    // No need to keep the D3D device reference.
			nullptr,                    // No need to know the feature level.
			nullptr                     // No need to keep the D3D device context reference.
			);

		return SUCCEEDED(hr);
	}
#endif
}
