#include "Widgets/MWidget.h"

#include "Widgets/MonaWidgetRoot.h"

namespace Durin
{
	auto MWidget::RevealDelta(FMonaRect Target, float Padding) const -> float
	{
		const auto View = GetArrangedBounds();
		const float Start = Target.Min.y - View.Min.y;
		const float End = Target.Max.y - View.Max.y;
		if (Start >= 0 && End <= 0) return 0;
		if (End >= Start) return Start;
		Padding = std::min(Padding, (Start - End) * 0.5f);
		return Start < 0 ? Start - Padding : End + Padding;
	}

	auto MWidget::Construct() -> void {}

	auto MWidget::AsWidget() -> std::shared_ptr<MWidget> { return shared_from_this(); }

	auto MWidget::BindAttribute(FName Key, bool Live, std::function<void()> Evaluate) -> void
	{
		UnregisterAttribute(Key);
		if (!Attributes) Attributes = std::make_unique<FAttributes>();
		Attributes->Bindings.push_back(std::make_shared<FAttributeBinding>(Key, Live, std::move(Evaluate)));
		if (Live)
		{
			if (!std::exchange(Attributes->Live, true) && Root) Root->LiveAttributes.push_back(shared_from_this());
		}
		else InvalidateAttributes();
	}

	auto MWidget::UnregisterAttribute(FName Key) -> void
	{
		if (!Attributes || !CanChange()) return;
		std::erase_if(Attributes->Bindings, [Key](const auto& Entry) { return Entry->Key == Key; });
		if (Attributes->Live && std::ranges::none_of(Attributes->Bindings, &FAttributeBinding::Live))
		{
			Attributes->Live = false;
			if (Root) std::erase(Root->LiveAttributes, shared_from_this());
		}
		if (Attributes->Bindings.empty())
		{
			if (Root && Attributes->Queued) std::erase(Root->DirtyAttributes, shared_from_this());
			Attributes.reset();
		}
	}

	auto MWidget::InvalidateAttributes() -> void
	{
		if (Root && Attributes && !std::exchange(Attributes->Queued, true))
			Root->DirtyAttributes.push_back(shared_from_this());
	}

	auto MWidget::UpdateAttributes(bool Live) -> void
	{
		if (!Attributes) return;
		if (!Live) Attributes->Queued = false;
		// Applying one attribute can detach the widget or replace another binding.
		if (Attributes->Bindings.size() == 1)
		{
			const auto Entry = Attributes->Bindings.front();
			if (Entry->Live == Live) Entry->Evaluate();
			return;
		}
		const auto Bindings = Attributes->Bindings;
		for (const auto& Entry : Bindings)
		{
			if (!Root || !Attributes) return;
			if (Entry->Live == Live && std::ranges::contains(Attributes->Bindings, Entry)) Entry->Evaluate();
		}
	}

