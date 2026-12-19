// Tests 3 to 5 and 7: photos one after the other in one MediaCapture session (the first part is the session code of
// wp81CamAgent/src/Camera.cpp).
// Merged from wp81camdump (pictures) and wp81vidcam
// (H.264 recordings, port stream); their READMEs and comments explain the findings behind this code.
//
// The WinRT MediaCapture API is used without app identity: the activation factories are obtained directly from the DLLs
// implementing the runtime classes (DllGetActivationFactory).

#include "stdafx.h"
#include <vector>
#include "Encoder.h"
#include "Probe.h"
#include "Frames.h"
#include "FrameSink.h"
#include "StillFilter.h"

using Microsoft::WRL::ComPtr;
namespace WF = ABI::Windows::Foundation;
namespace WFC = ABI::Windows::Foundation::Collections;
namespace WSS = ABI::Windows::Storage::Streams;
namespace WM = ABI::Windows::Media;
namespace WMC = ABI::Windows::Media::Capture;
namespace WMD = ABI::Windows::Media::Devices;
namespace WMP = ABI::Windows::Media::MediaProperties;

#define WINDOWS_MEDIA_DLL "C:\\Windows\\System32\\Windows.Media.dll"
#define VIDEOSINK_RT_DLL "C:\\Windows\\System32\\VideoSink_RT.dll"
#define MFCAPTUREENGINE_DLL "C:\\Windows\\System32\\MFCaptureEngine.dll"

static const UINT32 VIDEO_WIDTH = 1280, VIDEO_HEIGHT = 720;	// when the camera has it, else the largest
static const DWORD PREVIEW_MS = 2000;		// before a picture: exposure, focus and white balance settle
static const DWORD NO_FRAME_MS = 15000;	// a stream without a new frame for that long is stuck
static const DWORD asyncTimeoutMs = 30000;

static Win32Api win32Api;

// RAII HSTRING
class HStr {
public:
	HSTRING h = nullptr;
	HStr() {}
	explicit HStr(const wchar_t *s) { WindowsCreateString(s, (UINT32)wcslen(s), &h); }
	~HStr() { if (h) WindowsDeleteString(h); }
	const wchar_t *c_str() const { return h ? WindowsGetStringRawBuffer(h, nullptr) : L""; }
	HSTRING *operator&() { return &h; }
};

#define CHECK(hr, what) \
	if (FAILED(hr)) { printf("%s failed 0x%08lX\n", what, (unsigned long)(hr)); return hr; } \
	else if (verbose) { printf("%s OK\n", what); }

// Gets an activation factory directly from the DLL implementing the runtime class.
static HRESULT GetFactory(const char *dllPath, const wchar_t *className, REFIID iid, void **ppv)
{
	*ppv = nullptr;
	HMODULE hModule = win32Api.LoadLibraryA(dllPath);
	if (hModule == NULL)
	{
		DWORD err = GetLastError();
		printf("LoadLibraryA(%s) failed 0x%08lX\n", dllPath, err);
		return HRESULT_FROM_WIN32(err);
	}

	typedef HRESULT(WINAPI *DllGetActivationFactoryFn)(HSTRING, IActivationFactory **);
	DllGetActivationFactoryFn fn = (DllGetActivationFactoryFn)GetProcAddress(hModule, "DllGetActivationFactory");
	if (fn == NULL)
	{
		DWORD err = GetLastError();
		printf("GetProcAddress(DllGetActivationFactory) in %s failed 0x%08lX\n", dllPath, err);
		return HRESULT_FROM_WIN32(err);
	}

	HStr name(className);
	ComPtr<IActivationFactory> factory;
	HRESULT hr = fn(name.h, &factory);
	if (FAILED(hr))
	{
		printf("DllGetActivationFactory(%ls) failed 0x%08lX\n", className, (unsigned long)hr);
		return hr;
	}
	hr = factory->QueryInterface(iid, ppv);
	if (FAILED(hr))
	{
		printf("QueryInterface on the factory of %ls failed 0x%08lX\n", className, (unsigned long)hr);
	}
	return hr;
}

// Creates an instance of a runtime class having a default constructor.
static HRESULT ActivateInstance(const char *dllPath, const wchar_t *className, REFIID iid, void **ppv)
{
	ComPtr<IActivationFactory> factory;
	HRESULT hr = GetFactory(dllPath, className, __uuidof(IActivationFactory), (void **)factory.GetAddressOf());
	if (FAILED(hr)) return hr;

	ComPtr<IInspectable> instance;
	hr = factory->ActivateInstance(&instance);
	if (FAILED(hr))
	{
		printf("ActivateInstance(%ls) failed 0x%08lX\n", className, (unsigned long)hr);
		return hr;
	}
	hr = instance->QueryInterface(iid, ppv);
	if (FAILED(hr))
	{
		printf("QueryInterface on %ls failed 0x%08lX\n", className, (unsigned long)hr);
	}
	return hr;
}

static HRESULT WaitAction(WF::IAsyncAction *action, const char *what)
{
	ComPtr<WF::IAsyncInfo> info;
	HRESULT hr = action->QueryInterface(__uuidof(WF::IAsyncInfo), (void **)info.GetAddressOf());
	if (FAILED(hr)) return hr;

	// AsyncStatus: 0 Started, 1 Completed, 2 Canceled, 3 Error
	DWORD elapsed = 0;
	Beat(asyncTimeoutMs + 30000);
	for (;;)
	{
		AsyncStatus status;
		hr = info->get_Status(&status);
		if (FAILED(hr)) return hr;

		int s = (int)status;
		if (s == 1)
		{
			return action->GetResults();
		}
		if (s == 2)
		{
			printf("%s was canceled\n", what);
			return E_ABORT;
		}
		if (s == 3)
		{
			HRESULT errorCode = E_FAIL;
			info->get_ErrorCode(&errorCode);
			return errorCode;
		}
		if (elapsed >= asyncTimeoutMs)
		{
			printf("%s timed out after %lu ms\n", what, elapsed);
			info->Cancel();
			return HRESULT_FROM_WIN32(ERROR_TIMEOUT);
		}
		Sleep(10);
		elapsed += 10;
	}
}

// ---------------------------------------------------------------------------------------------------
// Camera sounds
//
// The capture engine (MFCaptureEngine.dll) plays a sound when a recording starts (CoreMmRes.dll resource 0xC30,
// DoStartRecord) and stops (0xC31, DoStopRecord). MediaCaptureServer::_Initialize (WINDOWS.MEDIA.DLL) creates the
// engine and initializes it with an attribute store holding MF_CAPTURE_ENGINE_CAMERA_REGIONAL_SOUND_LEVEL. With a
// custom VideoSource it sets MF_CAPTURE_ENGINE_CUSTOM_CAMERA_SOUND = 1 instead: the application plays its own
// sounds, and the engine none (CCameraSoundPlayer flag bit 0 cleared). So IMFCaptureEngine::Initialize is hooked
// (vtable patch, shared by all the engine instances) to add MF_CAPTURE_ENGINE_CUSTOM_CAMERA_SOUND = 1.
// Same technique as the shutter sound of wp81camdump.

