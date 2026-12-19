// Who keeps the photo buffers: every AddRef and Release of the MFPlat memory buffers of at least 4 MB, with its caller.

#include "stdafx.h"
#include "Probe.h"

using Microsoft::WRL::ComPtr;

typedef ULONG(STDMETHODCALLTYPE *RefFn)(IUnknown *);
static RefFn realAddRef, realRelease;
struct Call { IUnknown *object; void *caller; void *caller2; BYTE add; BYTE result; DWORD thread; };
static Call calls[6000];
static volatile LONG callCount = 0;

static BOOL Big(IUnknown *object)
{
	DWORD size = 0;
	return SUCCEEDED(((IMFMediaBuffer *)object)->GetMaxLength(&size)) && size >= 4 << 20;
}

static void Note(IUnknown *object, void *caller, BYTE add, ULONG result)
{
	LONG i = InterlockedIncrement(&callCount) - 1;
	if (i < ARRAYSIZE(calls)) calls[i] = { object, caller, nullptr, add, (BYTE)result, GetCurrentThreadId() };
}

static ULONG STDMETHODCALLTYPE HookAddRef(IUnknown *object)
{
	void *caller = __builtin_return_address(0);
	ULONG n = realAddRef(object);
	if (Big(object)) Note(object, caller, 1, n);
	return n;
}

static ULONG STDMETHODCALLTYPE HookRelease(IUnknown *object)
{
	void *caller = __builtin_return_address(0);
	BOOL big = Big(object);
	ULONG n = realRelease(object);
	if (big) Note(object, caller, 0, n);
	return n;
}

void TraceBuffers()
{
	ComPtr<IMFMediaBuffer> buffer;
	// The aligned buffers have the same class
	if (FAILED(MFCreateAlignedMemoryBuffer(5 << 20, 15, &buffer))) return;
	void **vtable = *(void ***)buffer.Get();
	printf("buffer vtable %p\n", (void *)vtable);
	DWORD old;
	if (!VirtualProtect(vtable, 12, PAGE_READWRITE, &old)) return;
	realAddRef = (RefFn)vtable[1];
	realRelease = (RefFn)vtable[2];
	vtable[1] = (void *)&HookAddRef;
	vtable[2] = (void *)&HookRelease;
	VirtualProtect(vtable, 12, old, &old);
	buffer.Detach();
	callCount = 0;
}

void PrintBufferCalls()
{
	LONG n = callCount;
	printf("%ld calls\n", n);
	for (LONG i = 0; i < n && i < ARRAYSIZE(calls); i++)
	{
		HMODULE module = NULL;
		char name[MAX_PATH] = "?";
		if (GetModuleHandleExW(6, (LPCWSTR)calls[i].caller, &module)) GetModuleFileNameA(module, name, MAX_PATH);
		const char *base = strrchr(name, '\\');
		printf("  %p %s -> %u by %s+0x%lX thread %lu\n", (void *)calls[i].object, calls[i].add ? "AddRef " : "Release", calls[i].result,
			base ? base + 1 : name, (unsigned long)((BYTE *)calls[i].caller - (BYTE *)module), calls[i].thread);
	}
	callCount = 0;
}
