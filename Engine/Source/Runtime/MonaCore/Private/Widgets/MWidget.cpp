#include "Widgets/MWidget.h"

#include "Widgets/MonaWidgetRoot.h"

namespace Durin
{
	MListView::MListView(float InRowHeight, FGenerate InGenerate)
		: Generate(std::move(InGenerate)), RowHeight(std::isfinite(InRowHeight) ? std::max(1.f, InRowHeight) : 1.f)
	{
	}

	auto MListView::RefreshItems(int32 Count) -> void
	{
		if (!CanChange()) return;
		ItemCount = std::max(0, Count);
		bRefresh = true;
		Invalidate(EMonaDirty::Arrange);
	}

	auto MListView::ScrollBy(float Delta) -> bool
	{
		if (!CanChange() || !std::isfinite(Delta)) return false;
		const auto Bounds = GetArrangedBounds();
		const float Height = Bounds.Max.y - Bounds.Min.y;
		const float Next = std::clamp(Offset + Delta, 0.f, std::max(0.f, ItemCount * RowHeight - Height));
		if (Next == Offset) return false;
		Offset = Next;
		Invalidate(EMonaDirty::Arrange);
		return true;
	}

	auto MListView::OnInput(const FMonaInput& Event) -> FMonaReply
	{
		return {Event.Type == EMonaInput::Wheel && ScrollBy(-Event.WheelDelta * RowHeight)};
	}

	auto MListView::GetVisibleRow(int32 Index) const -> std::shared_ptr<MWidget>
	{
		if (bRefresh || Index < First) return {};
		const auto Slot = static_cast<size_t>(Index - First);
		return Slot < GetChildren().size() ? GetChildren()[Slot] : nullptr;
	}

	auto MListView::OnArrangeChildren(FMonaRect Bounds, const FArrangeChild& Arrange) const -> void
	{
		float Y = Bounds.Min.y + First * RowHeight - Offset;
		for (const auto& Child : GetChildren())
		{
			Arrange(*Child, {{Bounds.Min.x, Y}, {Bounds.Max.x, Y + RowHeight}});
			Y += RowHeight;
		}
	}

	auto MListView::UpdateChildrenAfterLayout() -> void
	{
		const auto Bounds = GetArrangedBounds();
		const auto Clip = GetArrangedClip();
		const float Height = Bounds.Max.y - Bounds.Min.y;
		const auto Previous = Offset;
		Offset = std::min(Offset, std::max(0.f, ItemCount * RowHeight - Height));
		if (Offset != Previous) Invalidate(EMonaDirty::Arrange);

		const double Top = static_cast<double>(Offset) - Bounds.Min.y;
		auto ClampIndex = [this](double Index) {
			return static_cast<int32>(std::clamp(Index, 0., static_cast<double>(ItemCount)));
		};
		const auto Begin = ClampIndex(std::floor((Top + Clip.Min.y) / RowHeight));
		const auto End = Clip.Max.y > Clip.Min.y ? ClampIndex(std::ceil((Top + Clip.Max.y) / RowHeight)) : Begin;
		// Detach before rebinding so capture/focus loss reaches the previous item.
		std::vector<std::shared_ptr<MWidget>> Pool;
		const bool Reset = std::exchange(bRefresh, false);
		auto Release = [&](std::shared_ptr<MWidget> Row) {
			EditChild(EEdit::Remove, Row);
			Pool.push_back(std::move(Row));
		};
		while (!Children.empty() && (Reset || First + static_cast<int32>(Children.size()) > End))
			Release(Children.back());
		while (!Children.empty() && First < Begin)
		{
			Release(Children.front());
			++First;
		}
		if (Children.empty()) First = Begin;
		auto Insert = [&](EEdit Edit, int32 Index) {
			// A cancellation callback may have replaced the data source.
			if (bRefresh) return false;
			std::shared_ptr<MWidget> Row;
			if (!Pool.empty())
			{
				Row = std::move(Pool.back());
				Pool.pop_back();
			}
			return Generate && EditChild(Edit, Generate(Index, std::move(Row)));
		};
		while (First > Begin)
		{
			if (!Insert(EEdit::Prepend, First - 1)) return;
			--First;
		}
		while (First + static_cast<int32>(Children.size()) < End)
			if (!Insert(EEdit::Append, First + static_cast<int32>(Children.size()))) return;
	}

	auto MWidget::Construct() -> void {}

	auto MWidget::AsWidget() -> std::shared_ptr<MWidget> { return shared_from_this(); }

	auto MWidget::SetRoot(FMonaWidgetRoot* Owner) -> void
	{
		if (HasDynamicChildren())
		{
			if (Root) std::erase(Root->DynamicParents, shared_from_this());
			if (Owner) Owner->DynamicParents.push_back(shared_from_this());
		}
		const auto* Previous = GetStyleSet();
		Root = Owner;
		for (const auto& Child : Children) Child->SetRoot(Owner);
		if (Previous != GetStyleSet()) OnStyleChanged();
	}

	auto MWidget::GetStyleSet() const -> const FMonaStyleSet*
	{
		return Root ? Root->Style.get() : nullptr;
	}

