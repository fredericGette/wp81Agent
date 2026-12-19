#pragma once
#include <vector>

// The raw frames of the back sensor, without a stop, through wp81rawcam.sys (from wp81RawCamDump). No other camera session at the same time.
static const int RAW_WIDTH = 2600, RAW_HEIGHT = 1948, RAW_STRIDE = 3256;	// MIPI RAW10, GBRG

struct RawFrame
{
	std::vector<BYTE> data;
	double time = 0;	// NowMs(), end of the exposure
	BOOL settled = FALSE;	// taken with the last exposure asked
};

// Sensor in standby between two frames (less heat). To be set before RawOpen.
extern BOOL rawStandby;

double NowMs();

HRESULT RawOpen(int us, int iso);
// S_FALSE: nothing within the time
HRESULT RawWait(RawFrame *frame, DWORD timeoutMs);
void RawSetExposure(int us, int iso);	// seen 2 or 3 frames later
void RawClose();
