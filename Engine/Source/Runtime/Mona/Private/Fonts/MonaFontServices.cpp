#include "Fonts/MonaFontServices.h"
#include "Styling/MonaTextStyle.h"
#include "Fonts/FontFormatCache.h"
#include "Fonts/FontRasterCache.h"
#include "Fonts/ShapedTextCache.h"
#include "Fonts/MonaTextMetrics.h"
#include "Rendering/MonaDrawElements.h"

#include "Logging/LogMacros.h"
#include "Rendering/MonaFontContext.h"
#include "Misc/StringConvert.h"

#if defined(_WIN32)
#include "Fonts/WindowsGlyphAtlas.h"
#include <Windows.h>
#include <icu.h>
#include <d2d1.h>
#include <dwrite.h>
#include <wincodec.h>
#include <wrl/client.h>
#elif defined(__APPLE__)
#include "Fonts/MacOSFontBackend.h"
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

		struct FWindowsTextRun final : FShapedGlyphSequence
		{
			ComPtr<IDWriteTextLayout> Layout;
			FVector2f Origin;
			auto BuildCaretStops() const -> void override;
		};

		auto FWindowsTextRun::BuildCaretStops() const -> void
		{
			const auto Content = StringUtils::Utf8ToWide(Source);
			const float X = Origin.x;
			// Intersect shaping clusters with Unicode grapheme boundaries. A fallback
			// face can split one emoji sequence into several DirectWrite hits.
			UErrorCode Error = U_ZERO_ERROR;
			std::unique_ptr<UBreakIterator, decltype(&ubrk_close)> Breaks(ubrk_open(UBRK_CHARACTER, nullptr,
				reinterpret_cast<const UChar*>(Content.data()), int32(Content.size()), &Error), ubrk_close);
			Clusters.push_back({0, X, X, 0});
			size_t Byte = 0;
			float Leading = X;
			for (UINT32 Pos = 0; Pos < Content.size();)
			{
				DWRITE_HIT_TEST_METRICS Hit{};
				float End, Top;
				if (FAILED(Layout->HitTestTextPosition(Pos, TRUE, &End, &Top, &Hit)) || !Hit.length) break;
				if (Clusters.back().Byte == Byte)
					Leading = X + Hit.left + ((Hit.bidiLevel & 1) ? Hit.width : 0);
				if (!Pos) Clusters.front().Leading = Clusters.front().Trailing = Leading;
				Pos += Hit.length;
				Byte += FromUTF16(std::string_view(Source).substr(Byte), Hit.length);
				if (U_SUCCESS(Error) && Breaks && !ubrk_isBoundary(Breaks.get(), Pos)) continue;
				Clusters.push_back({Byte, Leading, X + End, Clusters.back().Advance + std::abs(X + End - Leading)});
			}
		}

		class FWindowsFontBackend
		{
			// Destroy COM objects before releasing our apartment reference.
			FApartment Apartment;
			ComPtr<IDWriteFactory> Write;
			ComPtr<IWICImagingFactory> Imaging;
			ComPtr<ID2D1Factory> Draw;
			FRasterTarget Scratch;
			ComPtr<FWindowsGlyphAtlas> Atlas;
			ComPtr<IDWriteFontCollection> Families;
			TFontFormatCache<ComPtr<IDWriteTextFormat>> Formats;

			auto ResolveFormat(const FMonaTextStyle& Style) -> IDWriteTextFormat*
			{
				if (const auto* Cached = Formats.Find(Style)) return Cached->Get();
				const auto Family = StringUtils::Utf8ToWide(Style.Family);
				UINT32 Index = 0;
				BOOL Found = FALSE;
				if (Families) Families->FindFamilyName(Family.c_str(), &Index, &Found);
				ComPtr<IDWriteTextFormat> Format;
				if (FAILED(Write->CreateTextFormat(Found ? Family.c_str() : L"Segoe UI", Families.Get(),
					static_cast<DWRITE_FONT_WEIGHT>(Style.Weight), DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
					Style.FontSize, L"zh-CN", &Format))
					|| FAILED(Format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP))) return nullptr;
				return Formats.Add(Style, std::move(Format)).Get();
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
			auto IsReady() const -> bool { return Draw.Get() != nullptr; }
			auto Shape(std::string_view Text, const FMonaTextStyle& Style) -> std::shared_ptr<FShapedGlyphSequence>;
			auto Rasterize(const FWindowsTextRun& Run, float Raster, FVector2f PixelOffset, FMonaTextLayout& Out) -> bool;
		};

		auto FWindowsFontBackend::Shape(std::string_view Text, const FMonaTextStyle& Style)
			-> std::shared_ptr<FShapedGlyphSequence>
		{
			if (!Style.IsValid()) return {};
			auto* Format = ResolveFormat(Style);
			if (!Format) return {};
			ComPtr<IDWriteTextLayout> Layout;
			const auto Content = StringUtils::Utf8ToWide(Text);
			// No wrapping or trimming. Use a zero layout box so overhangs report
			// ink relative to the origin without subtracting a large sentinel.
			if (FAILED(Write->CreateTextLayout(Content.data(), static_cast<UINT32>(Content.size()), Format,
				0, 0, &Layout))) return {};
			if (Style.LineHeight && FAILED(Layout->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM,
				Style.LineHeight, Style.Baseline))) return {};

			DWRITE_TEXT_METRICS Metrics{};
			DWRITE_OVERHANG_METRICS Ink{};
			if (FAILED(Layout->GetMetrics(&Metrics)) || FAILED(Layout->GetOverhangMetrics(&Ink))) return {};
			float X = std::ceil(std::max(0.f, Ink.left));
			float Y = std::ceil(std::max(0.f, Ink.top));
			DWRITE_LINE_METRICS First{};
			std::vector<DWRITE_LINE_METRICS> Lines;
			if (Metrics.lineCount > 1) Lines.resize(Metrics.lineCount);
			auto* Line = Lines.empty() ? &First : Lines.data();
			UINT32 Count = 0;
			if (FAILED(Layout->GetLineMetrics(Line, Metrics.lineCount, &Count))) return {};
			auto Result = std::make_shared<FWindowsTextRun>();
			Result->Advance = Metrics.widthIncludingTrailingWhitespace;
			Result->Baseline = Y + Line->baseline;
			Result->InkMin = {X - Ink.left, Y - Ink.top};
			Result->InkMax = {X + Metrics.layoutWidth + Ink.right, Y + Metrics.layoutHeight + Ink.bottom};
			Result->Size.x = std::max(1.f, std::ceil(std::max(X + Result->Advance, Result->InkMax.x)));
			Result->Size.y = std::max(1.f, std::ceil(std::max(Y + Metrics.height, Result->InkMax.y)));
			Result->Layout = std::move(Layout);
			Result->Origin = {X, Y};
			return Result;
		}

		auto FWindowsFontBackend::Rasterize(const FWindowsTextRun& Run, float Raster, FVector2f PixelOffset, FMonaTextLayout& Out) -> bool
		{
			const auto& Layout = Run.Layout;
			// A partial run needs the original shaping context but only its visible ink.
			if (Out.Size == Run.Size)
			{
				if (!Atlas)
				{
					Atlas = Microsoft::WRL::Make<FWindowsGlyphAtlas>();
					if (Atlas && SUCCEEDED(Write->CreateRenderingParams(&Atlas->Params)))
						Atlas->Surface = CreateTarget(FWindowsGlyphAtlas::Tile, FWindowsGlyphAtlas::Tile);
				}
				if (Atlas && Atlas->Draw(*Layout.Get(), Run.Origin.x, Run.Origin.y, Raster, Out)) return true;
				if (Atlas && !Atlas->Surface.Target) Atlas.Reset();
			}

			auto Mask = std::make_shared<FMonaTextMask>();
			Mask->Width = static_cast<uint32>(Out.PixelSize.x);
			Mask->Height = static_cast<uint32>(Out.PixelSize.y);
			Out.Mask = Mask;
			// Keep one software target for changing labels. Large masks never grow it.
			constexpr uint32 ScratchWidth = 256, ScratchHeight = 64;
			const bool Reuse = Mask->Width <= ScratchWidth && Mask->Height <= ScratchHeight;
			FRasterTarget Temporary;
			auto& Surface = Reuse ? Scratch : Temporary;
			if (!Surface.Target)
			{
				Surface = Reuse ? CreateTarget(ScratchWidth, ScratchHeight) : CreateTarget(Mask->Width, Mask->Height);
				if (!Surface.Target) return false;
			}
			auto& Target = Surface.Target;
			Mask->Pixels.resize(Mask->Width * Mask->Height);
			// Scale the draw at 96 DPI to match physical glyph origins in the atlas.
			Target->SetTransform(D2D1::Matrix3x2F(Raster, 0, 0, Raster, -PixelOffset.x, -PixelOffset.y));
			Target->BeginDraw();
			Target->Clear(D2D1::ColorF(0.f, 0.f, 0.f, 0.f));
			Target->DrawTextLayout({Run.Origin.x, Run.Origin.y}, Layout.Get(), Surface.Brush.Get());
			if (FAILED(Target->EndDraw()) || !Surface.ReadCoverage(Mask->Width, Mask->Height, Mask->Pixels.data()))
			{
				Surface = {};
				return false;
			}
			return true;
		}
	}

	using FPlatformFontBackend = FWindowsFontBackend;
	using FPlatformSequence = FWindowsTextRun;
