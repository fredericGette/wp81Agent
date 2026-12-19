#pragma once

#include "../pch.h"
#include "../Common/DeviceResources.h"

namespace wp81Beacon
{
	// Text shown between two signals: how to stop the beacon.
	class IdleText
	{
	public:
		IdleText(const std::shared_ptr<DX::DeviceResources>& deviceResources);
		void CreateDeviceDependentResources();
		void ReleaseDeviceDependentResources();
		void Render();

	private:
		std::shared_ptr<DX::DeviceResources> m_deviceResources;
		Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> m_brush;
		Microsoft::WRL::ComPtr<IDWriteTextFormat> m_textFormat;
	};
}
