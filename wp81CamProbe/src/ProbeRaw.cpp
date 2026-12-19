// Test 6: a raw frame of wp81RawCamDump (2600x1948, MIPI RAW10, GBRG) developed to NV12, with the time it takes.
// raw -in frame.raw -o out.nv12 [-size 1440x1080] [-black 190] [-wbr 1.9] [-wbb 1.6] [-shade 0.9] [-gain 1] [-n 1]

#include "stdafx.h"
#include <vector>
#include "Probe.h"
#include "Encoder.h"
#include "Script.h"	// wp81RawCamDump/app/src

static const int RAW_W = 2600, RAW_H = 1948, STRIDE = 3256;
static const int PW = RAW_W / 2, PH = RAW_H / 2;	// each Bayer plane

struct Range { int first, last; };
struct Job
{
	const BYTE *raw;
	BYTE *out;
	int w, h;
	UINT16 *planes[4];	// G (with B), B, R, G (with R)
	const UINT16 *shade;	// Q10 by r^2, 0..1023
	const BYTE *gamma;	// 0..4095 -> 0..255
	int black, wbr, wbb;	// wb Q10
	int stage;
	int part;
	LONG hot;
};

static void Unpack(Job &j, int y0, int y1)
{
	for (int y = y0; y < y1; y++)
	{
		for (int k = 0; k < 2; k++)
		{
			const BYTE *p = j.raw + (size_t)(y * 2 + k) * STRIDE;
			UINT16 *a = j.planes[k * 2] + (size_t)y * PW, *b = j.planes[k * 2 + 1] + (size_t)y * PW;
			for (int x = 0; x < PW; x += 2, p += 5)
			{
				UINT32 low = p[4];
				a[x] = (UINT16)(p[0] << 2 | (low & 3));
				b[x] = (UINT16)(p[1] << 2 | (low >> 2 & 3));
				a[x + 1] = (UINT16)(p[2] << 2 | (low >> 4 & 3));
				b[x + 1] = (UINT16)(p[3] << 2 | (low >> 6));
			}
		}
	}
}

// A pixel much brighter than its 4 neighbours of the same colour becomes the largest of them; the same for dark ones. In place.
static LONG HotPixels(Job &j, int y0, int y1)
{
	LONG fixed = 0;
	for (int c = 0; c < 4; c++)
		for (int y = y0 < 1 ? 1 : y0; y < (y1 > PH - 1 ? PH - 1 : y1); y++)
		{
			UINT16 *p = j.planes[c] + (size_t)y * PW;
			for (int x = 1; x < PW - 1; x++)
			{
				int v = p[x], l = p[x - 1], r = p[x + 1], u = p[x - PW], d = p[x + PW];
				int hi = l > r ? l : r, hi2 = u > d ? u : d;
				if (hi2 > hi) hi = hi2;
				if (v > hi + 24 + ((hi - j.black) >> 2)) { p[x] = (UINT16)hi; fixed++; }
			}
		}
	return fixed;
}

static inline int Sample(const UINT16 *p, int fx, int fy)	// Q8 position in a plane
{
	int x = fx >> 8, y = fy >> 8, ax = fx & 255, ay = fy & 255;
	if (fx < 0) { x = 0; ax = 0; }
	if (fy < 0) { y = 0; ay = 0; }
	if (x >= PW - 1) { x = PW - 2; ax = 255; }
	if (y >= PH - 1) { y = PH - 2; ay = 255; }
	const UINT16 *q = p + (size_t)y * PW + x;
	return ((q[0] * (256 - ax) + q[1] * ax) * (256 - ay) + (q[PW] * (256 - ax) + q[PW + 1] * ax) * ay) >> 12;	// Q4
}

