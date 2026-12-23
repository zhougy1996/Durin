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
		Root = Owner;
		for (const auto& Child : Children) Child->SetRoot(Owner);
	}

	auto MWidget::EditChild(EEdit Edit, std::shared_ptr<MWidget> Child) -> bool
	{
		if (!CanChange()) return false;
		if (Root && Root->bDispatch)
		{
			Root->Pending.emplace_back([Self = shared_from_this(), Edit, Child] { Self->EditChild(Edit, Child); });
			return true;
		}
		if (Edit == EEdit::Replace && (Children.empty() ? !Child : Children.front() == Child)) return true;
		if (!Child && Edit != EEdit::Replace) return false;

		if (Edit != EEdit::Remove && Child)
		{
			if (Child->Root || Child->GetParent() || Child->IsWindow() || weak_from_this().expired()) return false;
			for (auto Ancestor = shared_from_this(); Ancestor; Ancestor = Ancestor->GetParent())
				if (Ancestor == Child) return false;

			// A loss callback on the previous child may try to adopt the replacement.
			Child->ParentWidget = weak_from_this();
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
			auto Size = Child->GetCachedDesiredSize();
			Result.x = std::max(Result.x, Size.x);
			Result.y = std::max(Result.y, Size.y);
		}
		return Result;
	}

	auto MWidget::OnArrangeChildren(FMonaRect Bounds, const FArrangeChild& Arrange) const -> void
	{
		for (const auto& Child : Children) Arrange(*Child, Bounds);
	}

	auto MWidget::Paint(FMonaPaintList& Output, FMonaRect Bounds, FMonaRect Clip) const -> void
	{
		OnPaint(Output, Bounds, Clip);
	}

	auto MVerticalBox::ComputeDesiredSize() const -> FVector2f
	{
		FVector2f Result{};
		for (const auto& Child : GetChildren())
		{
			auto Size = Child->GetCachedDesiredSize();
			Result.x = std::max(Result.x, Size.x);
			Result.y += Size.y;
		}
		return Result;
	}

	auto MVerticalBox::OnArrangeChildren(FMonaRect Bounds, const FArrangeChild& Arrange) const -> void
	{
		for (const auto& Child : GetChildren())
		{
			Bounds.Max.y = Bounds.Min.y + Child->GetCachedDesiredSize().y;
			Arrange(*Child, Bounds);
			Bounds.Min.y = Bounds.Max.y;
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