// {efce38d3-8914-4674-a7df-ae1b3d654b8a} (same value used by WINDOWS.MEDIA.DLL for both CLSIDs)
static const GUID CLSID_MFCaptureEngineClassFactory_ =
	{ 0xefce38d3, 0x8914, 0x4674, { 0xa7, 0xdf, 0xae, 0x1b, 0x3d, 0x65, 0x4b, 0x8a } };
static const GUID CLSID_MFCaptureEngine_ =
	{ 0xefce38d3, 0x8914, 0x4674, { 0xa7, 0xdf, 0xae, 0x1b, 0x3d, 0x65, 0x4b, 0x8a } };
// IMFCaptureEngineClassFactory {8f02d140-56fc-4302-a705-3a97c78be779}
static const GUID IID_IMFCaptureEngineClassFactory_ =
	{ 0x8f02d140, 0x56fc, 0x4302, { 0xa7, 0x05, 0x3a, 0x97, 0xc7, 0x8b, 0xe7, 0x79 } };
// IMFCaptureEngine {a6bba433-176b-48b2-b375-53aa03473207}
static const GUID IID_IMFCaptureEngine_ =
	{ 0xa6bba433, 0x176b, 0x48b2, { 0xb3, 0x75, 0x53, 0xaa, 0x03, 0x47, 0x32, 0x07 } };
// MF_CAPTURE_ENGINE_CUSTOM_CAMERA_SOUND {e7e745df-6d9b-4cc3-a3b6-7dded4f61272}
static const GUID MF_CAPTURE_ENGINE_CUSTOM_CAMERA_SOUND_ =
	{ 0xe7e745df, 0x6d9b, 0x4cc3, { 0xa3, 0xb6, 0x7d, 0xde, 0xd4, 0xf6, 0x12, 0x72 } };

// IMFCaptureEngineClassFactory (not in the Windows Phone 8.1 SDK)
MIDL_INTERFACE("8f02d140-56fc-4302-a705-3a97c78be779")
IMFCaptureEngineClassFactory_ : public IUnknown
{
public:
	virtual HRESULT STDMETHODCALLTYPE CreateInstance(REFCLSID clsid, REFIID riid, LPVOID *ppvObject) = 0;
};

// IMFCaptureEngine::Initialize(IMFCaptureEngineOnEventCallback *, IMFAttributes *, IUnknown *audioSource, IUnknown *videoSource)
// is the 4th entry of the vtable (after the IUnknown methods).
#define CAPTURE_ENGINE_INITIALIZE_INDEX 3
typedef HRESULT(STDMETHODCALLTYPE *CaptureEngineInitializeFn)(IUnknown *engine, IUnknown *eventCallback,
	IMFAttributes *attributes, IUnknown *audioSource, IUnknown *videoSource);
static CaptureEngineInitializeFn realCaptureEngineInitialize = nullptr;
static IUnknown *hookedEngine = nullptr; // Kept alive: pins the DLL holding the patched vtable

static HRESULT STDMETHODCALLTYPE HookCaptureEngineInitialize(IUnknown *engine, IUnknown *eventCallback,
	IMFAttributes *attributes, IUnknown *audioSource, IUnknown *videoSource)
{
	if (attributes != nullptr)
	{
		HRESULT hr = attributes->SetUINT32(MF_CAPTURE_ENGINE_CUSTOM_CAMERA_SOUND_, TRUE);
		if (FAILED(hr)) printf("Warning: cannot disable the camera sounds 0x%08lX\n", (unsigned long)hr);
		else if (verbose) printf("IMFCaptureEngine::Initialize: MF_CAPTURE_ENGINE_CUSTOM_CAMERA_SOUND set (no sounds)\n");
	}
	else
	{
		printf("Warning: IMFCaptureEngine::Initialize without attributes, the camera sounds stay enabled\n");
	}
	return realCaptureEngineInitialize(engine, eventCallback, attributes, audioSource, videoSource);
}

// Hooks IMFCaptureEngine::Initialize, before MediaCapture creates and initializes its engine.
static HRESULT MuteCameraSounds()
{
	// CoCreateInstance fails with REGDB_E_CLASSNOTREG (no app identity): the class object is obtained directly
	// from the DLL. It's the DLL registered for the CLSID, so the module (and the vtable patched below) is the
	// one used by WINDOWS.MEDIA.DLL.
	HMODULE hModule = win32Api.LoadLibraryA(MFCAPTUREENGINE_DLL);
	if (hModule == NULL)
	{
		DWORD err = GetLastError();
		printf("LoadLibraryA(%s) failed 0x%08lX\n", MFCAPTUREENGINE_DLL, err);
		return HRESULT_FROM_WIN32(err);
	}

	typedef HRESULT(STDAPICALLTYPE *DllGetClassObjectFn)(REFCLSID, REFIID, LPVOID *);
	DllGetClassObjectFn getClassObject = (DllGetClassObjectFn)GetProcAddress(hModule, "DllGetClassObject");
	if (getClassObject == NULL)
	{
		DWORD err = GetLastError();
		printf("GetProcAddress(DllGetClassObject) in %s failed 0x%08lX\n", MFCAPTUREENGINE_DLL, err);
		return HRESULT_FROM_WIN32(err);
	}

	ComPtr<IClassFactory> classFactory;
	HRESULT hr = getClassObject(CLSID_MFCaptureEngineClassFactory_, __uuidof(IClassFactory), (void **)classFactory.GetAddressOf());
	CHECK(hr, "DllGetClassObject(MFCaptureEngineClassFactory)");

	ComPtr<IMFCaptureEngineClassFactory_> factory;
	hr = classFactory->CreateInstance(nullptr, IID_IMFCaptureEngineClassFactory_, (void **)factory.GetAddressOf());
	CHECK(hr, "IClassFactory::CreateInstance(MFCaptureEngineClassFactory)");

	ComPtr<IUnknown> engine;
	hr = factory->CreateInstance(CLSID_MFCaptureEngine_, IID_IMFCaptureEngine_, (void **)engine.GetAddressOf());
	CHECK(hr, "IMFCaptureEngineClassFactory::CreateInstance");

	void **vtable = *(void ***)engine.Get();
	void **entry = &vtable[CAPTURE_ENGINE_INITIALIZE_INDEX];
	if (*entry != (void *)&HookCaptureEngineInitialize)
	{
		DWORD oldProtect;
		if (!VirtualProtect(entry, sizeof(void *), PAGE_READWRITE, &oldProtect))
		{
			DWORD err = GetLastError();
			printf("VirtualProtect(IMFCaptureEngine vtable) failed 0x%08lX\n", err);
			return HRESULT_FROM_WIN32(err);
		}
		realCaptureEngineInitialize = (CaptureEngineInitializeFn)*entry;
		*entry = (void *)&HookCaptureEngineInitialize;
		VirtualProtect(entry, sizeof(void *), oldProtect, &oldProtect);
	}
	if (verbose) printf("IMFCaptureEngine::Initialize hooked\n");

	hookedEngine = engine.Detach();
	return S_OK;
}

