// Thumbnail of a picture or of a recording: a JPEG of at most 320x240 with the same aspect ratio.
//
// The first frame of a recording is always black on the Lumia 520 (the exposure isn't set yet). The thumbnail is the second
// keyframe, 1 s later: the first one that can be decoded alone and shows something.
//
// The MP4 is read here (only what that sample needs) rather than with an IMFSourceReader, and the H.264 decoder of the
// phone is obtained directly from its DLL, as everything else in this tool: no app identity, so no CoCreateInstance. Without a
// Direct3D manager it decodes in software, to frames in plain memory.

#include "stdafx.h"
#include "Camera.h"
#include <mftransform.h>
#include <wincodec.h>

using Microsoft::WRL::ComPtr;

static const UINT THUMB_WIDTH = 320, THUMB_HEIGHT = 240;
static const DWORD MAX_MOOV = 16 * 1024 * 1024, MAX_SAMPLE = 4 * 1024 * 1024;

static Win32Api win32Api;

#define CHECK(hr, what) \
	if (FAILED(hr)) { printf("Thumbnail: %s failed 0x%08lX\n", what, (unsigned long)(hr)); return hr; }

struct Buffer
{
	BYTE *data = nullptr;
	DWORD size = 0;
	~Buffer() { free(data); }
	BOOL Alloc(DWORD bytes)
	{
		free(data);
		data = (BYTE *)malloc(bytes ? bytes : 1);
		size = data ? bytes : 0;
		return data != nullptr;
	}
};

// ---------------------------------------------------------------------------------------------------
// MP4: one sample of the (only) track

static DWORD Be16(const BYTE *p) { return (DWORD)p[0] << 8 | p[1]; }
static DWORD Be32(const BYTE *p) { return Be16(p) << 16 | Be16(p + 2); }
static UINT64 Be64(const BYTE *p) { return (UINT64)Be32(p) << 32 | Be32(p + 4); }

struct Box
{
	const BYTE *data = nullptr; // after the size and the type
	DWORD size = 0;
};

static BOOL FindBox(const Box &parent, const char *type, Box *box)
{
	DWORD at = 0;
	while (parent.size - at >= 8)
	{
		DWORD size = Be32(parent.data + at);
		if (size < 8 || size > parent.size - at) return FALSE;
		if (memcmp(parent.data + at + 4, type, 4) == 0)
		{
			box->data = parent.data + at + 8;
			box->size = size - 8;
			return TRUE;
		}
		at += size;
	}
	return FALSE;
}

static BOOL ReadAt(HANDLE file, UINT64 offset, void *data, DWORD size)
{
	LARGE_INTEGER position;
	position.QuadPart = (LONGLONG)offset;
	DWORD read = 0;
	return SetFilePointerEx(file, position, NULL, FILE_BEGIN) && ReadFile(file, data, size, &read, NULL) && read == size;
}

static BOOL ReadMoov(HANDLE file, Buffer *moov)
{
	BYTE header[16];
	UINT64 at = 0;
	while (ReadAt(file, at, header, 8))
	{
		UINT64 size = Be32(header);
		DWORD headerSize = 8;
		if (size == 1)
		{
			if (!ReadAt(file, at + 8, header + 8, 8)) return FALSE;
			size = Be64(header + 8);
			headerSize = 16;
		}
		if (size < headerSize) return FALSE; // (0, up to the end of the file: not a finished recording)
		if (memcmp(header + 4, "moov", 4) == 0)
		{
			return size - headerSize <= MAX_MOOV && moov->Alloc((DWORD)size - headerSize) && ReadAt(file, at + headerSize, moov->data, moov->size);
		}
		at += size;
	}
	return FALSE;
}

static BOOL Append(Buffer *out, DWORD *used, const BYTE *nal, DWORD size)
{
	if (out->size - *used < 4 || out->size - *used - 4 < size) return FALSE;
	memcpy(out->data + *used, "\0\0\0\1", 4);
	memcpy(out->data + *used + 4, nal, size);
	*used += 4 + size;
	return TRUE;
}

// Number (from 0) of the second keyframe, 0 if there is only one
static DWORD SecondKeyFrame(const Box &stbl)
{
	Box stss;
	if (!FindBox(stbl, "stss", &stss) || stss.size < 16 || Be32(stss.data + 4) < 2) return 0;
	DWORD number = Be32(stss.data + 12);
	return number ? number - 1 : 0;
}