static void Develop(Job &j, int y0, int y1)
{
	int b4 = j.black << 4;
	for (int y = y0; y < y1; y++)
	{
		BYTE *oy = j.out + (size_t)y * j.w, *ouv = j.out + (size_t)j.w * j.h + (size_t)(y / 2) * j.w;
		int ry = (int)(((INT64)(2 * y + 1) * RAW_H * 128) / (2 * j.h));	// centre, Q8 of a half raw pixel = plane units x 256
		int dy = (2 * y - j.h) * 1024 / j.h;
		for (int x = 0; x < j.w; x++)
		{
			int rx = (int)(((INT64)(2 * x + 1) * RAW_W * 128) / (2 * j.w));
			int g1 = Sample(j.planes[0], rx - 64, ry - 64), g2 = Sample(j.planes[3], rx - 192, ry - 192);
			int b = Sample(j.planes[1], rx - 192, ry - 64), r = Sample(j.planes[2], rx - 64, ry - 192);
			int dx = (2 * x - j.w) * 1024 / j.w;
			int s = j.shade[(dx * dx * 16 + dy * dy * 9) / 25 >> 10];
			int g = (((g1 + g2) >> 1) - b4) * s >> 12;
			r = ((r - b4) * s >> 12) * j.wbr >> 10;
			b = ((b - b4) * s >> 12) * j.wbb >> 10;
			// Colour matrix (more saturated), Q8
			int R = (r * 400 - g * 120 - b * 24) >> 8, G = (-r * 60 + g * 390 - b * 74) >> 8, B = (-r * 10 - g * 130 + b * 396) >> 8;
			R = j.gamma[R < 0 ? 0 : R > 4095 ? 4095 : R];
			G = j.gamma[G < 0 ? 0 : G > 4095 ? 4095 : G];
			B = j.gamma[B < 0 ? 0 : B > 4095 ? 4095 : B];
			oy[x] = (BYTE)((77 * R + 150 * G + 29 * B + 128) >> 8);
			if (!((x | y) & 1))
			{
				ouv[x] = (BYTE)(((-43 * R - 85 * G + 128 * B + 128) >> 8) + 128 > 255 ? 255 : ((-43 * R - 85 * G + 128 * B + 128) >> 8) + 128);
				int v = ((128 * R - 107 * G - 21 * B + 128) >> 8) + 128;
				ouv[x + 1] = (BYTE)(v > 255 ? 255 : v);
			}
		}
	}
}

static DWORD WINAPI Worker(LPVOID param)
{
	Job &j = *(Job *)param;
	int total = j.stage == 2 ? j.h : PH, half = total / 2 & ~1;
	int y0 = j.part ? half : 0, y1 = j.part ? total : half;
	if (j.stage == 0) Unpack(j, y0, y1);
	else if (j.stage == 1) j.hot = HotPixels(j, y0, y1);
	else Develop(j, y0, y1);
	return 0;
}

static double RunStage(Job &j, int stage)
{
	double t = NowMs();
	j.stage = stage;
	j.part = 0;
	Job other = j;
	other.part = 1;
	HANDLE thread = CreateThread(nullptr, 0, Worker, &other, 0, nullptr);
	Worker(&j);
	if (thread) { WaitForSingleObject(thread, INFINITE); CloseHandle(thread); }
	j.hot += other.hot;
	return NowMs() - t;
}

