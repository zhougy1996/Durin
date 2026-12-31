#include "Widgets/MonaWidgetRoot.h"
#include "MonaEventRouter.h"
#include "Misc/Time.h"
#include "Templates/GuardValue.h"

namespace Durin
{
	namespace
	{
		auto IsBranchVisible(const MWidget& Widget) -> bool
		{
			if (!Widget.IsVisible()) return false;
			for (auto Parent = Widget.GetParent(); Parent; Parent = Parent->GetParent())
				if (!Parent->IsVisible()) return false;
			return true;
		}
	}

	struct FMonaActiveTimerHandle::FTimer
	{
		std::weak_ptr<MWidget> Owner;
		bool Surface = false;
		bool PerUpdate = false;
		bool Active = true;
		double Period, Deadline, Last;
		FMonaActiveTimerDelegate Callback;
		auto Cancel() -> void { Active = false; Callback = {}; }
	};

	auto FMonaActiveTimerHandle::Cancel() const -> void
	{
		if (auto Entry = Timer.lock()) Entry->Cancel();
	}

	auto FMonaActiveTimerHandle::IsActive() const -> bool
	{
		auto Entry = Timer.lock();
		return Entry && Entry->Active;
	}

	auto FMonaWidgetRoot::GetCurrentTime() const -> double
	{
		return Clock ? Clock() : FTime::Seconds();
	}

	auto MWidget::GetCurrentTime() const -> double
	{
		return Root ? Root->GetCurrentTime() : FTime::Seconds();
	}

	auto MWidget::RegisterActiveTimer(double Period, FMonaActiveTimerDelegate Callback) -> FMonaActiveTimerHandle
	{
		if (!Root) return {};
		return Root->AddTimer(this, Period, GetCurrentTime() + Period, std::move(Callback));
	}

	auto FMonaWidgetRoot::ScheduleOnce(MWidget& Owner, double Deadline, std::function<void(double)> Callback)
		-> FMonaActiveTimerHandle
	{
		if (!Callback) return {};
		return AddTimer(&Owner, 0, Deadline, [Call = std::move(Callback)](double Now, float) {
			Call(Now);
			return EMonaActiveTimerReturn::Stop;
		}, true);
	}

	auto FMonaWidgetRoot::AddTimer(MWidget* Owner, double Period, double Deadline, FMonaActiveTimerDelegate Callback, bool OneShot)
		-> FMonaActiveTimerHandle
	{
		if (!Callback || !std::isfinite(Deadline) || !std::isfinite(Period) || Period < 0
			|| (Owner && Owner->Root != this)) return {};
		auto Timer = std::make_shared<FTimer>();
		if (Owner) Timer->Owner = Owner->weak_from_this();
		else Timer->Surface = true;
		Timer->PerUpdate = Period == 0 && !OneShot;
		Timer->Period = Period;
		Timer->Deadline = Deadline;
		Timer->Last = Deadline - Period;
		Timer->Callback = std::move(Callback);
		Driver.Timers.push_back(Timer);
		FMonaActiveTimerHandle Handle;
		Handle.Timer = Timer;
		return Handle;
	}

	auto FMonaWidgetRoot::RetireTimers(MWidget& Owner) -> void
	{
		for (const auto& Timer : Driver.Timers)
			if (Timer->Owner.lock().get() == &Owner) Timer->Cancel();
	}

	auto FMonaWidgetRoot::PumpActiveTimers(double Now) -> void
	{
		if (!bWindowVisible || IsTreeLocked() || InputDepth || bFlushing || Driver.bTicking || Driver.bUpdatingWidgets) return;
		const TGuardValue Updating(Driver.bUpdatingWidgets, true);
		RunTimers(Now, true);
	}

	auto FMonaWidgetRoot::RunTimers(double Now, bool TimedOnly) -> void
	{
		if (Driver.Timers.empty()) return;
		// Freeze the count, not the array storage. Callbacks may add timers or retire siblings.
		const size_t Count = Driver.Timers.size();
		for (size_t I = 0; I < Count; ++I)
		{
			auto Timer = Driver.Timers[I];
			if (!Timer->Active || (Timer->PerUpdate ? TimedOnly : Now < Timer->Deadline)) continue;
			auto Owner = Timer->Owner.lock();
			if (!Timer->Surface && (!Owner || !IsBranchVisible(*Owner))) continue;
			if (TimedOnly) Requests.Add(EMonaWakeReason::Timer);
			const float Elapsed = float(std::max(0., Now - Timer->Last));
			Timer->Last = Now;
			auto Call = std::move(Timer->Callback);
			if (Call(Now, Elapsed) == EMonaActiveTimerReturn::Stop || !Timer->Active)
			{
				Timer->Cancel();
				continue;
			}
			Timer->Callback = std::move(Call);
			// Skip missed pulses without drifting away from the original phase.
			if (Timer->Period > 0)
				Timer->Deadline = Now + (Timer->Period - std::fmod(Now - Timer->Deadline, Timer->Period));
		}
		std::erase_if(Driver.Timers, [](const auto& Timer) { return !Timer->Active; });
	}

