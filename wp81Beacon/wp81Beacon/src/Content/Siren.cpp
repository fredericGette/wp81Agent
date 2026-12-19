#include "Siren.h"
#include "../Common/DirectXHelper.h"

using namespace wp81Beacon;

static const unsigned SAMPLE_RATE = 44100;

Siren::Siren(unsigned milliseconds) :
	m_master(nullptr),
	m_source(nullptr)
{
	// 1900 Hz and 2700 Hz, 150 ms each: the small speaker is loudest in this range. The clipped sine is louder than a pure one.
	const unsigned count = SAMPLE_RATE / 1000 * milliseconds;
	const unsigned toneLength = SAMPLE_RATE * 150 / 1000;
	m_samples.resize(count);
	float phase = 0.0f;
	for (unsigned i = 0; i < count; i++)
	{
		const float frequency = (i / toneLength) % 2 ? 2700.0f : 1900.0f;
		phase += 6.2831853f * frequency / SAMPLE_RATE;
		if (phase > 6.2831853f) phase -= 6.2831853f;
		float value = sinf(phase) * 3.0f;
		if (value > 1.0f) value = 1.0f;
		if (value < -1.0f) value = -1.0f;
		m_samples[i] = (int16_t)(value * 32000.0f);
	}

	WAVEFORMATEX format = {};
	format.wFormatTag = WAVE_FORMAT_PCM;
	format.nChannels = 1;
	format.nSamplesPerSec = SAMPLE_RATE;
	format.wBitsPerSample = 16;
	format.nBlockAlign = 2;
	format.nAvgBytesPerSec = SAMPLE_RATE * 2;

	HRESULT hr = XAudio2Create(&m_xaudio, 0, XAUDIO2_DEFAULT_PROCESSOR);
	if (SUCCEEDED(hr)) hr = m_xaudio->CreateMasteringVoice(&m_master);
	if (SUCCEEDED(hr)) hr = m_xaudio->CreateSourceVoice(&m_source, &format);
	DX::Log("Siren: hr=0x%08X", (unsigned)hr);
}

Siren::~Siren()
{
	if (m_source) m_source->DestroyVoice();
	if (m_master) m_master->DestroyVoice();
}

void Siren::Play()
{
	if (m_source == nullptr) return;
	Stop();
	XAUDIO2_BUFFER buffer = {};
	buffer.Flags = XAUDIO2_END_OF_STREAM;
	buffer.AudioBytes = (UINT32)(m_samples.size() * sizeof(int16_t));
	buffer.pAudioData = (const BYTE*)m_samples.data();
	HRESULT hr = m_source->SubmitSourceBuffer(&buffer);
	if (SUCCEEDED(hr)) hr = m_source->Start(0);
	if (FAILED(hr)) DX::Log("Siren: play hr=0x%08X", (unsigned)hr);
}

void Siren::Stop()
{
	if (m_source == nullptr) return;
	m_source->Stop(0);
	m_source->FlushSourceBuffers();
}

void Siren::Suspend()
{
	Stop();
	if (m_xaudio) m_xaudio->StopEngine();
}

void Siren::Resume()
{
	if (m_xaudio) m_xaudio->StartEngine();
}
