// Tests 1 and 2: segments of synthetic pictures through the hardware encoder.
// encode [-w 1440 -h 1080] [-fps 1 | -fps 1/6] [-scale 1] [-b 93000] [-p 100] [-rc -1] [-qp -1] [-vbv 0] [-n 60] [-s 1] [-noise 2]
//        [-in frames.nv12] [-o prefix] [-ll]
//   -scale N  the encoder is told N times the frame rate and the bit rate
//   -s N      N segments of n frames, with a forced keyframe at the start of each, in one encoder session
//   -halve N  half the bit rate from frame N, restored at the start of the next segment
//   -nudge N  3 % less, then back, every other segment, at frame N: resets the rate control
//   -in       NV12 frames of the right size, one after the other, played in a loop

#include "stdafx.h"
#include <vector>
#include "Encoder.h"
#include "Probe.h"

// A static scene (gradients, sharp edges), a moving block, and noise like the one of a sensor
static void Synthetic(BYTE *p, int w, int h, int frame, int noise)
{
	static unsigned int seed = 1;
	BYTE *y = p, *uv = p + w * h;
	for (int r = 0; r < h; r++)
		for (int c = 0; c < w; c++)
		{
			int v = 40 + (c * 120) / w + ((r / 60 + c / 60) & 1 ? 25 : 0) + (((c * 7 + r * 3) % 97) < 6 ? 30 : 0);
			seed = seed * 1103515245 + 12345;
			if (noise) v += (int)((seed >> 16) % (2 * noise + 1)) - noise;
			y[r * w + c] = (BYTE)(v < 16 ? 16 : v > 235 ? 235 : v);
		}
	int bx = (frame * 23) % (w - 160), by = h / 2 + (frame * 5) % (h / 2 - 160);
	for (int r = by; r < by + 160; r++) memset(y + r * w + bx, 200, 160);
	for (int r = 0; r < h / 2; r++)
		for (int c = 0; c < w; c += 2)
		{
			uv[r * w + c] = (BYTE)(110 + r * 36 / (h / 2));
			uv[r * w + c + 1] = (BYTE)(110 + c * 36 / w);
		}
}

HRESULT ProbeEncode(int argc, char *argv[])
{
	EncoderConfig c;
	c.width = ArgInt(argc, argv, "-w", 1440);
	c.height = ArgInt(argc, argv, "-h", 1080);
	const char *fps = Arg(argc, argv, "-fps", "1");
	const char *slash = strchr(fps, '/');
	UINT32 num = strtoul(fps, NULL, 10), den = slash ? strtoul(slash + 1, NULL, 10) : 1;
	UINT32 scale = ArgInt(argc, argv, "-scale", 1);
	c.fpsNum = num * scale;
	c.fpsDen = den;
	c.bitrate = ArgInt(argc, argv, "-b", 93000) * scale;
	c.profile = ArgInt(argc, argv, "-p", 100);
	c.rateControl = ArgInt(argc, argv, "-rc", -1);
	c.hiddenMode = ArgInt(argc, argv, "-hidden", -1);
	c.qp = ArgInt(argc, argv, "-qp", -1);
	c.vbvBytes = ArgInt(argc, argv, "-vbv", 0);
	c.lowLatency = ArgFlag(argc, argv, "-ll");
	int frames = ArgInt(argc, argv, "-n", 60), segments = ArgInt(argc, argv, "-s", 1), noise = ArgInt(argc, argv, "-noise", 2);
	c.gop = ArgInt(argc, argv, "-gop", frames);
	const char *prefix = Arg(argc, argv, "-o", nullptr);
	const char *input = Arg(argc, argv, "-in", nullptr);

	HRESULT hr = MFStartup(MF_VERSION, MFSTARTUP_LITE);
	if (FAILED(hr)) { printf("MFStartup 0x%08lX\n", (unsigned long)hr); return hr; }
	Encoder encoder;
	double t0 = NowMs();
	hr = encoder.Open(c);
	printf("Open: %.0f ms\n", NowMs() - t0);
	if (FAILED(hr)) return hr;

	DWORD size = c.width * c.height * 3 / 2;
	std::vector<BYTE> picture(size);
	int nudge = ArgInt(argc, argv, "-nudge", -1);
	int halve = ArgInt(argc, argv, "-halve", 0);
	FILE *in = input ? fopen(input, "rb") : nullptr;
	if (input && !in) { printf("Cannot open %s\n", input); return E_FAIL; }

	LONGLONG duration = 10000000LL * den / (num * scale);	// the times follow the rate the encoder is told
	LONGLONG time = 0;
	for (int s = 0; s < segments; s++)
	{
		FILE *file = nullptr;
		if (prefix)
		{
			char path[MAX_PATH];
			sprintf_s(path, sizeof(path), "%s-%02d.h264", prefix, s);
			file = fopen(path, "wb");
			if (file) fwrite(encoder.Header().data(), 1, encoder.Header().size(), file);
		}
		DWORD total = 0, first = 0, largest = 0;
		int out = 0, keys = 0, late = 0;
		double encodeMs = 0, worst = 0;
		std::vector<EncodedFrame> done;
		int budget = ArgInt(argc, argv, "-budget", 0);
		if (budget) encoder.StartSegment(budget, frames);
		for (int f = 0; f < frames; f++, time += duration)
		{
			Beat(30000);
			if (!in) Synthetic(picture.data(), c.width, c.height, s * frames + f, noise);
			else if (fread(picture.data(), 1, size, in) != size)
			{
				fseek(in, 0, SEEK_SET);
				if (fread(picture.data(), 1, size, in) != size) return E_FAIL;
			}
			if (nudge >= 0 && s && f == nudge) encoder.SetBitrate(s & 1 ? c.bitrate / 100 * 97 : c.bitrate);
			if (halve && f == halve) encoder.SetBitrate(c.bitrate / 2);
			if (halve && f == 0 && s) encoder.SetBitrate(c.bitrate);
			double t = NowMs();
			hr = encoder.Encode(picture.data(), time, duration, f == 0, done, 500);
			t = NowMs() - t;
			encodeMs += t;
			if (t > worst) worst = t;
			if (FAILED(hr)) return hr;
			if (hr == S_FALSE) { late++; if (verbose) printf("frame %d: no output\n", f); }
			for (EncodedFrame &e : done)
			{
				DWORD n = (DWORD)e.data.size();
				if (verbose) printf("frame %d: %lu bytes%s, %.0f ms\n", f, n, e.key ? " KEY" : "", t);
				if (file) fwrite(e.data.data(), 1, n, file);
				if (out == 0) first = n; else if (n > largest) largest = n;
				total += n;
				out++;
				if (e.key) keys++;
			}
			done.clear();
		}
		if (file) fclose(file);
		printf("segment %d: %d frames, %d keyframes, %d without output, %lu bytes (first %lu, largest other %lu), %.1f ms per frame, worst %.0f\n",
			s, out, keys, late, total, first, largest, encodeMs / frames, worst);
	}
	std::vector<EncodedFrame> rest;
	encoder.Drain(rest);
	printf("drain: %u frames\n", (unsigned)rest.size());
	encoder.Close();
	return S_OK;
}