// Position and size of a sample
static BOOL LocateSample(const Box &stbl, DWORD index, UINT64 *offset, DWORD *size)
{
	Box stsz, stsc, stco;
	if (!FindBox(stbl, "stsz", &stsz) || stsz.size < 12) return FALSE;
	DWORD sameSize = Be32(stsz.data + 4), count = Be32(stsz.data + 8);
	if (index >= count || (sameSize == 0 && (stsz.size - 12) / 4 < count)) return FALSE;

	// Its chunk: each stsc entry gives the number of samples of the chunks from its first one up to the next entry
	if (!FindBox(stbl, "stsc", &stsc) || stsc.size < 8) return FALSE;
	DWORD entries = Be32(stsc.data + 4), chunk = 0, first = 0; // first: first sample of the chunk
	if (entries == 0 || (stsc.size - 8) / 12 < entries) return FALSE;
	for (DWORD i = 0;; i++)
	{
		const BYTE *entry = stsc.data + 8 + i * 12;
		DWORD perChunk = Be32(entry + 4);
		chunk = Be32(entry);
		if (chunk == 0 || perChunk == 0) return FALSE;
		DWORD chunks = (index - first) / perChunk;
		if (i + 1 < entries)
		{
			DWORD next = Be32(entry + 12);
			if (next <= chunk) return FALSE;
			if (chunks >= next - chunk)
			{
				first += (next - chunk) * perChunk;
				continue;
			}
		}
		chunk += chunks;
		first += chunks * perChunk;
		break;
	}

	BOOL large = FALSE;
	if (!FindBox(stbl, "stco", &stco))
	{
		large = TRUE;
		if (!FindBox(stbl, "co64", &stco)) return FALSE;
	}
	if (stco.size < 8 || (stco.size - 8) / (large ? 8 : 4) < chunk) return FALSE;
	*offset = large ? Be64(stco.data + 8 + (chunk - 1) * 8) : Be32(stco.data + 8 + (chunk - 1) * 4);
	for (DWORD i = first; i < index; i++) *offset += sameSize ? sameSize : Be32(stsz.data + 12 + i * 4);
	*size = sameSize ? sameSize : Be32(stsz.data + 12 + index * 4);
	return TRUE;
}

// The sample in Annex-B (start codes), after the SPS and PPS of the avcC box
static BOOL ReadKeyFrame(HANDLE file, Buffer *out, UINT32 *width, UINT32 *height)
{
	Buffer moov;
	if (!ReadMoov(file, &moov)) return FALSE;
	Box box, trak, stbl, stsd, avcC;
	box.data = moov.data;
	box.size = moov.size;
	if (!FindBox(box, "trak", &trak) || !FindBox(trak, "mdia", &box) || !FindBox(box, "minf", &box) || !FindBox(box, "stbl", &stbl)) return FALSE;

	// The avc1 entry: 78 bytes, then its boxes
	if (!FindBox(stbl, "stsd", &stsd) || stsd.size < 8) return FALSE;
	box.data = stsd.data + 8;
	box.size = stsd.size - 8;
	if (!FindBox(box, "avc1", &box) || box.size < 78) return FALSE;
	*width = Be16(box.data + 24);
	*height = Be16(box.data + 26);
	box.data += 78;
	box.size -= 78;
	if (!FindBox(box, "avcC", &avcC) || avcC.size < 7) return FALSE;

	DWORD index = SecondKeyFrame(stbl), sampleSize = 0;
	UINT64 offset = 0;
	if (!LocateSample(stbl, index, &offset, &sampleSize)) return FALSE;
	if (verbose) printf("Thumbnail: frame %lu, %lu bytes at %llu\n", index, sampleSize, offset);

	Buffer sample;
	if (sampleSize == 0 || sampleSize > MAX_SAMPLE || !sample.Alloc(sampleSize) || !ReadAt(file, offset, sample.data, sampleSize)) return FALSE;

	// A start code is at most 3 bytes longer than the length before a NAL unit
	DWORD lengthSize = (avcC.data[4] & 3) + 1, used = 0;
	if (!out->Alloc(avcC.size * 4 + sampleSize * 4)) return FALSE;
	DWORD at = 5;
	for (int set = 0; set < 2; set++)
	{
		if (at >= avcC.size) return FALSE;
		DWORD count = avcC.data[at++] & (set == 0 ? 0x1F : 0xFF);
		for (DWORD i = 0; i < count; i++)
		{
			if (avcC.size - at < 2) return FALSE;
			DWORD size = Be16(avcC.data + at);
			at += 2;
			if (size > avcC.size - at || !Append(out, &used, avcC.data + at, size)) return FALSE;
			at += size;
		}
	}
	for (at = 0; sampleSize - at > lengthSize;)
	{
		DWORD size = 0;
		for (DWORD i = 0; i < lengthSize; i++) size = size << 8 | sample.data[at++];
		if (size > sampleSize - at || !Append(out, &used, sample.data + at, size)) return FALSE;
		at += size;
	}
	out->size = used;
	return TRUE;
}