	auto MWidget::RefreshStyle() -> void
	{
		OnStyleChanged();
		for (const auto& Child : Children) Child->RefreshStyle();
	}

	auto MWidget::EditChild(EEdit Edit, std::shared_ptr<MWidget> Child, FMonaSlot Slot) -> bool
	{
		if (!CanChange()) return false;
		const auto& P = Slot.Padding;
		if (P.Left < 0 || P.Top < 0 || P.Right < 0 || P.Bottom < 0
			|| !std::isfinite(P.Left + P.Right) || !std::isfinite(P.Top + P.Bottom)) return false;
		if (Slot.FillWeight && (!std::isfinite(*Slot.FillWeight) || *Slot.FillWeight <= 0)) return false;
		if (Root && Root->bDispatch)
		{
			Root->Pending.emplace_back([Self = shared_from_this(), Edit, Child, Slot] { Self->EditChild(Edit, Child, Slot); });
			return true;
		}
		if (Edit == EEdit::Replace && Children.empty() && !Child) return true;
		if (Edit == EEdit::Configure || (Edit == EEdit::Replace && Child && Child->GetParent().get() == this))
		{
			if (!Child || Child->GetParent().get() != this) return false;
			const auto Old = std::exchange(Child->ParentSlot, Slot);
			if (Old != Slot) Invalidate(Old.Padding == P ? EMonaDirty::Arrange : EMonaDirty::Layout);
			return true;
		}
		if (!Child && Edit != EEdit::Replace) return false;

		if (Edit != EEdit::Remove && Child)
		{
			if (Child->Root || Child->GetParent() || Child->IsWindow() || weak_from_this().expired()) return false;
			for (auto Ancestor = shared_from_this(); Ancestor; Ancestor = Ancestor->GetParent())
				if (Ancestor == Child) return false;

			// A loss callback on the previous child may try to adopt the replacement.
			Child->ParentWidget = weak_from_this();
			Child->ParentSlot = Slot;
			Child->SetRoot(Root);
		}

		if (Edit == EEdit::Replace || Edit == EEdit::Remove)
		{
			auto It = Edit == EEdit::Remove ? std::find(Children.begin(), Children.end(), Child) : Children.begin();
			if (It == Children.end() && Edit == EEdit::Remove) return false;
			if (It != Children.end())
			{
				auto Old = *It;
				if (Root) Root->LoseOwnership(Old.get());
				Old->SetRoot(nullptr);
				Old->ParentWidget.reset();
				Old->ParentSlot = {};
				Children.erase(It);
			}
		}
		if (Edit == EEdit::Prepend)
			Children.insert(Children.begin(), std::move(Child));
		else if (Edit != EEdit::Remove && Child)
			Children.push_back(std::move(Child));
		Invalidate(EMonaDirty::Layout);
		if (Root) Root->FlushEdits();
		return true;
	}

	auto MWidget::SetEnabled(bool Value) -> bool
	{
		if (!CanChange()) return false;
		if (Root && Root->bDispatch)
		{
			Root->Pending.emplace_back([Self = shared_from_this(), Value] { Self->SetEnabled(Value); });
			return true;
		}
		if (bEnabled == Value) return true;
		bEnabled = Value;
		if (Root)
		{
			Root->bRefreshHover = true;
			Invalidate(EMonaDirty::Paint);
			if (!Value) Root->LoseOwnership(this);
			Root->FlushEdits();
		}
		return true;
	}

	auto MWidget::IsEffectivelyEnabled() const -> bool
	{
		if (!bEnabled) return false;
		for (auto Node = GetParent(); Node; Node = Node->GetParent())
			if (!Node->IsEnabled()) return false;
		return true;
	}

	auto MWidget::ContainsWidget(std::shared_ptr<MWidget> Target) const -> bool
	{
		for (; Target; Target = Target->GetParent())
			if (Target.get() == this) return true;
		return false;
	}

	auto MWidget::HasFocusWithin() const -> bool { return Root && ContainsWidget(Root->GetFocus()); }
	auto MWidget::HasCapture() const -> bool { return Root && Root->GetCapture().get() == this; }

	auto MWidget::SetCollapsed(bool Value) -> bool
	{
		if (!CanChange()) return false;
		if (Root && Root->bDispatch)
		{
			Root->Pending.emplace_back([Self = shared_from_this(), Value] { Self->SetCollapsed(Value); });
			return true;
		}
		if (Value == bCollapsed) return true;
		bCollapsed = Value;
		if (Value && Root) Root->LoseOwnership(this);
		Invalidate(EMonaDirty::Layout);
		if (Root) Root->FlushEdits();
		return true;
	}

	auto MWidget::CanChange() const -> bool { return !Root || !Root->bTraversing; }

