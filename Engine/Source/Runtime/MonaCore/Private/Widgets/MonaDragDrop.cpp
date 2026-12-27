#include "Widgets/MonaWidgetRoot.h"
#include "MonaEventRouter.h"

namespace Durin
{
	auto MWidget::IsDragOverHandler() const -> bool
	{
		return Root && Root->DragHandler.lock().get() == this;
	}

	auto FMonaWidgetRoot::UpdateDrag(float DeltaSeconds) -> void
	{
		LastDragUpdate = std::chrono::steady_clock::now();
		// A stationary drag may outlive the source tree or its published snapshot.
		if (!Session.Event.Operation->IsSourceCurrent()) return CancelDragDrop();
		if (!PointerPixels) return;
		auto RefreshFeedback = [this] {
			if (!IsDragDropping() || !bDragOverDirty || !PointerPixels) return;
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
		if (Session.IsActive()) return false;
		const auto Delta = Event.Position - *DragOrigin;
		constexpr float Threshold = 5.f;
		if (Delta.x * Delta.x + Delta.y * Delta.y < Threshold * Threshold) return false;
		Click = {};
		DragOrigin.reset();
		auto Source = GetCapture();
		if (!Source) return false;

		bDispatch = true;
		auto Detected = Event.ForWidget(Source->GetArrangedGeometry());
		Detected.Type = EMonaInput::DragDetected;
		auto Reply = Source->OnInput(Detected);
		if (Reply.bHandled && Reply.DragDrop)
		{
			// Transfer ownership before callbacks. The operation survives source recycling.
			Session.Event = {Event, std::move(Reply.DragDrop)};
			Session.Target = this;
			LastDragUpdate = std::chrono::steady_clock::now();
			Capture.Assign({});
			ChangeHover({});
			CaptureChanged(Source);
			Source->OnInput({.Type = EMonaInput::CaptureLost, .Geometry = Source->GetArrangedGeometry()});
		}
		else if (Reply.bHandled && Reply.bRelease)
		{
			Capture.Assign({});
			CaptureChanged(Source);
		}
		bDispatch = false;
		FlushEdits();
		// A desktop host re-routes the threshold sample to the window under the pointer.
		if (IsDragDropping() && &Session == &LocalSession)
		{
			RefreshLayout();
			if (IsDragDropping()) RouteDrag(Event);
		}
		return Reply.bHandled || GetCapture() != Source;
	}

	auto FMonaWidgetRoot::BeginExternalDrag(std::shared_ptr<FMonaDragDropOperation> Operation) -> bool
	{
		if (bDispatch || bTraversing || Session.IsActive() || GetCapture() || !Operation || !Operation->IsSourceCurrent()) return false;
		Session.Event = {{}, std::move(Operation)};
		Session.Target = this;
		LastDragUpdate = std::chrono::steady_clock::now();
		bRefreshHover = bDragPaintDirty = true;
		return true;
	}

	auto FMonaWidgetRoot::TransferDragTo(FMonaWidgetRoot& Destination, FMonaInput Leaving) -> bool
	{
		if (!IsDragDropping() || &Destination.Session != &Session || bDispatch || bTraversing
			|| Destination.bDispatch || Destination.bTraversing) return false;
		if (this == &Destination) return true;
		Leaving.Position = Surface.PixelsToSurface(Leaving.Position);
		Leaving.Geometry = Surface;
		Session.Event.Pointer = Leaving;
		PointerLeave();
		if (!IsDragDropping()) return false;
		Session.Target = &Destination;
		Destination.LastDragUpdate = std::chrono::steady_clock::now();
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
