// Raw 2600x1948 (RAW10, GBRG or GRBG) to NV12 1440x1080, on two threads. The sensor regulates its black level and removes its defects.

#include "stdafx.h"
#include <vector>
#include "RawCapture.h"
#include "Develop.h"

static const int PW = RAW_WIDTH / 2, PH = RAW_HEIGHT / 2;	// a colour plane
static const int BLACK = 64;		// SMIA data_pedestal
static const double SHADING = 0.9;	// light lost in the corners: gain 1 + SHADING there
static const double GAIN = 1.5;		// before the gamma curve
// Colour matrix, Q8: rows R, G, B
static const int M[3][3] = { { 400, -120, -24 }, { -60, 390, -74 }, { -10, -130, 396 } };

static std::vector<UINT16> planes[4];	// GBRG: G (rows with B), B, R, G (rows with R). GRBG: G, R, B, G
static BOOL redFirst;			// GRBG
static BYTE gamma[4096];
// Horizontal interpolation, for the planes whose first pixel is at x = 0 and at x = 1
static int columnIndex[2][VIDEO_WIDTH];
static int columnWeight[2][VIDEO_WIDTH];	// Q8, of the next pixel
static int columnShade[VIDEO_WIDTH];		// Q10

struct Task
{
	int stage, part;
	const BYTE *raw;
	BYTE *out;
	int red, blue;	// Q8
};

void DevelopInit()
{
	for (auto &plane : planes) plane.assign((size_t)PW * PH, 0);
	for (int i = 0; i < 4096; i++)
	{
		double v = i * GAIN / 4096;
		// The brightest part is compressed instead of cut
		if (v > 0.7) v = 1 - 0.3 * exp(-(v - 0.7) / 0.3);
		v = v <= 0.0031308 ? 12.92 * v : 1.055 * pow(v, 1 / 2.4) - 0.055;
		gamma[i] = (BYTE)(v * 255 + 0.5);
	}
	for (int x = 0; x < VIDEO_WIDTH; x++)
	{
		double centre = (x + 0.5) * RAW_WIDTH / VIDEO_WIDTH - 0.5;
		for (int odd = 0; odd < 2; odd++)
		{
			double p = (centre - odd) / 2;
			if (p < 0) p = 0;
			if (p > PW - 1.01) p = PW - 1.01;
			columnIndex[odd][x] = (int)p;
			columnWeight[odd][x] = (int)((p - (int)p) * 256);
		}
		double d = (2.0 * x - VIDEO_WIDTH) / VIDEO_WIDTH;
		columnShade[x] = (int)(1024 * SHADING * d * d * 0.64);	// 0.64 + 0.36 = 1 in the corners
	}
}

void DevelopSetOrder(BOOL first) { redFirst = first; }

