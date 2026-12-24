#include "Widgets/MonaWidgetRoot.h"

namespace Durin
{
	auto MWidget::IsDragOverHandler() const -> bool
	{
		return Root && Root->DragHandler.lock().get() == this;
	}

	auto FMonaWidgetRoot::UpdateDrag(float DeltaSeconds) -> void
	{
		LastDragUpdate = std::chrono::steady_clock::now();
		if (!PointerPixels) return;
		auto RefreshFeedback = [this] {
			if (!IsDragDropping() || !bDragOverDirty || !PointerPixels) return;
			Drag.Pointer.Type = EMonaInput::Move;
			RouteDrag(Drag.Pointer);
			RefreshLayout();
		};
		// A model refresh can change the target before the tick. Scrolling can change it again.
		RefreshFeedback();
		auto Handler = DragHandler.lock();
		if (!Handler || !std::isfinite(DeltaSeconds) || DeltaSeconds <= 0) return;
		bDispatch = true;
		Handler->OnDragAutoScroll(Drag, std::min(DeltaSeconds, 0.1f));
		bDispatch = false;
		FlushEdits();
		RefreshLayout();
		RefreshFeedback();
	}

	auto FMonaWidgetRoot::DetectDrag(const FMonaInput& Event) -> bool
	{
		const auto Delta = Event.Position - *DragOrigin;
		constexpr float Threshold = 5.f;
		if (Delta.x * Delta.x + Delta.y * Delta.y < Threshold * Threshold) return false;
		DragOrigin.reset();
		auto Source = GetCapture();
		if (!Source) return false;

		bDispatch = true;
		auto Detected = Event;
		Detected.Type = EMonaInput::DragDetected;
		auto Reply = Source->OnInput(Detected);
		if (Reply.bHandled && Reply.DragDrop)
		{
			// Transfer ownership before callbacks. The operation survives source recycling.
			Drag = {Event, std::move(Reply.DragDrop)};
			LastDragUpdate = std::chrono::steady_clock::now();
			Capture.reset();
			ChangeHover({});
			bRefreshHover = bPaint = true;
			Source->OnInput({EMonaInput::CaptureLost});
		}
		else if (Reply.bHandled && Reply.bRelease)
		{
			Capture.reset();
			bRefreshHover = bPaint = true;
		}
		bDispatch = false;
		FlushEdits();
		if (IsDragDropping())
		{
			RefreshLayout();
			if (IsDragDropping()) RouteDrag(Event);
		}
		return Reply.bHandled || GetCapture() != Source;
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
			auto Target = DragTarget.lock();
			while (Target && !Target->OnDragOver(Drag)) Target = Target->GetParent();
			DragHandler = Target;
			Drag.Operation->OnDragged(Event, Target != nullptr);
			bPaint = true;
		}
		bDispatch = false;
		FlushEdits();
	}

	auto FMonaWidgetRoot::FinishDrag(bool Cancelled) -> void
	{
		// Unpublish before calling user code so cancellation and teardown cannot finish twice.
		auto Completed = std::exchange(Drag, FMonaDragDropEvent{});
		auto Leaf = DragTarget.lock();
		DragTarget.reset();
		DragHandler.reset();
		bDragOverDirty = false;
		bRefreshHover = bPaint = true;
		auto Result = EMonaDropResult::Cancelled;
		if (!Cancelled)
		{
			auto Target = Leaf;
			while (Target && !Target->OnDrop(Completed)) Target = Target->GetParent();
			Result = Target ? EMonaDropResult::Accepted : EMonaDropResult::Rejected;
		}
		for (auto Node = Leaf; Node; Node = Node->GetParent()) Node->OnDragLeave(Completed);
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
