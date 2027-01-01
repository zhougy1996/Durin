#include "Widgets/MonaWidgetRoot.h"
#include "MonaEventRouter.h"

namespace Durin
{
	auto MWidget::IsDragOverHandler() const -> bool
	{
		return Root && Root->IsDragDropping() && Root->Session.Drag->Handler.lock().get() == this;
	}

	auto FMonaWidgetRoot::StartDragTimer() -> void
	{
		// Drag ownership can survive recycling of the originating row.
		DragTimer = AddTimer(nullptr, 0, GetCurrentTime(), [this](double, float Elapsed) {
			FInputScope Scope(*this, Session.Drag->Event.Pointer.Id);
			RefreshLayout();
			if (Pointer().bSyntheticMove) RefreshPointer();
			if (IsDragDropping()) UpdateDrag(DragDelta < 0 ? Elapsed : DragDelta);
			return IsDragDropping() ? EMonaActiveTimerReturn::Continue : EMonaActiveTimerReturn::Stop;
		});
	}

	auto FMonaWidgetRoot::UpdateDrag(float DeltaSeconds) -> void
	{
		// A stationary drag may outlive the source tree or its published snapshot.
		if (!Session.Drag->Event.Operation->IsSourceCurrent()) return CancelDragDrop();
		if (!Pointer().PointerPixels) return;
		auto RefreshFeedback = [this] {
			if (!IsDragDropping() || !bDragOverDirty || !Pointer().PointerPixels) return;
			RouteDrag(false);
			RefreshLayout();
		};
		// A model refresh can change the target before the tick. Scrolling can change it again.
		RefreshFeedback();
		if (!IsDragDropping()) return;
		auto Handler = Session.Drag->Handler.lock();
		if (!Handler || !std::isfinite(DeltaSeconds) || DeltaSeconds <= 0) return;
		{
			const auto ScopeGuard = Notify();
			Handler->OnDragAutoScroll(Session.Drag->Event, std::min(DeltaSeconds, 0.1f));
		}
		FlushEdits();
		RefreshLayout();
		if (Pointer().bSyntheticMove) RefreshPointer();
		RefreshFeedback();
	}

	auto FMonaWidgetRoot::DetectDrag(const FMonaPointerEvent& Event) -> bool
	{
		if (Session.IsDragDropping()) return false;
		const auto Delta = Event.Position - Pointer().DragDetection->Origin;
		if (Delta.x * Delta.x + Delta.y * Delta.y < DragTriggerDistance * DragTriggerDistance) return false;
		Pointer().Click = {};
		auto Source = Pointer().DragDetection->Target.Pin();
		auto Trigger = Event;
		Trigger.Button = Pointer().DragDetection->Button;
		Pointer().DragDetection.reset();
		if (!Source || BuildPath(Source, EPathPurpose::Capture).empty()) return false;
		const FMonaEventRouter::FReplyContext Context(*this, Event.Source);
		auto Reply = FMonaReply::Unhandled();
		{
			const auto Notifying = Notify();
			Reply = Source->OnDragDetected(Source->GetArrangedGeometry(), Trigger);
		}
		FMonaEventRouter::ProcessReply(Context, Source, Reply, &Trigger);
		// A desktop host re-routes the threshold sample to the window under the pointer.
		if (IsDragDropping() && LocalSession != nullptr)
		{
			RefreshLayout();
			if (IsDragDropping()) RefreshPointer();
			if (IsDragDropping()) RouteDrag(false);
		}
		return Reply.IsEventHandled() || !Context.CanCapture();
	}

	auto FMonaWidgetRoot::TransferDragTo(FMonaWidgetRoot& Destination, FMonaInput Leaving) -> bool
	{
		if (!IsDragDropping() || &Destination.Session != &Session || IsTreeLocked()
			|| Destination.IsTreeLocked()) return false;
		if (Leaving.Id != Session.Drag->Event.Pointer.Id) return false;
		FInputScope Scope(*this, Leaving.Id);
		if (this == &Destination) return true;
		const auto Host = Destination.HostVersion;
		Leaving.Position = Surface.PixelsToSurface(Leaving.Position);
		Session.Drag->Event.Pointer = Leaving.AsPointer();
		PointerLeave();
		if (!IsDragDropping()) return false;
		if (Destination.HostVersion != Host || !Destination.Content)
		{
			CancelDragDrop();
			return false;
		}
		DragTimer.Cancel();
		// The destination may lose its host before its first local sample.
		Session.Drag->Surface = &Destination;
		Destination.StartDragTimer();
		Device().Samples[&Destination].bSyntheticMove = Destination.bDragPaintDirty = true;
		return true;
	}

	auto FMonaEventRouter::RouteDrag(FMonaWidgetRoot& Root, FPath Path, const FMonaDragDropEvent& Event) -> std::shared_ptr<MWidget>
	{
		const FReplyContext Context(Root, Event.Pointer.Source);
		auto Reply = FMonaReply::Unhandled();
		auto Target = Bubble(Path, [&](const FMonaArrangedWidget& Node) {
			Reply = Event.bDropping ? Node.Widget->OnDrop(Node.Geometry, Event) : Node.Widget->OnDragOver(Node.Geometry, Event);
			return Reply.IsEventHandled();
		});
		if (Target) ProcessReply(Context, Target, Reply);
		return Target;
	}

	auto FMonaWidgetRoot::RouteDrag(bool Dropping) -> void
	{
		Session.Drag->Event.bDropping = Dropping;
		{
			const auto ScopeGuard = Notify();
			if (Dropping) FinishDrag(false);
			else
			{
				bDragOverDirty = false;
				const auto Path = Session.Drag->Path.Pin();
				auto Target = FMonaEventRouter::RouteDrag(*this, Path, Session.Drag->Event);
				Session.Drag->Handler = Target;
				Session.Drag->Event.Operation->OnDragged(Surface, Session.Drag->Event.Pointer, Target != nullptr);
				bDragPaintDirty = true;
			}
		}
		FlushEdits();
	}

	auto FMonaWidgetRoot::FinishDrag(bool Cancelled) -> void
	{
		// Unpublish before calling user code so cancellation and teardown cannot finish twice.
		DragTimer.Cancel();
		auto Drag = std::exchange(*Session.Drag, {});
		Session.Drag = nullptr;
		auto& Completed = Drag.Event;
		auto Path = Drag.Path.Pin();
		bDragOverDirty = false;
		Pointer().bSyntheticMove = bDragPaintDirty = true;
		auto Result = EMonaDropResult::Cancelled;
		if (!Cancelled)
		{
			auto Target = FMonaEventRouter::RouteDrag(*this, Path, Completed);
			Result = Target ? EMonaDropResult::Accepted : EMonaDropResult::Rejected;
		}
		for (const auto& Node : Path) Node.Widget->OnDragLeave(Completed);
		Completed.Operation->OnDrop(Result, Completed.Pointer);
	}

	auto FMonaWidgetRoot::CancelDragDrop() -> void
	{
		if (!IsDragDropping()) return;
		if (IsTreeLocked())
		{
			PendingLosses.emplace_back([this, Operation = Session.Drag->Event.Operation] {
				if (IsDragDropping() && Session.Drag->Event.Operation == Operation) CancelDragDrop();
			});
			return;
		}
		{
			const auto ScopeGuard = Notify();
			FinishDrag(true);
		}
		FlushEdits();
	}
}