// ---------------------------------------------------------------------------------------------------
// H.264 decoder

static HRESULT CreateDecoder(IMFTransform **decoder)
{
	// CLSID_CMSH264DecoderMFT (wmcodecdsp.h, not in the phone SDK)
	static const CLSID CLSID_H264Decoder = { 0x62CE7E72, 0x4C71, 0x4D20, { 0xB1, 0x5D, 0x45, 0x28, 0x31, 0xA8, 0x7D, 0x9D } };
	HMODULE dll = win32Api.LoadLibraryA("C:\\Windows\\System32\\MSMPEG2VDEC.DLL");
	typedef HRESULT(STDAPICALLTYPE *DllGetClassObjectFn)(REFCLSID, REFIID, LPVOID *);
	DllGetClassObjectFn getClassObject = dll ? (DllGetClassObjectFn)GetProcAddress(dll, "DllGetClassObject") : nullptr;
	HRESULT hr = getClassObject ? S_OK : HRESULT_FROM_WIN32(GetLastError());
	CHECK(hr, "loading MSMPEG2VDEC.DLL");
	ComPtr<IClassFactory> factory;
	hr = getClassObject(CLSID_H264Decoder, __uuidof(IClassFactory), (void **)factory.GetAddressOf());
	CHECK(hr, "DllGetClassObject(H264 decoder)");
	hr = factory->CreateInstance(nullptr, __uuidof(IMFTransform), (void **)decoder);
	CHECK(hr, "CreateInstance(H264 decoder)");
	return S_OK;
}

struct FrameFormat
{
	UINT32 width = 0, height = 0;			// of the buffer
	LONG stride = 0;
	UINT32 left = 0, top = 0, visibleWidth = 0, visibleHeight = 0;
};

static HRESULT SetNv12Output(IMFTransform *decoder, FrameFormat *format)
{
	for (DWORD i = 0;; i++)
	{
		ComPtr<IMFMediaType> type;
		HRESULT hr = decoder->GetOutputAvailableType(0, i, &type);
		CHECK(hr, "finding the NV12 output of the decoder");
		GUID subtype = {};
		type->GetGUID(MF_MT_SUBTYPE, &subtype);
		if (verbose) printf("Thumbnail: decoder output %lu: %.4s\n", i, (const char *)&subtype.Data1);
		if (subtype != MFVideoFormat_NV12) continue;
		hr = decoder->SetOutputType(0, type.Get(), 0);
		CHECK(hr, "SetOutputType(NV12)");

		MFGetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, &format->width, &format->height);
		UINT32 stride = 0;
		format->stride = SUCCEEDED(type->GetUINT32(MF_MT_DEFAULT_STRIDE, &stride)) && (LONG)stride > 0 ? (LONG)stride : (LONG)format->width;
		format->left = format->top = 0;
		format->visibleWidth = format->width;
		format->visibleHeight = format->height;
		// 720p is coded as 1280x736 or so: the rest isn't part of the picture
		MFVideoArea area = {};
		if ((SUCCEEDED(type->GetBlob(MF_MT_MINIMUM_DISPLAY_APERTURE, (UINT8 *)&area, sizeof(area), nullptr)) ||
			SUCCEEDED(type->GetBlob(MF_MT_GEOMETRIC_APERTURE, (UINT8 *)&area, sizeof(area), nullptr))) &&
			area.OffsetX.value >= 0 && area.OffsetY.value >= 0 && area.Area.cx > 0 && area.Area.cy > 0 &&
			(UINT32)(area.OffsetX.value + area.Area.cx) <= format->width && (UINT32)(area.OffsetY.value + area.Area.cy) <= format->height)
		{
			format->left = area.OffsetX.value;
			format->top = area.OffsetY.value;
			format->visibleWidth = area.Area.cx;
			format->visibleHeight = area.Area.cy;
		}
		if (verbose)
		{
			printf("Thumbnail: frame %ux%u, stride %ld, visible %ux%u at %u,%u\n", format->width, format->height, format->stride,
				format->visibleWidth, format->visibleHeight, format->left, format->top);
		}
		return S_OK;
	}
}