// ---------------------------------------------------------------------------------------------------
// Formats

static void GetSize(WMP::IMediaEncodingProperties *props, UINT32 *width, UINT32 *height)
{
	*width = 0;
	*height = 0;
	ComPtr<WMP::IImageEncodingProperties> image;
	ComPtr<WMP::IVideoEncodingProperties> video;
	if (SUCCEEDED(props->QueryInterface(__uuidof(WMP::IImageEncodingProperties), (void **)image.GetAddressOf())))
	{
		image->get_Width(width);
		image->get_Height(height);
	}
	else if (SUCCEEDED(props->QueryInterface(__uuidof(WMP::IVideoEncodingProperties), (void **)video.GetAddressOf())))
	{
		video->get_Width(width);
		video->get_Height(height);
	}
}

static BOOL SameAspectRatio(UINT32 w1, UINT32 h1, UINT32 w2, UINT32 h2)
{
	// Tolerance of 2% (2592x1936 isn't exactly 4:3)
	UINT64 a = (UINT64)w1 * h2;
	UINT64 b = (UINT64)w2 * h1;
	UINT64 diff = a > b ? a - b : b - a;
	return diff * 50 <= (a > b ? a : b);
}

// Selects the largest resolution of a stream, or the preferred one when the camera has it. aspect (0: any): width / height to keep.
static HRESULT SelectLargestResolution(WMD::IMediaDeviceController *controller, WMC::MediaStreamType streamType,
	const char *name, UINT32 aspectWidth, UINT32 aspectHeight, UINT32 preferredWidth, UINT32 preferredHeight)
{
	char what[128];
	ComPtr<WFC::IVectorView<WMP::IMediaEncodingProperties *>> list;
	HRESULT hr = controller->GetAvailableMediaStreamProperties(streamType, &list);
	sprintf_s(what, sizeof(what), "GetAvailableMediaStreamProperties(%s)", name);
	CHECK(hr, what);

	unsigned int count = 0;
	hr = list->get_Size(&count);
	CHECK(hr, "IVectorView::get_Size");

	ComPtr<WMP::IMediaEncodingProperties> best;
	UINT64 bestPixels = 0;
	for (unsigned int i = 0; i < count; i++)
	{
		ComPtr<WMP::IMediaEncodingProperties> props;
		if (FAILED(list->GetAt(i, &props))) continue;

		UINT32 width, height;
		GetSize(props.Get(), &width, &height);
		if (verbose)
		{
			HStr subtype;
			props->get_Subtype(&subtype);
			printf("  %s format %u: %ux%u %ls\n", name, i, width, height, subtype.c_str());
		}
		if (aspectWidth != 0 && aspectHeight != 0 && !SameAspectRatio(width, height, aspectWidth, aspectHeight))
		{
			continue;
		}
		UINT64 pixels = width == preferredWidth && height == preferredHeight ? ~0ULL : (UINT64)width * height;
		if (pixels > bestPixels)
		{
			bestPixels = pixels;
			best = props;
		}
	}
	if (!best)
	{
		printf("No %s resolution available\n", name);
		return E_FAIL;
	}

	UINT32 width, height;
	GetSize(best.Get(), &width, &height);
	if (verbose) printf("%s resolution: %ux%u\n", name, width, height);

	ComPtr<WF::IAsyncAction> action;
	hr = controller->SetMediaStreamPropertiesAsync(streamType, best.Get(), &action);
	sprintf_s(what, sizeof(what), "SetMediaStreamPropertiesAsync(%s)", name);
	CHECK(hr, what);
	hr = WaitAction(action.Get(), what);
	CHECK(hr, "SetMediaStreamPropertiesAsync completion");
	return S_OK;
}

// ---------------------------------------------------------------------------------------------------
// Preview, to the preview sink of VideoSink_RT.dll: the camera streams and the 3A algorithms converge without any UI.
// Without it a picture is black on the Lumia 520. (A recording doesn't need it: the record stream drives the 3A.)

static FrameWriter previewWriter;	// set: the preview goes to it, instead of the preview sink of the phone
static HRESULT StartPreview(WMC::IMediaCapture *capture, WMD::IMediaDeviceController *controller)
{
	// The sensor keeps the field of view of the preview for the photo: a 16:9 preview gives
	// a 16:9 picture letterboxed in a 4:3 photo. So the preview uses the aspect ratio of the photo.
	ComPtr<WMP::IMediaEncodingProperties> photoProps;
	HRESULT hr = controller->GetMediaStreamProperties(WMC::MediaStreamType_Photo, &photoProps);
	CHECK(hr, "GetMediaStreamProperties(Photo)");
	UINT32 photoWidth, photoHeight;
	GetSize(photoProps.Get(), &photoWidth, &photoHeight);
	if (FAILED(SelectLargestResolution(controller, WMC::MediaStreamType_VideoPreview, "Preview",
		photoWidth, photoHeight, 0, 0)))
	{
		printf("Warning: no preview resolution with the aspect ratio of the photo (%ux%u)\n", photoWidth, photoHeight);
	}

	ComPtr<WMP::IMediaEncodingProperties> previewProps;
	hr = controller->GetMediaStreamProperties(WMC::MediaStreamType_VideoPreview, &previewProps);
	CHECK(hr, "GetMediaStreamProperties(VideoPreview)");

	ComPtr<WMP::IVideoEncodingProperties> previewVideo;
	hr = previewProps.As(&previewVideo);
	CHECK(hr, "QueryInterface(IVideoEncodingProperties)");
	ComPtr<WMP::IMediaEncodingProfile> profile;
	hr = ActivateInstance(WINDOWS_MEDIA_DLL, L"Windows.Media.MediaProperties.MediaEncodingProfile",
		__uuidof(WMP::IMediaEncodingProfile), (void **)profile.GetAddressOf());
	CHECK(hr, "Activate MediaEncodingProfile");
	hr = profile->put_Video(previewVideo.Get());
	CHECK(hr, "MediaEncodingProfile::put_Video");

	ComPtr<WM::IMediaExtension> sink;
	if (previewWriter)
	{
		FrameSinkFormat format = {};
		GetSize(previewProps.Get(), &format.width, &format.height);
		format.fpsNum = 30;
		format.fpsDen = 1;
		format.bitrate = 0;
		hr = CreateFrameSink(previewWriter, format, sink.GetAddressOf());
	}
	else hr = ActivateInstance(VIDEOSINK_RT_DLL, L"Windows.Phone.Media.Capture.MediaCapturePreviewSink",
		__uuidof(WM::IMediaExtension), (void **)sink.GetAddressOf());
	CHECK(hr, "Activate MediaCapturePreviewSink");

	ComPtr<WMC::IMediaCaptureVideoPreview> preview;
	hr = capture->QueryInterface(__uuidof(WMC::IMediaCaptureVideoPreview), (void **)preview.GetAddressOf());
	CHECK(hr, "QueryInterface(IMediaCaptureVideoPreview)");

	ComPtr<WF::IAsyncAction> action;
	hr = preview->StartPreviewToCustomSinkAsync(profile.Get(), sink.Get(), &action);
	CHECK(hr, "StartPreviewToCustomSinkAsync");
	hr = WaitAction(action.Get(), "StartPreviewToCustomSinkAsync");
	CHECK(hr, "StartPreviewToCustomSinkAsync completion");
	return S_OK;
}

