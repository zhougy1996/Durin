#include "Application/MonaDecoratedDragDropOp.h"
#include "Rendering/MonaDrawElements.h"

#include "Fonts/MonaTextMetrics.h"
#include "Styling/MonaCoreStyle.h"
#include "Styling/MonaTextStyle.h"

namespace Durin
{
	auto FMonaDecoratedDragDropOp::OnDragged(const FMonaGeometry& Geometry, const FMonaPointerEvent& Pointer, bool Handled) -> void
	{
		if (!Handled) PendingText = std::move(Rejection);
		Rejection.clear();
		if (Feedback != PendingText) Layout.reset();
		Scale = Geometry.PixelScale;
		Feedback = std::exchange(PendingText, {});
	}

	auto FMonaDecoratedDragDropOp::OnPaint(FMonaWindowElementList& Out, FVector2f Position, FMonaRect Clip) const -> void
	{
		static const auto Style = MonaCoreStyle::Get()->GetWidgetStyle<FMonaLabelStyle>("Label").Text;
		if (!Layout || !Layout->IsCurrent()) Layout = Mona::ShapeText(GetToolTip(), Style);
		if (!Layout) return;
		const FVector2f Padding{6, 3};
		const auto Size = Layout->Size + Padding * 2.f;
		auto Start = Position + FVector2f{12, 16};
		if (Start.x + Size.x > Clip.Max.x) Start.x = std::max(Clip.Min.x, Clip.Max.x - Size.x);
		if (Start.y + Size.y > Clip.Max.y) Start.y = std::max(Clip.Min.y, Position.y - Size.y - 4.f);
		Out.push_back({{Start, Start + Size}, Clip, 0xee292522});
		Start += Padding;
		FMonaDrawElement::MakeShapedText(Out, 0, {{Start, Start + Layout->Size}, Scale}, Layout, EMonaDrawEffect::None, Style.Foreground);
	}
}
