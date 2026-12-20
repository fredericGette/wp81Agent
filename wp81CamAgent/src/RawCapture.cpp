// The start and stop sequences are the recipe of "wp81RawCamDump capture --dump-script", run by the same interpreter: another order
// of these commands has frozen the phone (see "Hardware rules" in its README). Only the exposure and the frame length change here.

#include "stdafx.h"
#include "RawCapture.h"
#include "rawcam/Script.h"

static const int FRAMES_TO_SETTLE = 3;
static const double LINE_US = 16.463;
static const int FRAME_LINES = 60742;	// SMIA frame_length_lines of 1 s: the sensor sends 1 frame per second whatever the exposure

static const char *START_SCRIPT =
	"open all\n"
	"sensor 13 resp=8 nocheck\n"		// CSI state
	"sensor 0\n"				// POWER_ON
	"sensor 68 resp=32\n"			// GET_SENSOR_IDENTITY
	"sensor 45 u32:2592 u32:1944 u32:1 u32:1 u32:1 u32:2 u32:$GAIN_Q8 u32:$LINES u32:0 u32:$FRAME_INTERVAL_US\n"	// CONFIG_RESOLUTION
	"i2cw 0x0B00 00\n"			// lens shading: done in Develop.cpp
	"i2cw 0x0B04 01\n"			// black level: regulated by the sensor (it wanders otherwise)
	"i2cw 0x0B05 01\n"			// mapped defects
	"i2cw 0x0B06 01\n"			// single defects
	"i2cr 0x034C 4\n"			// size of the frames
	"set RDI_W $I2C0*256+$I2C1\n"
	"set RDI_H $I2C2*256+$I2C3\n"
	"set RDI_STRIDE $RDI_W*10/8\n"
	"i2cr 0x0006 1\n"			// SMIA pixel_order: 0 GRBG, 1 RGGB, 2 BGGR, 3 GBRG. After the size: i2cr replaces I2C0
	"set PIXEL_ORDER $I2C0\n"
	"set FRAME_BYTES $RDI_STRIDE+7/8*8*$RDI_H+65536\n"
	"sensor 67 u32:0 u32:$EXPOSURE_US u16:$GAIN_Q8 u16:0 resp=12\n"	// MANUAL_EXPOSURE
	"sensor 56 u32:171\n"			// SET_LENS_POSITION: infinity
	"sensor 55 resp=4\n"
	"vfe 1\n"				// POWER_ON
	"vfe 3\n"				// RESET
	"vfe 98 resp=12\n"			// GET_HW_VERSION
	"vfe 11 u32:0 u32:0 z16 01000000000000000000000000000000 u32:0 u32:1670400\n"	// ISPIF_CONFIG
	"vfe 7 u32:1 u32:0 u32:0 u32:0 u32:0 u32:0 u32:1 u32:0 u32:0 u32:0 u32:3 u32:3 u32:0 u8:0 z3 u32:2\n"	// OPERATION_CONFIG
	"vfe 42 u8:0 u8:0 u8:0\n"		// RDI_CONFIG
	"vfe 8 u32:2 u32:1 u32:$FRAME_INTERVAL_US z108 u32:0 u16:0 u16:0 u32:0 u32:0 u32:0 z24 z24 u16:$RDI_W u16:$RDI_H u16:$RDI_H u16:$RDI_STRIDE u32:24 u32:1 u32:$FRAME_INTERVAL_US u8:0 z3 z24 z24\n"	// AXI_OUTPUT_CONFIG
	"alloc F0 $FRAME_BYTES\n"
	"alloc F1 $FRAME_BYTES\n"
	"alloc F2 $FRAME_BYTES\n"
	"vfe 118 u32:$F0\n"			// RDI0_BUFFER_ENQUEUE
	"vfe 118 u32:$F1\n"
	"vfe 118 u32:$F2\n"
	"vfe 4 u32:0\n"				// START
	"sensor 2\n"				// START_STREAM
	"vfe 149 nocheck\n";			// START_CAPTURE_ACK_REQUEST
static const char *STOP_SCRIPT =
	"vfe 109 nocheck\n"			// STOP
	"vfe 3 nocheck\n"			// RESET
	"vfe 136 nocheck\n"			// RDI0_OUTPUT_FLUSH_BUFFER_QUEUE
	"vfe 2\n"				// POWER_OFF
	"sensor 3 nocheck\n"			// STOP_STREAM
	"sensor 1\n"				// POWER_OFF
	"close\n";

BOOL rawStandby = TRUE;
static const int STANDBY_MAX_US = 700000;	// not worth it for a longer exposure
static RawCamDevice *device;
static Script *script;
static unsigned long addresses[3], indexes[3];
static CRITICAL_SECTION lock;
static HANDLE ready, thread;
static volatile LONG stopping;
static BOOL redFirst;
// Under the lock
static RawFrame latest;
static BOOL full;
static int wantedUs, wantedIso;	// 0: no change asked
static HRESULT result;

