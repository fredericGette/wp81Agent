#pragma once

// NV12, stride = width for both. Averages the pixels covered by each output pixel (exact area, fixed point).
void ScaleNv12(const BYTE *in, int inWidth, int inHeight, BYTE *out, int outWidth, int outHeight);
// Mean of the luma
int MeanLuma(const BYTE *nv12, int width, int height);
