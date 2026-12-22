#include "Fonts/MonaFontServices.h"

#include "Logging/LogMacros.h"
#include "Misc/StringConvert.h"
#include "Rendering/MonaReview.h"
#include "Widgets/MControls.h"

#if defined(_WIN32)
#include <Windows.h>
#include <d2d1.h>
#include <dwrite.h>
#include <wincodec.h>
#include <wrl/client.h>
#endif

namespace Durin::Mona
{
#if defined(_WIN32)
	namespace
	{
		using Microsoft::WRL::ComPtr;

		// Match the UI thread's file dialogs. A host may already own a different apartment.
		struct FApartment
		{
			HRESULT Result = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
			~FApartment() { if (SUCCEEDED(Result)) CoUninitialize(); }
		};

		class FWindowsFontBackend
		{
			// Destroy COM objects before releasing our apartment reference.
			FApartment Apartment;
			ComPtr<IDWriteFactory> Write;
			ComPtr<IWICImagingFactory> Imaging;
			ComPtr<ID2D1Factory> Draw;

		public:
			FWindowsFontBackend()
			{
				if (FAILED(Apartment.Result) && Apartment.Result != RPC_E_CHANGED_MODE) return;
				if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
					reinterpret_cast<IUnknown**>(Write.GetAddressOf())))) return;
				if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
					IID_PPV_ARGS(&Imaging)))) return;
				D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, Draw.GetAddressOf());
			}

			DURIN_NONCOPYABLE(FWindowsFontBackend)
			auto Shape(const std::string& Text, const FMonaStyle& Style) const -> std::shared_ptr<const FMonaTextMask>;
		};

		thread_local std::optional<FWindowsFontBackend> Backend;

		auto FWindowsFontBackend::Shape(const std::string& Text, const FMonaStyle& Style) const
			-> std::shared_ptr<const FMonaTextMask>
		{
			if (!Draw) return {};
			ComPtr<IDWriteTextFormat> Format;
			ComPtr<IDWriteTextLayout> Layout;
			const auto Content = StringUtils::Utf8ToWide(Text);
			if (FAILED(Write->CreateTextFormat(StringUtils::Utf8ToWide(Style.Family).c_str(), nullptr, DWRITE_FONT_WEIGHT_NORMAL,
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

			ComPtr<IWICBitmap> Bitmap;
			ComPtr<ID2D1RenderTarget> Target;
			ComPtr<ID2D1SolidColorBrush> Brush;
			const auto Props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
				D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
			if (FAILED(Imaging->CreateBitmap(Mask->Width, Mask->Height, GUID_WICPixelFormat32bppPBGRA,
					WICBitmapCacheOnLoad, &Bitmap))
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
	}
#endif

	auto FMonaFontServices::Initialize() -> void
	{
#if defined(_WIN32)
		const double Start = Review::Now();
		// Exercise the software target as well as the factories before the first widget measures.
		if (!Backend.emplace().Shape("A", FMonaStyle{}))
		{
			Backend.reset();
			DURIN_WARN("Mona font warmup failed. Labels will retry with scoped resources.");
		}
		if (Review::CaptureSurfaces) DURIN_INFO("Mona review font startup {} ms", Review::Now() - Start);
#endif
	}

	auto FMonaFontServices::Shutdown() -> void
	{
#if defined(_WIN32)
		Backend.reset();
#endif
	}

	auto FMonaFontServices::Shape(const std::string& Text, const FMonaStyle& Style)
		-> std::shared_ptr<const FMonaTextMask>
	{
#if defined(_WIN32)
		if (Backend) return Backend->Shape(Text, Style);
		// Standalone widget roots can measure before application creation.
		return FWindowsFontBackend{}.Shape(Text, Style);
#else
		return {};
#endif
	}
}
