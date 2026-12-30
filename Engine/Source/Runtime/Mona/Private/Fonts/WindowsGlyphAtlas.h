#pragma once

#include "CoreMinimal.h"

#include "Rendering/MonaDrawElements.h"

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

	// A backend shares one glyph index across sizes and surfaces. Evicting a
	// page drops its slots and face references, never the pixels of a live draw.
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
		struct FPage
		{
			std::map<FKey, FSlot> Slots;
			std::shared_ptr<FMonaTextMask> Mask;
			int Left = 1, Top = 1, NextRow = 1;

			auto Fits(int W, int H) const -> bool
			{
				// Empty glyphs consume metadata even when no pixels are allocated.
				return Slots.size() < 4096 && (Left + W < Side ? Top : NextRow) + H < Side;
			}
		};
		std::list<FPage> Pages;
		bool bFailed = false;

		auto Find(const FKey& Key) -> const FSlot*
		{
			for (auto It = Pages.begin(); It != Pages.end(); ++It)
			{
				const auto Slot = It->Slots.find(Key);
				if (Slot == It->Slots.end()) continue;
				Pages.splice(Pages.begin(), Pages, It);
				return &Slot->second;
			}
			return nullptr;
		}

		auto Allocate(int W, int H) -> FPage&
		{
			for (auto It = Pages.begin(); It != Pages.end(); ++It)
			{
				if (!It->Fits(W, H)) continue;
				Pages.splice(Pages.begin(), Pages, It);
				return Pages.front();
			}
			constexpr size_t MaxPages = 4;
			if (Pages.size() == MaxPages) Pages.pop_back();
			return Pages.emplace_front();
		}

		auto Reject() -> HRESULT
		{
			// DirectWrite can finish Draw successfully after a rejected callback.
			bFailed = true;
			return E_FAIL;
		}

		auto Store(const FKey& Key, const DWRITE_GLYPH_RUN& Glyph, FVector2f Phase) -> const FSlot*
		{
			// Center the physical ink box in the tile. Detached accents can
			// otherwise fall entirely outside the tile and look like whitespace.
			DWRITE_FONT_METRICS Font;
			DWRITE_GLYPH_METRICS Ink;
			Glyph.fontFace->GetMetrics(&Font);
			if (FAILED(Glyph.fontFace->GetDesignGlyphMetrics(Glyph.glyphIndices, 1, &Ink))) return nullptr;
			const float Scale = Glyph.fontEmSize / Font.designUnitsPerEm;
			const float Wpx = (float(Ink.advanceWidth) - Ink.leftSideBearing - Ink.rightSideBearing) * Scale;
			const float Hpx = (float(Ink.advanceHeight) - Ink.topSideBearing - Ink.bottomSideBearing) * Scale;
			if (Wpx > Tile - 2 || Hpx > Tile - 2) return nullptr;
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
				return nullptr;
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
			if (X1 && (!X0 || !Y0 || X1 == Tile || Y1 == Tile)) return nullptr;
			const int W = X1 ? X1 - X0 : 0, H = Y1 ? Y1 - Y0 : 0;
			auto& [Slots, Page, Left, Top, NextRow] = Allocate(W, H);
			auto& Slot = Slots[Key];
			Slot.Face = Glyph.fontFace;
			if (!X1) return &Slot; // Whitespace still advances the pen.
			if (Left + W >= Side)
			{
				Left = 1;
				Top = NextRow;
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
			return &Slot;
		}

	public:
		static constexpr int Tile = 128;
		FRasterTarget Surface;
		Microsoft::WRL::ComPtr<IDWriteRenderingParams> Params;

		struct FDraw
		{
			FMonaTextLayout& Result;
			float Raster;
		};

		auto Draw(IDWriteTextLayout& Layout, float X, float Y, float Raster, FMonaTextLayout& Result) -> bool
		{
			FDraw Context{Result, Raster};
			bFailed = false;
			if (Surface.Target && SUCCEEDED(Layout.Draw(&Context, this, X, Y)) && !bFailed) return true;
			// A later fallback face may reject the run after earlier pages were recorded.
			Result.PageRuns.clear();
			return false;
		}

		HRESULT STDMETHODCALLTYPE DrawGlyphRun(void* Context, FLOAT X, FLOAT Y, DWRITE_MEASURING_MODE Mode,
			const DWRITE_GLYPH_RUN* Run, const DWRITE_GLYPH_RUN_DESCRIPTION*, IUnknown*) override
		{
			if (bFailed || Mode != DWRITE_MEASURING_MODE_NATURAL || Run->isSideways || Run->bidiLevel % 2) return Reject();
			const auto& [Result, Raster] = *static_cast<FDraw*>(Context);
			const float EmSize = Run->fontEmSize * Raster;
			DWRITE_RENDERING_MODE Rendering;
			if (FAILED(Run->fontFace->GetRecommendedRenderingMode(EmSize, 1.f, Mode, Params.Get(), &Rendering)))
				return Reject();
			// Drawing outlines separately can change antialiasing at large physical sizes.
			if (Rendering == DWRITE_RENDERING_MODE_OUTLINE) return Reject();
			for (UINT32 I = 0; I < Run->glyphCount; ++I)
			{
				const auto Offset = Run->glyphOffsets ? Run->glyphOffsets[I] : DWRITE_GLYPH_OFFSET{};
				const FVector2f Pen{(X + Offset.advanceOffset) * Raster, (Y - Offset.ascenderOffset) * Raster};
				const FVector2f Pixel{std::floor(Pen.x), std::floor(Pen.y)};
				const auto Phase = Pen - Pixel;
				const FKey Key{Run->fontFace, EmSize, Run->glyphIndices[I], Phase.x, Phase.y};
				const auto* Slot = Find(Key);
				if (!Slot)
				{
					const float Advance = Run->glyphAdvances[I] * Raster;
					const DWRITE_GLYPH_RUN Glyph{Run->fontFace, EmSize, 1, Run->glyphIndices + I,
						&Advance, nullptr, FALSE, 0};
					Slot = Store(Key, Glyph, Phase);
					if (!Slot) return Reject();
				}
				if (Slot->Size.x > 0)
				{
					const auto Start = Pixel + Slot->Bearing;
					if (Start.x < 0 || Start.y < 0 || Start.x + Slot->Size.x > Result.PixelSize.x
						|| Start.y + Slot->Size.y > Result.PixelSize.y) return Reject();
					const auto& Page = Pages.front().Mask;
					auto& Runs = Result.PageRuns;
					if (Runs.empty() || Runs.back().Page != Page) Runs.push_back({Page});
					Runs.back().Glyphs.push_back({{Start, Start + Slot->Size}, Slot->UV});
				}
				X += Run->glyphAdvances[I];
			}
			return S_OK;
		}

		HRESULT STDMETHODCALLTYPE IsPixelSnappingDisabled(void*, BOOL* Value) override { *Value = FALSE; return S_OK; }
		HRESULT STDMETHODCALLTYPE GetPixelsPerDip(void* Context, FLOAT* Value) override
		{
			*Value = static_cast<FDraw*>(Context)->Raster;
			return S_OK;
		}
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
