#include "Widgets/MWidget.h"

#include "Widgets/MonaWidgetRoot.h"
#include "Templates/GuardValue.h"

namespace Durin
{
#if !DURIN_BUILD_SHIPPING
	MWidget::MWidget(std::source_location Site) : CreationSite(Site)
	{
		static std::atomic<uint64> NextId{1};
		LifetimeId = NextId.fetch_add(1, std::memory_order_relaxed);
	}
#endif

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

	auto MWidget::GetChildren() const -> const FMonaChildView&
	{
		static const std::vector<std::shared_ptr<FMonaChildSlot>> Empty;
		static const FMonaChildView View{Empty, {}};
		return View;
	}

	auto MWidget::BindAttribute(const void* Member, bool AffectsVisibility, std::source_location Site, std::function<void()> Evaluate) -> void
	{
		if (!Attributes)
		{
			if (!Evaluate) return;
			Attributes = std::make_shared<FBindings>();
			if (Root)
			{
				// A parent may acquire its first binding after its children were mounted.
				auto& Widgets = Root->Driver.EditAttributeWidgets();
				auto Before = std::ranges::find_if(Widgets, [this](const auto& Child) { return ContainsWidget(Child.Pin()); });
				Widgets.emplace(Before, *this);
			}
		}
		else if (Attributes.use_count() > 1)
		{
			if (!Evaluate && !std::ranges::contains(*Attributes, Member, &FAttributeBinding::Member)) return;
			// A change handler is editing this widget's active evaluation snapshot.
			Attributes = std::make_shared<FBindings>(*Attributes);
		}
		auto& Bindings = *Attributes;
		const auto It = std::ranges::find(Bindings, Member, &FAttributeBinding::Member);
		if (Evaluate)
		{
			auto Binding = std::make_shared<FAttributeBinding>(Member, AffectsVisibility, std::move(Evaluate));
#if !DURIN_BUILD_SHIPPING
			Binding->Site = Site;
#endif
			if (It != Bindings.end()) *It = std::move(Binding);
			else if (AffectsVisibility) Bindings.insert(Bindings.begin(), std::move(Binding));
			else Bindings.push_back(std::move(Binding));
		}
		else if (It != Bindings.end())
		{
			Bindings.erase(It);
			if (Bindings.empty())
			{
				if (Root) std::erase_if(Root->Driver.EditAttributeWidgets(), [this](const auto& Entry) { return Entry.Pin().get() == this; });
				Attributes.reset();
			}
		}
	}

	auto MWidget::UpdateAttributes() -> void
	{
		const auto Generation = MountGeneration;
		const auto Snapshot = Attributes;
		if (!Snapshot) return;
		for (const auto& Entry : *Snapshot)
		{
			if (MountGeneration != Generation || !Attributes) return;
			if (IsCollapsed() && !Entry->AffectsVisibility) return;
			if (Snapshot != Attributes && !std::ranges::contains(*Attributes, Entry)) continue;
#if !DURIN_BUILD_SHIPPING
			const TGuardValue Active(Root->Invalidation.Evaluating,
				FMonaInvalidationRoot::FBindingSource{LifetimeId, Generation, Entry->Site});
#endif
			Entry->Evaluate();
		}
	}

	auto MWidget::SetRoot(FMonaWidgetRoot* Owner) -> void
	{
		if (Root == Owner) return;
		if (Root)
		{
			auto Matches = [this](const auto& Entry) { return Entry.Pin().get() == this; };
			if (HasDynamicChildren()) std::erase_if(Root->Arrangement.DynamicParents, Matches);
			if (CanTick()) std::erase_if(Root->Driver.TickableWidgets, Matches);
			if (Attributes) std::erase_if(Root->Driver.EditAttributeWidgets(), Matches);
			std::erase_if(Root->Driver.RefreshRequests, Matches);
		}
		++MountGeneration;
		if (Owner)
		{
			if (HasDynamicChildren()) Owner->Arrangement.DynamicParents.emplace_back(*this);
			if (CanTick()) Owner->Driver.TickableWidgets.emplace_back(*this);
			if (Attributes) Owner->Driver.EditAttributeWidgets().emplace_back(*this);
		}
		const auto* Previous = GetStyleSet();
		ArrangementIndex = {};
		Root = Owner;
		for (const auto& Child : GetChildren()) Child->SetRoot(Owner);
		if (Previous != GetStyleSet()) OnStyleChanged();
		OnRootChanged();
	}

	auto MWidget::RequestWidgetUpdate() -> void
	{
		if (!Root) return;
		auto& Requests = Root->Driver.RefreshRequests;
		if (std::ranges::none_of(Requests, [this](const auto& Entry) { return Entry.Pin().get() == this; }))
		{
			Requests.emplace_back(*this);
#if !DURIN_BUILD_SHIPPING
			Root->Invalidation.Trace(EMonaTraceEvent::Wake, this);
#endif
		}
	}

	auto MWidget::GetStyleSet() const -> const FMonaStyleSet*
	{
		return Root ? Root->Style.get() : nullptr;
	}

	auto MWidget::RefreshStyle() -> void
	{
		OnStyleChanged();
		for (const auto& Child : GetChildren()) Child->RefreshStyle();
	}

	auto MWidget::SetEnabled(TAttribute<bool> Value) -> void
	{
		if (Root && (Root->bDispatch || Root->bTraversing))
		{
			Root->Pending.emplace_back([Self = shared_from_this(), Value = std::move(Value)]() mutable {
				Self->SetEnabled(std::move(Value));
			});
			return;
		}
		EnabledAttribute.Assign(*this, std::move(Value), [this](bool Current) {
			if (!Root) return;
			Root->bRefreshHover = true;
			if (!Current) Root->LoseOwnership(this);
			Root->FlushEdits();
		});
	}

	auto MWidget::IsEffectivelyEnabled() const -> bool
	{
		if (!IsEnabled()) return false;
		for (auto Node = GetParent(); Node; Node = Node->GetParent())
			if (!Node->IsEnabled()) return false;
		return true;
	}

	auto MWidget::IsEffectivelyCollapsed() const -> bool
	{
		if (IsCollapsed()) return true;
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

	auto MWidget::SetCollapsed(TAttribute<bool> Value) -> void
	{
		if (Root && (Root->bDispatch || Root->bTraversing))
		{
			Root->Pending.emplace_back([Self = shared_from_this(), Value = std::move(Value)]() mutable {
				Self->SetCollapsed(std::move(Value));
			});
			return;
		}
		CollapsedAttribute.Assign(*this, std::move(Value), [this](bool Current) {
			if (!Root) return;
			if (Current) Root->LoseOwnership(this);
			Root->FlushEdits();
		});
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
			Root->DeferredInvalidations.push_back({FMonaWidgetRoot::FAttachment(*this), Reason});
			return;
		}
		Root->Invalidation.Invalidate(Reason, this);
	}

	auto MWidget::GetArrangedGeometry() const -> FMonaGeometry
	{
		const auto* Proxy = Root ? Root->Invalidation.Widgets.Find(*this) : nullptr;
		return Proxy ? Proxy->Geometry : FMonaGeometry{};
	}

	auto MWidget::GetSurfaceSize() const -> FVector2f
	{
		return Root ? Root->Surface.GetLocalSize() : FVector2f{};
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
		if (IsCollapsed())
		{
			Desired = {};
			return;
		}
		for (const auto& Child : GetChildren()) Child->Measure();
		Desired = ComputeDesiredSize();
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
