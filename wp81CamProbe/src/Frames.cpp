#include "stdafx.h"
#include <vector>
#include "Frames.h"

// One plane of interleaved channels (1: Y, 2: UV)
static void ScalePlane(const BYTE *in, int inWidth, int inHeight, BYTE *out, int outWidth, int outHeight, int channels)
{
	// Horizontal weights, 8 bits, sum 256 for each output pixel
	struct Span { int first, count; int offset; };
	std::vector<Span> spans(outWidth);
	std::vector<UINT16> weights;
	for (int x = 0; x < outWidth; x++)
	{
		double a = (double)x * inWidth / outWidth, b = (double)(x + 1) * inWidth / outWidth;
		int first = (int)a, last = (int)ceil(b) - 1;
		if (last >= inWidth) last = inWidth - 1;
		spans[x] = { first, last - first + 1, (int)weights.size() };
		int sum = 0;
		for (int i = first; i <= last; i++)
		{
			double cover = (i + 1 < b ? i + 1 : b) - (i > a ? i : a);
			int w = (int)(cover * 256 * outWidth / inWidth + 0.5);
			weights.push_back((UINT16)w);
			sum += w;
		}
		weights.back() = (UINT16)(weights.back() + 256 - sum);
	}
	std::vector<UINT32> row(outWidth * channels), acc(outWidth * channels);
	double rowScale = 256.0 * outHeight / inHeight;
	int done = -1;	// input row held in "row"
	for (int y = 0; y < outHeight; y++)
	{
		double a = (double)y * inHeight / outHeight, b = (double)(y + 1) * inHeight / outHeight;
		int first = (int)a, last = (int)ceil(b) - 1;
		if (last >= inHeight) last = inHeight - 1;
		memset(acc.data(), 0, acc.size() * sizeof(UINT32));
		int sum = 0;
		for (int r = first; r <= last; r++)
		{
			if (r != done)
			{
				const BYTE *src = in + (size_t)r * inWidth * channels;
				for (int x = 0; x < outWidth; x++)
				{
					const Span &s = spans[x];
					const UINT16 *w = &weights[s.offset];
					for (int c = 0; c < channels; c++)
					{
						const BYTE *p = src + s.first * channels + c;
						UINT32 v = 0;
						for (int i = 0; i < s.count; i++) v += w[i] * p[i * channels];
						row[x * channels + c] = v;
					}
				}
				done = r;
			}
			double cover = (r + 1 < b ? r + 1 : b) - (r > a ? r : a);
			int w = r == last ? 256 - sum : (int)(cover * rowScale + 0.5);
			sum += w;
			UINT32 *d = acc.data();
			const UINT32 *s = row.data();
			for (int i = 0; i < outWidth * channels; i++) d[i] += s[i] * w;
		}
		BYTE *o = out + (size_t)y * outWidth * channels;
		const UINT32 *s = acc.data();
		for (int i = 0; i < outWidth * channels; i++) o[i] = (BYTE)((s[i] + 32768) >> 16);
	}
}

void ScaleNv12(const BYTE *in, int inWidth, int inHeight, BYTE *out, int outWidth, int outHeight)
{
	ScalePlane(in, inWidth, inHeight, out, outWidth, outHeight, 1);
	ScalePlane(in + (size_t)inWidth * inHeight, inWidth / 2, inHeight / 2, out + (size_t)outWidth * outHeight, outWidth / 2, outHeight / 2, 2);
}

int MeanLuma(const BYTE *p, int width, int height)
{
	UINT64 sum = 0;
	UINT32 n = 0;
	for (int y = 0; y < height; y += 8)
		for (int x = 0; x < width; x += 8, n++) sum += p[(size_t)y * width + x];
	return n ? (int)(sum / n) : 0;
}
