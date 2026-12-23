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

		// Keep one short ASCII number layout. A digit's fractional origin depends on
		// its column, so never move its coverage to a different position.
		class FDigitColumns
		{
			struct FStrip
			{
				int Key = -1;
				std::vector<uint32> Pixels;
			};
			struct FColumn
			{
				uint32 First, Last, Left, Width;
				// A prime slot count keeps changes to either decimal place distinct.
				std::array<FStrip, 17> Strips;

				auto Key(std::string_view Text) const -> int
				{
					const int A = Text[First] - '0';
					return First == Last ? A : 10 * A + (Text[Last] - '0');
				}
			};
			static constexpr size_t MaxLength = 32;
			std::string Pattern;
			std::array<float, MaxLength> Advances{};
			std::vector<FColumn> Columns;
			std::shared_ptr<const FMonaTextMask> Base;

		public:
			auto Prepare(const FMonaTextRun& Run, IDWriteTextLayout& Layout, const FMonaTextMask& Mask) -> bool
			{
				const auto& Text = Run.Text;
				if (Run.NumberBegin == Run.NumberEnd || Text.size() > MaxLength || Mask.Width > 192 || Mask.Height > 32)
					return false;
				std::string Key = Text;
				for (size_t I = 0; I < Key.size(); ++I)
				{
					char& C = Key[I];
					if (C < ' ' || C > '~' || C == '#') return false;
					if (I >= Run.NumberBegin && I < Run.NumberEnd && C >= '0' && C <= '9') C = '#';
				}
				DWRITE_CLUSTER_METRICS Metrics[MaxLength];
				UINT32 Count = 0;
				if (FAILED(Layout.GetClusterMetrics(Metrics, MaxLength, &Count)) || Count != Text.size()) return false;
				if (Key == Pattern && Base)
				{
					if (Base->Width != Mask.Width || Base->Height != Mask.Height) return false;
					for (UINT32 I = 0; I < Count; ++I)
						if (Metrics[I].width != Advances[I]) return false;
					return true;
				}
				Base.reset();
				Pattern = std::move(Key);
				Columns.clear();
				// Ink can cross the advance boundary. Split adjoining digits at
				// their centers and key each shared edge by both glyphs.
				float Position = 0;
				uint32 Start = 0;
				for (UINT32 I = 0; I < Count; ++I)
				{
					Advances[I] = Metrics[I].width;
					const uint32 Left = static_cast<uint32>(Position);
					const uint32 Center = static_cast<uint32>(Position + Metrics[I].width / 2);
					Position += Metrics[I].width;
					if (Pattern[I] != '#') continue;
					const bool Previous = I && Pattern[I - 1] == '#';
					const bool Next = I + 1 < Count && Pattern[I + 1] == '#';
					if (!Previous) Start = Left ? Left - 1 : 0;
					if (!Columns.empty() && Start < Columns.back().Left + Columns.back().Width) return false;
					const uint32 Right = std::min(Mask.Width, static_cast<uint32>(std::ceil(Position)) + 1);
					if (Start >= Center || Center >= Right) return false;
					Columns.push_back({Previous ? I - 1 : I, I, Start, (Next ? Center : Right) - Start, {}});
					Start = Center;
				}
				return true;
			}

			auto Compose(const std::string& Text, FMonaTextMask& Mask) const -> bool
			{
				if (!Base) return false;
				for (const auto& C : Columns)
				{
					const int Key = C.Key(Text);
					if (C.Strips[Key % C.Strips.size()].Key != Key) return false;
				}
				Mask.Pixels = Base->Pixels;
				for (const auto& C : Columns)
				{
					const auto* Glyph = C.Strips[C.Key(Text) % C.Strips.size()].Pixels.data();
					for (uint32 Y = 0; Y < Mask.Height; ++Y)
						std::memcpy(Mask.Pixels.data() + Y * Mask.Width + C.Left, Glyph + Y * C.Width, C.Width * sizeof(uint32));
				}
				return true;
			}

			auto Learn(const std::string& Text, const std::shared_ptr<const FMonaTextMask>& Mask) -> void
			{
				if (!Base) Base = Mask;
				for (auto& C : Columns)
				{
					const int Key = C.Key(Text);
					auto& Strip = C.Strips[Key % C.Strips.size()];
					if (Strip.Key == Key) continue;
					auto& Glyph = Strip.Pixels;
					Glyph.resize(C.Width * Mask->Height);
					Strip.Key = Key;
					for (uint32 Y = 0; Y < Mask->Height; ++Y)
						std::memcpy(Glyph.data() + Y * C.Width, Mask->Pixels.data() + Y * Mask->Width + C.Left, C.Width * sizeof(uint32));
				}
			}
		};

		class FWindowsFontBackend
		{
			struct FRasterTarget
			{
				ComPtr<IWICBitmap> Bitmap;
				ComPtr<ID2D1RenderTarget> Target;
				ComPtr<ID2D1SolidColorBrush> Brush;
			};

			// Destroy COM objects before releasing our apartment reference.
			FApartment Apartment;
			ComPtr<IDWriteFactory> Write;
			ComPtr<IWICImagingFactory> Imaging;
			ComPtr<ID2D1Factory> Draw;
			FRasterTarget Scratch;
			FDigitColumns Digits;
			ComPtr<IDWriteTextFormat> DefaultFormat;

			// One immutable run per recent caption. Replacing its value keeps a long
			// drag from evicting all the other rows. Only the default font is eligible.
			struct FCaptionRun
			{
				std::string Text;
				std::shared_ptr<const FMonaTextMask> Mask;
			};
			std::unordered_map<std::string, FCaptionRun> Runs;
			std::deque<std::string> Captions;

			auto Rasterize(const FMonaTextRun& Run, const FMonaStyle& Style) -> std::shared_ptr<const FMonaTextMask>;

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
				if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
					IID_PPV_ARGS(&Imaging)))) return;
				D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, Draw.GetAddressOf());
			}

			DURIN_NONCOPYABLE(FWindowsFontBackend)
			auto Shape(const FMonaTextRun& Run, const FMonaStyle& Style) -> std::shared_ptr<const FMonaTextMask>;
		};

		thread_local std::optional<FWindowsFontBackend> Backend;

		auto FWindowsFontBackend::Shape(const FMonaTextRun& Run, const FMonaStyle& Style)
			-> std::shared_ptr<const FMonaTextMask>
		{
			const auto& Text = Run.Text;
			if (!Backend || Style.Family != "Segoe UI" || Style.FontSize != 16 || Text.size() > 32 || !Run.NumberBegin)
				return Rasterize(Run, Style);

			auto Caption = Text.substr(0, Run.NumberBegin);
			auto It = Runs.find(Caption);
			if (It != Runs.end() && It->second.Text == Text) return It->second.Mask;

			auto Mask = Rasterize(Run, Style);
			// At most 6 MiB of coverage per application thread, independent of list size.
			if (!Mask || Mask->Width > 192 || Mask->Height > 32) return Mask;
			if (It == Runs.end())
			{
				if (Captions.size() == 256)
				{
					Runs.erase(Captions.front());
					Captions.pop_front();
				}
				Captions.push_back(Caption);
				It = Runs.try_emplace(std::move(Caption)).first;
			}
			It->second = {Text, Mask};
			return Mask;
		}

		auto FWindowsFontBackend::Rasterize(const FMonaTextRun& Run, const FMonaStyle& Style)
			-> std::shared_ptr<const FMonaTextMask>
		{
			const auto& Text = Run.Text;
			if (!Draw) return {};
			const bool bDefault = Style.Family == "Segoe UI" && Style.FontSize == 16;
			ComPtr<IDWriteTextFormat> TemporaryFormat;
			auto& Format = bDefault ? DefaultFormat : TemporaryFormat;
			if (!Format)
			{
				if (FAILED(Write->CreateTextFormat(StringUtils::Utf8ToWide(Style.Family).c_str(), nullptr,
					DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
					Style.FontSize, L"zh-CN", &Format))) return {};
				if (FAILED(Format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP)))
				{
					Format.Reset();
					return {};
				}
			}
			ComPtr<IDWriteTextLayout> Layout;
			const auto Content = StringUtils::Utf8ToWide(Text);
			if (FAILED(Write->CreateTextLayout(Content.data(), static_cast<UINT32>(Content.size()), Format.Get(),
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

			// Keep one software target for changing labels. Large masks never grow it.
			constexpr uint32 ScratchWidth = 256, ScratchHeight = 64;
			const bool Reuse = Backend && Mask->Width <= ScratchWidth && Mask->Height <= ScratchHeight;
			const bool Numeric = Reuse && bDefault && X == 0 && Y == 0
				&& Digits.Prepare(Run, *Layout.Get(), *Mask);
			if (Numeric && Digits.Compose(Text, *Mask)) return Mask;
			FRasterTarget Temporary;
			auto& Surface = Reuse ? Scratch : Temporary;
			if (!Surface.Target)
			{
				Surface = Reuse ? CreateTarget(ScratchWidth, ScratchHeight) : CreateTarget(Mask->Width, Mask->Height);
				if (!Surface.Target) return {};
			}
			auto& [Bitmap, Target, Brush] = Surface;
			const WICRect Region{0, 0, static_cast<INT>(Mask->Width), static_cast<INT>(Mask->Height)};
			Mask->Pixels.resize(Mask->Width * Mask->Height);
			Target->BeginDraw();
			Target->Clear(D2D1::ColorF(0.f, 0.f, 0.f, 0.f));
			Target->DrawTextLayout({X, Y}, Layout.Get(), Brush.Get());
			if (FAILED(Target->EndDraw()) || FAILED(Bitmap->CopyPixels(&Region, Mask->Width * 4, Mask->Width * Mask->Height * 4,
				reinterpret_cast<BYTE*>(Mask->Pixels.data()))))
			{
				Surface = {};
				return {};
			}
			// Mona samples straight alpha and applies the foreground tint in the shader.
			for (auto& Pixel : Mask->Pixels) Pixel |= 0x00ffffffu;
			if (Numeric) Digits.Learn(Text, Mask);
			return Mask;
		}
	}
#endif

	auto FMonaFontServices::Initialize() -> void
	{
#if defined(_WIN32)
		const double Start = Review::Now();
		// Exercise the software target as well as the factories before the first widget measures.
		if (!Backend.emplace().Shape({"A"}, FMonaStyle{}))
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

	auto FMonaFontServices::Shape(const FMonaTextRun& Run, const FMonaStyle& Style)
		-> std::shared_ptr<const FMonaTextMask>
	{
#if defined(_WIN32)
		if (Backend) return Backend->Shape(Run, Style);
		// Standalone widget roots can measure before application creation.
		return FWindowsFontBackend{}.Shape(Run, Style);
#else
		return {};
#endif
	}
}
