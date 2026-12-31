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

	auto MWidget::GetChildren() const -> const FMonaChildView&
	{
		static const std::vector<std::shared_ptr<FMonaChildSlot>> Empty;
		static const FMonaChildView View{Empty, {}};
		return View;
	}

	auto MWidget::BindAttribute(const void* Member, FMonaAttributeDefinition Definition, FEvaluate Evaluate) -> void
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
		if (It != Bindings.end()) Bindings.erase(It);
		if (Evaluate)
		{
			auto Binding = std::make_shared<FAttributeBinding>(Member, Definition, std::move(Evaluate));
			auto Key = [](const auto& Entry) {
				return std::pair{!Entry->Definition.AffectsVisibility, Entry->Definition.Order};
			};
			Bindings.insert(std::ranges::upper_bound(Bindings, Key(Binding), {}, Key), Binding);
		}
		else if (Bindings.empty())
		{
			if (Root) std::erase_if(Root->Driver.EditAttributeWidgets(), [this](const auto& Entry) { return Entry.Pin().get() == this; });
			Attributes.reset();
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
			// A prior change notification can remove a later binding, including a child slot.
			if (Snapshot != Attributes && !std::ranges::contains(*Attributes, Entry)) continue;
			if (IsCollapsed() && !Entry->Definition.AffectsVisibility) return;
			Entry->Evaluate(Entry->Definition);
		}
	}

	auto MWidget::SetRoot(FMonaWidgetRoot* Owner) -> void
	{
		if (Root == Owner) return;
		if (Root)
		{
			auto Matches = [this](const auto& Entry) { return Entry.Pin().get() == this; };
			Root->RetireTimers(*this);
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
			if (Attributes)
			{
				Owner->Driver.EditAttributeWidgets().emplace_back(*this);
				if (Owner->Driver.Mounts) Owner->Driver.Mounts->emplace_back(*this);
			}
		}
		// Root and style callbacks can address the parent while it still owns the slot.
		const auto Changing = (Owner ? Owner : Root)->Notify();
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
		}
	}

	auto MWidget::GetStyleSet() const -> const FMonaStyleSet*
	{
		return Root ? Root->Style.get() : nullptr;
	}

	auto MWidget::RefreshStyle() -> void
	{
		const auto Mount = MountGeneration;
		OnStyleChanged();
		if (Mount != MountGeneration) return;
		// Style callbacks may change slots before measurement or retire a sibling.
		std::vector<FMonaWidgetAttachment> Children;
		for (const auto& Child : GetChildren()) Children.emplace_back(*Child);
		for (const auto& Entry : Children)
			if (auto Child = Entry.Pin()) Child->RefreshStyle();
	}

	auto MWidget::GetAttributeDescriptor() const -> const FMonaAttributeDescriptor&
	{
		using F = FMonaAttributeDescriptor;
		static const F Descriptor{
			F::Member<&MWidget::Visibility>({.Name = "Visibility", .AffectsVisibility = true,
				.OnChanged = [](MWidget& Widget) {
					if (!Widget.Root) return;
					auto* Root = Widget.Root;
					if (!Widget.IsVisible()) Root->LoseOwnership(&Widget);
					else Root->ReleaseInvisibleCaptures(Widget);
					Root->FlushEdits();
				}}),
			F::Member<&MWidget::EnabledAttribute>({.Name = "Enabled", .Prerequisite = "Visibility",
				.OnChanged = [](MWidget& Widget) {
					if (!Widget.Root) return;
					Widget.Root->QueueSyntheticMoves();
					if (!Widget.IsEnabled()) Widget.Root->LoseOwnership(&Widget);
					Widget.Root->FlushEdits();
				}})
		};
		return Descriptor;
	}

	auto MWidget::SetEnabled(TAttribute<bool> Value) -> void
	{
		if (Root && Root->DefersEdits())
		{
			DeferEdit([this, Value = std::move(Value)]() mutable { SetEnabled(std::move(Value)); });
			return;
		}
		EnabledAttribute.Assign(*this, std::move(Value));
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

	auto MWidget::HasFocusWithin() const -> bool { return Root && Root->User().Focus.Contains(this); }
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
		SetVisibility(std::move(Value).Transform([](bool Collapsed) {
			return Collapsed ? EMonaVisibility::Collapsed : EMonaVisibility::Visible;
		}));
	}

	auto MWidget::SetRenderTransform(FMonaTransform Transform, FVector2f Pivot) -> bool
	{
		if (!CanChange() || !Transform.IsFinite() || !std::isfinite(Pivot.x) || !std::isfinite(Pivot.y)) return false;
		if (Transform == RenderTransform && Pivot == RenderPivot) return true;
		RenderTransform = Transform;
		RenderPivot = Pivot;
		if (!Transform.Inverse() && Root) Root->LoseOwnership(this);
		Invalidate(EMonaInvalidateWidgetReason::Arrange);
		return true;
	}

	auto MWidget::SetVisibility(TAttribute<EMonaVisibility> Value) -> void
	{
		if (Root && Root->DefersEdits())
		{
			DeferEdit([this, Value = std::move(Value)]() mutable { SetVisibility(std::move(Value)); });
			return;
		}
		Visibility.Assign(*this, std::move(Value));
	}

	auto MWidget::CanChange() const -> bool { return !Root || !Root->bTraversing; }

	auto MWidget::DeferEdit(std::function<void()> Apply) -> void
	{
		Root->Pending.emplace_back([Mount = FMonaWidgetAttachment(*this), Apply = std::move(Apply)] {
			if (auto Owner = Mount.Pin()) Apply();
		});
	}

	auto MWidget::Invalidate(EMonaInvalidateWidgetReason Reason) -> void
	{
		if (!Root) return;
		if (Root->bTraversing)
		{
			Root->DeferredInvalidations.push_back({FMonaWidgetAttachment(*this), Reason});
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
		if (!CanChange()) return DeferEdit([this, Value] { SetSize(Value); });
		if (Value == Size || Value.x < 0 || Value.y < 0
			|| !std::isfinite(Value.x) || !std::isfinite(Value.y)) return;
		Size = Value;
		Invalidate(EMonaInvalidateWidgetReason::Layout);
	}

	auto MBox::SetColor(uint32 Value) -> void
	{
		if (!CanChange()) return DeferEdit([this, Value] { SetColor(Value); });
		if (Value == Color) return;
		Color = Value;
		Invalidate(EMonaInvalidateWidgetReason::Paint);
	}
}
