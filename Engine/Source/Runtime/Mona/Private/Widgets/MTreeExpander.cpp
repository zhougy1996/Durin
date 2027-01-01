#include "Widgets/MTreeExpander.h"
#include "Styling/MonaBrush.h"
#include "Styling/MonaIconStyle.h"
#include "Styling/MonaTextStyle.h"
#include "Styling/MonaCoreStyle.h"
#include "Widgets/MListViewBase.h"
#include "Widgets/MTreeViewBase.h"

namespace Durin
{
	auto MTreeExpander::ApplyStyle(const FMonaIconStyle& Value) -> void
	{
		if (Style == Value) return;
		const bool Resize = Style.Extent() != Value.Extent();
		Style = Value;
		Invalidate(Resize ? EMonaInvalidateWidgetReason::MeasureLeaf : EMonaInvalidateWidgetReason::Paint);
	}

	auto MTreeExpander::UpdateChildrenAfterLayout() -> void
	{
		// Resolve after the owning list publishes its mapping, including surviving reparented IDs.
		auto Parent = GetParent();
		while (Parent && !dynamic_cast<MTableRowBase*>(Parent.get())) Parent = Parent->GetParent();
		auto Bound = std::static_pointer_cast<MTableRowBase>(Parent);
		Row = Bound;
		const auto Index = Bound ? Bound->GetIndexInList() : std::nullopt;
		auto Tree = Index ? std::dynamic_pointer_cast<MTreeViewBase>(Bound->GetOwnerList()) : nullptr;
		const auto Node = Tree ? Tree->GetRowInfoAt(*Index) : std::nullopt;
		const int32 NewDepth = Node ? Node->Depth : 0;
		const bool Branch = Node && Node->bHasChildren;
		const bool Expanded = Branch && Tree->IsExpandedAt(*Index);
		if (Depth != NewDepth) Invalidate(EMonaInvalidateWidgetReason::Layout);
		else if (bBranch != Branch || bExpanded != Expanded) Invalidate(EMonaInvalidateWidgetReason::Paint);
		Depth = NewDepth;
		bBranch = Branch;
		bExpanded = Expanded;
	}

	auto MTreeExpander::ComputeDesiredSize() const -> FVector2f
	{
		auto Size = Style.Extent();
		Size.x += Depth * Indent;
		return Size;
	}

	auto MTreeExpander::ArrowBounds(FMonaRect Bounds) const -> FMonaRect
	{
		const auto Size = Style.Extent();
		const float Offset = std::clamp(Bounds.Max.x - Bounds.Min.x - Size.x, 0.f, Depth * Indent);
		const FVector2f Min{Bounds.Min.x + Offset, (Bounds.Min.y + Bounds.Max.y - Size.y) * 0.5f};
		return {Min, Min + Size};
	}

	auto MTreeExpander::OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void
	{
		const auto Arrow = ArrowBounds(Bounds);
		const auto& Styles = MonaCoreStyle::Resolve(GetStyleSet());
		const auto Bound = Guides ? Row.lock() : nullptr;
		if (Bound && Depth && Indent > 0 && !Bound->IsItemSelected())
		{
			const auto& Guide = Styles.GetWidgetStyle<FMonaBrush>("TreeGuide");
			const float Step = (Arrow.Min.x - Bounds.Min.x) / Depth;
			const float Center = (Style.Extent().x - Guide.Size.x) * .5f;
			for (int32 I = 0; Step >= 6 && I < Depth; ++I)
			{
				const float X = Bounds.Min.x + Step * I + Center;
				Guide.Paint(Out, {{X, Bounds.Min.y}, {X + Guide.Size.x, Bounds.Max.y}}, Clip);
			}
		}
		if (!bBranch) return;
		auto Brush = bExpanded ? Style.Alternate : Style.Normal;
		if (!IsEffectivelyEnabled()) Brush.Tint = Style.DisabledTint;
		else if (IsHovered()) Brush.Tint = Styles.GetWidgetStyle<FMonaLabelStyle>("Label").Text.Foreground;
		Brush.Paint(Out, Arrow, Clip, GetSurfaceScale());
	}

	auto MTreeExpander::OnMouseButtonDown(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply
	{
		if (Event.Button != EMouseButton::Left) return FMonaReply::Unhandled();
		if (!bBranch || !ArrowBounds(Geometry.Bounds).Contains(Geometry.Inverse.Point(Event.Position)))
			return FMonaReply::Unhandled();
		auto Bound = Row.lock();
		const auto Index = Bound ? Bound->GetIndexInList() : std::nullopt;
		auto Tree = Index ? std::dynamic_pointer_cast<MTreeViewBase>(Bound->GetOwnerList()) : nullptr;
		if (!Tree) return FMonaReply::Unhandled();
		Tree->ExpandAt(*Index, !Tree->IsExpandedAt(*Index), Event.Has(EKeyModFlags::Shift));
		return FMonaReply::Handled();
	}

	auto MTreeExpander::OnStyleChanged() -> void
	{
		ApplyStyle(MonaCoreStyle::Resolve(GetStyleSet()).GetWidgetStyle<FMonaIconStyle>("TreeExpander"));
	}
}
