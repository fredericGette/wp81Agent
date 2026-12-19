#pragma once

void Beat(DWORD ms);			// main.cpp: the watchdog ends the process without another call within that time
double NowMs();
void GetMemory(DWORD *privateKb, DWORD *handles);
const char *Arg(int argc, char *argv[], const char *name, const char *fallback);
int ArgInt(int argc, char *argv[], const char *name, int fallback);
BOOL ArgFlag(int argc, char *argv[], const char *name);

HRESULT ProbeEncode(int argc, char *argv[]);
HRESULT ProbePhoto(int argc, char *argv[]);
void TraceBuffers();
void PrintBufferCalls();
HRESULT ProbePreview(int argc, char *argv[]);
HRESULT ProbeRaw(int argc, char *argv[]);
HRESULT ProbeRawStream(int argc, char *argv[]);