static HRESULT StopPreview(WMC::IMediaCapture *capture)
{
	ComPtr<WMC::IMediaCaptureVideoPreview> preview;
	HRESULT hr = capture->QueryInterface(__uuidof(WMC::IMediaCaptureVideoPreview), (void **)preview.GetAddressOf());
	CHECK(hr, "QueryInterface(IMediaCaptureVideoPreview)");

	ComPtr<WF::IAsyncAction> action;
	hr = preview->StopPreviewAsync(&action);
	CHECK(hr, "StopPreviewAsync");
	hr = WaitAction(action.Get(), "StopPreviewAsync");
	CHECK(hr, "StopPreviewAsync completion");
	return S_OK;
}

// ---------------------------------------------------------------------------------------------------
// Session

static HRESULT OpenCamera(WMC::IMediaCapture **result, WMD::IMediaDeviceController **controllerResult)
{
	ComPtr<WMC::IMediaCapture> capture;
	HRESULT hr = ActivateInstance(WINDOWS_MEDIA_DLL, RuntimeClass_Windows_Media_Capture_MediaCapture,
		__uuidof(WMC::IMediaCapture), (void **)capture.GetAddressOf());
	CHECK(hr, "Activate MediaCapture");

	// Video only: no microphone
	ComPtr<WMC::IMediaCaptureInitializationSettings> settings;
	hr = ActivateInstance(WINDOWS_MEDIA_DLL, RuntimeClass_Windows_Media_Capture_MediaCaptureInitializationSettings,
		__uuidof(WMC::IMediaCaptureInitializationSettings), (void **)settings.GetAddressOf());
	CHECK(hr, "Activate MediaCaptureInitializationSettings");
	hr = settings->put_StreamingCaptureMode(WMC::StreamingCaptureMode_Video);
	CHECK(hr, "put_StreamingCaptureMode(Video)");

	// The camera resource is acquired here; the default video device is the back camera
	ComPtr<WF::IAsyncAction> action;
	hr = capture->InitializeWithSettingsAsync(settings.Get(), &action);
	CHECK(hr, "InitializeWithSettingsAsync");
	// Given to the caller from here: it must be closed, whatever fails next
	*result = capture.Get();
	capture.Get()->AddRef();
	hr = WaitAction(action.Get(), "InitializeWithSettingsAsync");
	CHECK(hr, "InitializeWithSettingsAsync completion");

	ComPtr<WMD::IVideoDeviceController> videoController;
	hr = capture->get_VideoDeviceController(&videoController);
	CHECK(hr, "get_VideoDeviceController");
	hr = videoController->QueryInterface(__uuidof(WMD::IMediaDeviceController), (void **)controllerResult);
	CHECK(hr, "QueryInterface(IMediaDeviceController)");
	return S_OK;
}

static void CloseCamera(WMC::IMediaCapture *capture)
{
	Beat(60000);
	ComPtr<WF::IClosable> closable;
	if (capture && SUCCEEDED(capture->QueryInterface(__uuidof(WF::IClosable), (void **)closable.GetAddressOf()))) closable->Close();
}

// A read/write stream over a new file
static HRESULT CreateFileStream(const wchar_t *path, WSS::IRandomAccessStream **stream)
{
	// CreateRandomAccessStreamOnFile only opens an existing file, and doesn't truncate it: create (or truncate) the file first.
	HANDLE hFile = CreateFile2(path, GENERIC_WRITE, 0, CREATE_ALWAYS, NULL);
	if (hFile == INVALID_HANDLE_VALUE)
	{
		DWORD err = GetLastError();
		printf("CreateFile2(%ls) failed 0x%08lX\n", path, err);
		return HRESULT_FROM_WIN32(err);
	}
	CloseHandle(hFile);

	// Resolved at runtime from SHCORE.DLL rather than through the api-ms-win-shcore-stream-winrt api set.
	HMODULE hShcore = win32Api.LoadLibraryA("C:\\Windows\\System32\\SHCORE.DLL");
	decltype(&::CreateRandomAccessStreamOnFile) create = hShcore == NULL ? nullptr :
		reinterpret_cast<decltype(&::CreateRandomAccessStreamOnFile)>(GetProcAddress(hShcore, "CreateRandomAccessStreamOnFile"));
	if (create == nullptr)
	{
		DWORD err = GetLastError();
		printf("Cannot find CreateRandomAccessStreamOnFile in SHCORE.DLL 0x%08lX\n", err);
		return HRESULT_FROM_WIN32(err);
	}
	HRESULT hr = create(path, 1 /* FileAccessMode_ReadWrite */, __uuidof(WSS::IRandomAccessStream), (void **)stream);
	CHECK(hr, "CreateRandomAccessStreamOnFile");
	return S_OK;
}

// Closes the stream, returns its size
static UINT64 CloseFileStream(WSS::IRandomAccessStream *stream)
{
	UINT64 size = 0;
	stream->get_Size(&size);
	ComPtr<WF::IClosable> closable;
	if (SUCCEEDED(stream->QueryInterface(__uuidof(WF::IClosable), (void **)closable.GetAddressOf()))) closable->Close();
	return size;
}

static HRESULT CameraInit()
{
	HRESULT hr = RoInitialize(RO_INIT_MULTITHREADED);
	CHECK(hr, "RoInitialize");
	// MediaCapture starts Media Foundation itself; this is for the event queues of the stream sink
	hr = MFStartup(MF_VERSION, MFSTARTUP_LITE);
	CHECK(hr, "MFStartup");
	if (FAILED(MuteCameraSounds())) printf("Warning: the camera sounds stay enabled\n");
	return S_OK;
}

// Photos in a loop
//
// photo [-m stream|lowlag] [-f nv12|jpeg] [-s 2592x1936] [-e <us>] [-i <iso>] [-n 10] [-gap <ms>] [-nopreview]
//       [-size 1440x1080] [-o file.nv12] [-one]    (-o: the scaled frames one after the other; -one: only the last one)
// record: photo + -encode prefix [-b 93000] [-scale 1] [-seg 60]: the scaled frames encoded, one file per segment