double NowMs()
{
	static LARGE_INTEGER frequency = {};
	LARGE_INTEGER t;
	if (!frequency.QuadPart) QueryPerformanceFrequency(&frequency);
	QueryPerformanceCounter(&t);
	return t.QuadPart * 1000.0 / frequency.QuadPart;
}

// The exposure command sets the frame length to what the exposure needs: made longer again for a short one
static void SetFrameLength(int us)
{
	if (us / LINE_US > FRAME_LINES - 50) return;
	unsigned char data[2] = { (unsigned char)(FRAME_LINES >> 8), (unsigned char)FRAME_LINES };
	long status = 0;
	if (!device->I2cWrite(0x20, 0x0340, data, 2, &status) || status < 0) printf("Raw: frame length refused 0x%08lX\n", (unsigned long)status);
}

// SMIA mode_select: 0 = standby, 1 = streaming. The sensor stays powered, the VFE keeps waiting: only the sensor rests between two frames.
static BOOL SetStreaming(BOOL on)
{
	unsigned char data = on ? 1 : 0;
	long status = 0;
	if (device->I2cWrite(0x20, 0x0100, &data, 1, &status) && status >= 0) return TRUE;
	printf("Raw: streaming %d refused 0x%08lX\n", on, (unsigned long)status);
	return FALSE;
}

static BOOL Send(BOOL sensor, unsigned long command, const void *input, unsigned long size, unsigned long responseSize)
{
	unsigned char response[16];
	long status = 0;
	unsigned long cameraResult = 1, length = 0;
	if (device->Command(sensor != FALSE, command, (const unsigned char *)input, size, responseSize ? response : NULL, responseSize, &length, &status,
		&cameraResult) && status >= 0 && cameraResult == 0) return TRUE;
	printf("Raw: %s command %lu failed, status 0x%08lX, result %lu, error %lu\n", sensor ? "sensor" : "VFE", command, (unsigned long)status, cameraResult, device->LastError());
	return FALSE;
}

// The only user of the device while the stream runs
static DWORD WINAPI CaptureThread(LPVOID)
{
	std::vector<BYTE> buffer((size_t)RAW_STRIDE * RAW_HEIGHT);
	double last = NowMs(), due = last;
	int us = wantedUs, sinceChange = 0;
	HRESULT hr = S_OK;
	EnterCriticalSection(&lock);
	wantedUs = 0;
	LeaveCriticalSection(&lock);
	// In standby mode the frame length stays the shortest one for the exposure: the frame comes as soon as possible after the wake-up
	if (!rawStandby || us >= STANDBY_MAX_US) SetFrameLength(us);
	BOOL resting = FALSE;
	double woken = 0, lead = us / 1000.0 + 150;	// ms between the wake-up and the frame
	while (!stopping)
	{
		if (resting)
		{
			double wait = due - lead - NowMs();
			if (wait > 1) { Sleep(wait > 100 ? 100 : (DWORD)wait); continue; }
			if (!SetStreaming(TRUE)) { hr = E_FAIL; break; }
			resting = FALSE;
			woken = NowMs();
		}
		RAWCAM_VFE_MESSAGE message = {};
		int got = device->WaitVfeMessage(1000, &message);
		double now = NowMs();
		if (got < 0) { printf("Raw: wait failed, error %lu\n", device->LastError()); hr = E_FAIL; break; }
		if (got == 0)
		{
			if (now - last > 20000) { printf("Raw: no frame for 20 s\n"); hr = HRESULT_FROM_WIN32(ERROR_TIMEOUT); break; }
			continue;
		}
		const unsigned long *words = (const unsigned long *)message.Payload;
		int b = -1;
		for (int w = 0; w < 32 && b < 0; w++) for (int k = 0; k < 3; k++) if (words[w] == addresses[k]) b = k;
		if (b < 0) continue;
		last = now;
		sinceChange++;
		if (woken)
		{
			if (verbose) printf("Raw: frame %.0f ms after the wake-up (%.0f expected), %d us\n", now - woken, lead, us);
			lead = now - woken;
			woken = 0;
		}
		// More than 1 frame per second only if the sensor refused the frame length
		BOOL keep = now >= due - 100;
		if (keep)
		{
			due = now - due > 1000 ? now + 1000 : due + 1000;
			if (!device->ReadFrame(indexes[b], 0, buffer.data(), (unsigned long)buffer.size())) { printf("Raw: read failed, error %lu\n", device->LastError()); hr = E_FAIL; break; }
		}
		if (!Send(FALSE, 118, &addresses[b], 4, 0)) { hr = E_FAIL; break; }	// the buffer goes back to the queue

		int newUs, newIso;
		EnterCriticalSection(&lock);
		if (keep)
		{
			latest.data.swap(buffer);
			latest.time = now;
			latest.settled = sinceChange >= FRAMES_TO_SETTLE && !wantedUs;
			full = TRUE;
		}
		newUs = wantedUs;
		newIso = wantedIso;
		wantedUs = 0;
		LeaveCriticalSection(&lock);
		if (buffer.empty()) buffer.resize((size_t)RAW_STRIDE * RAW_HEIGHT);
		if (keep) SetEvent(ready);
		if (newUs)
		{
			struct { UINT32 zero, us; UINT16 gain, zero2; } exposure = { 0, (UINT32)newUs, (UINT16)(newIso * 256 / 100), 0 };
			if (Send(TRUE, 67, &exposure, sizeof(exposure), 12) && (!rawStandby || newUs >= STANDBY_MAX_US)) SetFrameLength(newUs);
			sinceChange = 0;
			lead += (newUs - us) / 1000.0;
			us = newUs;
		}
		if (rawStandby && keep && us < STANDBY_MAX_US)
		{
			if (!SetStreaming(FALSE)) { hr = E_FAIL; break; }
			resting = TRUE;
		}
	}
	// The stop sequence has only been tested with a sensor that streams
	if (resting && SetStreaming(TRUE)) Sleep(us / 1000 + 300);
	EnterCriticalSection(&lock);
	result = hr;
	LeaveCriticalSection(&lock);
	SetEvent(ready);
	return 0;
}

