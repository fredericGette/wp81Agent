#pragma once

#include "../pch.h"
#include <xaudio2.h>

namespace wp81Beacon
{
	// Two-tone siren at full amplitude, generated once and played with XAudio2.
	// The volume of the phone itself is set by wp81Agent. An audio error is logged and leaves the app silent.
	class Siren
	{
	public:
		Siren(unsigned milliseconds);
		~Siren();
		void Play();
		void Stop();
		void Suspend();
		void Resume();

	private:
		std::vector<int16_t> m_samples;
		Microsoft::WRL::ComPtr<IXAudio2> m_xaudio;
		IXAudio2MasteringVoice* m_master;
		IXAudio2SourceVoice* m_source;
	};
}