template <typename TResult, typename TOperation>
static HRESULT WaitOperation(TOperation *operation, const char *what, TResult **result)
{
	ComPtr<WF::IAsyncInfo> info;
	HRESULT hr = operation->QueryInterface(__uuidof(WF::IAsyncInfo), (void **)info.GetAddressOf());
	if (FAILED(hr)) return hr;
	ULONGLONG start = GetTickCount64();
	for (;;)
	{
		AsyncStatus status;
		hr = info->get_Status(&status);
		if (FAILED(hr)) return hr;
		if ((int)status == 1) return operation->GetResults(result);
		if ((int)status == 2) return E_ABORT;
		if ((int)status == 3)
		{
			HRESULT code = E_FAIL;
			info->get_ErrorCode(&code);
			return code;
		}
		if (GetTickCount64() - start > asyncTimeoutMs)
		{
			printf("%s timed out\n", what);
			info->Cancel();
			return HRESULT_FROM_WIN32(ERROR_TIMEOUT);
		}
		Sleep(2);
	}
}

static HRESULT SetExposure(WMC::IMediaCapture *capture, INT64 us, UINT32 iso)
{
	ComPtr<WMD::IVideoDeviceController> controller;
	HRESULT hr = capture->get_VideoDeviceController(&controller);
	if (FAILED(hr)) return hr;
	ComPtr<WMD::IAdvancedVideoCaptureDeviceController2> advanced;
	hr = controller.As(&advanced);
	CHECK(hr, "IAdvancedVideoCaptureDeviceController2");
	ComPtr<WF::IAsyncAction> action;
	if (us > 0)
	{
		ComPtr<WMD::IExposureControl> exposure;
		hr = advanced->get_ExposureControl(&exposure);
		CHECK(hr, "get_ExposureControl");
		WF::TimeSpan value;
		value.Duration = us * 10;
		hr = exposure->SetValueAsync(value, &action);
		if (SUCCEEDED(hr)) hr = WaitAction(action.Get(), "ExposureControl");
		CHECK(hr, "ExposureControl::SetValueAsync");
	}
	if (iso > 0)
	{
		ComPtr<WMD::IIsoSpeedControl> control;
		ComPtr<WMD::IIsoSpeedControl2> control2;
		hr = advanced->get_IsoSpeedControl(&control);
		if (SUCCEEDED(hr)) hr = control.As(&control2);
		CHECK(hr, "IIsoSpeedControl2");
		action.Reset();
		hr = control2->SetValueAsync(iso, &action);
		if (SUCCEEDED(hr)) hr = WaitAction(action.Get(), "IsoSpeedControl");
		CHECK(hr, "IsoSpeedControl::SetValueAsync");
	}
	return S_OK;
}

typedef HRESULT(WINAPI *OverStreamFn)(IStream *, int, REFIID, void **);
typedef HRESULT(WINAPI *OverRandomFn)(IUnknown *, REFIID, void **);
static OverStreamFn overStream;
static OverRandomFn overRandom;

// The whole content of a WinRT stream
static HRESULT ReadAll(IUnknown *random, std::vector<BYTE> &data)
{
	ComPtr<WSS::IRandomAccessStream> stream;
	HRESULT hr = random->QueryInterface(__uuidof(WSS::IRandomAccessStream), (void **)stream.GetAddressOf());
	CHECK(hr, "IRandomAccessStream");
	UINT64 size = 0;
	stream->get_Size(&size);
	stream->Seek(0);
	ComPtr<IStream> plain;
	hr = overRandom(stream.Get(), __uuidof(IStream), (void **)plain.GetAddressOf());
	CHECK(hr, "CreateStreamOverRandomAccessStream");
	if (data.size() != size) data.resize((size_t)size);
	ULONG total = 0;
	while (total < size)
	{
		ULONG read = 0;
		hr = plain->Read(data.data() + total, (ULONG)(size - total), &read);
		if (FAILED(hr) || !read) break;
		total += read;
	}
	return total == size ? S_OK : E_FAIL;
}

// Photo sequence: the camera takes photos by itself, as fast as it can, and gives each one to an event handler
typedef WF::ITypedEventHandler<WMC::LowLagPhotoSequenceCapture *, WMC::PhotoCapturedEventArgs *> PhotoHandler;
class SequenceHandler : public PhotoHandler
{
	LONG refs = 1;
public:
	CRITICAL_SECTION lock;
	std::vector<ComPtr<IUnknown>> frames;
	volatile LONG received = 0, dropped = 0;
	SequenceHandler() { InitializeCriticalSectionEx(&lock, 0, 0); }
	STDMETHODIMP QueryInterface(REFIID iid, void **ppv) override
	{
		if (iid == __uuidof(IUnknown) || iid == __uuidof(IAgileObject) || iid == __uuidof(PhotoHandler))
		{
			*ppv = this;
			AddRef();
			return S_OK;
		}
		*ppv = nullptr;
		return E_NOINTERFACE;
	}
	STDMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&refs); }
	STDMETHODIMP_(ULONG) Release() override { return InterlockedDecrement(&refs); }	// static
	STDMETHODIMP Invoke(WMC::ILowLagPhotoSequenceCapture *, WMC::IPhotoCapturedEventArgs *args) override
	{
		ComPtr<WMC::ICapturedFrame> frame;
		if (FAILED(args->get_Frame(&frame))) return S_OK;
		InterlockedIncrement(&received);
		EnterCriticalSection(&lock);
		if (frames.size() < 1) frames.push_back(frame);
		else InterlockedIncrement(&dropped);	// the memory is small
		LeaveCriticalSection(&lock);
		if (dropped)
		{
			ComPtr<WF::IClosable> closable;
			if (frames.empty() || frames[0].Get() != frame.Get()) if (SUCCEEDED(frame.As(&closable))) closable->Close();
		}
		return S_OK;
	}
	HRESULT Next(ComPtr<IUnknown> &frame, DWORD timeoutMs)
	{
		ULONGLONG start = GetTickCount64();
		while (GetTickCount64() - start < timeoutMs)
		{
			EnterCriticalSection(&lock);
			if (!frames.empty())
			{
				frame = frames[0];
				frames.erase(frames.begin());
			}
			LeaveCriticalSection(&lock);
			if (frame) return S_OK;
			Sleep(2);
		}
		return HRESULT_FROM_WIN32(ERROR_TIMEOUT);
	}
};
static SequenceHandler *sequenceHandler;

