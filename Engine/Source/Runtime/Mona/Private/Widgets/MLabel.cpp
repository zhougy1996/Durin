#include "Widgets/MControls.h"

#if defined(_WIN32)
#include <Windows.h>
#include <d2d1.h>
#include <dwrite.h>
#include <wincodec.h>
#include <wrl/client.h>
#endif

namespace Durin
{
	namespace
	{
#if defined(_WIN32)
		using Microsoft::WRL::ComPtr;

		auto Wide(const std::string& Text) -> std::wstring
		{
			const int Count = MultiByteToWideChar(CP_UTF8, 0, Text.c_str(), -1, nullptr, 0);
			if (!Count) return {};
			std::wstring Result(Count, L'\0');
			MultiByteToWideChar(CP_UTF8, 0, Text.c_str(), -1, Result.data(), Count);
			Result.pop_back();
			return Result;
		}

		// Use a software target so measurement and coverage work before RHI initialization.
		auto Shape(const std::string& Text, const FMonaStyle& Style) -> std::shared_ptr<const FMonaTextMask>
		{
			struct FApartment
			{
				HRESULT Result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
				~FApartment() { if (SUCCEEDED(Result)) CoUninitialize(); }
			} Apartment;
			if (FAILED(Apartment.Result) && Apartment.Result != RPC_E_CHANGED_MODE) return {};
			ComPtr<IDWriteFactory> Write;
			ComPtr<IDWriteTextFormat> Format;
			ComPtr<IDWriteTextLayout> Layout;
			const auto Content = Wide(Text);
			if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
				reinterpret_cast<IUnknown**>(Write.GetAddressOf())))
				|| FAILED(Write->CreateTextFormat(Wide(Style.Family).c_str(), nullptr, DWRITE_FONT_WEIGHT_NORMAL,
					DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, Style.FontSize, L"zh-CN", &Format))
				|| FAILED(Format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP))
				|| FAILED(Write->CreateTextLayout(Content.data(), static_cast<UINT32>(Content.size()), Format.Get(),
					4096, 1024, &Layout))) return {};

			DWRITE_TEXT_METRICS Metrics{};
			DWRITE_OVERHANG_METRICS Ink{};
			if (FAILED(Layout->GetMetrics(&Metrics)) || FAILED(Layout->GetOverhangMetrics(&Ink))) return {};
			const float X = std::ceil(std::max(0.f, Ink.left));
			const float Y = std::ceil(std::max(0.f, Ink.top));
			auto Mask = std::make_shared<FMonaTextMask>();
			Mask->Width = static_cast<uint32>(std::clamp(std::ceil(X + std::max(Metrics.widthIncludingTrailingWhitespace,
				Metrics.layoutWidth + Ink.right)), 1.f, 4096.f));
			Mask->Height = static_cast<uint32>(std::clamp(std::ceil(Y + std::max(Metrics.height,
				Metrics.layoutHeight + Ink.bottom)), 1.f, 1024.f));

			ComPtr<IWICImagingFactory> Imaging;
			ComPtr<IWICBitmap> Bitmap;
			ComPtr<ID2D1Factory> Draw;
			ComPtr<ID2D1RenderTarget> Target;
			ComPtr<ID2D1SolidColorBrush> Brush;
			const auto Props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
				D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
			if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&Imaging)))
				|| FAILED(Imaging->CreateBitmap(Mask->Width, Mask->Height, GUID_WICPixelFormat32bppPBGRA,
					WICBitmapCacheOnLoad, &Bitmap))
				|| FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, Draw.GetAddressOf()))
				|| FAILED(Draw->CreateWicBitmapRenderTarget(Bitmap.Get(), Props, &Target))
				|| FAILED(Target->CreateSolidColorBrush(D2D1::ColorF(D2D1::ColorF::White), &Brush))) return {};
			Target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
			Target->BeginDraw();
			Target->Clear(D2D1::ColorF(0.f, 0.f, 0.f, 0.f));
			Target->DrawTextLayout({X, Y}, Layout.Get(), Brush.Get());
			if (FAILED(Target->EndDraw())) return {};
			Mask->Pixels.resize(Mask->Width * Mask->Height);
			if (FAILED(Bitmap->CopyPixels(nullptr, Mask->Width * 4, Mask->Width * Mask->Height * 4,
				reinterpret_cast<BYTE*>(Mask->Pixels.data())))) return {};
			// Mona samples straight alpha and applies the foreground tint in the shader.
			for (auto& Pixel : Mask->Pixels) Pixel |= 0x00ffffffu;
			return Mask;
		}
#else
		auto Shape(const std::string&, const FMonaStyle&) -> std::shared_ptr<const FMonaTextMask> { return {}; }
#endif
	}

	MLabel::MLabel(std::string InText, FMonaStyle InStyle) : Text(std::move(InText))
	{
		SetStyle(std::move(InStyle));
	}

	auto MLabel::SetText(std::string Value) -> void
	{
		if (!CanChange() || Text == Value) return;
		Text = std::move(Value);
		Mask.reset();
		Invalidate(EMonaDirty::Layout);
	}

	auto MLabel::SetStyle(FMonaStyle Value) -> void
	{
		if (!CanChange() || Style == Value || !std::isfinite(Value.FontSize) || Value.FontSize <= 0
			|| !std::isfinite(Value.Padding) || Value.Padding < 0) return;
		const bool bFont = Style.Family != Value.Family || Style.FontSize != Value.FontSize;
		const bool bLayout = bFont || Style.Padding != Value.Padding;
		if (bFont) Mask.reset();
		Style = std::move(Value);
		Invalidate(bLayout ? EMonaDirty::Layout : EMonaDirty::Paint);
	}

	auto MLabel::ComputeDesiredSize() const -> FVector2f
	{
		if (!Mask && !Text.empty()) Mask = Shape(Text, Style);
		const float Margin = Style.Padding * 2;
		return {Margin + (Mask ? Mask->Width : 0), Margin + (Mask ? Mask->Height : 0)};
	}

	auto MLabel::OnPaint(FMonaPaintList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void
	{
		if (!Mask) return;
		const FVector2f Start = Bounds.Min + FVector2f{Style.Padding, Style.Padding};
		const FVector2f Size{static_cast<float>(Mask->Width), static_cast<float>(Mask->Height)};
		Out.push_back({.Bounds = {Start, Start + Size}, .Clip = Clip, .Color = Style.Foreground, .Text = Mask});
	}
}
