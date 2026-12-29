#include "Widgets/MonaWidgetRoot.h"
#include "Misc/Time.h"
#include "Templates/GuardValue.h"

namespace Durin
{
	auto FMonaWidgetRoot::TickWidgets() -> void
	{
		if (!bDispatch && !bTraversing) Driver.Tick();
	}

	auto FMonaWidgetRoot::FUpdateDriver::Tick() -> void
	{
		if (bTicking || TickableWidgets.empty()) return;
		const TGuardValue Ticking(bTicking, true);
		const double Now = FTime::Seconds();
		const float Delta = static_cast<float>(Now - LastTick.value_or(Now));
		LastTick = Now;
		// Callbacks may remove siblings or mount new widgets. New entries wait for the next frame.
		const auto Widgets = TickableWidgets;
		for (const auto& Entry : Widgets)
		{
			if (auto Widget = Entry.Pin(); Widget && !Widget->IsEffectivelyCollapsed())
				Widget->Tick(Widget->GetArrangedGeometry(), Now, Delta);
		}
	}

	auto FMonaWidgetRoot::FUpdateDriver::EditAttributeWidgets() -> FAttributeWidgets&
	{
		// Copy only when a binding changes membership during evaluation.
		if (AttributeWidgets.use_count() > 1) AttributeWidgets = std::make_shared<FAttributeWidgets>(*AttributeWidgets);
		return *AttributeWidgets;
	}

	auto FMonaWidgetRoot::FUpdateDriver::Evaluate() -> void
	{
		const TGuardValue Updating(bUpdatingWidgets, true);
		if (!RefreshRequests.empty())
		{
			for (auto& Weak : std::exchange(RefreshRequests, {}))
				if (auto Widget = Weak.Pin()) Widget->OnWidgetUpdate();
		}
		// Resolve visibility before evaluating content or reusing the paint snapshot.
		// Hold a stable list because change handlers can replace entire subtrees.
		if (!AttributeWidgets->empty())
		{
			const auto Widgets = AttributeWidgets;
			for (const auto& Entry : *Widgets)
			{
				auto Widget = Entry.Pin();
				if (!Widget) continue;
				const auto Parent = Widget->GetParent();
				if (!Parent || !Parent->IsEffectivelyCollapsed()) Widget->UpdateAttributes();
			}
		}
	}

	auto FMonaWidgetRoot::Update() -> std::shared_ptr<const FMonaWindowElementList>
	{
		float DeltaSeconds = 0;
		if (IsDragDropping())
			DeltaSeconds = std::chrono::duration<float>(std::chrono::steady_clock::now() - LastDragUpdate).count();
		return Update(DeltaSeconds);
	}

	auto FMonaWidgetRoot::Update(float DeltaSeconds, std::optional<double> TimeSeconds) -> std::shared_ptr<const FMonaWindowElementList>
	{
		const auto& Snapshot = Publisher.CachedElements.Snapshot;
		if (bTraversing || bDispatch || Driver.bUpdatingWidgets) return Snapshot;
		Driver.Evaluate();
		Publisher.LastPaint = {};
		if (!Menus.PendingRow.expired()) Menus.UpdatePending(*this, TimeSeconds ? *TimeSeconds : FTime::Seconds());
		if (Pending.empty() && DeferredInvalidations.empty() && Invalidation.Widgets.Volatile.empty()
			&& !bDragPaintDirty && !Invalidation.NeedsPaint()
			&& !bRefreshHover && Style == RequestedStyle() && !IsDragDropping()) return Snapshot;
		RefreshLayout();
		if (IsDragDropping()) UpdateDrag(DeltaSeconds);
		if (!Invalidation.Widgets.Volatile.empty())
		{
			bTraversing = true;
			Invalidation.UpdateVolatilePaint(TimeSeconds ? *TimeSeconds : FTime::Seconds());
			bTraversing = false;
			FlushEdits();
			if (Invalidation.NeedsLayout()) RefreshLayout();
		}
		if (!std::exchange(bDragPaintDirty, false) && !Invalidation.NeedsPaint()) return Snapshot;
		return Publisher.Publish(*this);
	}
}
