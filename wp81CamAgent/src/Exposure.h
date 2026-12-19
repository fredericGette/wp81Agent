#pragma once

// Our own exposure: longer up to 1 s, then ISO up to 400, then longer up to 6 s, then ISO up to 1600.
class Exposure
{
public:
	Exposure() { Split(); }
	int Us() const { return us; }
	int Iso() const { return iso; }
	// level: FrameStats::level of a settled frame. TRUE: Us() and Iso() changed
	BOOL Follow(double level);
	void Set(int newUs, int newIso) { product = (double)newUs * newIso / 100; us = newUs; iso = newIso; }

private:
	void Split();
	double product = 20000;	// microseconds at ISO 100
	int us = 0, iso = 0;
};