static BYTE Clamp(int value) { return (BYTE)(value < 0 ? 0 : value > 255 ? 255 : value); }

// BT.601, studio range
static BOOL Nv12ToBgr(const BYTE *nv12, DWORD size, const FrameFormat &f, Buffer *bgr)
{
	if (f.stride < (LONG)f.width || (UINT64)f.stride * f.height * 3 / 2 > size) return FALSE;
	if (!bgr->Alloc(f.visibleWidth * f.visibleHeight * 3)) return FALSE;
	const BYTE *chroma = nv12 + f.stride * f.height;
	BYTE *out = bgr->data;
	for (UINT32 y = f.top; y < f.top + f.visibleHeight; y++)
	{
		const BYTE *lumaRow = nv12 + y * f.stride, *chromaRow = chroma + y / 2 * f.stride;
		for (UINT32 x = f.left; x < f.left + f.visibleWidth; x++)
		{
			int c = 298 * (lumaRow[x] - 16) + 128, u = chromaRow[x & ~1u] - 128, v = chromaRow[x | 1] - 128;
			*out++ = Clamp((c + 516 * u) >> 8);
			*out++ = Clamp((c - 100 * u - 208 * v) >> 8);
			*out++ = Clamp((c + 409 * v) >> 8);
		}
	}
	return TRUE;
}

static HRESULT DecodeFrame(const Buffer &h264, UINT32 width, UINT32 height, Buffer *bgr, FrameFormat *format)
{
	ComPtr<IMFTransform> decoder;
	HRESULT hr = CreateDecoder(&decoder);
	if (FAILED(hr)) return hr;

	ComPtr<IMFMediaType> type;
	hr = MFCreateMediaType(&type);
	CHECK(hr, "MFCreateMediaType");
	type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
	type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
	type->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
	MFSetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, width, height);
	MFSetAttributeRatio(type.Get(), MF_MT_FRAME_RATE, 30, 1);
	MFSetAttributeRatio(type.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
	hr = decoder->SetInputType(0, type.Get(), 0);
	CHECK(hr, "SetInputType(H264)");
	hr = SetNv12Output(decoder.Get(), format);
	if (FAILED(hr)) return hr;

	ComPtr<IMFMediaBuffer> buffer;
	hr = MFCreateMemoryBuffer(h264.size, &buffer);
	CHECK(hr, "MFCreateMemoryBuffer");
	BYTE *data = nullptr;
	hr = buffer->Lock(&data, nullptr, nullptr);
	CHECK(hr, "IMFMediaBuffer::Lock");
	memcpy(data, h264.data, h264.size);
	buffer->Unlock();
	buffer->SetCurrentLength(h264.size);
	ComPtr<IMFSample> sample;
	hr = MFCreateSample(&sample);
	CHECK(hr, "MFCreateSample");
	sample->AddBuffer(buffer.Get());
	sample->SetSampleTime(0);
	sample->SetSampleDuration(333333);
	sample->SetUINT32(MFSampleExtension_CleanPoint, TRUE);

	decoder->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
	decoder->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
	hr = decoder->ProcessInput(0, sample.Get(), 0);
	CHECK(hr, "ProcessInput");
	// No other frame comes: it gives this one at once
	decoder->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
	decoder->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN, 0);

	for (int attempt = 0; attempt < 10; attempt++)
	{
		MFT_OUTPUT_STREAM_INFO info = {};
		hr = decoder->GetOutputStreamInfo(0, &info);
		CHECK(hr, "GetOutputStreamInfo");
		MFT_OUTPUT_DATA_BUFFER output = {};
		ComPtr<IMFSample> frame;
		if (!(info.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES)))
		{
			ComPtr<IMFMediaBuffer> memory;
			hr = MFCreateAlignedMemoryBuffer(info.cbSize, MF_16_BYTE_ALIGNMENT, &memory);
			CHECK(hr, "MFCreateAlignedMemoryBuffer");
			hr = MFCreateSample(&frame);
			CHECK(hr, "MFCreateSample");
			frame->AddBuffer(memory.Get());
			output.pSample = frame.Get();
		}
		DWORD status = 0;
		hr = decoder->ProcessOutput(0, 1, &output, &status);
		if (output.pEvents) output.pEvents->Release();
		if (!frame) frame.Attach(output.pSample);
		if (hr == MF_E_TRANSFORM_STREAM_CHANGE)
		{
			hr = SetNv12Output(decoder.Get(), format);
			if (FAILED(hr)) return hr;
			continue;
		}
		CHECK(hr, "ProcessOutput");
		if (!frame) continue;

		ComPtr<IMFMediaBuffer> pixels;
		hr = frame->ConvertToContiguousBuffer(&pixels);
		CHECK(hr, "ConvertToContiguousBuffer");
		DWORD size = 0;
		hr = pixels->Lock(&data, nullptr, &size);
		CHECK(hr, "IMFMediaBuffer::Lock");
		BOOL ok = Nv12ToBgr(data, size, *format, bgr);
		pixels->Unlock();
		if (!ok) printf("Thumbnail: unexpected frame (%lu bytes for %ux%u)\n", size, format->width, format->height);
		return ok ? S_OK : E_UNEXPECTED;
	}
	printf("Thumbnail: no frame decoded\n");
	return E_FAIL;
}

