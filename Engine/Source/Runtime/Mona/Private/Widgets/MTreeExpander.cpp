#include "Widgets/MTreeExpander.h"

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
		const auto Id = Bound ? Bound->GetItemId() : std::nullopt;
		auto Tree = Id ? std::dynamic_pointer_cast<MTreeView>(Bound->GetOwnerList()) : nullptr;
		const auto Node = Tree ? Tree->GetRowInfo(*Id) : std::nullopt;
		const int32 NewDepth = Node ? Node->Depth : 0;
		const bool Branch = Node && Node->bHasChildren;
		const bool Expanded = Branch && Tree->IsItemExpanded(*Id);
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
		const FVector2f Min{Bounds.Min.x + Depth * Indent, (Bounds.Min.y + Bounds.Max.y - Size.y) * 0.5f};
		return {Min, Min + Size};
	}

	auto MTreeExpander::OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void
	{
		if (!bBranch) return;
		auto Brush = bExpanded ? Style.Alternate : Style.Normal;
		if (!IsEffectivelyEnabled()) Brush.Tint = Style.DisabledTint;
		Brush.Paint(Out, ArrowBounds(Bounds), Clip, GetSurfaceScale());
	}

	auto MTreeExpander::OnInput(const FMonaInput& Event) -> FMonaReply
	{
		if (Event.Type != EMonaInput::Down || !bBranch || !ArrowBounds(Event.Geometry.Bounds).Contains(Event.Position))
			return {};
		auto Bound = Row.lock();
		const auto Id = Bound ? Bound->GetItemId() : std::nullopt;
		auto Tree = Id ? std::dynamic_pointer_cast<MTreeView>(Bound->GetOwnerList()) : nullptr;
		if (!Tree) return {};
		Tree->ExpandFromInput(*Id, !Tree->IsItemExpanded(*Id), Event.Has(EKeyModFlags::Shift));
		return {true};
	}
}
