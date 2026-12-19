// Volume of the phone, with PhoneAudio.dll (see Lumia520/content/libraries/phoneaudio.md).

#include "common.h"

struct AudioEndpoint
{
	DWORD type;
	DWORD padding;
	LONGLONG id;
};

typedef HRESULT(WINAPI* GetVolumeByTypeFn)(DWORD type, AudioEndpoint* endpoint, float* volume);
typedef HRESULT(WINAPI* SetContextualVolumeFn)(AudioEndpoint endpoint, DWORD type, float volume);
typedef HRESULT(WINAPI* IsMutedFn)(BOOL* muted);
typedef HRESULT(WINAPI* SetMuteFn)(BOOL mute);

static GetVolumeByTypeFn g_get;
static SetContextualVolumeFn g_set;
static IsMutedFn g_isMuted;
static SetMuteFn g_setMute;

static bool LoadPhoneAudio()
{
	static HMODULE dll = nullptr;
	if (!dll)
	{
		dll = LoadLibraryExW(L"C:\\Windows\\System32\\PhoneAudio.dll", nullptr, 0);
		if (!dll) { Log("Volume: PhoneAudio.dll error %lu", GetLastError()); return false; }
		g_get = (GetVolumeByTypeFn)GetProcAddress(dll, "PhoneAudioGetVolumeByType");
		g_set = (SetContextualVolumeFn)GetProcAddress(dll, "PhoneAudioSetContextualVolume");
		g_isMuted = (IsMutedFn)GetProcAddress(dll, "PhoneAudioIsMuted");
		g_setMute = (SetMuteFn)GetProcAddress(dll, "PhoneAudioSetMute");
	}
	return g_get && g_set && g_isMuted && g_setMute;
}

bool VolumeGet(DWORD type, float& volume)
{
	AudioEndpoint endpoint = {};
	volume = 0;
	HRESULT hr = LoadPhoneAudio() ? g_get(type, &endpoint, &volume) : E_NOTIMPL;
	Log("Volume: type %lu = %.3f, endpoint %lu, hr=0x%08X", type, volume, endpoint.type, (unsigned)hr);
	return SUCCEEDED(hr);
}

bool VolumeSet(DWORD type, float volume)
{
	AudioEndpoint endpoint = {};
	float current = 0;
	if (!LoadPhoneAudio()) return false;
	HRESULT hr = g_get(type, &endpoint, &current);
	if (SUCCEEDED(hr)) hr = g_set(endpoint, type, volume);
	if (FAILED(hr)) Log("Volume: type %lu to %.3f hr=0x%08X", type, volume, (unsigned)hr);
	return SUCCEEDED(hr);
}

bool VolumeMute(BOOL mute, BOOL* previous)
{
	if (!LoadPhoneAudio()) return false;
	if (previous && FAILED(g_isMuted(previous))) *previous = FALSE;
	HRESULT hr = g_setMute(mute);
	if (FAILED(hr)) Log("Volume: mute %d hr=0x%08X", mute, (unsigned)hr);
	return SUCCEEDED(hr);
}

// Types: 0 ringer and notifications, 1 media.
void VolumeMaximum(VolumeSaved& saved)
{
	saved.valid = VolumeGet(0, saved.volume[0]) && VolumeGet(1, saved.volume[1]);
	bool ok = VolumeMute(FALSE, &saved.muted);
	ok = VolumeSet(0, VOLUME_MAX) && ok;
	ok = VolumeSet(1, VOLUME_MAX) && ok;
	Log("Volume maximum: %s", ok ? "OK" : "failed");
}

void VolumeRestore(const VolumeSaved& saved)
{
	if (!saved.valid) return;
	VolumeSet(0, saved.volume[0]);
	VolumeSet(1, saved.volume[1]);
	if (saved.muted) VolumeMute(TRUE, nullptr);
	Log("Volume restored");
}
