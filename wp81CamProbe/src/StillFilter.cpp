// nokia_mft_still.dll post-processes every photo in our process (chroma and luma noise filters, vibrance), in software, and its output
// samples are leaked by its caller (Lumia520/content/libraries/nokia_mft_still.md). The vtable of its IMFTransform, shared by
// all the instances, is patched: the filters are turned off with their own attributes, and the leaked samples are released.

#include "stdafx.h"
#include <mftransform.h>
#include "Probe.h"
#include "StillFilter.h"

using Microsoft::WRL::ComPtr;

static const GUID CLSID_NokiaStill = { 0x64AA37E0, 0x0A1B, 0x4C30, { 0xAB, 0x52, 0x72, 0x13, 0x09, 0xB5, 0xE3, 0x50 } };
static const GUID ENABLE_VIBRANCE = { 0x7DCAF1EE, 0x191A, 0x4326, { 0xAC, 0x3C, 0xB0, 0x4E, 0x98, 0x07, 0x7C, 0xD8 } };
static const GUID ENABLE_CHROMA = { 0x02A13F44, 0xF5DE, 0x48B3, { 0xAC, 0x57, 0x23, 0xB6, 0x5E, 0x41, 0x89, 0x14 } };
static const GUID ENABLE_LUMA = { 0x8481FE29, 0x99C2, 0x4308, { 0x94, 0x10, 0xCF, 0x38, 0x31, 0x3C, 0x07, 0xEF } };

typedef HRESULT(STDMETHODCALLTYPE *MessageFn)(IMFTransform *, MFT_MESSAGE_TYPE, ULONG_PTR);
typedef HRESULT(STDMETHODCALLTYPE *InputFn)(IMFTransform *, DWORD, IMFSample *, DWORD);
typedef HRESULT(STDMETHODCALLTYPE *OutputFn)(IMFTransform *, DWORD, DWORD, MFT_OUTPUT_DATA_BUFFER *, DWORD *);
static MessageFn realMessage;
static InputFn realInput;
static OutputFn realOutput;
static BOOL keepFilters, fixLeak;
volatile LONG stillFlushes = 0, stillForgotten = 0, stillPictures = 0;
double stillFilterMs = 0;

static HRESULT STDMETHODCALLTYPE HookMessage(IMFTransform *mft, MFT_MESSAGE_TYPE message, ULONG_PTR param)
{
	if (message == MFT_MESSAGE_COMMAND_FLUSH)
	{
		InterlockedIncrement(&stillFlushes);
		// IMFTransform is at +0x04 of the object, the 4 pending samples at +0x58
		IMFSample **pending = (IMFSample **)((BYTE *)mft - 4 + 0x58);
		for (int i = 0; i < 4; i++)
		{
			if (!pending[i]) continue;
			printf("still filter: pending sample %p of stream %d at a flush\n", (void *)pending[i], i);
		}
	}
	else if (verbose) printf("still filter: message 0x%lX\n", (unsigned long)message);
	return realMessage(mft, message, param);
}

static HRESULT STDMETHODCALLTYPE HookInput(IMFTransform *mft, DWORD stream, IMFSample *sample, DWORD flags)
{
	HRESULT hr = realInput(mft, stream, sample, flags);
	if (verbose)
	{
		DWORD length = 0;
		if (sample) sample->GetTotalLength(&length);
		printf("%.0f still filter: input stream %lu sample %p, %lu bytes, 0x%08lX\n", NowMs(), stream, (void *)sample, length, (unsigned long)hr);
	}
	return hr;
}

