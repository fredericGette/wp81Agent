// Raw frames -> NV12 -> hardware encoder -> MP4 segments cut at each minute of the clock.

#include "stdafx.h"
#include <vector>
#include "Camera.h"
#include "RawCapture.h"
#include "Develop.h"
#include "Exposure.h"
#include "Encoder.h"
#include "Mp4Writer.h"
#include "Recorder.h"

static const DWORD MAX_BYTES = 697500;		// 93 kbit/s during a minute
static const double TARGET_BYTES = 655000;	// asked; the encoder goes up to 5 % above
static const int TOLD_FPS = 30;			// told 1 fps, its rate control skips frames. Told 30 with 30 times the bit rate: same bits per frame
static const unsigned long MAX_GROWTH_KB = 49152;	// of the private memory (~98 MB) since the first segment
static const double MIN_SEGMENT_MS = 10000;	// the first one isn't cut shorter than this

int recordStage = 0;
BOOL recordQuiet = FALSE;
static Encoder encoder;
static Mp4Writer writer;
static double perFrame;			// bytes asked for each frame
static double segmentStart, segmentEnd;	// NowMs()
static wchar_t segmentDay[MAX_PATH], segmentPath[MAX_PATH];
static wchar_t segmentQuarter[16];	// "YYYYMMDD-HHQ"
static wchar_t thumbPath[MAX_PATH];	// thumbnail made for this segment, empty if none
static wchar_t lastQuarter[16], quarterPath[MAX_PATH];	// of the last thumbnail, kept in a file: one per quarter of an hour, also after a new start

static HRESULT OpenEncoder(double bytes)
{
	EncoderConfig config;
	config.width = VIDEO_WIDTH;
	config.height = VIDEO_HEIGHT;
	config.fpsNum = TOLD_FPS;
	config.bitrate = (UINT32)(bytes * 8 * TOLD_FPS);
	config.gop = 1000;		// keyframes only when asked
	config.rateControl = 1;	// PeakVBR. CBR skips frames: up to half of them when the picture is noisy
	perFrame = bytes;
	return encoder.Open(config);
}

static void AskPerFrame(double bytes, BOOL always = FALSE)
{
	if (bytes < 1000) bytes = 1000;
	if (!always && perFrame && fabs(bytes / perFrame - 1) < 0.03) return;	// each change disturbs the rate control
	perFrame = bytes;
	encoder.SetBitrate((UINT32)(bytes * 8 * TOLD_FPS));
}

