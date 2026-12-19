#include "IdleText.h"
#include "../Common/DirectXHelper.h"

using namespace wp81Beacon;

static const wchar_t TEXT_IDLE[] = L"Beacon\n\nTo stop it, hold the Back button and close this app in the task switcher.";

IdleText::IdleText(const std::shared_ptr<DX::DeviceResources>& deviceResources) :
	m_deviceResources(deviceResources)
{
	DX::ThrowIfFailed(m_deviceResources->GetDWriteFactory()->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
		DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 26.0f, L"en-US", &m_textFormat));
	DX::ThrowIfFailed(m_textFormat->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER));
	DX::ThrowIfFailed(m_textFormat->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER));
	CreateDeviceDependentResources();
}

void IdleText::CreateDeviceDependentResources()
{
	DX::ThrowIfFailed(m_deviceResources->GetD2DDeviceContext()->CreateSolidColorBrush(D2D1::ColorF(D2D1::ColorF::White), &m_brush));
}

void IdleText::ReleaseDeviceDependentResources()
{
	m_brush.Reset();
}

void IdleText::Render()
{
	ID2D1DeviceContext* context = m_deviceResources->GetD2DDeviceContext();
	DX::Size size = m_deviceResources->GetLogicalSize();
	context->BeginDraw();
	context->SetTransform(m_deviceResources->GetOrientationTransform2D());
	context->DrawText(TEXT_IDLE, (UINT32)wcslen(TEXT_IDLE), m_textFormat.Get(),
		D2D1::RectF(20.0f, 0.0f, size.Width - 20.0f, size.Height), m_brush.Get());
	// D2DERR_RECREATE_TARGET: the device is lost, handled by the next Present.
	HRESULT hr = context->EndDraw();
	if (hr != D2DERR_RECREATE_TARGET) DX::ThrowIfFailed(hr);
}
