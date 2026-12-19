#include "stdafx.h"
#include <initguid.h>
#include <mftransform.h>
#include <codecapi.h>
#include <icodecapi.h>
#include "Encoder.h"

using Microsoft::WRL::ComPtr;

#define ENCODER_DLL "C:\\Windows\\System32\\QcVidEncmftH2648930.dll"
static const GUID CLSID_QcomH264Encoder = { 0x7790EE16, 0x08E3, 0x426D, { 0xAA, 0xDA, 0xF9, 0x67, 0x74, 0x30, 0x8E, 0xA1 } };

static Win32Api win32Api;

#define CHECK(hr, what) \
	if (FAILED(hr)) { printf("Encoder: %s failed 0x%08lX\n", what, (unsigned long)(hr)); return hr; } \
	else if (verbose) { printf("Encoder: %s OK\n", what); }

HRESULT Encoder::SetApi(const GUID &id, const char *name, UINT32 value, BOOL boolean)
{
	VARIANT v = {};
	if (boolean) { v.vt = VT_BOOL; v.boolVal = value ? VARIANT_TRUE : VARIANT_FALSE; }
	else { v.vt = VT_UI4; v.ulVal = value; }
	HRESULT hr = api->SetValue(&id, &v);
	if (FAILED(hr)) printf("Encoder: %s = %u failed 0x%08lX\n", name, value, (unsigned long)hr);
	else if (verbose) printf("Encoder: %s = %u\n", name, value);
	return hr;
}

HRESULT Encoder::SetBitrate(UINT32 bitrate)
{
	SetApi(CODECAPI_AVEncCommonMaxBitRate, "MaxBitRate", bitrate);
	return SetApi(CODECAPI_AVEncCommonMeanBitRate, "MeanBitRate", bitrate);
}

void Encoder::FollowBudget()
{
	if (framesLeft <= 0) return;
	LONG perFrame = budgetLeft > 0 ? budgetLeft / framesLeft : 0;
	if (perFrame < 500) perFrame = 500;
	UINT32 bitrate = (UINT32)((UINT64)perFrame * 8 * config.fpsNum / config.fpsDen);
	// Only real changes: each one resets a part of the rate control
	if (currentBitrate && bitrate * 20 > currentBitrate * 19 && bitrate * 20 < currentBitrate * 21) return;
	currentBitrate = bitrate;
	SetBitrate(bitrate);
}

HRESULT Encoder::SetQp(UINT32 qp) { return SetApi(CODECAPI_AVEncVideoEncodeQP, "EncodeQP", qp); }