static void Unpack(const BYTE *raw, int y0, int y1)
{
	for (int y = y0; y < y1; y++)
	{
		for (int k = 0; k < 2; k++)
		{
			const BYTE *p = raw + (size_t)(y * 2 + k) * RAW_STRIDE;
			UINT16 *a = &planes[k * 2][(size_t)y * PW], *b = &planes[k * 2 + 1][(size_t)y * PW];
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

// An isolated pixel far above its 4 neighbours of the same colour takes the value of the brightest one: the hot pixels that the sensor
// doesn't know. The threshold follows the brightness, so that the grain of a bright area isn't touched.
static void HotPixels(int y0, int y1)
{
	for (auto &plane : planes)
		for (int y = y0 < 1 ? 1 : y0; y < (y1 > PH - 1 ? PH - 1 : y1); y++)
		{
			UINT16 *p = &plane[(size_t)y * PW];
			const UINT16 *up = p - PW, *down = p + PW;
			for (int x = 1; x < PW - 1; x++)
			{
				int v = p[x];
				if (v <= p[x - 1] + 16 || v <= p[x + 1] + 16) continue;	// nearly always
				int most = p[x - 1] > p[x + 1] ? p[x - 1] : p[x + 1];
				if (up[x] > most) most = up[x];
				if (down[x] > most) most = down[x];
				if (v > most + 16 + ((most - BLACK) >> 2)) p[x] = (UINT16)most;
			}
		}
}

// A row of a plane at the height of an output row (first pixel of the plane at raw row "odd"), then at the output columns. Q4, without black.
static void Row(const UINT16 *plane, double centre, int oddY, int oddX, short *temp, int *out)
{
	double p = (centre - oddY) / 2;
	if (p < 0) p = 0;
	if (p > PH - 1.01) p = PH - 1.01;
	int y = (int)p, w = (int)((p - y) * 256);
	const UINT16 *a = plane + (size_t)y * PW, *b = a + PW;
	for (int x = 0; x < PW; x++) temp[x] = (short)(((a[x] * (256 - w) + b[x] * w) >> 4) - BLACK * 16);
	const int *index = columnIndex[oddX], *weight = columnWeight[oddX];
	for (int x = 0; x < VIDEO_WIDTH; x++) out[x] = temp[index[x]] * (256 - weight[x]) + temp[index[x] + 1] * weight[x];	// Q12
}

static inline int Clamp12(int v) { return v < 0 ? 0 : v > 4095 ? 4095 : v; }

static void Render(const Task &t, int y0, int y1)
{
	short temp[PW];
	static const int W = VIDEO_WIDTH;
	std::vector<int> rows(W * 4);
	int *g1 = rows.data(), *p1 = g1 + W, *p2 = p1 + W, *g2 = p2 + W;
	int *b = redFirst ? p2 : p1, *r = redFirst ? p1 : p2;
	for (int y = y0; y < y1; y++)
	{
		double centre = (y + 0.5) * RAW_HEIGHT / VIDEO_HEIGHT - 0.5;
		Row(planes[0].data(), centre, 0, 0, temp, g1);
		Row(planes[1].data(), centre, 0, 1, temp, p1);
		Row(planes[2].data(), centre, 1, 0, temp, p2);
		Row(planes[3].data(), centre, 1, 1, temp, g2);
		double d = (2.0 * y - VIDEO_HEIGHT) / VIDEO_HEIGHT;
		int rowShade = 1024 + (int)(1024 * SHADING * d * d * 0.36);
		for (int x = 0; x < W; x++)
		{
			int shade = rowShade + columnShade[x];
			// 0 to 959 x 16 -> 0 to 4095 (x 4.27 / 16), with the shading and the white balance
			int green = ((g1[x] + g2[x]) >> 9) * shade >> 10, red = ((r[x] >> 8) * shade >> 10) * t.red >> 8, blue = ((b[x] >> 8) * shade >> 10) * t.blue >> 8;
			green = green * 273 >> 10;
			red = red * 273 >> 10;
			blue = blue * 273 >> 10;
			// All three saturate together: a lamp stays white
			green = green > 4095 ? 4095 : green;
			red = red > 4095 ? 4095 : red;
			blue = blue > 4095 ? 4095 : blue;
			r[x] = Clamp12((red * M[0][0] + green * M[0][1] + blue * M[0][2]) >> 8);
			g1[x] = Clamp12((red * M[1][0] + green * M[1][1] + blue * M[1][2]) >> 8);
			b[x] = Clamp12((red * M[2][0] + green * M[2][1] + blue * M[2][2]) >> 8);
		}
		for (int x = 0; x < W; x++) { r[x] = gamma[r[x]]; g1[x] = gamma[g1[x]]; b[x] = gamma[b[x]]; }
		BYTE *luma = t.out + (size_t)y * W;
		for (int x = 0; x < W; x++) luma[x] = (BYTE)((47 * r[x] + 157 * g1[x] + 16 * b[x] + 4224) >> 8);
		if (y & 1) continue;
		BYTE *chroma = t.out + (size_t)W * VIDEO_HEIGHT + (size_t)(y / 2) * W;
		for (int x = 0; x < W; x += 2)
		{
			int red = r[x] + r[x + 1], green = g1[x] + g1[x + 1], blue = b[x] + b[x + 1];
			chroma[x] = (BYTE)((-26 * red - 86 * green + 112 * blue + 65792) >> 9);
			chroma[x + 1] = (BYTE)((112 * red - 102 * green - 10 * blue + 65792) >> 9);
		}
	}
}

static DWORD WINAPI Work(LPVOID param)
{
	const Task &t = *(const Task *)param;
	int total = t.stage != 1 ? PH : VIDEO_HEIGHT, half = total / 2 & ~1;
	int y0 = t.part ? half : 0, y1 = t.part ? total : half;
	if (t.stage == 0) Unpack(t.raw, y0, y1);
	else if (t.stage == 2) HotPixels(y0, y1);
	else Render(t, y0, y1);
	return 0;
}

static void RunTask(Task t)
{
	t.part = 0;
	Task other = t;
	other.part = 1;
	HANDLE thread = CreateThread(nullptr, 0, Work, &other, 0, nullptr);
	Work(&t);
	if (thread) { WaitForSingleObject(thread, INFINITE); CloseHandle(thread); }
	else Work(&other);
}

FrameStats DevelopPrepare(const BYTE *raw)
{
	Task t = {};
	t.raw = raw;
	RunTask(t);
	t.stage = 2;
	RunTask(t);

	const std::vector<UINT16> &redPlane = planes[redFirst ? 1 : 2], &bluePlane = planes[redFirst ? 2 : 1];
	FrameStats stats = {};
	double roots = 0, red = 0, green = 0, blue = 0;
	int n = 0, neutral = 0;
	for (int y = 4; y < PH - 4; y += 6)
		for (int x = 4; x < PW - 4; x += 6, n++)
		{
			size_t i = (size_t)y * PW + x;
			int g = (planes[0][i] + planes[3][i]) / 2 - BLACK, r = redPlane[i] - BLACK, b = bluePlane[i] - BLACK;
			if (g > 0) roots += sqrt((double)g);
			// For the white balance: neither dark nor saturated, and a colour that a lamp or the sky can give to a grey surface
			if (g < 24 || g > 700 || r > 800 || b > 800) continue;
			double wr = (double)g / (r < 1 ? 1 : r), wb = (double)g / (b < 1 ? 1 : b);
			if (wr < 0.75 || wr > 2.3 || wb < 1.1 || wb > 3 || wr * wb < 1.7 || wr * wb > 3.4) continue;
			red += (double)r / g;
			blue += (double)b / g;
			green += 1;
			neutral++;
		}
	double mean = roots / n;
	stats.level = mean * mean / (1023 - BLACK);
	if (neutral > n / 50) { stats.red = green / red; stats.blue = green / blue; }
	return stats;
}

void DevelopRender(const WhiteBalance &balance, BYTE *nv12)
{
	Task t = {};
	t.stage = 1;
	t.out = nv12;
	t.red = (int)(balance.red * 256);
	t.blue = (int)(balance.blue * 256);
	RunTask(t);
}