// ---------------------------------------------------------------------------------------------------
// Scaling and JPEG (WIC)

static HRESULT SaveScaled(IWICImagingFactory *factory, IWICBitmapSource *source, const wchar_t *path)
{
	UINT width = 0, height = 0;
	HRESULT hr = source->GetSize(&width, &height);
	if (SUCCEEDED(hr) && (width == 0 || height == 0)) hr = E_UNEXPECTED;
	CHECK(hr, "IWICBitmapSource::GetSize");
	// Fits in 320x240, rounded to the nearest pixel
	UINT thumbWidth = THUMB_WIDTH, thumbHeight = (THUMB_WIDTH * height + width / 2) / width;
	if (thumbHeight > THUMB_HEIGHT)
	{
		thumbHeight = THUMB_HEIGHT;
		thumbWidth = (THUMB_HEIGHT * width + height / 2) / height;
	}
	if (thumbWidth == 0) thumbWidth = 1;
	if (thumbHeight == 0) thumbHeight = 1;

	ComPtr<IWICBitmapScaler> scaler;
	hr = factory->CreateBitmapScaler(&scaler);
	CHECK(hr, "CreateBitmapScaler");
	hr = scaler->Initialize(source, thumbWidth, thumbHeight, WICBitmapInterpolationModeFant);
	CHECK(hr, "IWICBitmapScaler::Initialize");

	ComPtr<IWICStream> stream;
	hr = factory->CreateStream(&stream);
	CHECK(hr, "CreateStream");
	hr = stream->InitializeFromFilename(path, GENERIC_WRITE);
	CHECK(hr, "creating the file");
	ComPtr<IWICBitmapEncoder> encoder;
	hr = factory->CreateEncoder(GUID_ContainerFormatJpeg, nullptr, &encoder);
	CHECK(hr, "CreateEncoder(JPEG)");
	hr = encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache);
	CHECK(hr, "IWICBitmapEncoder::Initialize");
	ComPtr<IWICBitmapFrameEncode> frame;
	hr = encoder->CreateNewFrame(&frame, nullptr);
	CHECK(hr, "CreateNewFrame");
	hr = frame->Initialize(nullptr);
	CHECK(hr, "IWICBitmapFrameEncode::Initialize");
	hr = frame->SetSize(thumbWidth, thumbHeight);
	CHECK(hr, "IWICBitmapFrameEncode::SetSize");
	WICPixelFormatGUID format = GUID_WICPixelFormat24bppBGR;
	hr = frame->SetPixelFormat(&format);
	CHECK(hr, "IWICBitmapFrameEncode::SetPixelFormat");
	hr = frame->WriteSource(scaler.Get(), nullptr);
	CHECK(hr, "IWICBitmapFrameEncode::WriteSource");
	hr = frame->Commit();
	CHECK(hr, "IWICBitmapFrameEncode::Commit");
	hr = encoder->Commit();
	CHECK(hr, "IWICBitmapEncoder::Commit");
	if (verbose) printf("Thumbnail: %ux%u -> %ux%u\n", width, height, thumbWidth, thumbHeight);
	return S_OK;
}

static HRESULT CreateFactory(IWICImagingFactory **factory)
{
	HMODULE codecs = win32Api.LoadLibraryA("C:\\Windows\\System32\\WINDOWSCODECS.DLL");
	typedef HRESULT(WINAPI *CreateFactoryFn)(UINT sdkVersion, IWICImagingFactory **factory);
	CreateFactoryFn createFactory = codecs ? (CreateFactoryFn)GetProcAddress(codecs, "WICCreateImagingFactory_Proxy") : nullptr;
	HRESULT hr = createFactory ? S_OK : HRESULT_FROM_WIN32(GetLastError());
	CHECK(hr, "loading WINDOWSCODECS.DLL");
	hr = createFactory(WINCODEC_SDK_VERSION, factory);
	CHECK(hr, "WICCreateImagingFactory_Proxy");
	return S_OK;
}