static HRESULT PhotoLoop(WMC::IMediaCapture *capture, WMD::IMediaDeviceController *controller, int argc, char *argv[])
{
	BOOL lowLag = strcmp(Arg(argc, argv, "-m", "lowlag"), "lowlag") == 0;
	BOOL sequence = strcmp(Arg(argc, argv, "-m", "lowlag"), "sequence") == 0;
	BOOL nv12 = strcmp(Arg(argc, argv, "-f", "nv12"), "nv12") == 0;
	UINT32 width = 2592, height = 1936, outWidth = 1440, outHeight = 1080;
	sscanf(Arg(argc, argv, "-s", "2592x1936"), "%ux%u", &width, &height);
	sscanf(Arg(argc, argv, "-size", "1440x1080"), "%ux%u", &outWidth, &outHeight);
	int count = ArgInt(argc, argv, "-n", 10), iso = ArgInt(argc, argv, "-i", 0), exposure = ArgInt(argc, argv, "-e", 0);
	int period = ArgInt(argc, argv, "-period", 0);
	const char *output = Arg(argc, argv, "-o", nullptr);
	const char *prefix = Arg(argc, argv, "-encode", nullptr);
	BOOL one = ArgFlag(argc, argv, "-one");
	double t0 = NowMs();

	HRESULT hr = SelectLargestResolution(controller, WMC::MediaStreamType_Photo, "Photo", 0, 0, width, height);
	if (FAILED(hr)) return hr;
	if (!ArgFlag(argc, argv, "-nopreview"))
	{
		hr = StartPreview(capture, controller);
		if (FAILED(hr)) return hr;
		Sleep(PREVIEW_MS);
	}
	if (exposure || iso)
	{
		hr = SetExposure(capture, exposure, iso);
		if (FAILED(hr)) return hr;
	}

	if (ArgFlag(argc, argv, "-stopview"))
	{
		Sleep(1000);
		hr = StopPreview(capture);
		if (FAILED(hr)) return hr;
	}

	ComPtr<WMP::IImageEncodingPropertiesStatics> statics;
	hr = GetFactory(WINDOWS_MEDIA_DLL, L"Windows.Media.MediaProperties.ImageEncodingProperties",
		__uuidof(WMP::IImageEncodingPropertiesStatics), (void **)statics.GetAddressOf());
	CHECK(hr, "ImageEncodingProperties statics");
	ComPtr<WMP::IImageEncodingProperties> format;
	if (nv12)
	{
		ComPtr<WMP::IImageEncodingPropertiesStatics2> statics2;
		hr = statics.As(&statics2);
		CHECK(hr, "IImageEncodingPropertiesStatics2");
		hr = statics2->CreateUncompressed(WMP::MediaPixelFormat_Nv12, &format);
	}
	else hr = statics->CreateJpeg(&format);
	CHECK(hr, "ImageEncodingProperties");
	format->put_Width(width);
	format->put_Height(height);

	ComPtr<WMC::ILowLagPhotoCapture> fast;
	if (lowLag)
	{
		ComPtr<WMC::IMediaCapture2> capture2;
		hr = capture->QueryInterface(__uuidof(WMC::IMediaCapture2), (void **)capture2.GetAddressOf());
		CHECK(hr, "IMediaCapture2");
		ComPtr<WF::IAsyncOperation<WMC::LowLagPhotoCapture *>> prepare;
		hr = capture2->PrepareLowLagPhotoCaptureAsync(format.Get(), &prepare);
		if (SUCCEEDED(hr)) hr = WaitOperation<WMC::ILowLagPhotoCapture>(prepare.Get(), "PrepareLowLagPhotoCaptureAsync", fast.GetAddressOf());
		CHECK(hr, "PrepareLowLagPhotoCaptureAsync");
	}

	ComPtr<WMC::ILowLagPhotoSequenceCapture> series;
	if (sequence)
	{
		ComPtr<WMD::IVideoDeviceController> videoController;
		ComPtr<WMD::IAdvancedVideoCaptureDeviceController2> advanced;
		ComPtr<WMD::ILowLagPhotoSequenceControl> control;
		hr = capture->get_VideoDeviceController(&videoController);
		if (SUCCEEDED(hr)) hr = videoController.As(&advanced);
		if (SUCCEEDED(hr)) hr = advanced->get_LowLagPhotoSequence(&control);
		CHECK(hr, "LowLagPhotoSequenceControl");
		boolean supported = false;
		UINT32 past = 0;
		FLOAT fastest = 0;
		control->get_Supported(&supported);
		control->get_MaxPastPhotos(&past);
		control->get_MaxPhotosPerSecond(&fastest);
		printf("Photo sequence: supported %d, max past photos %u, max %.2f photos per second\n", supported, past, fastest);
		ComPtr<WMC::IMediaCapture2> capture2;
		hr = capture->QueryInterface(__uuidof(WMC::IMediaCapture2), (void **)capture2.GetAddressOf());
		CHECK(hr, "IMediaCapture2");
		ComPtr<WF::IAsyncOperation<WMC::LowLagPhotoSequenceCapture *>> prepare;
		hr = capture2->PrepareLowLagPhotoSequenceCaptureAsync(format.Get(), &prepare);
		if (SUCCEEDED(hr)) hr = WaitOperation<WMC::ILowLagPhotoSequenceCapture>(prepare.Get(), "PrepareLowLagPhotoSequenceCaptureAsync", series.GetAddressOf());
		CHECK(hr, "PrepareLowLagPhotoSequenceCaptureAsync");
		EventRegistrationToken token;
		sequenceHandler = new SequenceHandler();
		hr = series->add_PhotoCaptured(sequenceHandler, &token);
		CHECK(hr, "add_PhotoCaptured");
		ComPtr<WF::IAsyncAction> action;
		hr = series->StartAsync(&action);
		if (SUCCEEDED(hr)) hr = WaitAction(action.Get(), "StartAsync");
		CHECK(hr, "LowLagPhotoSequenceCapture::StartAsync");
	}

	std::vector<BYTE> data, scaled(outWidth * outHeight * 3 / 2);
	FILE *file = output && !one ? fopen(output, "wb") : nullptr;
	Encoder encoder;
	std::vector<EncodedFrame> encoded;
	FILE *video = nullptr;
	int segmentFrames = ArgInt(argc, argv, "-seg", 60);
	EncoderConfig config;
	if (prefix)
	{
		UINT32 scale = ArgInt(argc, argv, "-scale", 1);
		config.width = outWidth;
		config.height = outHeight;
		config.bitrate = ArgInt(argc, argv, "-b", 93000) * scale;
		config.fpsNum = scale;
		config.gop = segmentFrames;
		config.rateControl = ArgInt(argc, argv, "-rc", -1);
		config.qp = ArgInt(argc, argv, "-qp", -1);
		hr = encoder.Open(config);
		if (FAILED(hr)) return hr;
	}
	DWORD memory, handles, firstMemory = 0;
	printf("Ready after %.0f ms\n", NowMs() - t0);
	double start = NowMs(), captureTotal = 0, worst = 0;
	DWORD bytes = 0;
	int segmentBytes = 0, failures = 0;
	for (int i = 0; i < count && !stopRequested; i++)
	{
		Beat(60000);
		double t = NowMs();
		ComPtr<IUnknown> source;
		if (sequence) hr = sequenceHandler->Next(source, 10000);
		else if (lowLag)
		{
			ComPtr<WF::IAsyncOperation<WMC::CapturedPhoto *>> operation;
			ComPtr<WMC::ICapturedPhoto> photo;
			ComPtr<WMC::ICapturedFrame> frame;
			hr = fast->CaptureAsync(&operation);
			if (SUCCEEDED(hr)) hr = WaitOperation<WMC::ICapturedPhoto>(operation.Get(), "CaptureAsync", photo.GetAddressOf());
			if (SUCCEEDED(hr)) hr = photo->get_Frame(&frame);
			if (SUCCEEDED(hr)) hr = frame.As(&source);
		}
		else
		{
			ComPtr<IStream> memoryStream;
			ComPtr<WSS::IRandomAccessStream> random;
			hr = CreateStreamOnHGlobal(NULL, TRUE, &memoryStream);
			if (SUCCEEDED(hr)) hr = overStream(memoryStream.Get(), 0, __uuidof(WSS::IRandomAccessStream), (void **)random.GetAddressOf());
			ComPtr<WF::IAsyncAction> action;
			if (SUCCEEDED(hr)) hr = capture->CapturePhotoToStreamAsync(format.Get(), random.Get(), &action);
			if (SUCCEEDED(hr)) hr = WaitAction(action.Get(), "CapturePhotoToStreamAsync");
			if (SUCCEEDED(hr)) hr = random.As(&source);
		}
		if (FAILED(hr))
		{
			printf("photo %d failed 0x%08lX after %.0f ms\n", i, (unsigned long)hr, NowMs() - t);
			if (++failures >= 3) break;
			continue;
		}
		double captured = NowMs();
		hr = ReadAll(source.Get(), data);
		if (FAILED(hr)) return hr;
		ComPtr<WF::IClosable> closable;
		if (SUCCEEDED(source.As(&closable))) closable->Close();
		source.Reset();
		double read = NowMs(), scaleMs = 0, encodeMs = 0;
		int luma = -1;
		if (nv12 && data.size() == (size_t)width * height * 3 / 2)
		{
			ScaleNv12(data.data(), width, height, scaled.data(), outWidth, outHeight);
			luma = MeanLuma(scaled.data(), outWidth, outHeight);
			scaleMs = NowMs() - read;
			if (file) fwrite(scaled.data(), 1, scaled.size(), file);
			if (prefix)
			{
				BOOL first = i % segmentFrames == 0;
				if (first)
				{
					if (video) { fclose(video); printf("segment %d: %d bytes\n", i / segmentFrames - 1, segmentBytes); }
					char path[MAX_PATH];
					sprintf_s(path, sizeof(path), "%s-%03d.h264", prefix, i / segmentFrames);
					video = fopen(path, "wb");
					if (video) fwrite(encoder.Header().data(), 1, encoder.Header().size(), video);
					segmentBytes = 0;
					if (ArgInt(argc, argv, "-budget", 0)) encoder.StartSegment(ArgInt(argc, argv, "-budget", 0), segmentFrames);
				}
				double e = NowMs();
				hr = encoder.Encode(scaled.data(), (LONGLONG)i * 10000000 / config.fpsNum, 10000000 / config.fpsNum, first, encoded, 500);
				if (FAILED(hr)) return hr;
				encodeMs = NowMs() - e;
				for (EncodedFrame &f : encoded)
				{
					if (video) fwrite(f.data.data(), 1, f.data.size(), video);
					segmentBytes += (int)f.data.size();
				}
				encoded.clear();
			}
		}
		bytes = (DWORD)data.size();
		captureTotal += captured - t;
		if (captured - t > worst) worst = captured - t;
		GetMemory(&memory, &handles);
		if (i == 1) firstMemory = memory;
		if (count <= 20 || i % 20 == 0 || verbose)
		{
			printf("photo %d: t=%.0f, capture %.0f ms, read %.0f, scale %.0f, encode %.0f, %lu bytes, luma %d, %lu KB, %lu handles\n", i,
				t - start, captured - t, read - captured, scaleMs, encodeMs, bytes, luma, memory, handles);
		}
		ReleaseSamples();
		if (ArgFlag(argc, argv, "-trace")) PrintBufferCalls();
		double next = start + (double)(i + 1) * period;
		while (period && NowMs() < next && !stopRequested) Sleep(2);
	}
	double elapsed = NowMs() - start;
	printf("%d photos in %.0f ms: %.0f ms each (capture mean %.0f, worst %.0f), memory +%ld KB since the second one, %d failures\n", count, elapsed,
		elapsed / count, captureTotal / count, worst, (long)memory - (long)firstMemory, failures);
	printf("still filter: %ld pictures, %.0f ms each, %ld flushes, %ld samples forgotten\n", stillPictures,
		stillPictures ? stillFilterMs / stillPictures : 0, stillFlushes, stillForgotten);
	if (video) fclose(video);
	if (file) fclose(file);
	if (output && one && (file = fopen(output, "wb")) != nullptr)
	{
		if (nv12) fwrite(scaled.data(), 1, scaled.size(), file);
		else fwrite(data.data(), 1, data.size(), file);
		fclose(file);
	}
	if (fast)
	{
		ComPtr<WF::IAsyncAction> action;
		if (SUCCEEDED(fast->FinishAsync(&action))) WaitAction(action.Get(), "FinishAsync");
	}
	if (series)
	{
		printf("sequence: %ld photos received, %ld dropped\n", sequenceHandler->received, sequenceHandler->dropped);
		ComPtr<WF::IAsyncAction> action;
		if (SUCCEEDED(series->StopAsync(&action))) WaitAction(action.Get(), "StopAsync");
		action.Reset();
		if (SUCCEEDED(series->FinishAsync(&action))) WaitAction(action.Get(), "FinishAsync");
	}
	encoder.Close();
	StopPreview(capture);
	return S_OK;
}

