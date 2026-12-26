#pragma once

#include "CoreMinimal.h"

#include "Fonts/MonaFontServices.h"
#include "Rendering/MonaReview.h"

#include <Windows.h>
#include <d2d1.h>
#include <dwrite.h>
#include <wincodec.h>
#include <wrl/implements.h>

namespace Durin::Mona
{
	// Software raster resources belong to the application thread.
	struct FRasterTarget
	{
		Microsoft::WRL::ComPtr<IWICBitmap> Bitmap;
		Microsoft::WRL::ComPtr<ID2D1RenderTarget> Target;
		Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> Brush;

		// Direct2D renders premultiplied BGRA. Only alpha carries glyph coverage.
		auto ReadCoverage(uint32 Width, uint32 Height, uint8* Out) const -> bool
		{
			Microsoft::WRL::ComPtr<IWICBitmapLock> Lock;
			WICRect Region{0, 0, static_cast<INT>(Width), static_cast<INT>(Height)};
			UINT Stride, Bytes;
			BYTE* Data;
			if (FAILED(Bitmap->Lock(&Region, WICBitmapLockRead, &Lock)) || FAILED(Lock->GetStride(&Stride))
				|| FAILED(Lock->GetDataPointer(&Bytes, &Data))) return false;
			for (uint32 Y = 0; Y < Height; ++Y)
				for (uint32 X = 0; X < Width; ++X)
					Out[Y * Width + X] = Data[Y * Stride + X * 4 + 3];
			return true;
		}
	};

