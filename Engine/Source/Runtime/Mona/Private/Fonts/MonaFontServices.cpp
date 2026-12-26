#include "Fonts/MonaFontServices.h"

#include "Logging/LogMacros.h"
#include "Misc/StringConvert.h"
#include "Rendering/MonaReview.h"
#include "Styling/MonaStyle.h"

#if defined(_WIN32)
#include "Fonts/WindowsGlyphAtlas.h"
#include <Windows.h>
#include <d2d1.h>
#include <dwrite.h>
#include <wincodec.h>
#include <wrl/client.h>
#elif defined(__APPLE__)
#include "Fonts/MacOSFontBackend.h"
#endif

namespace Durin::Mona
{
	namespace Review
	{
		thread_local FTextProbe* TextProbe = nullptr;
		FTextProbe::FTextProbe() : Previous(std::exchange(TextProbe, this)) {}
		FTextProbe::~FTextProbe() { TextProbe = Previous; }
	}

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
			FRasterTarget Scratch;
			ComPtr<FWindowsGlyphAtlas> RegularAtlas, LargeAtlas;
			ComPtr<IDWriteFontCollection> Families;
			struct FFormat
			{
				std::string Family;
				float Size;
				uint16 Weight;
				ComPtr<IDWriteTextFormat> Value;
			};
			std::vector<FFormat> Formats;

