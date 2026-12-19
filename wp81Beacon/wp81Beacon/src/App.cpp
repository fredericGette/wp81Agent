#include "App.h"
#include "Common/DirectXHelper.h"

using namespace wp81Beacon;

using namespace Microsoft::WRL;
using namespace Microsoft::WRL::Wrappers;
using namespace ABI::Windows::ApplicationModel;
using namespace ABI::Windows::ApplicationModel::Core;
using namespace ABI::Windows::ApplicationModel::Activation;
using namespace ABI::Windows::UI::Core;
using namespace ABI::Windows::Foundation;
using namespace ABI::Windows::Graphics::Display;

// The main function is only used to initialize our IFrameworkView class.
// C++/CX equivalent: [Platform::MTAThread] int main(Platform::Array<Platform::String^>^)
int main()
{
	RoInitializeWrapper roInit(RO_INIT_MULTITHREADED);
	DX::ThrowIfFailed(roInit);

	DX::Log("wp81Beacon started");

	ComPtr<ICoreApplication> coreApplication;
	DX::ThrowIfFailed(GetActivationFactory(HStringReference(RuntimeClass_Windows_ApplicationModel_Core_CoreApplication).Get(), &coreApplication));

	ComPtr<Direct3DApplicationSource> direct3DApplicationSource = Make<Direct3DApplicationSource>();
	DX::ThrowIfFailed(coreApplication->Run(direct3DApplicationSource.Get()));
	return 0;
}

IFACEMETHODIMP Direct3DApplicationSource::CreateView(IFrameworkView** view)
{
	return Make<App>().CopyTo(view);
}

App::App() :
	m_windowClosed(false),
	m_windowVisible(true)
{
}

// The first method called when the IFrameworkView is being created.
IFACEMETHODIMP App::Initialize(ICoreApplicationView* applicationView)
{
	// Register event handlers for app lifecycle. This example includes Activated, so that we
	// can make the CoreWindow active and start rendering on the window.
	EventRegistrationToken token;

	DX::ThrowIfFailed(applicationView->add_Activated(
		Callback<__FITypedEventHandler_2_Windows__CApplicationModel__CCore__CCoreApplicationView_Windows__CApplicationModel__CActivation__CIActivatedEventArgs>(
			this, &App::OnActivated).Get(),
		&token));

	ComPtr<ICoreApplication> coreApplication;
	DX::ThrowIfFailed(GetActivationFactory(HStringReference(RuntimeClass_Windows_ApplicationModel_Core_CoreApplication).Get(), &coreApplication));

	DX::ThrowIfFailed(coreApplication->add_Suspending(
		Callback<__FIEventHandler_1_Windows__CApplicationModel__CSuspendingEventArgs>(this, &App::OnSuspending).Get(),
		&token));

	DX::ThrowIfFailed(coreApplication->add_Resuming(
		Callback<__FIEventHandler_1_IInspectable>(this, &App::OnResuming).Get(),
		&token));

	// At this point we have access to the device.
	// We can create the device-dependent resources.
	m_deviceResources = std::make_shared<DX::DeviceResources>();
	return S_OK;
}

// Called when the CoreWindow object is created (or re-created).
IFACEMETHODIMP App::SetWindow(ICoreWindow* window)
{
	m_window = window;

	EventRegistrationToken token;

	DX::ThrowIfFailed(window->add_VisibilityChanged(
		Callback<__FITypedEventHandler_2_Windows__CUI__CCore__CCoreWindow_Windows__CUI__CCore__CVisibilityChangedEventArgs>(
			this, &App::OnVisibilityChanged).Get(),
		&token));

	DX::ThrowIfFailed(window->add_Closed(
		Callback<__FITypedEventHandler_2_Windows__CUI__CCore__CCoreWindow_Windows__CUI__CCore__CCoreWindowEventArgs>(
			this, &App::OnWindowClosed).Get(),
		&token));

	ComPtr<IDisplayInformationStatics> displayInformationStatics;
	DX::ThrowIfFailed(GetActivationFactory(HStringReference(RuntimeClass_Windows_Graphics_Display_DisplayInformation).Get(), &displayInformationStatics));

	DX::ThrowIfFailed(displayInformationStatics->add_DisplayContentsInvalidated(
		Callback<__FITypedEventHandler_2_Windows__CGraphics__CDisplay__CDisplayInformation_IInspectable>(
			this, &App::OnDisplayContentsInvalidated).Get(),
		&token));

	// SizeChanged, DpiChanged and OrientationChanged are not handled on Windows Phone (same as the template).

	m_deviceResources->SetWindow(window);
	return S_OK;
}

// Initializes scene resources, or loads a previously saved app state.
IFACEMETHODIMP App::Load(HSTRING /*entryPoint*/)
{
	if (m_main == nullptr)
	{
		m_main = std::unique_ptr<wp81BeaconMain>(new wp81BeaconMain(m_deviceResources));
	}
	return S_OK;
}

// This method is called after the window becomes active.
IFACEMETHODIMP App::Run()
{
	ComPtr<ICoreDispatcher> dispatcher;
	DX::ThrowIfFailed(m_window->get_Dispatcher(&dispatcher));

	while (!m_windowClosed)
	{
		if (m_windowVisible)
		{
			DX::ThrowIfFailed(dispatcher->ProcessEvents(CoreProcessEventsOption_ProcessAllIfPresent));

			m_main->Update();
			m_main->Render();
			m_deviceResources->Present();
			Sleep(30);	// nothing moves on the screen
		}
		else
		{
			DX::ThrowIfFailed(dispatcher->ProcessEvents(CoreProcessEventsOption_ProcessOneAndAllPending));
		}
	}
	return S_OK;
}

// Required for IFrameworkView.
// Terminate events do not cause Uninitialize to be called. It will be called if your IFrameworkView
// class is torn down while the app is in the foreground.
IFACEMETHODIMP App::Uninitialize()
{
	return S_OK;
}

// Application lifecycle event handlers.

HRESULT App::OnActivated(ICoreApplicationView* applicationView, IActivatedEventArgs* /*args*/)
{
	// Run() won't start until the CoreWindow is activated.
	ComPtr<ICoreWindow> window;
	DX::ThrowIfFailed(applicationView->get_CoreWindow(&window));
	return window->Activate();
}

HRESULT App::OnSuspending(IInspectable* /*sender*/, ISuspendingEventArgs* /*args*/)
{
	DX::Log("Suspending");

	if (m_main) m_main->Suspend();
	m_deviceResources->Trim();
	return S_OK;
}

HRESULT App::OnResuming(IInspectable* /*sender*/, IInspectable* /*args*/)
{
	DX::Log("Resuming");

	if (m_main) m_main->Resume();
	return S_OK;
}

// Window event handlers.

HRESULT App::OnVisibilityChanged(ICoreWindow* /*sender*/, IVisibilityChangedEventArgs* args)
{
	boolean visible;
	DX::ThrowIfFailed(args->get_Visible(&visible));
	m_windowVisible = visible != 0;
	return S_OK;
}

HRESULT App::OnWindowClosed(ICoreWindow* /*sender*/, ICoreWindowEventArgs* /*args*/)
{
	m_windowClosed = true;
	return S_OK;
}

// DisplayInformation event handlers.

HRESULT App::OnDisplayContentsInvalidated(IDisplayInformation* /*sender*/, IInspectable* /*args*/)
{
	m_deviceResources->ValidateDevice();
	return S_OK;
}
