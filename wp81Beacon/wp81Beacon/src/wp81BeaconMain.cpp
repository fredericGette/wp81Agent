#include "wp81BeaconMain.h"
#include "Common/DirectXHelper.h"

using namespace wp81Beacon;
using namespace Microsoft::WRL;
using namespace Microsoft::WRL::Wrappers;
using namespace ABI::Windows::Phone::Devices::Notification;
using namespace ABI::Windows::System::Display;

static const unsigned PERIOD_MS = 60000;
static const unsigned SIGNAL_MS = 3000;
// White then black, 200 ms each: 2.5 flashes per second. Keep it below 3 per second (photosensitive epilepsy).
static const unsigned FLASH_MS = 200;

wp81BeaconMain::wp81BeaconMain(const std::shared_ptr<DX::DeviceResources>& deviceResources) :
	m_deviceResources(deviceResources),
	m_start(GetTickCount64()),
	m_signals(0),
	m_signal(false)
{
	m_deviceResources->RegisterDeviceNotify(this);
	m_text = std::unique_ptr<IdleText>(new IdleText(m_deviceResources));
	m_siren = std::unique_ptr<Siren>(new Siren(SIGNAL_MS));

	ComPtr<IVibrationDeviceStatics> vibrationStatics;
	HRESULT hr = ABI::Windows::Foundation::GetActivationFactory(
		HStringReference(RuntimeClass_Windows_Phone_Devices_Notification_VibrationDevice).Get(), &vibrationStatics);
	if (SUCCEEDED(hr)) hr = vibrationStatics->GetDefault(&m_vibration);
	DX::Log("Vibration device: hr=0x%08X", (unsigned)hr);

	// Keeps the screen on and unlocked while the app is visible. The system releases it when the app is suspended, and
	// restores it when it's resumed.
	ComPtr<IInspectable> instance;
	hr = RoActivateInstance(HStringReference(RuntimeClass_Windows_System_Display_DisplayRequest).Get(), &instance);
	if (SUCCEEDED(hr)) hr = instance.As(&m_displayRequest);
	if (SUCCEEDED(hr)) hr = m_displayRequest->RequestActive();
	DX::Log("Display request: hr=0x%08X", (unsigned)hr);
}

wp81BeaconMain::~wp81BeaconMain()
{
	m_deviceResources->RegisterDeviceNotify(nullptr);
}

void wp81BeaconMain::StartSignal()
{
	m_signal = true;
	DX::Log("Signal %u", ++m_signals);
	m_siren->Play();
	if (m_vibration)
	{
		ABI::Windows::Foundation::TimeSpan duration;
		duration.Duration = SIGNAL_MS * 10000LL;	// 100 ns units
		HRESULT hr = m_vibration->Vibrate(duration);
		if (FAILED(hr)) DX::Log("Vibrate: hr=0x%08X", (unsigned)hr);
	}
}

void wp81BeaconMain::StopSignal()
{
	m_signal = false;
	m_siren->Stop();
	if (m_vibration) m_vibration->Cancel();
}

void wp81BeaconMain::Update()
{
	const bool signal = (GetTickCount64() - m_start) % PERIOD_MS < SIGNAL_MS;
	if (signal && !m_signal) StartSignal();
	else if (!signal && m_signal) StopSignal();
}

void wp81BeaconMain::Render()
{
	auto context = m_deviceResources->GetD3DDeviceContext();
	auto viewport = m_deviceResources->GetScreenViewport();
	context->RSSetViewports(1, &viewport);
	ID3D11RenderTargetView* const targets[1] = { m_deviceResources->GetBackBufferRenderTargetView() };
	context->OMSetRenderTargets(1, targets, nullptr);
	const bool white = m_signal && (GetTickCount64() - m_start) % PERIOD_MS / FLASH_MS % 2 == 0;
	context->ClearRenderTargetView(targets[0], white ? DirectX::Colors::White : DirectX::Colors::Black);
	if (!m_signal) m_text->Render();
}

void wp81BeaconMain::Suspend()
{
	StopSignal();
	m_siren->Suspend();
}

// Signals again at once.
void wp81BeaconMain::Resume()
{
	m_siren->Resume();
	m_start = GetTickCount64();
}

void wp81BeaconMain::OnDeviceLost()
{
	m_text->ReleaseDeviceDependentResources();
}

void wp81BeaconMain::OnDeviceRestored()
{
	m_text->CreateDeviceDependentResources();
}