	auto MWidget::SetRoot(FMonaWidgetRoot* Owner) -> void
	{
		auto Transfer = [&](auto Member) {
			if (Root) std::erase(Root->*Member, shared_from_this());
			if (Owner) (Owner->*Member).push_back(shared_from_this());
		};
		if (HasDynamicChildren()) Transfer(&FMonaWidgetRoot::DynamicParents);
		if (CanTick()) Transfer(&FMonaWidgetRoot::TickableWidgets);
		if (Attributes)
		{
			if (Attributes->Live) Transfer(&FMonaWidgetRoot::LiveAttributes);
			if (Root && std::exchange(Attributes->Queued, false)) std::erase(Root->DirtyAttributes, shared_from_this());
		}
		const auto* Previous = GetStyleSet();
		if (Root && !Root->DeferredInvalidations.empty())
			std::erase_if(Root->DeferredInvalidations, [this](const auto& Request) { return Request.Widget.lock().get() == this; });
		ArrangementIndex = {};
		Root = Owner;
		if (Attributes && std::ranges::any_of(Attributes->Bindings, [](const auto& Entry) { return !Entry->Live; }))
			InvalidateAttributes();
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

	auto MWidget::EditChild(EEdit Edit, std::shared_ptr<MWidget> Child, FMonaSlot Slot, FPlacementData Data) -> bool
	{
		if (!Slot.IsValid()) return false;
		if (const auto* Size = std::get_if<FMonaBoxSize>(&Data); Size && !Size->IsValid()) return false;
		if (const auto* Cell = std::get_if<FMonaGridCell>(&Data); Cell && !Cell->IsValid()) return false;
		if (Root && (Root->bDispatch || Root->bTraversing))
		{
			Root->Pending.emplace_back([Self = shared_from_this(), Edit, Child, Slot, Data] { Self->EditChild(Edit, Child, Slot, Data); });
			return true;
		}
		if (Edit == EEdit::Replace && Children.empty() && !Child) return true;
		if (Edit == EEdit::Configure || (Edit == EEdit::Replace && Child && Child->GetParent().get() == this))
		{
			if (!Child || Child->GetParent().get() != this) return false;
			if (Child->ParentSlot == Slot && Child->PlacementData == Data) return true;
			bool MeasureAgain = Child->ParentSlot.Padding != Slot.Padding;
			if (Child->PlacementData != Data)
			{
				if (const auto* Size = std::get_if<FMonaBoxSize>(&Data))
					MeasureAgain |= Size->Limits != std::get<FMonaBoxSize>(Child->PlacementData).Limits;
				else MeasureAgain |= std::holds_alternative<FMonaGridCell>(Data);
				OnSlotsChanged();
			}
			Child->ParentSlot = Slot;
			Child->PlacementData = Data;
			Invalidate(MeasureAgain ? EMonaInvalidateWidgetReason::Layout : EMonaInvalidateWidgetReason::Arrange);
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
			Child->PlacementData = Data;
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
				Old->PlacementData = {};
				Children.erase(It);
			}
		}
		if (Edit == EEdit::Prepend)
			Children.insert(Children.begin(), std::move(Child));
		else if (Edit != EEdit::Remove && Child)
			Children.push_back(std::move(Child));
		OnSlotsChanged();
		Invalidate(EMonaInvalidateWidgetReason::ChildOrder);
		if (Root) Root->FlushEdits();
		return true;
	}

	auto MWidget::SetChildOrder(std::vector<std::shared_ptr<MWidget>> Order) -> bool
	{
		if (Root && (Root->bDispatch || Root->bTraversing))
		{
			Root->Pending.emplace_back([Self = shared_from_this(), Order = std::move(Order)]() mutable {
				Self->SetChildOrder(std::move(Order));
			});
			return true;
		}
		if (Children == Order) return true;
		if (Children.size() != Order.size()) return false;
		std::unordered_set<MWidget*> Seen;
		for (const auto& Child : Order)
			if (!Child || Child->GetParent().get() != this || !Seen.insert(Child.get()).second) return false;
		Children.swap(Order);
		OnSlotsChanged();
		Invalidate(EMonaInvalidateWidgetReason::ChildOrder);
		return true;
	}

