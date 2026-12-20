#pragma once

static const int VIDEO_WIDTH = 1440, VIDEO_HEIGHT = 1080;

struct WhiteBalance { double red, blue; };	// gains, green = 1

struct FrameStats
{
	double level;		// brightness, 0 to 1: the square of the mean square root, so that a lamp or a window weighs less
	double red, blue;	// white balance gains that make the picture neutral; 0: too dark to say
};

// Raw frame to NV12, VIDEO_WIDTH x VIDEO_HEIGHT, BT.709, 16-235
void DevelopInit();
void DevelopSetOrder(BOOL redFirst);	// TRUE: GRBG, FALSE (default): GBRG
FrameStats DevelopPrepare(const BYTE *raw);	// unpacks, measures
void DevelopRender(const WhiteBalance &balance, BYTE *nv12);	// the frame of the last DevelopPrepare