	auto FMonaWidgetRoot::GetWakeSchedule(double Now) const -> FMonaWakeSchedule
	{
		using enum EMonaWakeReason;
		if (!bWindowVisible) return {};
		auto Work = Requests;
		if (Arrangement.bPendingReflow || !Arrangement.Reveals.empty() || !Pending.empty() || !PendingLosses.empty() || bCancelPending || !DeferredInvalidations.empty() || !Driver.RefreshRequests.empty()) Work.Add(Request);
		if (bDragPaintDirty || HasSyntheticMoves() || this->Invalidation.NeedsPaint() || Style != RequestedStyle())
			Work.Add(EMonaWakeReason::Invalidation);
		if (Publisher.HasViewport) Work.Add(Viewport);
		for (const auto& Entry : Driver.Timers)
		{
			if (!Entry->Active) continue;
			auto Owner = Entry->Owner.lock();
			if (!Entry->Surface && (!Owner || !IsBranchVisible(*Owner))) continue;
			if (Entry->PerUpdate || Entry->Deadline <= Now) Work.Add(Timer);
			if (!Entry->PerUpdate) Work.Include(Entry->Deadline);
		}
		for (const auto& Entry : Driver.TickableWidgets)
			if (auto Widget = Entry.Pin(); Widget && IsBranchVisible(*Widget))
			{
				Work.Add(Tick);
				break;
			}
		for (const auto& Entry : *Driver.AttributeWidgets)
		{
			auto Widget = Entry.Pin();
			if (!Widget || !Widget->Attributes) continue;
			auto Parent = Widget->GetParent();
			if (Parent && Parent->IsEffectivelyCollapsed()) continue;
			// Visibility bindings precede ordinary bindings and can expand a collapsed widget.
			if (Widget->IsCollapsed() && !Widget->Attributes->front()->Definition.AffectsVisibility) continue;
			Work.Add(Sample);
			break;
		}
		return Work;
	}

	auto FMonaWidgetRoot::TickWidgets() -> void
	{
		if (bWindowVisible && !InputDepth && !IsTreeLocked() && !bFlushing && !Driver.bUpdatingWidgets) Driver.Tick(GetCurrentTime());
	}

	auto FMonaWidgetRoot::FUpdateDriver::Tick(double Now) -> void
	{
		if (bTicking || TickableWidgets.empty()) return;
		const TGuardValue Ticking(bTicking, true);
		const float Delta = static_cast<float>(Now - LastTick.value_or(Now));
		LastTick = Now;
		// Callbacks may remove siblings or mount new widgets. New entries wait for the next frame.
		const auto Widgets = TickableWidgets;
		for (const auto& Entry : Widgets)
		{
			if (auto Widget = Entry.Pin(); Widget && IsBranchVisible(*Widget))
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
			EvaluateAttributes(*Widgets);
		}
	}

	auto FMonaWidgetRoot::FUpdateDriver::EvaluateAttributes(const FAttributeWidgets& Widgets) -> void
	{
		for (const auto& Entry : Widgets)
		{
			auto Widget = Entry.Pin();
			if (!Widget) continue;
			const auto Parent = Widget->GetParent();
			if (!Parent || !Parent->IsEffectivelyCollapsed()) Widget->UpdateAttributes();
		}
	}

	auto FMonaWidgetRoot::Update() -> std::shared_ptr<const FMonaWindowElementList>
	{
		return Update(-1.f);
	}

	auto FMonaWidgetRoot::Update(float DeltaSeconds, std::optional<double> TimeSeconds) -> std::shared_ptr<const FMonaWindowElementList>
	{
		if (!bWindowVisible || IsTreeLocked() || InputDepth || bFlushing || Driver.bTicking || Driver.bUpdatingWidgets)
			return Publisher.CachedElements.Snapshot;
		return Driver.Update(*this, DeltaSeconds, TimeSeconds ? *TimeSeconds : GetCurrentTime());
	}

	auto FMonaWidgetRoot::FUpdateDriver::Update(FMonaWidgetRoot& Root, float DeltaSeconds, double Now)
		-> std::shared_ptr<const FMonaWindowElementList>
	{
		const TGuardValue Updating(bUpdatingWidgets, true);
		Root.Requests = {};
		Root.FlushEdits();
		Evaluate();
		Root.DragDelta = DeltaSeconds;
		Root.RunTimers(Now, false);
		Root.RefreshLayout(true);

		// A hover callback may dirty geometry again. Leave that movement for the next tick.
		if (!Root.Invalidation.NeedsLayout() && Root.HasSyntheticMoves())
		{
			Root.ForEachPointer([&](FMonaInputId Id, auto& State) {
				if (!State.bSyntheticMove || Root.Invalidation.NeedsLayout()) return;
				FInputScope Scope(Root, Id);
				FMonaEventRouter::SynthesizeMove(Root);
				if (Root.Invalidation.NeedsLayout()) Root.RefreshLayout();
			});
		}
		if (Root.Invalidation.NeedsLayout() || (!std::exchange(Root.bDragPaintDirty, false) && !Root.Invalidation.NeedsPaint()))
			return Root.Publisher.CachedElements.Snapshot;
		auto Snapshot = Root.Publisher.Publish(Root);
		Root.FlushLosses();
		return Snapshot;
	}
}