			auto ResolveFormat(const FMonaTextStyle& Style) -> IDWriteTextFormat*
			{
				for (const auto& Entry : Formats)
					if (Entry.Size == Style.FontSize && Entry.Weight == Style.Weight && Entry.Family == Style.Family)
						return Entry.Value.Get();
				const auto Family = StringUtils::Utf8ToWide(Style.Family);
				UINT32 Index = 0;
				BOOL Found = FALSE;
				if (Families) Families->FindFamilyName(Family.c_str(), &Index, &Found);
				ComPtr<IDWriteTextFormat> Format;
				if (FAILED(Write->CreateTextFormat(Found ? Family.c_str() : L"Segoe UI", Families.Get(),
					static_cast<DWRITE_FONT_WEIGHT>(Style.Weight), DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
					Style.FontSize, L"zh-CN", &Format))
					|| FAILED(Format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP))) return nullptr;
				if (Formats.size() == 16) Formats.erase(Formats.begin());
				Formats.push_back({Style.Family, Style.FontSize, Style.Weight, std::move(Format)});
				return Formats.back().Value.Get();
			}

			auto CreateTarget(uint32 Width, uint32 Height) const -> FRasterTarget
			{
				FRasterTarget Result;
				const auto Props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
					D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
				if (FAILED(Imaging->CreateBitmap(Width, Height, GUID_WICPixelFormat32bppPBGRA,
						WICBitmapCacheOnLoad, &Result.Bitmap))
					|| FAILED(Draw->CreateWicBitmapRenderTarget(Result.Bitmap.Get(), Props, &Result.Target))
					|| FAILED(Result.Target->CreateSolidColorBrush(D2D1::ColorF(D2D1::ColorF::White), &Result.Brush))) return {};
				Result.Target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
				return Result;
			}

		public:
			FWindowsFontBackend()
			{
				if (FAILED(Apartment.Result) && Apartment.Result != RPC_E_CHANGED_MODE) return;
				if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
					reinterpret_cast<IUnknown**>(Write.GetAddressOf())))) return;
				if (FAILED(Write->GetSystemFontCollection(&Families))) return;
				if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
					IID_PPV_ARGS(&Imaging)))) return;
				D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, Draw.GetAddressOf());
			}

			DURIN_NONCOPYABLE(FWindowsFontBackend)
			auto Shape(const std::string& Text, const FMonaTextStyle& Style, float Scale,
				std::vector<FCaretStop>* Stops = nullptr) -> std::shared_ptr<const FMonaTextLayout>;
		};

		thread_local std::optional<FWindowsFontBackend> Backend;

		auto FWindowsFontBackend::Shape(const std::string& Text, const FMonaTextStyle& Style, float Scale, std::vector<FCaretStop>* Stops)
			-> std::shared_ptr<const FMonaTextLayout>
		{
			if (!Draw || !Style.IsValid()) return {};
			auto* Format = ResolveFormat(Style);
			if (!Format) return {};
			ComPtr<IDWriteTextLayout> Layout;
			const auto Content = StringUtils::Utf8ToWide(Text);
			if (FAILED(Write->CreateTextLayout(Content.data(), static_cast<UINT32>(Content.size()), Format,
				4096, 1024, &Layout))) return {};
			auto SetLineMetrics = [&](float Factor) {
				return Style.LineHeight == 0 || SUCCEEDED(Layout->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM,
					Style.LineHeight * Factor, Style.Baseline * Factor));
			};
			if (!SetLineMetrics(1)) return {};

			DWRITE_TEXT_METRICS Metrics{};
			DWRITE_OVERHANG_METRICS Ink{};
			if (FAILED(Layout->GetMetrics(&Metrics)) || FAILED(Layout->GetOverhangMetrics(&Ink))) return {};
			float X = std::ceil(std::max(0.f, Ink.left));
			float Y = std::ceil(std::max(0.f, Ink.top));
			if (Stops)
			{
				// Map DirectWrite clusters to UTF-8 before raster scaling. Whitespace has no atlas quads.
				Stops->push_back({0, X});
				size_t Byte = 0;
				for (UINT32 Pos = 0; Pos < Content.size();)
				{
					DWRITE_HIT_TEST_METRICS Hit{};
					float Right, Top;
					if (FAILED(Layout->HitTestTextPosition(Pos, TRUE, &Right, &Top, &Hit)) || !Hit.length)
					{
						Stops->clear();
						break;
					}
					Pos += Hit.length;
					for (UINT32 Units = 0; Units < Hit.length && Byte < Text.size();)
					{
						Units += static_cast<uint8>(Text[Byte]) >= 0xf0 ? 2 : 1;
						do { ++Byte; } while (Byte < Text.size() && (Text[Byte] & 0xc0) == 0x80);
					}
					Stops->push_back({Byte, X + Right});
				}
			}
			auto Result = std::make_shared<FMonaTextLayout>();
			Result->Size.x = std::clamp(std::ceil(X + std::max(Metrics.widthIncludingTrailingWhitespace,
				Metrics.layoutWidth + Ink.right)), 1.f, 4096.f);
			Result->Size.y = std::clamp(std::ceil(Y + std::max(Metrics.height,
				Metrics.layoutHeight + Ink.bottom)), 1.f, 1024.f);
			Result->Scale = Scale;
			Result->PixelSize = Result->Size;
			float RasterSize = Style.FontSize;
			// Keep logical metrics stable. Rasterize at the device size when it fits the mask budget.
			if (Scale > 1 && Result->Size.x * Scale <= 4096 && Result->Size.y * Scale <= 1024)
			{
				RasterSize *= Scale;
				if (!SetLineMetrics(Scale)) return {};
				if (FAILED(Layout->SetFontSize(RasterSize, {0, static_cast<UINT32>(Content.size())}))) return {};
				Result->PixelSize = {std::ceil(Result->Size.x * Scale), std::ceil(Result->Size.y * Scale)};
				X *= Scale;
				Y *= Scale;
			}
			if (Backend && Style.bUseGlyphAtlas)
			{
				// Keep large glyphs from evicting the regular page during monitor changes.
				constexpr float RegularEmPixels = 72.f;
				auto& Atlas = RasterSize > RegularEmPixels ? LargeAtlas : RegularAtlas;
				if (!Atlas)
				{
					Atlas = Microsoft::WRL::Make<FWindowsGlyphAtlas>();
					if (Atlas && SUCCEEDED(Write->CreateRenderingParams(&Atlas->Params)))
						Atlas->Surface = CreateTarget(FWindowsGlyphAtlas::Tile, FWindowsGlyphAtlas::Tile);
				}
				if (Atlas && Atlas->Draw(*Layout.Get(), X, Y, *Result)) return Result;
				if (Atlas && !Atlas->Surface.Target) Atlas.Reset();
			}

			auto Mask = std::make_shared<FMonaTextMask>();
			Mask->Width = static_cast<uint32>(Result->PixelSize.x);
			Mask->Height = static_cast<uint32>(Result->PixelSize.y);
			Result->Mask = Mask;
			// Keep one software target for changing labels. Large masks never grow it.
			constexpr uint32 ScratchWidth = 256, ScratchHeight = 64;
			const bool Reuse = Backend && Mask->Width <= ScratchWidth && Mask->Height <= ScratchHeight;
			FRasterTarget Temporary;
			auto& Surface = Reuse ? Scratch : Temporary;
			if (!Surface.Target)
			{
				Surface = Reuse ? CreateTarget(ScratchWidth, ScratchHeight) : CreateTarget(Mask->Width, Mask->Height);
				if (!Surface.Target) return {};
			}
			auto& Target = Surface.Target;
			Mask->Pixels.resize(Mask->Width * Mask->Height);
			Target->BeginDraw();
			Target->Clear(D2D1::ColorF(0.f, 0.f, 0.f, 0.f));
			Target->DrawTextLayout({X, Y}, Layout.Get(), Surface.Brush.Get());
			if (FAILED(Target->EndDraw()) || !Surface.ReadCoverage(Mask->Width, Mask->Height, Mask->Pixels.data()))
			{
				Surface = {};
				return {};
			}
			return Result;
		}
	}
#endif

	auto FMonaFontServices::Initialize() -> void
	{
#if defined(_WIN32)
		const double Start = Review::Now();
		// Exercise the software target as well as the factories before the first widget measures.
		if (!Backend.emplace().Shape("A", FMonaTextStyle{}, 1))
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

	auto FMonaFontServices::Shape(const std::string& Text, const FMonaTextStyle& Style, float Scale, std::vector<FCaretStop>* Stops)
		-> std::shared_ptr<const FMonaTextLayout>
	{
		if (Stops) Stops->clear();
#if defined(_WIN32) || defined(__APPLE__)
		auto* Probe = Review::TextProbe;
		const double Start = Probe ? FTime::Seconds() : 0;
		// Standalone widget roots can measure before application creation.
#if defined(__APPLE__)
		auto Result = ShapeMacOSText(Text, Style, Scale, Stops);
#else
		auto Result = Backend ? Backend->Shape(Text, Style, Scale, Stops)
			: FWindowsFontBackend{}.Shape(Text, Style, Scale, Stops);
#endif
		if (Probe)
		{
			++Probe->Shapes;
			Probe->ShapeSeconds += FTime::Seconds() - Start;
		}
		return Result;
#else
		return {};
#endif
	}
}
