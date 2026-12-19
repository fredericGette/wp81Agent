#pragma once

// Continuous recording in segments of a minute, <dir>\YYYYMMDD\YYYYMMDD-HHMMSS.mp4, until stopRequested (or seconds, if not 0).
// recordStage, to measure the heat of each part: 1 = camera only, 2 = camera and Develop, 0 = all.
extern int recordStage;
// Prints only what is unusual (wp81Agent writes the output to its log, on the card)
extern BOOL recordQuiet;
// The first segment of each quarter of an hour also gets a thumbnail, .jpg next to the .mp4.
// fixedUs: exposure, 0 = automatic. onFile: each finished segment, with the last exposure.
// S_FALSE: it must be started again, the process has grown too much.
HRESULT RecordSegments(const wchar_t *dir, DWORD seconds, int fixedUs, int fixedIso, void (*onFile)(const wchar_t *path, int us, int iso));