// The names are in local time, the durations follow NowMs(): a change of the clock doesn't disturb the segments
static HRESULT StartSegment(const wchar_t *dir, double now)
{
	SYSTEMTIME t;
	GetLocalTime(&t);
	double toNextMinute = 60000 - (t.wSecond * 1000.0 + t.wMilliseconds);
	segmentStart = now;
	segmentEnd = now + (toNextMinute < MIN_SEGMENT_MS ? toNextMinute + 60000 : toNextMinute);
	swprintf_s(segmentDay, MAX_PATH, L"%s\\%04u%02u%02u", dir, t.wYear, t.wMonth, t.wDay);
	if (!CreateDirectoryW(segmentDay, NULL) && GetLastError() != ERROR_ALREADY_EXISTS) return HRESULT_FROM_WIN32(GetLastError());
	swprintf_s(segmentQuarter, ARRAYSIZE(segmentQuarter), L"%04u%02u%02u-%02u%u", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute / 15);
	thumbPath[0] = 0;
	swprintf_s(segmentPath, MAX_PATH, L"%s\\%04u%02u%02u-%02u%02u%02u.mp4", segmentDay, t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
	writer.Start(VIDEO_WIDTH, VIDEO_HEIGHT, encoder.Header());
	return S_OK;
}

// It waits as <name>.jpg.tmp2 until its segment is saved
static void MakeThumbnail(const BYTE *nv12)
{
	if (wcscmp(segmentQuarter, lastQuarter) == 0) return;
	swprintf_s(thumbPath, MAX_PATH, L"%.*s.jpg", (int)wcslen(segmentPath) - 4, segmentPath);
	wchar_t waiting[MAX_PATH];
	swprintf_s(waiting, MAX_PATH, L"%s.tmp2", thumbPath);
	HRESULT hr = SaveNv12Thumbnail(nv12, VIDEO_WIDTH, VIDEO_HEIGHT, waiting);
	if (SUCCEEDED(hr)) return;
	printf("Warning: no thumbnail 0x%08lX\n", (unsigned long)hr);
	thumbPath[0] = 0;
}

static void ReadLastQuarter(const wchar_t *dir)
{
	swprintf_s(quarterPath, MAX_PATH, L"%s\\last-thumbnail", dir);
	HANDLE file = CreateFile2(quarterPath, GENERIC_READ, FILE_SHARE_READ, OPEN_EXISTING, nullptr);
	if (file == INVALID_HANDLE_VALUE) return;
	DWORD read = 0;
	if (!ReadFile(file, lastQuarter, sizeof(lastQuarter) - sizeof(wchar_t), &read, NULL)) read = 0;
	lastQuarter[read / sizeof(wchar_t)] = 0;
	CloseHandle(file);
}

// The segment first: its thumbnail never exists without it
static HRESULT SaveSegment(double end)
{
	CreateDirectoryW(segmentDay, NULL);	// wp81Agent removes the empty ones
	HRESULT hr = writer.Save(segmentPath, end);
	if (FAILED(hr)) { printf("Cannot write %ls 0x%08lX\n", segmentPath, (unsigned long)hr); return hr; }
	if (!thumbPath[0]) return S_OK;
	wchar_t waiting[MAX_PATH];
	swprintf_s(waiting, MAX_PATH, L"%s.tmp2", thumbPath);
	if (!MoveFileExW(waiting, thumbPath, MOVEFILE_REPLACE_EXISTING)) { printf("Warning: no thumbnail, error %lu\n", GetLastError()); return S_OK; }
	wcscpy_s(lastQuarter, ARRAYSIZE(lastQuarter), segmentQuarter);
	HANDLE file = CreateFile2(quarterPath, GENERIC_WRITE, 0, CREATE_ALWAYS, nullptr);
	if (file == INVALID_HANDLE_VALUE) return S_OK;
	DWORD written;
	WriteFile(file, lastQuarter, (DWORD)(wcslen(lastQuarter) * sizeof(wchar_t)), &written, NULL);
	CloseHandle(file);
	return S_OK;
}

HRESULT RecordSegments(const wchar_t *dir, DWORD seconds, int fixedUs, int fixedIso, void (*onFile)(const wchar_t *path, int us, int iso))
{
	CreateDirectoryW(dir, NULL);
	ReadLastQuarter(dir);
	DevelopInit();
	Exposure exposure;
	if (fixedUs) exposure.Set(fixedUs, fixedIso);
	// Between a lamp and daylight; then the mean of what the frames say, changed only between two segments
	WhiteBalance balance = { 1.3, 1.8 };
	double redSum = 0, blueSum = 0;
	int balanceFrames = 0;
	BOOL balanced = FALSE;

	RoInitialize(RO_INIT_MULTITHREADED);
	HRESULT hr = MFStartup(MF_VERSION, MFSTARTUP_LITE);
	if (FAILED(hr)) return hr;
	if (!recordStage) hr = OpenEncoder(TARGET_BYTES / 60);
	if (FAILED(hr)) return hr;
	hr = RawOpen(exposure.Us(), exposure.Iso());
	DevelopSetOrder(RawRedFirst());

	std::vector<BYTE> nv12((size_t)VIDEO_WIDTH * VIDEO_HEIGHT * 3 / 2);
	double times[16] = {};		// of the last frames given to the encoder, by number
	LONGLONG count = 0;
	std::vector<EncodedFrame> encoded;
	RawFrame raw;
	BOOL recording = FALSE;
	double start = NowMs(), lastFrame = start, lastSize = 0, developMs = 0, encodeMs = 0;
	int given = 0;			// in this segment
	BOOL lowered = FALSE;		// the bit rate, in this segment
	double correction = 1;		// what the encoder must be asked to give the target
	BOOL restart = FALSE, less = FALSE, renew = FALSE;
	unsigned long firstKb = 0;	// memory at the end of the first segment
	FrameStats stats = {};
	while (SUCCEEDED(hr) && !stopRequested && (!seconds || NowMs() - start < seconds * 1000.0))
	{
		hr = RawWait(&raw, 1000);
		if (hr != S_OK) continue;	// the watchdog, or an error of RawCapture, ends a stuck camera
		Beat(60000);
		double t = NowMs();
		if (recordStage)
		{
			if (recordStage == 2) { DevelopPrepare(raw.data.data()); DevelopRender(balance, nv12.data()); developMs += NowMs() - t; }
			if (++given % 60 == 0) printf("stage %d: %d frames, develop %.0f ms\n", recordStage, given, developMs / given);
			continue;
		}
		stats = DevelopPrepare(raw.data.data());
		if (raw.settled && !fixedUs && exposure.Follow(stats.level))
		{
			if (verbose) printf("level %.3f: %d us, ISO %d\n", stats.level, exposure.Us(), exposure.Iso());
			RawSetExposure(exposure.Us(), exposure.Iso());
		}
		if (stats.red > 0) { redSum += stats.red; blueSum += stats.blue; balanceFrames++; }
		// The recording starts once the exposure is right, 20 s at most
		if (!recording && !fixedUs && !(raw.settled && stats.level > 0.06 && stats.level < 0.12) && NowMs() - start < 20000) continue;

		BOOL first = !recording || raw.time >= segmentEnd;
		if (first)
		{
			if (recording)
			{
				hr = SaveSegment(raw.time);
				if (FAILED(hr)) break;
				onFile(segmentPath, exposure.Us(), exposure.Iso());
				double minutes = (segmentEnd - segmentStart) / 60000;
				if (!recordQuiet || writer.Frames() != given || writer.Size() > MAX_BYTES * minutes) printf("%d frames of %d, %lu bytes, %.0f a frame asked, %d us ISO %d, level %.3f, balance %.2f %.2f, develop %.0f, encode %.0f ms\n", writer.Frames(),
					given, writer.Size(), perFrame, exposure.Us(), exposure.Iso(), stats.level, balance.red, balance.blue, developMs / given, encodeMs / given);
				// Only a whole segment at a constant rate says what the encoder does with it
				if (minutes > 0.5 && given > 40)
				{
					correction *= lowered ? 0.97 : TARGET_BYTES * minutes / writer.Size();
					if (correction > 1.1) correction = 1.1;
					if (correction < 0.7) correction = 0.7;
				}
			}
			if (recording && !firstKb) firstKb = PrivateKb();
			if (recording && PrivateKb() > firstKb + MAX_GROWTH_KB)
			{
				printf("%lu KB of memory: the recording starts again in a new process\n", PrivateKb());
				recording = FALSE;
				renew = TRUE;
				break;
			}
			if (balanceFrames)
			{
				double red = redSum / balanceFrames, blue = blueSum / balanceFrames, k = balanced ? 0.3 : 1;
				balance.red += (red - balance.red) * k;
				balance.blue += (blue - balance.blue) * k;
				balanced = TRUE;
				redSum = blueSum = 0;
				balanceFrames = 0;
			}
			hr = StartSegment(dir, raw.time);
			if (FAILED(hr)) { printf("Cannot create the folder of the day 0x%08lX\n", (unsigned long)hr); break; }
			recording = TRUE;
			given = 0;
			lowered = FALSE;
			developMs = encodeMs = 0;
		}
		// The same number of bytes per minute whatever the time between two frames
		double period = exposure.Us() < 980000 ? 1000 : exposure.Us() / 1000.0 + 250;
		double left = segmentEnd - raw.time, bytesLeft = MAX_BYTES * (segmentEnd - segmentStart) / 60000 - writer.Size();
		// At night, 10 to 20 frames per segment: what is left of the minute is shared again before each frame, as a keyframe or a change of the
		// light weighs too much for a correction between segments
		const BOOL few = period > 2000;
		double share = 0;
		if (few)
		{
			double nominal = TARGET_BYTES * period / 60000, framesLeft = ceil(left / period - 0.1);
			share = (TARGET_BYTES * (segmentEnd - segmentStart) / 60000 - writer.Size()) / (framesLeft < 1 ? 1 : framesLeft);
			if (share > nominal * 1.3) share = nominal * 1.3;
			if (share < nominal * 0.35) share = nominal * 0.35;
		}
		if (first)
		{
			double wanted = TARGET_BYTES * period / 60000 * (few ? 1 : correction);
			if (wanted > perFrame * 3 || wanted < perFrame / 3)
			{
				// After a large change of the bit rate, the running encoder has made a keyframe of 632 KB: started again instead (~100 ms)
				encoder.Close();
				hr = OpenEncoder(wanted);
				if (FAILED(hr)) break;
			}
			else restart = given == 0 && count > 0;
		}
		else if (restart)
		{
			// After each keyframe asked, the encoder adds the bit rate once more to what it gives (11 KB a frame, then 22, 32...), until the bit
			// rate changes: changed on the next frame, by 3 % at least
			double wanted = few ? share : TARGET_BYTES * period / 60000 * correction;
			if (less) wanted *= 0.97;
			less = !less;
			if (fabs(wanted / perFrame - 1) < 0.02) wanted = perFrame * (wanted < perFrame ? 0.97 : 1.03);
			AskPerFrame(wanted, TRUE);
			restart = FALSE;
		}
		else if (few)
		{
			if (fabs(share / perFrame - 1) > 0.08) AskPerFrame(share);
			lowered = TRUE;
		}
		else if (given >= 10 && given % 5 == 0 && lastSize * left / period > bytesLeft)
		{
			// Something moves a lot: the rest of the segment must be lighter
			// (not below 0.35: the encoder takes a few frames to follow, and a change of more than 3 reopens it at the next segment)
			double least = TARGET_BYTES * period / 60000 * correction * 0.35, wanted = perFrame * 0.95 * bytesLeft / (lastSize * left / period);
			AskPerFrame(wanted > least ? wanted : perFrame < least ? perFrame : least);
			lowered = TRUE;
		}

		DevelopRender(balance, nv12.data());
		if (first) MakeThumbnail(nv12.data());
		double t2 = NowMs();
		developMs += t2 - t;
		LONGLONG index = count++;
		times[index & 15] = raw.time;
		hr = encoder.Encode(nv12.data(), index * 10000000 / TOLD_FPS, 10000000 / TOLD_FPS, first, encoded, 500);
		encodeMs += NowMs() - t2;
		given++;
		for (EncodedFrame &e : encoded)
		{
			double time = times[((e.time * TOLD_FPS + 5000000) / 10000000) & 15];
			if (time < segmentStart || (!writer.Frames() && !e.key)) continue;	// late, of the segment before
			writer.Add(e.data, time, e.key);
			lastSize = lastSize && !e.key ? lastSize * 0.8 + e.data.size() * 0.2 : e.key ? lastSize : (double)e.data.size();
		}
		encoded.clear();
		lastFrame = raw.time;
	}
	if (hr == S_FALSE) hr = S_OK;
	if (recording && writer.Frames())
	{
		// Ended early: a stop, or an error of the camera
		double end = lastFrame + (exposure.Us() < 980000 ? 1000 : exposure.Us() / 1000.0 + 250);
		if (SUCCEEDED(SaveSegment(end))) onFile(segmentPath, exposure.Us(), exposure.Iso());
	}
	RawClose();
	encoder.Close();
	FILETIME created, ended, kernel, user;
	if (!recordQuiet && GetProcessTimes(GetCurrentProcess(), &created, &ended, &kernel, &user))
		printf("CPU %.1f s kernel, %.1f s user, in %.0f s\n", (((ULONGLONG)kernel.dwHighDateTime << 32) + kernel.dwLowDateTime) / 1e7,
			(((ULONGLONG)user.dwHighDateTime << 32) + user.dwLowDateTime) / 1e7, (NowMs() - start) / 1000);
	return SUCCEEDED(hr) && renew ? S_FALSE : hr;
}