HRESULT ProbeRaw(int argc, char *argv[])
{
	Job j = {};
	j.w = 1440;
	j.h = 1080;
	sscanf(Arg(argc, argv, "-size", "1440x1080"), "%dx%d", &j.w, &j.h);
	j.black = ArgInt(argc, argv, "-black", 190);
	j.wbr = (int)(atof(Arg(argc, argv, "-wbr", "1.9")) * 1024);
	j.wbb = (int)(atof(Arg(argc, argv, "-wbb", "1.6")) * 1024);
	double shading = atof(Arg(argc, argv, "-shade", "0.9")), gain = atof(Arg(argc, argv, "-gain", "1"));
	std::vector<BYTE> raw((size_t)STRIDE * RAW_H), out((size_t)j.w * j.h * 3 / 2), gamma(4096);
	FILE *file = fopen(Arg(argc, argv, "-in", ""), "rb");
	if (!file || fread(raw.data(), 1, raw.size(), file) != raw.size()) { printf("Cannot read the raw file\n"); return E_FAIL; }
	fclose(file);
	std::vector<UINT16> planes((size_t)PW * PH * 4), shade(2048);
	for (int i = 0; i < 4; i++) j.planes[i] = planes.data() + (size_t)PW * PH * i;
	for (int i = 0; i < 2048; i++) shade[i] = (UINT16)(1024 * (1 + shading * i / 1024));
	// Linear 0..(1023 - black) -> 0..4095 through "gain", then the sRGB curve
	for (int i = 0; i < 4096; i++)
	{
		double v = i * gain / 4 / (1023.0 - j.black);	// i: raw units x 4
		if (v > 1) v = 1;
		v = v <= 0.0031308 ? 12.92 * v : 1.055 * pow(v, 1 / 2.4) - 0.055;
		gamma[i] = (BYTE)(v * 255 + 0.5);
	}
	j.raw = raw.data();
	j.out = out.data();
	j.shade = shade.data();
	j.gamma = gamma.data();
	for (int i = 0, n = ArgInt(argc, argv, "-n", 1); i < n; i++)
	{
		j.hot = 0;
		double a = RunStage(j, 0), b = RunStage(j, 1), c = RunStage(j, 2);
		printf("raw: unpack %.0f ms, hot pixels %.0f ms (%ld fixed), develop %.0f ms, total %.0f ms\n", a, b, j.hot, c, a + b + c);
	}
	file = fopen(Arg(argc, argv, "-o", "raw.nv12"), "wb");
	if (file) { fwrite(out.data(), 1, out.size(), file); fclose(file); }
	return S_OK;
}

// ---------------------------------------------------------------------------------------------------
// rawstream [-t <seconds>] [-e <us>] [-i <iso>] [-noae] [-maxe <us>] [-period 1000] [-encode <prefix>] [-b 84000] [-o last.nv12]:
// the raw frames without a stop, one each period developed and encoded, in segments of a minute.
// The start is the recipe of "wp81RawCamDump capture --dump-script", run by its own code: another order has frozen the phone.

static const char *START_SCRIPT =
	"open all\n"
	"sensor 13 resp=8 nocheck\n"
	"sensor 0\n"
	"sensor 68 resp=32\n"
	"sensor 45 u32:2592 u32:1944 u32:1 u32:1 u32:1 u32:2 u32:$GAIN_Q8 u32:$LINES u32:0 u32:$FRAME_INTERVAL_US\n"
	"?OFF i2cw 0x0B00 00\n"
	"?OFF i2cw 0x0B04 00\n"
	"?OFF i2cw 0x0B05 00\n"
	"?OFF i2cw 0x0B06 00\n"
	"?SINGLE i2cw 0x0B06 01\n"
	"i2cr 0x0B00 8\n"
	"i2cr 0x0008 2\n"
	"i2cr 0x034C 4\n"
	"set RDI_W $I2C0*256+$I2C1\n"
	"set RDI_H $I2C2*256+$I2C3\n"
	"set RDI_STRIDE $RDI_W*10/8\n"
	"set FRAME_BYTES $RDI_STRIDE+7/8*8*$RDI_H+65536\n"
	"sensor 67 u32:0 u32:$EXPOSURE_US u16:$GAIN_Q8 u16:0 resp=12\n"
	"sensor 56 u32:$LENS\n"
	"sensor 55 resp=4\n"
	"vfe 1\n"
	"vfe 3\n"
	"vfe 98 resp=12\n"
	"vfe 11 u32:0 u32:0 z16 01000000000000000000000000000000 u32:0 u32:1670400\n"
	"vfe 7 u32:1 u32:0 u32:0 u32:0 u32:0 u32:0 u32:1 u32:0 u32:0 u32:0 u32:3 u32:3 u32:0 u8:0 z3 u32:2\n"
	"vfe 42 u8:0 u8:0 u8:0\n"
	"vfe 8 u32:2 u32:1 u32:$FRAME_INTERVAL_US z108 u32:0 u16:0 u16:0 u32:0 u32:0 u32:0 z24 z24 u16:$RDI_W u16:$RDI_H u16:$RDI_H u16:$RDI_STRIDE u32:24 u32:1 u32:$FRAME_INTERVAL_US u8:0 z3 z24 z24\n"
	"alloc F0 $FRAME_BYTES fill=0xCD\n"
	"alloc F1 $FRAME_BYTES fill=0xCD\n"
	"alloc F2 $FRAME_BYTES fill=0xCD\n"
	"vfe 118 u32:$F0\n"
	"vfe 118 u32:$F1\n"
	"vfe 118 u32:$F2\n"
	"vfe 4 u32:0\n"
	"sensor 2\n"
	"vfe 149 nocheck\n";
