#include "Workspace/MTextureEditorViewport.h"
#include "Rendering/StaticTextureDisplaySource.h"
#include "Preview/TexturePreview.h"

namespace Durin::TextureEditor
{
	auto MTextureEditorViewport::Present(const FTexturePreview& Preview, float InZoom, bool Checkerboard) -> void
	{
		const FVector2f Extent(float(Preview.GetWidth()), float(Preview.GetHeight()));
		const bool Changed = FStaticTextureDisplaySource::Update(Display, Preview.GetDisplayTexture().GetReference())
			|| Size != Extent || Zoom != InZoom || bChecker != Checkerboard;
		if (!Changed) return;
		if (Size != Extent || InZoom == 0) Pan = {};
		Size = Extent;
		Zoom = InZoom;
		bChecker = Checkerboard;
		Invalidate(EMonaInvalidateWidgetReason::Paint);
	}

	auto MTextureEditorViewport::ResetPan() -> void
	{
		Pan = {};
		Last.reset();
		Invalidate(EMonaInvalidateWidgetReason::Paint);
	}

	auto MTextureEditorViewport::Scale(FMonaRect Bounds) const -> float
	{
		if (Zoom > 0) return Zoom / GetSurfaceScale();
		const auto Available = Bounds.Max - Bounds.Min - FVector2f(32.f);
		return std::clamp(std::min(Available.x / Size.x, Available.y / Size.y), 0.001f, 16.f);
	}

	auto MTextureEditorViewport::OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void
	{
		Out.push_back({Bounds, Clip, 0xff181614});
		if (!Display || Size.x <= 0 || Size.y <= 0) return;
		const auto Extent = Size * Scale(Bounds);
		const auto Start = (Bounds.Max + Bounds.Min - Extent) * 0.5f + Pan;
		const auto End = Start + Extent;
		if (bChecker)
		{
			const FMonaRect Visible{{std::max(Start.x, Clip.Min.x), std::max(Start.y, Clip.Min.y)},
				{std::min(End.x, Clip.Max.x), std::min(End.y, Clip.Max.y)}};
			constexpr float Cell = 16;
			// Bound work by the visible canvas, even for a highly magnified mip.
			for (int Y = int((Visible.Min.y - Start.y) / Cell); Start.y + Y * Cell < Visible.Max.y; ++Y)
				for (int X = int((Visible.Min.x - Start.x) / Cell); Start.x + X * Cell < Visible.Max.x; ++X)
				{
					const auto P = Start + FVector2f(X * Cell, Y * Cell);
					Out.push_back({{P, P + FVector2f(Cell)}, Visible, (X + Y) % 2 ? 0xff707070u : 0xff494949u});
				}
		}
		Out.push_back({{Start, End}, Clip, 0xffffffff, Display});
	}

	auto MTextureEditorViewport::OnInput(const FMonaInput& Event) -> FMonaReply
	{
		if (Event.Type == EMonaInput::CaptureLost || Event.Type == EMonaInput::FocusLost) Last.reset();
		if (Event.Type == EMonaInput::MiddleUp && Last)
		{
			Last.reset();
			return {.bHandled = true, .bRelease = true};
		}
		if (!Display) return {};
		if (Event.Type == EMonaInput::MiddleDown)
		{
			Last = Event.Position;
			return {.bHandled = true, .bCapture = true};
		}
		if (Event.Type == EMonaInput::Move && Last)
		{
			Pan += Event.Position - *Last;
			Last = Event.Position;
			Invalidate(EMonaInvalidateWidgetReason::Paint);
			return {.bHandled = true};
		}
		if (Event.Type == EMonaInput::Wheel && Event.Has(EKeyModFlags::Control) && OnZoom)
		{
			const auto Current = Scale(GetArrangedGeometry().Bounds) * GetSurfaceScale();
			Zoom = std::clamp(Current * std::pow(1.25f, Event.WheelDelta), 0.01f, 64.f);
			OnZoom(Zoom);
			Invalidate(EMonaInvalidateWidgetReason::Paint);
			return {.bHandled = true};
		}
		return {};
	}
}
