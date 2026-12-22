#include "Widgets/MWidget.h"

#include "Widgets/MonaWidgetRoot.h"

namespace Durin
{
	auto MWidget::Construct() -> void {}

	auto MWidget::AsWidget() -> std::shared_ptr<MWidget> { return shared_from_this(); }

	auto MWidget::SetRoot(FMonaWidgetRoot* Owner) -> void
	{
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

		if (Edit != EEdit::Append)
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
		if (Edit != EEdit::Remove && Child)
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
		if (Reason == EMonaDirty::Layout)
		{
			Root->Entries.clear();
			Root->bLayout = true;
		}
		Root->bPaint = true;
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