	// DirectWrite owns shaping and fallback. This single-page renderer only places
	// horizontal glyphs. Each layout references a single page.
	class FWindowsGlyphAtlas final : public Microsoft::WRL::RuntimeClass<
		Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>, IDWriteTextRenderer>
	{
		static constexpr int Side = 512;
		struct FSlot
		{
			Microsoft::WRL::ComPtr<IDWriteFontFace> Face;
			FVector2f Bearing;
			FVector2f Size{};
			FMonaRect UV;
		};
		using FKey = std::tuple<IDWriteFontFace*, float, uint16, float, float>;
		std::map<FKey, FSlot> Slots;
		std::shared_ptr<FMonaTextMask> Page;
		int Left = 1, Top = 1, NextRow = 1;
		bool bFailed = false;
		bool bFull = false;

		auto Reject() -> HRESULT
		{
			// DirectWrite can finish Draw successfully after a rejected callback.
			bFailed = true;
			return E_FAIL;
		}

		auto Store(const DWRITE_GLYPH_RUN& Glyph, FVector2f Phase, FSlot& Slot) -> bool
		{
			// Center the physical ink box in the tile. Detached accents can
			// otherwise fall entirely outside the tile and look like whitespace.
			DWRITE_FONT_METRICS Font;
			DWRITE_GLYPH_METRICS Ink;
			Glyph.fontFace->GetMetrics(&Font);
			if (FAILED(Glyph.fontFace->GetDesignGlyphMetrics(Glyph.glyphIndices, 1, &Ink))) return false;
			const float Scale = Glyph.fontEmSize / Font.designUnitsPerEm;
			const float Wpx = (float(Ink.advanceWidth) - Ink.leftSideBearing - Ink.rightSideBearing) * Scale;
			const float Hpx = (float(Ink.advanceHeight) - Ink.topSideBearing - Ink.bottomSideBearing) * Scale;
			if (Wpx > Tile - 2 || Hpx > Tile - 2) return false;
			const FVector2f Origin{
				std::round((Tile - Wpx) * 0.5f - Ink.leftSideBearing * Scale - Phase.x),
				std::round((Tile - Hpx) * 0.5f + (Ink.verticalOriginY - Ink.topSideBearing) * Scale - Phase.y)};
			Surface.Target->BeginDraw();
			Surface.Target->Clear(D2D1::ColorF(0.f, 0.f, 0.f, 0.f));
			Surface.Target->DrawGlyphRun({Origin.x + Phase.x, Origin.y + Phase.y}, &Glyph, Surface.Brush.Get());
			std::array<uint8, Tile * Tile> Pixels;
			if (FAILED(Surface.Target->EndDraw()) || !Surface.ReadCoverage(Tile, Tile, Pixels.data()))
			{
				Surface = {};
				return false;
			}

			int X0 = Tile, Y0 = Tile, X1 = 0, Y1 = 0;
			for (int Y = 0; Y < Tile; ++Y)
				for (int X = 0; X < Tile; ++X)
					if (Pixels[Y * Tile + X])
					{
						X0 = std::min(X0, X);
						Y0 = std::min(Y0, Y);
						X1 = std::max(X1, X + 1);
						Y1 = std::max(Y1, Y + 1);
					}
			Slot.Face = Glyph.fontFace;
			if (!X1) return true; // Whitespace still advances the pen.
			if (!X0 || !Y0 || X1 == Tile || Y1 == Tile) return false;
			const int W = X1 - X0, H = Y1 - Y0;
			if (Left + W >= Side)
			{
				Left = 1;
				Top = NextRow;
			}
			if (Top + H >= Side)
			{
				bFull = true;
				return false;
			}

			if (!Page)
			{
				Page = std::make_shared<FMonaTextMask>();
				Page->Width = Page->Height = Side;
				Page->Pixels.resize(Side * Side);
			}

			std::lock_guard Lock(Page->UploadMutex);
			for (int Y = 0; Y < H; ++Y)
				for (int X = 0; X < W; ++X)
					Page->Pixels[(Top + Y) * Side + Left + X] = Pixels[(Y0 + Y) * Tile + X0 + X];
			Slot.Bearing = FVector2f(X0, Y0) - Origin;
			Slot.Size = FVector2f(W, H);
			Slot.UV = {FVector2f(Left, Top) / float(Side), FVector2f(Left + W, Top + H) / float(Side)};
			Left += W + 2;
			NextRow = std::max(NextRow, Top + H + 2);
			Page->RowStart = Top;
			Page->RowEnd = NextRow - 1;
			++Page->Revision;
			return true;
		}

	public:
		static constexpr int Tile = 128;
		FRasterTarget Surface;
		Microsoft::WRL::ComPtr<IDWriteRenderingParams> Params;

		auto Draw(IDWriteTextLayout& Layout, float X, float Y, FMonaTextLayout& Result) -> bool
		{
			auto DrawOnce = [&] {
				bFailed = bFull = false;
				if (!Surface.Target || FAILED(Layout.Draw(&Result, this, X, Y)) || bFailed)
				{
					Result.Glyphs.clear();
					return false;
				}
				if (!Result.Glyphs.empty()) Result.Mask = Page;
				return true;
			};

			const bool StartedEmpty = !Page;
			if (DrawOnce()) return true;
			if (!bFull || StartedEmpty) return false;

			// Replay the whole layout so no UVs refer to the previous page.
			Page.reset();
			Slots.clear();
			Left = Top = NextRow = 1;
			return DrawOnce();
		}

		HRESULT STDMETHODCALLTYPE DrawGlyphRun(void* Context, FLOAT X, FLOAT Y, DWRITE_MEASURING_MODE Mode,
			const DWRITE_GLYPH_RUN* Run, const DWRITE_GLYPH_RUN_DESCRIPTION*, IUnknown*) override
		{
			if (bFailed || Mode != DWRITE_MEASURING_MODE_NATURAL || Run->isSideways || Run->bidiLevel % 2) return Reject();
			DWRITE_RENDERING_MODE Rendering;
			if (FAILED(Run->fontFace->GetRecommendedRenderingMode(Run->fontEmSize, 1.f, Mode, Params.Get(), &Rendering)))
				return Reject();
			// Drawing outlines separately can change antialiasing at large physical sizes.
			if (Rendering == DWRITE_RENDERING_MODE_OUTLINE) return Reject();
			auto& Result = *static_cast<FMonaTextLayout*>(Context);
			for (UINT32 I = 0; I < Run->glyphCount; ++I)
			{
				const auto Offset = Run->glyphOffsets ? Run->glyphOffsets[I] : DWRITE_GLYPH_OFFSET{};
				const FVector2f Pen{X + Offset.advanceOffset, Y - Offset.ascenderOffset};
				const FVector2f Pixel{std::floor(Pen.x), std::floor(Pen.y)};
				const auto Phase = Pen - Pixel;
				const FKey Key{Run->fontFace, Run->fontEmSize, Run->glyphIndices[I], Phase.x, Phase.y};
				auto [It, Added] = Slots.try_emplace(Key);
				auto& Slot = It->second;
				if (Added)
				{
					const DWRITE_GLYPH_RUN Glyph{Run->fontFace, Run->fontEmSize, 1, Run->glyphIndices + I,
						Run->glyphAdvances + I, nullptr, FALSE, 0};
					auto* Probe = Review::TextProbe;
					const double Start = Probe ? FTime::Seconds() : 0;
					const bool Stored = Store(Glyph, Phase, Slot);
					if (Probe)
					{
						++Probe->GlyphMisses;
						Probe->GlyphSeconds += FTime::Seconds() - Start;
					}
					if (!Stored)
					{
						Slots.erase(It);
						return Reject();
					}
				}
				if (Slot.Size.x > 0)
				{
					const auto Start = Pixel + Slot.Bearing;
					if (Start.x < 0 || Start.y < 0 || Start.x + Slot.Size.x > Result.PixelSize.x
						|| Start.y + Slot.Size.y > Result.PixelSize.y) return Reject();
					Result.Glyphs.push_back({{Start, Start + Slot.Size}, Slot.UV});
				}
				X += Run->glyphAdvances[I];
			}
			return S_OK;
		}

		HRESULT STDMETHODCALLTYPE IsPixelSnappingDisabled(void*, BOOL* Value) override { *Value = FALSE; return S_OK; }
		HRESULT STDMETHODCALLTYPE GetPixelsPerDip(void*, FLOAT* Value) override { *Value = 1; return S_OK; }
		HRESULT STDMETHODCALLTYPE GetCurrentTransform(void*, DWRITE_MATRIX* Value) override
		{
			*Value = {1, 0, 0, 1, 0, 0};
			return S_OK;
		}
		HRESULT STDMETHODCALLTYPE DrawUnderline(void*, FLOAT, FLOAT, const DWRITE_UNDERLINE*, IUnknown*) override { return Reject(); }
		HRESULT STDMETHODCALLTYPE DrawStrikethrough(void*, FLOAT, FLOAT, const DWRITE_STRIKETHROUGH*, IUnknown*) override { return Reject(); }
		HRESULT STDMETHODCALLTYPE DrawInlineObject(void*, FLOAT, FLOAT, IDWriteInlineObject*, BOOL, BOOL, IUnknown*) override { return Reject(); }
	};
}
