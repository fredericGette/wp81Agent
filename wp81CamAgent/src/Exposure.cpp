#include "stdafx.h"
#include "Exposure.h"

static const double TARGET = 0.085;			// FrameStats::level
static const double SHORTEST = 50, ONE_SECOND = 980000;	// with the 1 s frame length of RawCapture.cpp
static const double LONGEST = 5750000;			// 6 s from one frame to the next
static const double LOW_ISO = 4, HIGH_ISO = 16;		// x ISO 100

void Exposure::Split()
{
	double e = product, gain = 1;
	if (e > ONE_SECOND) { gain = e / ONE_SECOND; e = ONE_SECOND; }
	if (gain > LOW_ISO) { gain = LOW_ISO; e = product / gain; }
	if (e > LONGEST) { e = LONGEST; gain = product / e; }
	if (e > 10000)
	{
		// Whole periods of the light of 50 Hz lamps; the gain makes up for the rest
		double whole = floor(e / 10000) * 10000;
		gain *= e / whole;
		e = whole;
	}
	us = (int)e;
	iso = (int)(gain * 100 + 0.5);
	if (iso > HIGH_ISO * 100) iso = (int)(HIGH_ISO * 100);
}

BOOL Exposure::Follow(double level)
{
	double factor = TARGET / (level < 0.0005 ? 0.0005 : level);
	if (factor > 0.8 && factor < 1.25) return FALSE;
	// A saturated picture, or a black one, doesn't tell how far it is: several steps
	if (factor > 32) factor = 32;
	if (factor < 0.1) factor = 0.1;
	double before = product;
	product *= factor;
	if (product < SHORTEST) product = SHORTEST;
	if (product > LONGEST * HIGH_ISO) product = LONGEST * HIGH_ISO;
	if (product == before) return FALSE;
	Split();
	return TRUE;
}
