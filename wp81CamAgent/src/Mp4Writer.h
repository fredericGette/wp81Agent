#pragma once
#include <vector>

// One H.264 track, one duration per frame, the index at the start of the file. Everything stays in memory until Save.
class Mp4Writer
{
public:
	void Start(int width, int height, const std::vector<BYTE> &header);	// SPS + PPS, Annex B
	void Add(const std::vector<BYTE> &annexB, double timeMs, BOOL key);
	// endMs: the end of the last frame. Written as <path>.tmp, then renamed: never half a file.
	HRESULT Save(const wchar_t *path, double endMs) const;
	int Frames() const { return (int)frames.size(); }
	DWORD Size() const { return (DWORD)data.size(); }

private:
	struct Frame { DWORD size; double time; BOOL key; };
	int width = 0, height = 0;
	std::vector<BYTE> sps, pps, data;
	std::vector<Frame> frames;
};