HRESULT ProbePhoto(int argc, char *argv[])
{
	HRESULT hr = CameraInit();
	if (FAILED(hr)) return hr;
	HMODULE shcore = win32Api.LoadLibraryA("C:\\Windows\\System32\\SHCORE.DLL");
	overStream = (OverStreamFn)GetProcAddress(shcore, "CreateRandomAccessStreamOverStream");
	overRandom = (OverRandomFn)GetProcAddress(shcore, "CreateStreamOverRandomAccessStream");
	if (!overStream || !overRandom) return E_NOINTERFACE;
	if (ArgFlag(argc, argv, "-trace")) TraceBuffers();
	if (!ArgFlag(argc, argv, "-nohook"))
	{
		hr = HookStillFilter(ArgFlag(argc, argv, "-filters"), !ArgFlag(argc, argv, "-leak"));
		printf("Still filter hook: 0x%08lX\n", (unsigned long)hr);
	}
	ComPtr<WMC::IMediaCapture> capture;
	ComPtr<WMD::IMediaDeviceController> controller;
	hr = OpenCamera(&capture, &controller);
	if (SUCCEEDED(hr)) hr = PhotoLoop(capture.Get(), controller.Get(), argc, argv);
	controller.Reset();
	CloseCamera(capture.Get());
	return hr;
}