HRESULT Encoder::Open(const EncoderConfig &c)
{
	config = c;
	HMODULE dll = win32Api.LoadLibraryA(ENCODER_DLL);
	if (!dll) { HRESULT e = HRESULT_FROM_WIN32(GetLastError()); CHECK(e, "LoadLibrary"); return E_FAIL; }
	if (config.hiddenMode >= 0)
	{
		// Table of 4 pairs {eAVEncCommonRateControlMode, mode of the driver}, in the writable data of this version of the DLL
		DWORD *table = (DWORD *)((BYTE *)dll + 0x3F1A8);
		static const DWORD expected[] = { 0, 0, 1, 1, 2, 2, 3, 3 };
		if (memcmp(table, expected, sizeof(expected)) == 0 || (table[0] == 0 && table[2] == 1 && table[4] == 2)) table[1] = config.hiddenMode;
		else printf("Encoder: unknown version, rate control mode %d not set\n", config.hiddenMode);
		config.rateControl = 0;
	}
	typedef HRESULT(STDAPICALLTYPE *GetClassFn)(REFCLSID, REFIID, LPVOID *);
	GetClassFn getClass = (GetClassFn)GetProcAddress(dll, "DllGetClassObject");
	if (!getClass) return E_NOINTERFACE;
	ComPtr<IClassFactory> factory;
	HRESULT hr = getClass(CLSID_QcomH264Encoder, __uuidof(IClassFactory), (void **)factory.GetAddressOf());
	CHECK(hr, "DllGetClassObject");
	hr = factory->CreateInstance(nullptr, __uuidof(IMFTransform), (void **)mft.GetAddressOf());
	CHECK(hr, "CreateInstance");
	ComPtr<IMFAttributes> attributes;
	hr = mft->GetAttributes(&attributes);
	CHECK(hr, "GetAttributes");
	hr = attributes->SetUINT32(MF_TRANSFORM_ASYNC_UNLOCK, TRUE);
	CHECK(hr, "MF_TRANSFORM_ASYNC_UNLOCK");
	if (config.lowLatency) attributes->SetUINT32(MF_LOW_LATENCY, TRUE);
	hr = mft.As(&events);
	CHECK(hr, "IMFMediaEventGenerator");
	hr = mft.As(&api);
	CHECK(hr, "ICodecAPI");

	if (config.rateControl >= 0) SetApi(CODECAPI_AVEncCommonRateControlMode, "RateControlMode", config.rateControl);
	SetApi(CODECAPI_AVEncMPVGOPSize, "GOPSize", config.gop);
	if (config.vbvBytes) SetApi(CODECAPI_AVEncCommonBufferSize, "BufferSize", config.vbvBytes);
	if (config.qp >= 0) SetApi(CODECAPI_AVEncVideoEncodeQP, "EncodeQP", config.qp);

	ComPtr<IMFMediaType> type;
	MFCreateMediaType(&type);
	type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
	type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
	MFSetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, config.width, config.height);
	MFSetAttributeRatio(type.Get(), MF_MT_FRAME_RATE, config.fpsNum, config.fpsDen);
	MFSetAttributeRatio(type.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
	type->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
	type->SetUINT32(MF_MT_AVG_BITRATE, config.bitrate);
	type->SetUINT32(MF_MT_MPEG2_PROFILE, config.profile);
	type->SetUINT32(MF_MT_MPEG2_LEVEL, config.level);
	hr = mft->SetOutputType(0, type.Get(), 0);
	CHECK(hr, "SetOutputType");

	ComPtr<IMFMediaType> input;
	MFCreateMediaType(&input);
	input->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
	input->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
	MFSetAttributeSize(input.Get(), MF_MT_FRAME_SIZE, config.width, config.height);
	MFSetAttributeRatio(input.Get(), MF_MT_FRAME_RATE, config.fpsNum, config.fpsDen);
	MFSetAttributeRatio(input.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
	input->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
	input->SetUINT32(MF_MT_DEFAULT_STRIDE, config.width);
	hr = mft->SetInputType(0, input.Get(), 0);
	CHECK(hr, "SetInputType");

	hr = mft->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
	CHECK(hr, "BEGIN_STREAMING");
	hr = mft->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
	CHECK(hr, "START_OF_STREAM");

	ComPtr<IMFMediaType> current;
	UINT32 size = 0;
	if (SUCCEEDED(mft->GetOutputCurrentType(0, &current)) && SUCCEEDED(current->GetBlobSize(MF_MT_MPEG_SEQUENCE_HEADER, &size)) && size)
	{
		header.resize(size);
		current->GetBlob(MF_MT_MPEG_SEQUENCE_HEADER, header.data(), size, nullptr);
	}
	UINT32 profile = 0, level = 0;
	if (current) { current->GetUINT32(MF_MT_MPEG2_PROFILE, &profile); current->GetUINT32(MF_MT_MPEG2_LEVEL, &level); }
	printf("Encoder: %ux%u, told %u/%u fps, %u bit/s, profile %u, level %u, header of %u bytes:", config.width, config.height,
		config.fpsNum, config.fpsDen, config.bitrate, profile, level, size);
	for (BYTE b : header) printf(" %02X", b);
	printf("\n");
	return S_OK;
}

HRESULT Encoder::ReadOutput(std::vector<EncodedFrame> &out)
{
	MFT_OUTPUT_STREAM_INFO info = {};
	mft->GetOutputStreamInfo(0, &info);
	MFT_OUTPUT_DATA_BUFFER data = {};
	ComPtr<IMFSample> own;
	if (!(info.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES)))
	{
		ComPtr<IMFMediaBuffer> buffer;
		MFCreateMemoryBuffer(info.cbSize ? info.cbSize : 4 << 20, &buffer);
		MFCreateSample(&own);
		own->AddBuffer(buffer.Get());
		data.pSample = own.Get();
	}
	DWORD status = 0;
	HRESULT hr = mft->ProcessOutput(0, 1, &data, &status);
	if (data.pEvents) data.pEvents->Release();
	if (FAILED(hr)) { printf("Encoder: ProcessOutput failed 0x%08lX\n", (unsigned long)hr); return hr; }
	ComPtr<IMFSample> sample;
	if (own) sample = own;
	else sample.Attach(data.pSample);
	EncodedFrame frame;
	sample->GetSampleTime(&frame.time);
	UINT32 clean = 0;
	sample->GetUINT32(MFSampleExtension_CleanPoint, &clean);
	frame.key = clean != 0;
	ComPtr<IMFMediaBuffer> buffer;
	hr = sample->ConvertToContiguousBuffer(&buffer);
	BYTE *bytes;
	DWORD length;
	if (SUCCEEDED(hr)) hr = buffer->Lock(&bytes, nullptr, &length);
	if (FAILED(hr)) return hr;
	frame.data.assign(bytes, bytes + length);
	budgetLeft -= (LONG)length;
	buffer->Unlock();
	out.push_back(std::move(frame));
	return S_OK;
}

