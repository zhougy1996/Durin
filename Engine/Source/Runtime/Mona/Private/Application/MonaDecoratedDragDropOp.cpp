#include "Application/MonaDecoratedDragDropOp.h"

#include "Fonts/MonaFontServices.h"
#include "Styling/MonaStyle.h"

namespace Durin
{
	auto FMonaDecoratedDragDropOp::OnDragged(const FMonaInput& Pointer, bool Handled) -> void
	{
		if (!Handled) PendingText = std::move(Rejection);
		Rejection.clear();
		if (Feedback != PendingText || Scale != Pointer.Geometry.PixelScale) Layout.reset();
		Scale = Pointer.Geometry.PixelScale;
		Feedback = std::exchange(PendingText, {});
	}

	auto FMonaDecoratedDragDropOp::OnPaint(FMonaWindowElementList& Out, FVector2f Position, FMonaRect Clip) const -> void
	{
		const auto& Style = FMonaStyleSet::Resolve(nullptr).Label.Text;
		if (!Layout) Layout = Mona::FMonaFontServices::Shape(GetToolTip(), Style, Scale);
		if (!Layout || !Layout->Mask) return;
		const FVector2f Padding{6, 3};
		const auto Size = Layout->Size + Padding * 2.f;
		auto Start = Position + FVector2f{12, 16};
		if (Start.x + Size.x > Clip.Max.x) Start.x = std::max(Clip.Min.x, Clip.Max.x - Size.x);
		if (Start.y + Size.y > Clip.Max.y) Start.y = std::max(Clip.Min.y, Position.y - Size.y - 4.f);
		Out.push_back({{Start, Start + Size}, Clip, 0xee292522});
		Start += Padding;
		Out.push_back({.Bounds = {Start, Start + Layout->Size}, .Clip = Clip, .Color = Style.Foreground, .Text = Layout});
	}
}