	auto MWidget::Invalidate(EMonaDirty Reason) -> void
	{
		if (!CanChange() || !Root) return;
		if (Reason == EMonaDirty::MeasureLeaf && !Root->bMeasure)
		{
			auto& Leaves = Root->DirtyLeaves;
			if (Leaves.empty() || Leaves.back() != this) Leaves.push_back(this);
		}
		if (Reason == EMonaDirty::Layout)
		{
			// Tree edits invalidate all borrowed pointers before the next traversal.
			Root->DirtyLeaves.clear();
			Root->Entries.clear();
			Root->bMeasure = true;
		}
		if (Reason == EMonaDirty::Layout || Reason == EMonaDirty::Arrange) Root->bLayout = true;
		Root->bPaint = true;
	}

	auto MWidget::GetSurfaceScale() const -> float
	{
		return Root ? Root->Scale : 1.f;
	}

	auto MWidget::HasFocus() const -> bool
	{
		return Root && Root->GetFocus().get() == this;
	}

	auto MWidget::Measure() -> void
	{
		if (bCollapsed)
		{
			Desired = {};
			return;
		}
		for (const auto& Child : Children) Child->Measure();
		Desired = ComputeDesiredSize();
	}

	auto MWidget::ComputeDesiredSize() const -> FVector2f
	{
		FVector2f Result{};
		for (const auto& Child : Children)
		{
			if (Child->IsCollapsed()) continue;
			const auto Size = Child->Desired + Child->ParentSlot.Padding.Size();
			Result.x = std::max(Result.x, Size.x);
			Result.y = std::max(Result.y, Size.y);
		}
		return Result;
	}

	auto MWidget::AlignIn(FMonaRect Bounds) const -> FMonaRect
	{
		auto Align = [](float& Start, float& End, float Size, EMonaAlign Rule) {
			const float Space = std::max(0.f, End - Start);
			Size = Rule == EMonaAlign::Fill ? Space : std::min(Space, Size);
			if (Rule == EMonaAlign::Center) Start += (Space - Size) * 0.5f;
			if (Rule == EMonaAlign::End) Start += Space - Size;
			End = Start + Size;
		};
		const auto& P = ParentSlot.Padding;
		Bounds.Min += FVector2f{P.Left, P.Top};
		Bounds.Max -= FVector2f{P.Right, P.Bottom};
		Align(Bounds.Min.x, Bounds.Max.x, Desired.x, ParentSlot.Horizontal);
		Align(Bounds.Min.y, Bounds.Max.y, Desired.y, ParentSlot.Vertical);
		return Bounds;
	}

	auto MWidget::OnArrangeChildren(FMonaRect Bounds, const FArrangeChild& Arrange) const -> void
	{
		for (const auto& Child : Children)
			if (!Child->IsCollapsed()) Arrange(*Child, Child->AlignIn(Bounds));
	}

	auto MWidget::Paint(FMonaPaintList& Output, FMonaRect Bounds, FMonaRect Clip) const -> void
	{
		OnPaint(Output, Bounds, Clip);
	}

	auto MBoxPanel::ComputeDesiredSize() const -> FVector2f
	{
		FVector2f Result{};
		for (const auto& Child : GetChildren())
		{
			if (Child->IsCollapsed()) continue;
			const auto Size = Child->Desired + Child->ParentSlot.Padding.Size();
			Result.x = bHorizontal ? Result.x + Size.x : std::max(Result.x, Size.x);
			Result.y = bHorizontal ? std::max(Result.y, Size.y) : Result.y + Size.y;
		}
		return Result;
	}

	auto MBoxPanel::OnArrangeChildren(FMonaRect Bounds, const FArrangeChild& Arrange) const -> void
	{
		auto Axis = [this](FVector2f Size) { return bHorizontal ? Size.x : Size.y; };
		double Weight = 0;
		float Remaining = Axis(Bounds.Max - Bounds.Min);
		for (const auto& Child : GetChildren())
		{
			if (Child->IsCollapsed()) continue;
			const auto& Slot = Child->ParentSlot;
			Remaining -= Axis(Slot.Padding.Size());
			if (Slot.FillWeight) Weight += *Slot.FillWeight;
			else Remaining -= Axis(Child->Desired);
		}
		const double Unit = Weight > 0 ? std::max(0.f, Remaining) / Weight : 0;
		auto& Start = bHorizontal ? Bounds.Min.x : Bounds.Min.y;
		auto& End = bHorizontal ? Bounds.Max.x : Bounds.Max.y;
		for (const auto& Child : GetChildren())
		{
			if (Child->IsCollapsed()) continue;
			const auto& Slot = Child->ParentSlot;
			const float Size = Slot.FillWeight ? float(Unit * *Slot.FillWeight) : Axis(Child->Desired);
			End = Start + Size + Axis(Slot.Padding.Size());
			Arrange(*Child, Child->AlignIn(Bounds));
			Start = End;
		}
	}

	auto MBox::SetSize(FVector2f Value) -> void
	{
		if (!CanChange() || Value == Size || Value.x < 0 || Value.y < 0
			|| !std::isfinite(Value.x) || !std::isfinite(Value.y)) return;
		Size = Value;
		Invalidate(EMonaDirty::Layout);
	}

	auto MBox::SetColor(uint32 Value) -> void
	{
		if (!CanChange() || Value == Color) return;
		Color = Value;
		Invalidate(EMonaDirty::Paint);
	}
}