// DemuxMFT0.dll (DemuxMFT0+0x5DE8) cuts the buffer of a photo in 4 (picture + 3 metadata), gives the 4 samples to this filter,
// and loses 2 references per stream, each one keeping the whole buffer (7.5 MB):
// - the samples that ProcessOutput returns are never released;
// - +0x615A: GetBufferByIndex overwrites the pointer to the buffer of the sample, without releasing it first.
// These references belong to nobody: they are released here, once DemuxMFT0 is done (the photo has been delivered).
static IMFSample *forgotten[64];
static int forgottenCount = 0;
void ReleaseSamples()
{
	for (int i = 0; i < forgottenCount; i++)
	{
		ComPtr<IMFMediaBuffer> buffer;
		if (SUCCEEDED(forgotten[i]->GetBufferByIndex(0, &buffer))) buffer.Get()->Release();
		forgotten[i]->Release();
	}
	stillForgotten += forgottenCount;
	forgottenCount = 0;
}

static HRESULT STDMETHODCALLTYPE HookOutput(IMFTransform *mft, DWORD flags, DWORD count, MFT_OUTPUT_DATA_BUFFER *buffers, DWORD *status)
{
	if (!keepFilters)
	{
		ComPtr<IMFAttributes> attributes;
		if (SUCCEEDED(mft->GetAttributes(&attributes)) && attributes)
		{
			attributes->SetUINT32(ENABLE_VIBRANCE, 0);
			attributes->SetUINT32(ENABLE_CHROMA, 0);
			attributes->SetUINT32(ENABLE_LUMA, 0);
		}
	}
	double t = NowMs();
	HRESULT hr = realOutput(mft, flags, count, buffers, status);
	t = NowMs() - t;
	if (SUCCEEDED(hr))
	{
		InterlockedIncrement(&stillPictures);
		stillFilterMs += t;
		for (DWORD i = 0; fixLeak && i < count && forgottenCount < 64; i++)
			if (buffers[i].pSample) forgotten[forgottenCount++] = buffers[i].pSample;
		if (verbose) for (DWORD i = 0; i < count; i++)
		{
			ULONG refs = 0;
			if (buffers[i].pSample) { buffers[i].pSample->AddRef(); refs = buffers[i].pSample->Release(); }
			printf("%.0f still filter: output stream %lu sample %p, %lu references, %.0f ms\n", NowMs(), buffers[i].dwStreamID, (void *)buffers[i].pSample, refs, t);
		}
	}
	return hr;
}

static void Patch(void **entry, void *hook, void **real)
{
	DWORD old;
	if (*entry == hook || !VirtualProtect(entry, sizeof(void *), PAGE_READWRITE, &old)) return;
	*real = *entry;
	*entry = hook;
	VirtualProtect(entry, sizeof(void *), old, &old);
}

HRESULT HookStillFilter(BOOL keep, BOOL fix)
{
	static Win32Api win32Api;
	keepFilters = keep;
	fixLeak = fix;
	HMODULE dll = win32Api.LoadLibraryA("C:\\Windows\\System32\\nokia_mft_still.dll");
	if (!dll) return HRESULT_FROM_WIN32(GetLastError());
	typedef HRESULT(STDAPICALLTYPE *GetClassFn)(REFCLSID, REFIID, LPVOID *);
	GetClassFn getClass = (GetClassFn)GetProcAddress(dll, "DllGetClassObject");
	ComPtr<IClassFactory> factory;
	HRESULT hr = getClass ? getClass(CLSID_NokiaStill, __uuidof(IClassFactory), (void **)factory.GetAddressOf()) : E_NOINTERFACE;
	static ComPtr<IMFTransform> mft;	// kept: pins the vtable
	if (SUCCEEDED(hr)) hr = factory->CreateInstance(nullptr, __uuidof(IMFTransform), (void **)mft.GetAddressOf());
	if (FAILED(hr)) return hr;
	void **vtable = *(void ***)mft.Get();
	Patch(&vtable[23], (void *)&HookMessage, (void **)&realMessage);
	Patch(&vtable[24], (void *)&HookInput, (void **)&realInput);
	Patch(&vtable[25], (void *)&HookOutput, (void **)&realOutput);
	return S_OK;
}
