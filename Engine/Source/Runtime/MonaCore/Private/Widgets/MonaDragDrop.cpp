#include "Widgets/MonaWidgetRoot.h"
#include "MonaEventRouter.h"

namespace Durin
{
	auto MWidget::IsDragOverHandler() const -> bool
	{
		return Root && Root->DragHandler.lock().get() == this;
	}

	auto FMonaWidgetRoot::StartDragTimer() -> void
	{
		// Drag ownership can survive recycling of the originating row.
		DragTimer = AddTimer(nullptr, 0, GetCurrentTime(), [this](double, float Elapsed) {
			FInputScope Scope(*this, Session.Event.Pointer.Id);
			RefreshLayout();
			if (IsDragDropping()) UpdateDrag(DragDelta < 0 ? Elapsed : DragDelta);
			return IsDragDropping() ? EMonaActiveTimerReturn::Continue : EMonaActiveTimerReturn::Stop;
		});
	}

	auto FMonaWidgetRoot::UpdateDrag(float DeltaSeconds) -> void
	{
		// A stationary drag may outlive the source tree or its published snapshot.
		if (!Session.Event.Operation->IsSourceCurrent()) return CancelDragDrop();
		if (!Pointer().PointerPixels) return;
		auto RefreshFeedback = [this] {
			if (!IsDragDropping() || !bDragOverDirty || !Pointer().PointerPixels) return;
			Session.Event.Pointer.Type = EMonaInput::Move;
			RouteDrag(Session.Event.Pointer);
			RefreshLayout();
		};
		// A model refresh can change the target before the tick. Scrolling can change it again.
		RefreshFeedback();
		auto Handler = DragHandler.lock();
		if (!Handler || !std::isfinite(DeltaSeconds) || DeltaSeconds <= 0) return;
		bDispatch = true;
		Handler->OnDragAutoScroll(Session.Event.ForWidget(Handler->GetArrangedGeometry()), std::min(DeltaSeconds, 0.1f));
		bDispatch = false;
		FlushEdits();
		RefreshLayout();
		RefreshFeedback();
	}

	auto FMonaWidgetRoot::DetectDrag(const FMonaInput& Event) -> bool
	{
		if (Session.IsDragDropping()) return false;
		const auto Delta = Event.Position - *Pointer().DragOrigin;
		constexpr float Threshold = 5.f;
		if (Delta.x * Delta.x + Delta.y * Delta.y < Threshold * Threshold) return false;
		Pointer().Click = {};
		Pointer().DragOrigin.reset();
		auto Source = GetCapture();
		if (!Source) return false;

		bDispatch = true;
		auto Detected = Event.ForWidget(Source->GetArrangedGeometry());
		Detected.Type = EMonaInput::DragDetected;
		const auto Host = HostVersion, Focus = User().FocusVersion, Capture = Pointer().CaptureVersion;
		auto Reply = Source->OnInput(Detected);
		FMonaEventRouter::ProcessReply(*this, Detected, Source, Reply, Focus, Capture, Host);
		// A desktop host re-routes the threshold sample to the window under the pointer.
		if (IsDragDropping() && LocalSession != nullptr)
		{
			RefreshLayout();
			if (IsDragDropping()) RouteDrag(Event);
		}
		return Reply.bHandled || GetCapture() != Source;
	}

	auto FMonaWidgetRoot::TransferDragTo(FMonaWidgetRoot& Destination, FMonaInput Leaving) -> bool
	{
		if (!IsDragDropping() || &Destination.Session != &Session || bDispatch || bTraversing
			|| Destination.bDispatch || Destination.bTraversing) return false;
		if (Leaving.Id != Session.Event.Pointer.Id) return false;
		FInputScope Scope(*this, Leaving.Id);
		if (this == &Destination) return true;
		const auto Host = Destination.HostVersion;
		Leaving.Position = Surface.PixelsToSurface(Leaving.Position);
		Leaving.Geometry = Surface;
		Session.Event.Pointer = Leaving;
		PointerLeave();
		if (!IsDragDropping()) return false;
		if (Destination.HostVersion != Host || !Destination.Content)
		{
			CancelDragDrop();
			return false;
		}
		DragTimer.Cancel();
		// The destination may lose its host before its first local sample.
		Destination.Pointers.try_emplace(Leaving.Id);
		Session.Target = &Destination;
		Destination.StartDragTimer();
		Destination.bRefreshHover = Destination.bDragPaintDirty = true;
		return true;
	}

	auto FMonaWidgetRoot::RouteDrag(const FMonaInput& Event) -> void
	{
		if (Event.IsCancel()) return CancelDragDrop();
		if (Event.Type != EMonaInput::Move && Event.Type != EMonaInput::Up) return;
		bDispatch = true;
		if (Event.Type == EMonaInput::Up) FinishDrag(false);
		else
		{
			bDragOverDirty = false;
			auto Target = FMonaEventRouter::Bubble(DragTarget.Pin(), Session.Event, [](MWidget& Node, const FMonaDragDropEvent& Routed) {
				return Node.OnDragOver(Routed);
			});
			DragHandler = Target;
			Session.Event.Operation->OnDragged(Event, Target != nullptr);
			bDragPaintDirty = true;
		}
		bDispatch = false;
		FlushEdits();
	}

	auto FMonaWidgetRoot::FinishDrag(bool Cancelled) -> void
	{
		// Unpublish before calling user code so cancellation and teardown cannot finish twice.
		DragTimer.Cancel();
		Session.Target = nullptr;
		auto Completed = std::exchange(Session.Event, FMonaDragDropEvent{});
		auto Path = DragTarget.Pin();
		DragTarget.Assign({});
		DragHandler.reset();
		bDragOverDirty = false;
		bRefreshHover = bDragPaintDirty = true;
		auto Result = EMonaDropResult::Cancelled;
		if (!Cancelled)
		{
			auto Target = FMonaEventRouter::Bubble(Path, Completed, [](MWidget& Node, const FMonaDragDropEvent& Routed) {
				return Node.OnDrop(Routed);
			});
			Result = Target ? EMonaDropResult::Accepted : EMonaDropResult::Rejected;
		}
		for (const auto& Node : Path) Node.Widget->OnDragLeave(Completed.ForWidget(Node.Geometry));
		Completed.Operation->OnDrop(Result, Completed.Pointer);
	}

	auto FMonaWidgetRoot::CancelDragDrop() -> void
	{
		if (!IsDragDropping() || bTraversing) return;
		if (bDispatch)
		{
			Pending.emplace_back([this] { CancelDragDrop(); });
			return;
		}
		bDispatch = true;
		FinishDrag(true);
		bDispatch = false;
		FlushEdits();
	}
}
