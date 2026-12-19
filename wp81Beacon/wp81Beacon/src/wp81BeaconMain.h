#pragma once

#include "Common/DeviceResources.h"
#include "Content/IdleText.h"
#include "Content/Siren.h"

#include <windows.phone.devices.notification.h>
#include <windows.system.display.h>

namespace wp81Beacon
{
	// The beacon: 3 s of white flashes, siren and vibration at the start of every minute, until the app is closed.
	class wp81BeaconMain : public DX::IDeviceNotify
	{
	public:
		wp81BeaconMain(const std::shared_ptr<DX::DeviceResources>& deviceResources);
		~wp81BeaconMain();
		void Update();
		void Render();
		void Suspend();
		void Resume();

		// IDeviceNotify
		virtual void OnDeviceLost();
		virtual void OnDeviceRestored();

	private:
		void StartSignal();
		void StopSignal();

		std::shared_ptr<DX::DeviceResources> m_deviceResources;
		std::unique_ptr<IdleText> m_text;
		std::unique_ptr<Siren> m_siren;
		Microsoft::WRL::ComPtr<ABI::Windows::Phone::Devices::Notification::IVibrationDevice> m_vibration;
		Microsoft::WRL::ComPtr<ABI::Windows::System::Display::IDisplayRequest> m_displayRequest;
		ULONGLONG m_start;		// start of the first minute
		unsigned m_signals;		// number of signals, for the log
		bool m_signal;			// a signal is in progress
	};
}
