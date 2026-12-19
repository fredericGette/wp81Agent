// The camera: one MediaCapture session per picture, recording or stream. Merged from wp81camdump (pictures) and wp81vidcam
// (H.264 recordings, port stream); their READMEs and comments explain the findings behind this code.
//
// The WinRT MediaCapture API is used without app identity: the activation factories are obtained directly from the DLLs
// implementing the runtime classes (DllGetActivationFactory).

#include "stdafx.h"
#include "Camera.h"
#include "H264Sink.h"
#include "TcpServer.h"
#include "TsMuxer.h"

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
	hr = ActivateInstance(VIDEOSINK_RT_DLL, L"Windows.Phone.Media.Capture.MediaCapturePreviewSink",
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

HRESULT CameraInit()
{
	HRESULT hr = RoInitialize(RO_INIT_MULTITHREADED);
	CHECK(hr, "RoInitialize");
	// MediaCapture starts Media Foundation itself; this is for the event queues of the stream sink
	hr = MFStartup(MF_VERSION, MFSTARTUP_LITE);
	CHECK(hr, "MFStartup");
	if (FAILED(MuteCameraSounds())) printf("Warning: the camera sounds stay enabled\n");
	return S_OK;
}

// ---------------------------------------------------------------------------------------------------
// Picture

static HRESULT CapturePhoto(WMC::IMediaCapture *capture, WMD::IMediaDeviceController *controller, const wchar_t *path)
{
	// Not fatal: the default resolution is used if it fails
	SelectLargestResolution(controller, WMC::MediaStreamType_Photo, "Photo", 0, 0, 0, 0);
	HRESULT hr = StartPreview(capture, controller);
	if (FAILED(hr)) return hr;
	Sleep(PREVIEW_MS);

	ComPtr<WMP::IImageEncodingPropertiesStatics> imageStatics;
	hr = GetFactory(WINDOWS_MEDIA_DLL, L"Windows.Media.MediaProperties.ImageEncodingProperties",
		__uuidof(WMP::IImageEncodingPropertiesStatics), (void **)imageStatics.GetAddressOf());
	CHECK(hr, "Get ImageEncodingProperties statics");
	ComPtr<WMP::IImageEncodingProperties> jpeg;
	hr = imageStatics->CreateJpeg(&jpeg);
	CHECK(hr, "ImageEncodingProperties::CreateJpeg");

	ComPtr<WSS::IRandomAccessStream> stream;
	hr = CreateFileStream(path, &stream);
	if (FAILED(hr)) return hr;
	ComPtr<WF::IAsyncAction> action;
	hr = capture->CapturePhotoToStreamAsync(jpeg.Get(), stream.Get(), &action);
	if (SUCCEEDED(hr)) hr = WaitAction(action.Get(), "CapturePhotoToStreamAsync");
	UINT64 size = CloseFileStream(stream.Get());
	CHECK(hr, "CapturePhotoToStreamAsync");
	if (size == 0)
	{
		printf("The picture is empty\n");
		return E_FAIL;
	}

	UINT32 width = 0, height = 0;
	ComPtr<WMP::IMediaEncodingProperties> photoProps;
	if (SUCCEEDED(controller->GetMediaStreamProperties(WMC::MediaStreamType_Photo, &photoProps))) GetSize(photoProps.Get(), &width, &height);
	AddExifToJpeg(path, size, width, height, 0, TRUE, 0, TRUE);
	StopPreview(capture);
	return S_OK;
}

HRESULT CameraPhoto(const wchar_t *path)
{
	ComPtr<WMC::IMediaCapture> capture;
	ComPtr<WMD::IMediaDeviceController> controller;
	HRESULT hr = OpenCamera(&capture, &controller);
	if (SUCCEEDED(hr)) hr = CapturePhoto(capture.Get(), controller.Get(), path);
	controller.Reset();
	CloseCamera(capture.Get());
	return hr;
}

// ---------------------------------------------------------------------------------------------------
// Video

// MP4 profile: H.264 video of the size and frame rate of the selected camera format, no audio
static HRESULT CreateProfile(WMD::IMediaDeviceController *controller, WMP::IMediaEncodingProfile **result, H264SinkFormat *format)
{
	HRESULT hr = SelectLargestResolution(controller, WMC::MediaStreamType_VideoRecord, "Video", 0, 0, VIDEO_WIDTH, VIDEO_HEIGHT);
	if (FAILED(hr)) return hr;
	ComPtr<WMP::IMediaEncodingProperties> cameraProps;
	hr = controller->GetMediaStreamProperties(WMC::MediaStreamType_VideoRecord, &cameraProps);
	CHECK(hr, "GetMediaStreamProperties(VideoRecord)");
	GetSize(cameraProps.Get(), &format->width, &format->height);
	format->fpsNum = 30;
	format->fpsDen = 1;
	ComPtr<WMP::IVideoEncodingProperties> cameraVideo;
	ComPtr<WMP::IMediaRatio> rate;
	UINT32 num = 0, den = 0;
	if (SUCCEEDED(cameraProps.As(&cameraVideo)) && SUCCEEDED(cameraVideo->get_FrameRate(&rate)) && rate &&
		SUCCEEDED(rate->get_Numerator(&num)) && SUCCEEDED(rate->get_Denominator(&den)) && num && den)
	{
		format->fpsNum = num;
		format->fpsDen = den;
	}
	// About 0.1 bit per pixel: 720p30 -> 2.8 Mbit/s
	UINT32 fps = (format->fpsNum + format->fpsDen / 2) / format->fpsDen;
	format->bitrate = (UINT32)((UINT64)format->width * format->height * fps / 10);

	// Not VideoEncodingQuality_Auto: it ignores the bitrate when recording to a file (~9.5 Mbit/s for 720p on the Lumia 520).
	ComPtr<WMP::IMediaEncodingProfileStatics> statics;
	hr = GetFactory(WINDOWS_MEDIA_DLL, L"Windows.Media.MediaProperties.MediaEncodingProfile",
		__uuidof(WMP::IMediaEncodingProfileStatics), (void **)statics.GetAddressOf());
	CHECK(hr, "Get MediaEncodingProfile statics");
	ComPtr<WMP::IMediaEncodingProfile> profile;
	hr = statics->CreateMp4(WMP::VideoEncodingQuality_HD720p, &profile);
	CHECK(hr, "MediaEncodingProfile::CreateMp4");
	hr = profile->put_Audio(nullptr);
	CHECK(hr, "MediaEncodingProfile::put_Audio(null)");
	ComPtr<WMP::IVideoEncodingProperties> props;
	hr = profile->get_Video(&props);
	CHECK(hr, "MediaEncodingProfile::get_Video");
	props->put_Width(format->width);
	props->put_Height(format->height);
	rate.Reset();
	if (SUCCEEDED(props->get_FrameRate(&rate)) && rate)
	{
		rate->put_Numerator(format->fpsNum);
		rate->put_Denominator(format->fpsDen);
	}
	hr = props->put_Bitrate(format->bitrate);
	CHECK(hr, "VideoEncodingProperties::put_Bitrate");
	*result = profile.Detach();
	return S_OK;
}

static HRESULT StopRecord(WMC::IMediaCapture *capture)
{
	ComPtr<WF::IAsyncAction> action;
	HRESULT hr = capture->StopRecordAsync(&action);
	CHECK(hr, "StopRecordAsync");
	hr = WaitAction(action.Get(), "StopRecordAsync");
	CHECK(hr, "StopRecordAsync completion");
	return S_OK;
}

static HRESULT RecordToFile(WMC::IMediaCapture *capture, WMD::IMediaDeviceController *controller, const wchar_t *path, DWORD durationMs)
{
	ComPtr<WMP::IMediaEncodingProfile> profile;
	H264SinkFormat format = {};
	HRESULT hr = CreateProfile(controller, &profile, &format);
	if (FAILED(hr)) return hr;
	// Read/write: the MP4 sink goes back to the start of the file at the end
	ComPtr<WSS::IRandomAccessStream> stream;
	hr = CreateFileStream(path, &stream);
	if (FAILED(hr)) return hr;

	ComPtr<WF::IAsyncAction> action;
	hr = capture->StartRecordToStreamAsync(profile.Get(), stream.Get(), &action);
	if (SUCCEEDED(hr)) hr = WaitAction(action.Get(), "StartRecordToStreamAsync");
	if (SUCCEEDED(hr))
	{
		ULONGLONG start = GetTickCount64();
		while (!stopRequested && GetTickCount64() - start < durationMs)
		{
			Beat(60000);
			Sleep(100);
		}
		hr = StopRecord(capture);
	}
	UINT64 size = CloseFileStream(stream.Get());
	CHECK(hr, "StartRecordToStreamAsync");
	if (size == 0)
	{
		printf("The recording is empty\n");
		return E_FAIL;
	}
	return S_OK;
}

HRESULT CameraRecord(const wchar_t *path, DWORD durationMs)
{
	ComPtr<WMC::IMediaCapture> capture;
	ComPtr<WMD::IMediaDeviceController> controller;
	HRESULT hr = OpenCamera(&capture, &controller);
	if (SUCCEEDED(hr)) hr = RecordToFile(capture.Get(), controller.Get(), path, durationMs);
	controller.Reset();
	CloseCamera(capture.Get());
	return hr;
}

// ---------------------------------------------------------------------------------------------------
// Stream to the network client

// One access unit: in MPEG-TS for an HTTP client (timestamps: the player follows the clock of the phone), in Annex-B for a
// raw client, with its access unit delimiter (AUD) moved after it: a parser finds the end of a frame at the start of the next
// access unit, so the delimiter sent at once ends the frame without waiting 1/30 s for the next one.
static BOOL SendToClient(const BYTE *data, DWORD size, LONGLONG time100ns, BOOL keyFrame)
{
	if (!TcpServer::IsHttp())
	{
		// Leading AUD (00 00 00 01 09 xx, or 00 00 01 09 xx) of the encoder: removed
		DWORD skip = 0;
		if (size >= 6 && data[0] == 0 && data[1] == 0 && data[2] == 0 && data[3] == 1 && (data[4] & 0x1F) == 9) skip = 6;
		else if (size >= 5 && data[0] == 0 && data[1] == 0 && data[2] == 1 && (data[3] & 0x1F) == 9) skip = 5;
		// AUD of the next frame, primary_pic_type 7 (any slice type)
		static const BYTE aud[6] = { 0, 0, 0, 1, 0x09, 0xF0 };
		return TcpServer::Send(data + skip, size - skip) && TcpServer::Send(aud, sizeof(aud));
	}
	const BYTE *packets;
	DWORD packetsSize;
	TsMuxer::MuxFrame(data, size, time100ns, keyFrame, &packets, &packetsSize);
	return TcpServer::Send(packets, packetsSize);
}

static HRESULT StreamToClient(WMC::IMediaCapture *capture, WMD::IMediaDeviceController *controller)
{
	ComPtr<WMP::IMediaEncodingProfile> profile;
	H264SinkFormat format = {};
	HRESULT hr = CreateProfile(controller, &profile, &format);
	if (FAILED(hr)) return hr;
	ComPtr<WM::IMediaExtension> sink;
	TsMuxer::Reset();
	hr = CreateH264Sink(SendToClient, format, sink.GetAddressOf());
	CHECK(hr, "Create H264Sink");

	ComPtr<WF::IAsyncAction> action;
	hr = capture->StartRecordToCustomSinkAsync(profile.Get(), sink.Get(), &action);
	if (SUCCEEDED(hr)) hr = WaitAction(action.Get(), "StartRecordToCustomSinkAsync");
	CHECK(hr, "StartRecordToCustomSinkAsync");

	LONG frames = 0;
	ULONGLONG lastFrame = GetTickCount64();
	while (!stopRequested && !TcpServer::ClientGone())
	{
		Beat(60000);
		Sleep(100);
		if (h264SinkStats.frames != frames)
		{
			frames = h264SinkStats.frames;
			lastFrame = GetTickCount64();
		}
		else if (GetTickCount64() - lastFrame > NO_FRAME_MS)
		{
			printf("No frame for %lu ms\n", NO_FRAME_MS);
			hr = HRESULT_FROM_WIN32(ERROR_TIMEOUT);
			break;
		}
	}
	HRESULT stopHr = StopRecord(capture);
	return FAILED(hr) ? hr : stopHr;
}

HRESULT CameraStream()
{
	ComPtr<WMC::IMediaCapture> capture;
	ComPtr<WMD::IMediaDeviceController> controller;
	HRESULT hr = OpenCamera(&capture, &controller);
	if (SUCCEEDED(hr)) hr = StreamToClient(capture.Get(), controller.Get());
	controller.Reset();
	CloseCamera(capture.Get());
	return hr;
}