	auto MWidget::SetEnabled(bool Value) -> bool
	{
		if (Root && (Root->bDispatch || Root->bTraversing))
		{
			Root->Pending.emplace_back([Self = shared_from_this(), Value] { Self->SetEnabled(Value); });
			return true;
		}
		if (bEnabled == Value) return true;
		bEnabled = Value;
		if (Root)
		{
			Root->bRefreshHover = true;
			Invalidate(EMonaInvalidateWidgetReason::Paint);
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

	auto MWidget::IsEffectivelyCollapsed() const -> bool
	{
		if (bCollapsed) return true;
		for (auto Node = GetParent(); Node; Node = Node->GetParent())
			if (Node->IsCollapsed()) return true;
		return false;
	}

	auto MWidget::ContainsWidget(std::shared_ptr<MWidget> Target) const -> bool
	{
		for (; Target; Target = Target->GetParent())
			if (Target.get() == this) return true;
		return false;
	}

	auto MWidget::HasFocusWithin() const -> bool { return Root && Root->Focus.Contains(this); }
	auto MWidget::ShouldShowFocusWithin() const -> bool
	{
		return HasFocusWithin() && Root->GetFocusCause() != EMonaFocusCause::Pointer;
	}
	auto MWidget::GetFocusedDescendant() const -> std::shared_ptr<MWidget>
	{
		return HasFocusWithin() ? Root->GetFocus() : nullptr;
	}
	auto MWidget::HasCapture() const -> bool { return Root && Root->GetCapture().get() == this; }

	auto MWidget::SetCollapsed(bool Value) -> bool
	{
		if (Root && (Root->bDispatch || Root->bTraversing))
		{
			Root->Pending.emplace_back([Self = shared_from_this(), Value] { Self->SetCollapsed(Value); });
			return true;
		}
		if (Value == bCollapsed) return true;
		bCollapsed = Value;
		if (Value && Root) Root->LoseOwnership(this);
		Invalidate(EMonaInvalidateWidgetReason::Visibility);
		if (Root) Root->FlushEdits();
		return true;
	}

	auto MWidget::CanChange() const -> bool { return !Root || !Root->bTraversing; }

	auto MWidget::SetVolatilePaint(bool Active) -> void
	{
		if (!CanChange() || bVolatilePaint == Active) return;
		bVolatilePaint = Active;
		if (Root) Root->Invalidation.SetVolatile(*this);
	}

	auto MWidget::Invalidate(EMonaInvalidateWidgetReason Reason) -> void
	{
		if (!Root) return;
		if (Root->bTraversing)
		{
			Root->DeferredInvalidations.push_back({weak_from_this(), Reason});
			return;
		}
		Root->Invalidation.Invalidate(Reason, this);
	}

	auto MWidget::GetArrangedGeometry() const -> FMonaGeometry
	{
		const auto* Proxy = Root ? Root->Invalidation.Widgets.Find(*this) : nullptr;
		return Proxy ? Proxy->Geometry : FMonaGeometry{};
	}

	auto MWidget::GetSurfaceScale() const -> float
	{
		return Root ? Root->Surface.PixelScale : 1.f;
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
			Result.x = std::min(std::numeric_limits<float>::max(), std::max(Result.x, Size.x));
			Result.y = std::min(std::numeric_limits<float>::max(), std::max(Result.y, Size.y));
		}
		return Result;
	}

	auto MWidget::AlignIn(FMonaRect Bounds) const -> FMonaRect
	{
		auto Align = [](float& Start, float& End, float Size, EMonaAlign Rule) {
			const float Space = std::max(0.f, End - Start);
			if (Rule == EMonaAlign::Fill || Size >= Space)
			{
				End = std::max(Start, End);
				return;
			}
			if (Rule == EMonaAlign::Center) Start += (Space - Size) * 0.5f;
			if (Rule == EMonaAlign::End) Start += Space - Size;
			End = Start + Size;
		};
		const auto& P = ParentSlot.Padding;
		Bounds.Min.x = std::min(Bounds.Max.x, Bounds.Min.x + P.Left);
		Bounds.Min.y = std::min(Bounds.Max.y, Bounds.Min.y + P.Top);
		Bounds.Max -= FVector2f{P.Right, P.Bottom};
		Align(Bounds.Min.x, Bounds.Max.x, Desired.x, ParentSlot.Horizontal);
		Align(Bounds.Min.y, Bounds.Max.y, Desired.y, ParentSlot.Vertical);
		return Bounds;
	}

	auto MWidget::OnArrangeChildren(FMonaRect Bounds, const FArrangeChild& Arrange) const -> void
	{
		if (auto* Child = Arrange.Query) return Arrange(*Child, Child->AlignIn(Bounds));
		for (const auto& Child : Children)
			if (!Child->IsCollapsed()) Arrange(*Child, Child->AlignIn(Bounds));
	}

	auto MBox::SetSize(FVector2f Value) -> void
	{
		if (!CanChange() || Value == Size || Value.x < 0 || Value.y < 0
			|| !std::isfinite(Value.x) || !std::isfinite(Value.y)) return;
		Size = Value;
		Invalidate(EMonaInvalidateWidgetReason::Layout);
	}

	auto MBox::SetColor(uint32 Value) -> void
	{
		if (!CanChange() || Value == Color) return;
		Color = Value;
		Invalidate(EMonaInvalidateWidgetReason::Paint);
	}
}
