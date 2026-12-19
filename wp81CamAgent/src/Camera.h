#pragma once

// One MediaCapture session per call, and one per process: without app identity a session leaks ~10 MB and ~100 handles (Lumia
// 520), so each one runs in a worker process (main.cpp). On error, the last line printed is the reason.
HRESULT CameraInit();
// JPEG at the largest resolution
HRESULT CameraPhoto(const wchar_t *path);
// MP4, H.264, 720p, no sound. Ends earlier (the file stays valid) when a stop is requested.
HRESULT CameraRecord(const wchar_t *path, DWORD durationMs);
// To the client of TcpServer, until it leaves or a stop is requested
HRESULT CameraStream();

// Exif.cpp. exposure100ns and iso: 0 if unknown. Returns the new size of the file, 0 on failure.
UINT64 AddExifToJpeg(const wchar_t *path, UINT64 fileSize, UINT32 width, UINT32 height, INT64 exposure100ns, BOOL exposureAuto,
	UINT32 iso, BOOL isoAuto);

// Thumbnail.cpp. JPEG of at most 320x240, of a picture or of a recording (its second keyframe: the first frame is black). Not with CameraInit.
HRESULT CreateThumbnail(const wchar_t *path, BOOL video, const wchar_t *thumbPath);

// Thumbnail.cpp. The same, of a frame in memory. COM must be initialized.
HRESULT SaveNv12Thumbnail(const BYTE *nv12, int width, int height, const wchar_t *thumbPath);

// main.cpp: private memory of this process, 0 if unknown
unsigned long PrivateKb();

// main.cpp: the watchdog ends the process if the main thread doesn't call this again within that time (camera driver stuck).
void Beat(DWORD ms);