static const char *STOP_SCRIPT =
	"vfe 109 nocheck\n"
	"vfe 3 nocheck\n"
	"vfe 136 nocheck\n"
	"vfe 2\n"
	"sensor 3 nocheck\n"
	"sensor 1\n"
	"close\n";

struct Stream
{
	RawCamDevice device;
	unsigned long address[3], index[3];
	int period;
	CRITICAL_SECTION lock;
	HANDLE ready;
	std::vector<BYTE> raw;	// the last frame kept, when "full"
	BOOL full;
	int rawIso;
	volatile LONG stop;
	HRESULT result;
	LONG frames, kept, busy;
	double readMs, longest;
	// Asked by the other thread, sent by the one that owns the device
	int newUs, newIso;
	int frameLines;	// -fll: SMIA frame_length_lines, so that the sensor sends one frame per period whatever the exposure. 0: not set
};

static void SetFrameLength(Stream &s, int us)
{
	if (!s.frameLines || us / 16.463 > s.frameLines - 50) return;	// the driver has set it for this exposure
	unsigned char data[2] = { (unsigned char)(s.frameLines >> 8), (unsigned char)s.frameLines }, read[4] = {};
	long status = 0;
	if (!s.device.I2cWrite(0x20, 0x0340, data, 2, &status) || status < 0) printf("frame length refused 0x%08lX\n", (unsigned long)status);
	if (s.device.I2cRead(0x20, 0x0340, read, 4, &status) && status >= 0) printf("frame length %d, line length %d\n", read[0] << 8 | read[1], read[2] << 8 | read[3]);
}