#elif defined(__APPLE__)
	using FPlatformFontBackend = FMacOSFontBackend;
	using FPlatformSequence = FMacOSTextRun;
#endif

#if defined(_WIN32) || defined(__APPLE__)
	struct FMonaFontContext::FBackend : FPlatformFontBackend
	{
		FShapedTextCache Sequences;
		FFontRasterCache Rasters;
#if defined(_WIN32)
		const DWORD Owner = GetCurrentThreadId();
		~FBackend() { require(Owner == GetCurrentThreadId()); }
#endif
	};
#endif

	auto WarmUpFonts() -> void
	{
#if defined(_WIN32)
		if (!ShapeText("A", FMonaTextStyle{}))
			DURIN_WARN("Mona font warmup failed. The next text request will retry.");
#endif
	}

	auto ShapeText(std::string_view Text, const FMonaTextStyle& Style)
		-> FShapedGlyphSequencePtr
	{
#if defined(_WIN32) || defined(__APPLE__)
		auto Context = FMonaFontContext::Current();
		if (!Context) return {};
		if (!Context->Backend)
		{
			auto Backend = std::make_shared<FMonaFontContext::FBackend>();
			if (!Backend->IsReady()) return {};
			Context->Backend = std::move(Backend);
		}
		auto& Sequences = Context->Backend->Sequences;
		if (auto Cached = Sequences.Find(Text, Style)) return Cached;
		auto Run = Context->Backend->Shape(Text, Style);
		if (Run)
		{
			Run->Owner = Context;
			Run->Source = Text;
			Sequences.Add(Run, Style);
		}
		return Run;
#else
		return {};
#endif
	}

	auto FShapedGlyphSequence::IsCurrent() const -> bool
	{
		const auto Context = Owner.lock();
		return Context && Context == FMonaFontContext::Current();
	}

	auto ResolveTextCoverage(const FShapedGlyphSequencePtr& Sequence, float Scale, FVector2f Offset,
		FVector2f Pixels, FVector2f Extent) -> std::shared_ptr<const FMonaTextLayout>
	{
#if defined(_WIN32) || defined(__APPLE__)
		if (!Sequence->IsCurrent()) return {};
		auto& Backend = *FMonaFontContext::Current()->Backend;
		return Backend.Rasters.Resolve(Sequence, Scale, Offset, Pixels, Extent, [&](FMonaTextLayout& Result) {
			// Only ShapeText binds the current provider to a sequence.
			return Backend.Rasterize(static_cast<const FPlatformSequence&>(*Sequence), std::max(1.f, Scale), Offset, Result);
		});
#else
		return {};
#endif
	}
}
