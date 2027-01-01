#pragma once

#include "CoreMinimal.h"
#include "Styling/MonaTextStyle.h"

#include "Fonts/WindowsGlyphAtlas.h"
#include "Fonts/MonaTextMetrics.h"
#include "Misc/StringConvert.h"
#include "gtest/gtest.h"

namespace Durin::Tests
{
	// Use a fresh DirectWrite layout and draw the entire string in one operation.
	// Only the target extent comes from the widget under test.
	inline auto DrawReference(FMonaDrawElement& Element, const std::string& Text, const FMonaTextStyle& Style) -> void
	{
		using Microsoft::WRL::ComPtr;
		FMonaTextLayout Measured;
		if (const auto* Run = Element.GetShapedText())
		{
			Measured.Size = Run->Sequence->Size;
			Measured.Scale = Run->Scale;
			Measured.PixelSize = {std::ceil(Measured.Size.x * Run->Scale), std::ceil(Measured.Size.y * Run->Scale)};
		}
		else
		{
			ASSERT_TRUE(Element.GetText());
			Measured = *Element.GetText();
		}
		ComPtr<IDWriteFactory> Write;
		ASSERT_HRESULT_SUCCEEDED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
			reinterpret_cast<IUnknown**>(Write.GetAddressOf())));
		ComPtr<IDWriteTextFormat> Format;
		ASSERT_HRESULT_SUCCEEDED(Write->CreateTextFormat(StringUtils::Utf8ToWide(Style.Family).c_str(), nullptr,
			static_cast<DWRITE_FONT_WEIGHT>(Style.Weight), DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
			Style.FontSize, L"zh-CN", &Format));
		ASSERT_HRESULT_SUCCEEDED(Format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP));
		const auto String = StringUtils::Utf8ToWide(Text);
		ComPtr<IDWriteTextLayout> Layout;
		ASSERT_HRESULT_SUCCEEDED(Write->CreateTextLayout(String.data(), UINT32(String.size()), Format.Get(),
			Measured.Size.x, Measured.Size.y, &Layout));
		DWRITE_OVERHANG_METRICS Ink{};
		ASSERT_HRESULT_SUCCEEDED(Layout->GetOverhangMetrics(&Ink));
		ComPtr<IWICImagingFactory> Imaging;
		ASSERT_HRESULT_SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&Imaging)));
		ComPtr<ID2D1Factory> Draw;
		ASSERT_HRESULT_SUCCEEDED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, Draw.GetAddressOf()));
		auto Mask = std::make_shared<FMonaTextMask>();
		Mask->Width = uint32(Measured.PixelSize.x);
		Mask->Height = uint32(Measured.PixelSize.y);
		Mona::FRasterTarget Surface;
		ASSERT_HRESULT_SUCCEEDED(Imaging->CreateBitmap(Mask->Width, Mask->Height, GUID_WICPixelFormat32bppPBGRA,
			WICBitmapCacheOnLoad, &Surface.Bitmap));
		const auto Props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
			D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
		ASSERT_HRESULT_SUCCEEDED(Draw->CreateWicBitmapRenderTarget(Surface.Bitmap.Get(), Props, &Surface.Target));
		ASSERT_HRESULT_SUCCEEDED(Surface.Target->CreateSolidColorBrush(D2D1::ColorF(D2D1::ColorF::White), &Surface.Brush));
		const float Scale = Measured.PixelSize == Measured.Size ? 1.f : Measured.Scale;
		Surface.Target->SetTransform(D2D1::Matrix3x2F::Scale(Scale, Scale));
		Surface.Target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
		Surface.Target->BeginDraw();
		Surface.Target->Clear(D2D1::ColorF(0.f, 0.f, 0.f, 0.f));
		Surface.Target->DrawTextLayout({std::ceil(std::max(0.f, Ink.left)), std::ceil(std::max(0.f, Ink.top))},
			Layout.Get(), Surface.Brush.Get());
		ASSERT_HRESULT_SUCCEEDED(Surface.Target->EndDraw());
		Mask->Pixels.resize(size_t(Mask->Width) * Mask->Height);
		ASSERT_TRUE(Surface.ReadCoverage(Mask->Width, Mask->Height, Mask->Pixels.data()));
		Element.Payload = std::make_shared<FMonaTextLayout>(FMonaTextLayout{Measured.Size, Measured.Scale, Measured.PixelSize, Mask});
	}
}