// Every access to the device is made here once the stream runs
static DWORD WINAPI CaptureThread(LPVOID param)
{
	Stream &s = *(Stream *)param;
	double start = NowMs(), due = start, last = start;
	int iso = s.newIso;
	SetFrameLength(s, s.newUs);
	s.newUs = 0;
	std::vector<BYTE> buffer(s.raw.size());
	while (!s.stop)
	{
		RAWCAM_VFE_MESSAGE message = {};
		int got = s.device.WaitVfeMessage(2000, &message);
		if (got < 0) { printf("wait failed, error %lu\n", s.device.LastError()); s.result = E_FAIL; break; }
		if (got == 0)
		{
			if (NowMs() - last > 15000) { printf("no frame for 15 s\n"); s.result = E_ABORT; break; }
			continue;
		}
		const unsigned long *words = (const unsigned long *)message.Payload;
		int b = -1;
		for (int w = 0; w < 32 && b < 0; w++) for (int k = 0; k < 3; k++) if (words[w] == s.address[k]) b = k;
		if (b < 0) continue;
		double now = NowMs();
		if (s.frames++ && now - last > s.longest) s.longest = now - last;
		last = now;
		BOOL keep = now >= due - 20;
		if (keep)
		{
			while (due <= now + 20) due += s.period;
			if (!s.device.ReadFrame(s.index[b], 0, buffer.data(), (unsigned long)buffer.size())) { printf("read failed, error %lu\n", s.device.LastError()); s.result = E_FAIL; break; }
			s.readMs += NowMs() - now;
		}
		long status = 0;
		unsigned long result = 1, length = 0;
		if (!s.device.Command(false, 118, (const unsigned char *)&s.address[b], 4, NULL, 0, &length, &status, &result) || status < 0 || result != 0)
		{
			printf("buffer not given back: status 0x%08lX result %lu\n", (unsigned long)status, result);
			s.result = E_FAIL;
			break;
		}
		if (keep)
		{
			EnterCriticalSection(&s.lock);
			if (s.full) s.busy++;
			s.raw.swap(buffer);
			s.full = TRUE;
			s.rawIso = iso;
			s.kept++;
			LeaveCriticalSection(&s.lock);
			SetEvent(s.ready);
		}
		EnterCriticalSection(&s.lock);
		int us = s.newUs, newIso = s.newIso;
		s.newUs = 0;
		LeaveCriticalSection(&s.lock);
		if (us)
		{
			struct { UINT32 zero, us; UINT16 gain, zero2; } exposure = { 0, (UINT32)us, (UINT16)(newIso * 256 / 100), 0 };
			unsigned char response[12];
			if (!s.device.Command(true, 67, (const unsigned char *)&exposure, sizeof(exposure), response, 12, &length, &status, &result) || status < 0 || result != 0)
				printf("exposure refused: status 0x%08lX result %lu\n", (unsigned long)status, result);
			iso = newIso;
			SetFrameLength(s, us);
		}
	}
	SetEvent(s.ready);
	return 0;
}

// ISO 100 to 33 ms, then ISO to 400, then the exposure to its limit, then ISO to 1600
static void SplitExposure(double product, int maxUs, int *us, int *iso)	// product: us x iso / 100
{
	double e = product, i = 1;
	if (e > 33000) { i = e / 33000; if (i > 4) i = 4; e = product / i; }
	if (e > maxUs) { e = maxUs; i = product / e; if (i > 16) i = 16; }
	if (e < 30) e = 30;
	// Lamps on 50 Hz: whole periods of their light
	if (e > 10000 && i < 16) { double whole = floor(e / 10000) * 10000; i = i * e / whole; e = whole; if (i > 16) i = 16; }
	*us = (int)e;
	*iso = (int)(i * 100 + 0.5);
}

static double MeanGreen(const Job &j)
{
	UINT64 sum = 0;
	int n = 0;
	for (int y = 8; y < PH - 8; y += 8) for (int x = 8; x < PW - 8; x += 8, n++) sum += j.planes[0][(size_t)y * PW + x];
	return (double)sum / n;
}