// ---------------------------------------------------------------------------------------------------
// preview [-e <us>] [-i <iso>] [-t <seconds>] [-o frame.nv12]: the frames of the 4:3 preview (1024x768), without any photo

static CRITICAL_SECTION previewLock;
static std::vector<BYTE> previewFrame;
static double previewLast, previewLongest;
static LONG previewCount;
static std::vector<UINT16> previewSum;	// -encode: all the frames since the last one encoded (at most 256)
static int previewSummed = 0;
static BOOL previewAdd = FALSE;

static BOOL OnPreviewFrame(const BYTE *data, DWORD size, LONGLONG, BOOL)
{
	EnterCriticalSection(&previewLock);
	double now = NowMs();
	if (previewLast && now - previewLast > previewLongest) previewLongest = now - previewLast;
	previewLast = now;
	previewCount++;
	if (previewAdd && previewSummed < 256)
	{
		if (previewSum.size() != size) previewSum.assign(size, 0);
		UINT16 *sum = previewSum.data();
		if (previewSummed == 0) for (DWORD i = 0; i < size; i++) sum[i] = data[i];
		else for (DWORD i = 0; i < size; i++) sum[i] = (UINT16)(sum[i] + data[i]);
		previewSummed++;
	}
	else if (!previewAdd) previewFrame.assign(data, data + size);
	LeaveCriticalSection(&previewLock);
	return TRUE;
}

// The mean of all the frames received in each period, encoded
static HRESULT PreviewRecord(int argc, char *argv[])
{
	const char *prefix = Arg(argc, argv, "-encode", "");
	int period = ArgInt(argc, argv, "-period", 1000), segments = ArgInt(argc, argv, "-segments", 2), scale = ArgInt(argc, argv, "-scale", 30);
	int frames = 60000 / period;
	EncoderConfig config;
	config.width = 1024;
	config.height = 768;
	config.bitrate = ArgInt(argc, argv, "-b", 93000) / 1000 * period * scale;	// per frame, as many bits as 93 kbit/s gives
	config.fpsNum = scale;
	config.gop = frames;
	config.rateControl = ArgInt(argc, argv, "-rc", 0);
	Encoder encoder;
	HRESULT hr = encoder.Open(config);
	if (FAILED(hr)) return hr;
	std::vector<BYTE> mean(1024 * 768 * 3 / 2);
	std::vector<EncodedFrame> encoded;
	LONGLONG time = 0;
	previewAdd = TRUE;
	double start = NowMs();
	for (int s = 0, n = 0; s < segments && !stopRequested; s++)
	{
		char path[MAX_PATH];
		sprintf_s(path, sizeof(path), "%s-%03d.h264", prefix, s);
		FILE *file = fopen(path, "wb");
		if (!file) return E_FAIL;
		fwrite(encoder.Header().data(), 1, encoder.Header().size(), file);
		if (ArgInt(argc, argv, "-budget", 0)) encoder.StartSegment(ArgInt(argc, argv, "-budget", 0), frames);
		DWORD total = 0;
		int out = 0, least = 999, most = 0;
		double encodeMs = 0;
		for (int f = 0; f < frames && !stopRequested; f++, n++, time += 10000000 / scale)
		{
			Beat(60000);
			while (NowMs() < start + (double)(n + 1) * period) Sleep(2);
			EnterCriticalSection(&previewLock);
			int count = previewSummed;
			if (count && previewSum.size() == mean.size())
			{
				UINT32 scaleFactor = 65536 / count;
				for (size_t i = 0; i < mean.size(); i++) mean[i] = (BYTE)((previewSum[i] * scaleFactor + 32768) >> 16);
			}
			previewSummed = 0;
			LeaveCriticalSection(&previewLock);
			if (count < least) least = count;
			if (count > most) most = count;
			double t = NowMs();
			hr = encoder.Encode(mean.data(), time, 10000000 / scale, f == 0, encoded, 500);
			encodeMs += NowMs() - t;
			if (FAILED(hr)) return hr;
			for (EncodedFrame &e : encoded) { fwrite(e.data.data(), 1, e.data.size(), file); total += (DWORD)e.data.size(); out++; }
			encoded.clear();
		}
		fclose(file);
		DWORD memory, handles;
		GetMemory(&memory, &handles);
		printf("segment %d: %d frames, %lu bytes, %d to %d camera frames in each, encode %.0f ms, %lu KB, %lu handles\n", s, out, total, least, most,
			encodeMs / frames, memory, handles);
	}
	previewAdd = FALSE;
	encoder.Close();
	return S_OK;
}

static HRESULT PreviewLoop(WMC::IMediaCapture *capture, WMD::IMediaDeviceController *controller, int argc, char *argv[])
{
	HRESULT hr = SelectLargestResolution(controller, WMC::MediaStreamType_Photo, "Photo", 0, 0, 2048, 1536);
	if (SUCCEEDED(hr)) hr = StartPreview(capture, controller);
	if (FAILED(hr)) return hr;
	Sleep(PREVIEW_MS);
	int us = ArgInt(argc, argv, "-e", 0), iso = ArgInt(argc, argv, "-i", 0), seconds = ArgInt(argc, argv, "-t", 8);
	if (us || iso) SetExposure(capture, us, iso);
	if (Arg(argc, argv, "-encode", nullptr))
	{
		hr = PreviewRecord(argc, argv);
		StopPreview(capture);
		return hr;
	}
	for (int i = 0; i < seconds && !stopRequested; i++)
	{
		Beat(60000);
		LONG before = previewCount;
		previewLongest = 0;
		Sleep(1000);
		EnterCriticalSection(&previewLock);
		DWORD memory, handles;
		GetMemory(&memory, &handles);
		printf("second %d: %ld frames, longest interval %.0f ms, %u bytes, luma %d, %lu KB\n", i, previewCount - before, previewLongest, (unsigned)previewFrame.size(),
			previewFrame.size() >= 1024 * 768 ? MeanLuma(previewFrame.data(), 1024, 768) : -1, memory);
		LeaveCriticalSection(&previewLock);
	}
	const char *output = Arg(argc, argv, "-o", nullptr);
	FILE *file = output ? fopen(output, "wb") : nullptr;
	if (file) { fwrite(previewFrame.data(), 1, previewFrame.size(), file); fclose(file); }
	return StopPreview(capture);
}

HRESULT ProbePreview(int argc, char *argv[])
{
	InitializeCriticalSectionEx(&previewLock, 0, 0);
	previewWriter = OnPreviewFrame;
	HRESULT hr = CameraInit();
	if (FAILED(hr)) return hr;
	ComPtr<WMC::IMediaCapture> capture;
	ComPtr<WMD::IMediaDeviceController> controller;
	hr = OpenCamera(&capture, &controller);
	if (SUCCEEDED(hr)) hr = PreviewLoop(capture.Get(), controller.Get(), argc, argv);
	controller.Reset();
	CloseCamera(capture.Get());
	return hr;
}
