#pragma once
// Before the camera is opened. keep: the filters stay on. fix: ReleaseSamples frees the leaked samples.
HRESULT HookStillFilter(BOOL keep, BOOL fix);
extern volatile LONG stillFlushes, stillForgotten, stillPictures;
extern double stillFilterMs;
void ReleaseSamples();	// after each photo