// Halved while it is converted (BT.709, studio range): one chroma sample per pixel, and 1/4 of the memory
HRESULT SaveNv12Thumbnail(const BYTE *nv12, int width, int height, const wchar_t *thumbPath)
{
	static ComPtr<IWICImagingFactory> factory;
	HRESULT hr = factory ? S_OK : CreateFactory(&factory);
	if (FAILED(hr)) return hr;
	const UINT w = width / 2, h = height / 2;
	Buffer bgr;
	if (!bgr.Alloc(w * h * 3)) return E_OUTOFMEMORY;
	BYTE *out = bgr.data;
	for (UINT y = 0; y < h; y++)
	{
		const BYTE *top = nv12 + 2 * y * width, *bottom = top + width, *chroma = nv12 + (height + y) * width;
		for (UINT x = 0; x < 2 * w; x += 2)
		{
			int c = 298 * ((top[x] + top[x + 1] + bottom[x] + bottom[x + 1] + 2) / 4 - 16) + 128, u = chroma[x] - 128, v = chroma[x + 1] - 128;
			*out++ = Clamp((c + 541 * u) >> 8);
			*out++ = Clamp((c - 55 * u - 136 * v) >> 8);
			*out++ = Clamp((c + 459 * v) >> 8);
		}
	}
	ComPtr<IWICBitmap> bitmap;
	hr = factory->CreateBitmapFromMemory(w, h, GUID_WICPixelFormat24bppBGR, w * 3, bgr.size, bgr.data, &bitmap);
	CHECK(hr, "CreateBitmapFromMemory");
	wchar_t temp[MAX_PATH];
	swprintf_s(temp, MAX_PATH, L"%s.tmp", thumbPath);
	hr = SaveScaled(factory.Get(), bitmap.Get(), temp);
	if (SUCCEEDED(hr) && !MoveFileExW(temp, thumbPath, MOVEFILE_REPLACE_EXISTING)) hr = HRESULT_FROM_WIN32(GetLastError());
	if (FAILED(hr)) DeleteFileW(temp);
	return hr;
}

HRESULT CreateThumbnail(const wchar_t *path, BOOL video, const wchar_t *thumbPath)
{
	HRESULT hr = RoInitialize(RO_INIT_MULTITHREADED);
	CHECK(hr, "RoInitialize");
	ComPtr<IWICImagingFactory> factory;
	hr = CreateFactory(&factory);
	if (FAILED(hr)) return hr;

	if (!video)
	{
		ComPtr<IWICBitmapDecoder> decoder;
		hr = factory->CreateDecoderFromFilename(path, nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &decoder);
		CHECK(hr, "CreateDecoderFromFilename");
		ComPtr<IWICBitmapFrameDecode> frame;
		hr = decoder->GetFrame(0, &frame);
		CHECK(hr, "IWICBitmapDecoder::GetFrame");
		return SaveScaled(factory.Get(), frame.Get(), thumbPath);
	}

	Buffer h264, bgr;
	UINT32 width = 0, height = 0;
	HANDLE file = CreateFile2(path, GENERIC_READ, FILE_SHARE_READ, OPEN_EXISTING, NULL);
	hr = file == INVALID_HANDLE_VALUE ? HRESULT_FROM_WIN32(GetLastError()) : S_OK;
	CHECK(hr, "opening the recording");
	BOOL ok = ReadKeyFrame(file, &h264, &width, &height);
	CloseHandle(file);
	hr = ok ? S_OK : MF_E_INVALID_FILE_FORMAT;
	CHECK(hr, "reading the MP4");

	hr = MFStartup(MF_VERSION, MFSTARTUP_LITE);
	CHECK(hr, "MFStartup");
	FrameFormat format;
	hr = DecodeFrame(h264, width, height, &bgr, &format);
	if (FAILED(hr)) return hr;
	ComPtr<IWICBitmap> bitmap;
	hr = factory->CreateBitmapFromMemory(format.visibleWidth, format.visibleHeight, GUID_WICPixelFormat24bppBGR,
		format.visibleWidth * 3, bgr.size, bgr.data, &bitmap);
	CHECK(hr, "CreateBitmapFromMemory");
	return SaveScaled(factory.Get(), bitmap.Get(), thumbPath);
}