// Handles the events of the encoder until one of the conditions, or the timeout
HRESULT Encoder::Pump(std::vector<EncodedFrame> &out, BOOL untilInput, BOOL untilOutput, BOOL untilDrained, DWORD timeoutMs)
{
	ULONGLONG start = GetTickCount64();
	for (;;)
	{
		if (untilInput && inputsWanted > 0) return S_OK;
		ComPtr<IMFMediaEvent> event;
		HRESULT hr = events->GetEvent(MF_EVENT_FLAG_NO_WAIT, &event);
		if (hr == MF_E_NO_EVENTS_AVAILABLE)
		{
			if (GetTickCount64() - start >= timeoutMs) return HRESULT_FROM_WIN32(ERROR_TIMEOUT);
			Sleep(1);
			continue;
		}
		if (FAILED(hr)) return hr;
		MediaEventType type = MEUnknown;
		HRESULT status = S_OK;
		event->GetType(&type);
		event->GetStatus(&status);
		if (type == METransformNeedInput) inputsWanted++;
		else if (type == METransformHaveOutput)
		{
			hr = ReadOutput(out);
			if (FAILED(hr)) return hr;
			if (untilOutput) return S_OK;
		}
		else if (type == METransformDrainComplete) { if (untilDrained) return S_OK; }
		else
		{
			printf("Encoder: event %lu, status 0x%08lX\n", (unsigned long)type, (unsigned long)status);
			if (type == MEError) return FAILED(status) ? status : E_FAIL;
		}
	}
}

HRESULT Encoder::Encode(const BYTE *nv12, LONGLONG time, LONGLONG duration, BOOL forceKey, std::vector<EncodedFrame> &out, DWORD waitMs)
{
	HRESULT hr = Pump(out, TRUE, FALSE, FALSE, 5000);
	if (FAILED(hr)) { printf("Encoder: no input wanted 0x%08lX\n", (unsigned long)hr); return hr; }
	FollowBudget();
	if (framesLeft > 0) framesLeft--;
	if (forceKey) SetApi(CODECAPI_AVEncVideoForceKeyFrame, "ForceKeyFrame", 1);
	DWORD size = config.width * config.height * 3 / 2;
	ComPtr<IMFMediaBuffer> buffer;
	ComPtr<IMFSample> sample;
	hr = MFCreateMemoryBuffer(size, &buffer);
	if (FAILED(hr)) return hr;
	BYTE *bytes;
	buffer->Lock(&bytes, nullptr, nullptr);
	memcpy(bytes, nv12, size);
	buffer->Unlock();
	buffer->SetCurrentLength(size);
	MFCreateSample(&sample);
	sample->AddBuffer(buffer.Get());
	sample->SetSampleTime(time);
	sample->SetSampleDuration(duration);
	inputsWanted--;
	hr = mft->ProcessInput(0, sample.Get(), 0);
	if (FAILED(hr)) { printf("Encoder: ProcessInput failed 0x%08lX\n", (unsigned long)hr); return hr; }
	hr = Pump(out, FALSE, TRUE, FALSE, waitMs);
	return hr == HRESULT_FROM_WIN32(ERROR_TIMEOUT) ? S_FALSE : hr;	// S_FALSE: the frame comes out later
}

HRESULT Encoder::Drain(std::vector<EncodedFrame> &out)
{
	HRESULT hr = mft->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
	if (SUCCEEDED(hr)) hr = mft->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN, 0);
	if (SUCCEEDED(hr)) hr = Pump(out, FALSE, FALSE, TRUE, 5000);
	if (FAILED(hr)) printf("Encoder: drain failed 0x%08lX\n", (unsigned long)hr);
	return hr;
}

void Encoder::Close()
{
	if (!mft) return;
	mft->ProcessMessage(MFT_MESSAGE_NOTIFY_END_STREAMING, 0);
	ComPtr<IMFShutdown> shutdown;
	if (SUCCEEDED(mft.As(&shutdown))) shutdown->Shutdown();
	api.Reset();
	events.Reset();
	mft.Reset();
	header.clear();
	inputsWanted = 0;
	currentBitrate = 0;
	framesLeft = 0;
}