HRESULT ProbeRawStream(int argc, char *argv[])
{
	static Stream s;
	InitializeCriticalSectionEx(&s.lock, 0, 0);
	s.ready = CreateEventExW(nullptr, nullptr, 0, EVENT_ALL_ACCESS);
	s.period = ArgInt(argc, argv, "-period", 1000);
	s.raw.resize((size_t)STRIDE * RAW_H);
	int us = ArgInt(argc, argv, "-e", 100000), iso = ArgInt(argc, argv, "-i", 200), seconds = ArgInt(argc, argv, "-t", 30), maxUs = ArgInt(argc, argv, "-maxe", 940000);
	BOOL automatic = !ArgFlag(argc, argv, "-noae");
	s.newIso = iso;
	s.newUs = us;
	s.frameLines = ArgInt(argc, argv, "-fll", 0);
	double target = atof(Arg(argc, argv, "-target", "75"));

	Job j = {};
	j.w = 1440;
	j.h = 1080;
	j.wbr = (int)(atof(Arg(argc, argv, "-wbr", "0.97")) * 1024);
	j.wbb = (int)(atof(Arg(argc, argv, "-wbb", "2.38")) * 1024);
	std::vector<BYTE> raw(s.raw.size()), out((size_t)j.w * j.h * 3 / 2), gamma(4096);
	std::vector<UINT16> planes((size_t)PW * PH * 4), shade(2048);
	for (int i = 0; i < 4; i++) j.planes[i] = planes.data() + (size_t)PW * PH * i;
	for (int i = 0; i < 2048; i++) shade[i] = (UINT16)(1024 * (1 + 0.9 * i / 1024));
	for (int i = 0; i < 4096; i++)
	{
		double v = i * 1.7 / 4 / (1023.0 - 190);
		if (v > 1) v = 1;
		v = v <= 0.0031308 ? 12.92 * v : 1.055 * pow(v, 1 / 2.4) - 0.055;
		gamma[i] = (BYTE)(v * 255 + 0.5);
	}
	j.out = out.data();
	j.shade = shade.data();
	j.gamma = gamma.data();

	const char *prefix = Arg(argc, argv, "-encode", nullptr);
	Encoder encoder;
	HRESULT hr = S_OK;
	if (prefix)
	{
		RoInitialize(RO_INIT_MULTITHREADED);
		MFStartup(MF_VERSION);
		EncoderConfig config;
		config.bitrate = ArgInt(argc, argv, "-b", 84000) / 1000 * s.period * 30;
		config.fpsNum = 30;
		config.gop = 1000;
		config.rateControl = 0;
		hr = encoder.Open(config);
		if (FAILED(hr)) return hr;
	}

	if (!s.device.Connect()) { printf("wp81rawcam not started? error %lu\n", s.device.LastError()); return E_FAIL; }
	Script script(s.device);
	script.SetVariable("EXPOSURE_US", us);
	script.SetVariable("OFF", !ArgFlag(argc, argv, "-corr"));	// -corr: the sensor corrects its black level and its defects
	script.SetVariable("SINGLE", ArgFlag(argc, argv, "-corr"));
	script.SetVariable("GAIN_Q8", iso * 256 / 100);
	script.SetVariable("LINES", (unsigned long)(us / 16.463));
	script.SetVariable("LENS", ArgInt(argc, argv, "-f", 171));
	script.SetVariable("FRAME_INTERVAL_US", (maxUs > us ? maxUs : us) + 20000);
	double t0 = NowMs();
	if (!script.Run(START_SCRIPT, "start")) return E_FAIL;	// the end of the process closes the session
	for (int i = 0; i < 3; i++)
	{
		char name[8];
		sprintf_s(name, sizeof(name), "F%d", i);
		script.GetVariable(name, &s.address[i]);
		sprintf_s(name, sizeof(name), "F%d_IDX", i);
		script.GetVariable(name, &s.index[i]);
	}
	printf("stream started in %.0f ms\n", NowMs() - t0);
	HANDLE thread = CreateThread(nullptr, 0, CaptureThread, &s, 0, nullptr);

	double start = NowMs(), segmentStart = start, developMs = 0, encodeMs = 0;
	FILE *file = nullptr;
	int segment = 0, inSegment = 0, output = 0, sinceChange = 0;
	DWORD bytes = 0;
	LONGLONG time = 0;
	double mean = 0;
	std::vector<EncodedFrame> encoded;
	while (!stopRequested && s.result == S_OK && NowMs() - start < seconds * 1000.0)
	{
		Beat(60000);
		WaitForSingleObject(s.ready, 1000);
		EnterCriticalSection(&s.lock);
		BOOL got = s.full;
		if (got) raw.swap(s.raw);
		s.full = FALSE;
		int frameIso = s.rawIso;
		LeaveCriticalSection(&s.lock);
		if (!got) continue;
		double t = NowMs();
		j.raw = raw.data();
		j.black = ArgInt(argc, argv, "-black", 187 + (frameIso - 100) * 11 / 1500);
		RunStage(j, 0);
		RunStage(j, 1);
		mean = MeanGreen(j) - j.black;
		RunStage(j, 2);
		developMs += NowMs() - t;

		// A change shows 2 or 3 frames later: at most one each 4
		if (automatic && ++sinceChange >= 4 && (mean < target * 0.85 || mean > target * 1.18))
		{
			double factor = target / (mean < 1 ? 1 : mean);
			if (factor > 8) factor = 8;
			if (factor < 0.125) factor = 0.125;
			int newUs, newIso;
			SplitExposure((double)us * iso / 100 * factor, maxUs, &newUs, &newIso);
			if (newUs != us || newIso != iso)
			{
				us = newUs;
				iso = newIso;
				EnterCriticalSection(&s.lock);
				s.newUs = us;
				s.newIso = iso;
				LeaveCriticalSection(&s.lock);
				sinceChange = 0;
			}
		}

		static FILE *dump = Arg(argc, argv, "-dump", nullptr) ? fopen(Arg(argc, argv, "-dump", nullptr), "wb") : nullptr;
		if (dump) { fwrite(out.data(), 1, out.size(), dump); fflush(dump); }
		t = NowMs();
		BOOL newSegment = prefix && (!file || t - segmentStart >= 60000);
		if (newSegment || (!prefix && t - segmentStart >= 10000))
		{
			if (inSegment)
			{
				DWORD memory, handles;
				GetMemory(&memory, &handles);
				printf("%.0f s: %d frames, %d out, %lu bytes, camera %ld, kept %ld, busy %ld, longest %.0f ms, read %.0f, develop %.0f, encode %.0f ms, %d us ISO %d, level %.0f, %lu KB, %lu handles\n",
					(t - start) / 1000, inSegment, output, bytes, s.frames, s.kept, s.busy, s.longest, s.readMs / s.kept, developMs / inSegment, encodeMs / inSegment,
					us, iso, mean, memory, handles);
				segmentStart += prefix ? 60000 : 10000;
			}
			else segmentStart = t;
			inSegment = output = 0;
			bytes = 0;
			developMs = encodeMs = s.longest = 0;
			if (prefix)
			{
				if (file) fclose(file);
				char path[MAX_PATH];
				sprintf_s(path, sizeof(path), "%s-%03d.h264", prefix, segment++);
				file = fopen(path, "wb");
				if (!file) { hr = E_FAIL; break; }
				fwrite(encoder.Header().data(), 1, encoder.Header().size(), file);
			}
		}
		inSegment++;
		if (prefix)
		{
			hr = encoder.Encode(out.data(), time, 10000000 / 30, newSegment, encoded, 500);
			time += 10000000 / 30;
			encodeMs += NowMs() - t;
			if (FAILED(hr)) break;
			for (EncodedFrame &e : encoded) { fwrite(e.data.data(), 1, e.data.size(), file); bytes += (DWORD)e.data.size(); output++; }
			encoded.clear();
		}
	}
	s.stop = 1;
	if (thread) { WaitForSingleObject(thread, 30000); CloseHandle(thread); }
	if (file) fclose(file);
	printf("stopping after %.0f s: 0x%08lX, %ld frames of the camera, %ld kept, %d us ISO %d, level %.0f\n", (NowMs() - start) / 1000, (unsigned long)s.result, s.frames, s.kept, us, iso, mean);
	if (!script.Run(STOP_SCRIPT, "stop")) printf("stop failed\n");
	const char *last = Arg(argc, argv, "-o", nullptr);
	file = last ? fopen(last, "wb") : nullptr;
	if (file) { fwrite(out.data(), 1, out.size(), file); fclose(file); }
	last = Arg(argc, argv, "-rawout", nullptr);
	file = last ? fopen(last, "wb") : nullptr;
	if (file) { fwrite(raw.data(), 1, raw.size(), file); fclose(file); }
	if (prefix) encoder.Close();
	return FAILED(hr) ? hr : s.result;
}
