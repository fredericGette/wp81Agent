#pragma once

#include "pch.h"
#include "Common/DeviceResources.h"
#include "wp81BeaconMain.h"

namespace wp81Beacon
{
	// Main entry point for our app. Connects the app with the Windows shell and handles application lifecycle events.
	// Plain C++ equivalent of the C++/CX "ref class App sealed : public IFrameworkView".
	class App : public Microsoft::WRL::RuntimeClass<ABI::Windows::ApplicationModel::Core::IFrameworkView>
	{
		InspectableClass(L"wp81Beacon.App", BaseTrust)

	public:
		App();

		// IFrameworkView Methods.
		IFACEMETHODIMP Initialize(ABI::Windows::ApplicationModel::Core::ICoreApplicationView* applicationView) override;
		IFACEMETHODIMP SetWindow(ABI::Windows::UI::Core::ICoreWindow* window) override;
		IFACEMETHODIMP Load(HSTRING entryPoint) override;
		IFACEMETHODIMP Run() override;
		IFACEMETHODIMP Uninitialize() override;

	private:
		// Application lifecycle event handlers.
		HRESULT OnActivated(ABI::Windows::ApplicationModel::Core::ICoreApplicationView* applicationView, ABI::Windows::ApplicationModel::Activation::IActivatedEventArgs* args);
		HRESULT OnSuspending(IInspectable* sender, ABI::Windows::ApplicationModel::ISuspendingEventArgs* args);
		HRESULT OnResuming(IInspectable* sender, IInspectable* args);

		// Window event handlers.
		HRESULT OnVisibilityChanged(ABI::Windows::UI::Core::ICoreWindow* sender, ABI::Windows::UI::Core::IVisibilityChangedEventArgs* args);
		HRESULT OnWindowClosed(ABI::Windows::UI::Core::ICoreWindow* sender, ABI::Windows::UI::Core::ICoreWindowEventArgs* args);

		// DisplayInformation event handlers.
		HRESULT OnDisplayContentsInvalidated(ABI::Windows::Graphics::Display::IDisplayInformation* sender, IInspectable* args);

		std::shared_ptr<DX::DeviceResources> m_deviceResources;
		std::unique_ptr<wp81BeaconMain> m_main;
		Microsoft::WRL::ComPtr<ABI::Windows::UI::Core::ICoreWindow> m_window;
		bool m_windowClosed;
		bool m_windowVisible;
	};

	// Creates the IFrameworkView (C++/CX "ref class Direct3DApplicationSource").
	class Direct3DApplicationSource : public Microsoft::WRL::RuntimeClass<ABI::Windows::ApplicationModel::Core::IFrameworkViewSource>
	{
		InspectableClass(L"wp81Beacon.Direct3DApplicationSource", BaseTrust)

	public:
		IFACEMETHODIMP CreateView(ABI::Windows::ApplicationModel::Core::IFrameworkView** view) override;
	};
}