// The driver is never started at boot: a fault in it must not prevent the phone from starting
static void StartDriver()
{
	SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, 1 /* CONNECT */);
	SC_HANDLE service = scm ? OpenServiceW(scm, L"wp81rawcam", 0x10 /* START */) : NULL;
	if (!service || (!StartServiceW(service, 0, nullptr) && GetLastError() != ERROR_SERVICE_ALREADY_RUNNING))
		printf("Raw: cannot start wp81rawcam, error %lu\n", GetLastError());
	if (service) CloseServiceHandle(service);
	if (scm) CloseServiceHandle(scm);
}

HRESULT RawOpen(int us, int iso)
{
	InitializeCriticalSectionEx(&lock, 0, 0);
	ready = CreateEventExW(nullptr, nullptr, 0, EVENT_ALL_ACCESS);
	device = new RawCamDevice;
	if (!device->Connect())
	{
		StartDriver();
		if (!device->Connect()) { printf("Raw: cannot open wp81rawcam, error %lu\n", device->LastError()); return E_FAIL; }
	}
	script = new Script(*device);
	script->SetVariable("EXPOSURE_US", us);
	script->SetVariable("GAIN_Q8", iso * 256 / 100);
	script->SetVariable("LINES", (unsigned long)(us / LINE_US));
	script->SetVariable("FRAME_INTERVAL_US", us < 980000 ? 1000000 : us + 20000);
	// After a failure the driver closes the session itself, when the handle closes
	if (!script->Run(START_SCRIPT, "start")) { delete device; device = nullptr; return E_FAIL; }
	for (int i = 0; i < 3; i++)
	{
		char name[8];
		sprintf_s(name, sizeof(name), "F%d", i);
		script->GetVariable(name, &addresses[i]);
		sprintf_s(name, sizeof(name), "F%d_IDX", i);
		script->GetVariable(name, &indexes[i]);
	}
	unsigned long order = 3;
	script->GetVariable("PIXEL_ORDER", &order);
	redFirst = order == 0;
	if (order != 0 && order != 3) printf("Raw: unknown pixel order %lu, read as GBRG\n", order);
	wantedUs = us;
	wantedIso = iso;
	thread = CreateThread(nullptr, 0, CaptureThread, nullptr, 0, nullptr);
	return thread ? S_OK : HRESULT_FROM_WIN32(GetLastError());
}

BOOL RawRedFirst() { return redFirst; }

HRESULT RawWait(RawFrame *frame, DWORD timeoutMs)
{
	WaitForSingleObject(ready, timeoutMs);
	EnterCriticalSection(&lock);
	HRESULT hr = result;
	if (SUCCEEDED(hr) && !full) hr = S_FALSE;
	if (hr == S_OK)
	{
		frame->data.swap(latest.data);
		frame->time = latest.time;
		frame->settled = latest.settled;
		full = FALSE;
	}
	LeaveCriticalSection(&lock);
	return hr;
}

void RawSetExposure(int us, int iso)
{
	EnterCriticalSection(&lock);
	wantedUs = us;
	wantedIso = iso;
	LeaveCriticalSection(&lock);
}

void RawClose()
{
	if (!device) return;
	stopping = 1;
	if (thread)
	{
		WaitForSingleObject(thread, 30000);
		CloseHandle(thread);
		thread = NULL;
	}
	if (!script->Run(STOP_SCRIPT, "stop")) printf("Raw: the stop sequence failed\n");
	delete script;
	delete device;
	device = nullptr;
}
