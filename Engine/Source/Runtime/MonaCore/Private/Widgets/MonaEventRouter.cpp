#include "Widgets/MonaWidgetRoot.h"
#include "MonaEventRouter.h"
#include "Misc/Time.h"
#include "Application/MonaUICommandList.h"

namespace Durin
{
	auto FMonaWidgetRoot::FWeakWidgetPath::Contains(const MWidget* Widget) const -> bool
	{
		return std::ranges::any_of(Nodes, [Widget](const auto& Node) { return Node.Pin().get() == Widget; });
	}

	auto FMonaWidgetRoot::FWeakWidgetPath::Assign(const FWidgetPath& Path) -> void
	{
		Nodes.clear();
		Nodes.reserve(Path.size());
		for (const auto& Node : Path) Nodes.emplace_back(*Node.Widget);
	}

	auto FMonaWidgetRoot::FWeakWidgetPath::Pin() const -> FWidgetPath
	{
		// Parent links cannot change without LoseOwnership. Never skip a missing node.
		FWidgetPath Path;
		Path.reserve(Nodes.size());
		for (const auto& Node : Nodes)
		{
			auto Widget = Node.Pin();
			if (!Widget) return {};
			Path.push_back({Widget, Widget->GetArrangedGeometry()});
		}
		return Path;
	}

	auto FMonaWidgetRoot::FWeakWidgetPath::Take(const MWidget* Subtree) -> std::shared_ptr<MWidget>
	{
		if (Subtree && !Contains(Subtree)) return {};
		auto Previous = Leaf();
		Nodes.clear();
		return Previous;
	}

	auto FMonaWidgetRoot::BuildPath(const std::shared_ptr<MWidget>& Target, EPathPurpose Purpose) const -> FWidgetPath
	{
		if (!Target || (Purpose == EPathPurpose::Focus && !Target->SupportsKeyboardFocus())) return {};
		FWidgetPath Path;
		for (auto Node = Target; Node; Node = Node->GetParent())
		{
			if (Node->Root != this || Node->IsCollapsed()) return {};
			if (!Node->IsEnabled())
			{
				// Disabled hits occlude siblings. Only their enabled ancestors can handle input.
				if (Purpose != EPathPurpose::Hit) return {};
				Path.clear();
			}
			else Path.push_back({Node, Node->GetArrangedGeometry()});
		}
		// Popups form a separate pointer tree. The keyboard stays on the anchor.
		if (!Path.empty() && Path.back().Widget != Content)
		{
			if (Purpose == EPathPurpose::Focus ||
				!std::ranges::contains(Menus.Stack, Path.back().Widget, &FMonaMenuStack::FMenu::Content)) return {};
		}
		return Path;
	}

	auto FMonaWidgetRoot::FocusPath() const -> FWidgetPath
	{
		auto Target = GetFocus();
		return Target && Target->SupportsKeyboardFocus() ? Focus.Pin() : FWidgetPath{};
	}

	auto FMonaWidgetRoot::ChangePath(FWeakWidgetPath& Current, const FWidgetPath& Next, auto&& Notify) -> void
	{
		if (Current.Leaf() == (Next.empty() ? nullptr : Next.front().Widget)) return;
		auto Previous = Current.Pin();
		Current.Assign(Next);
		FMonaEventRouter::Transition(Previous, Next, Notify);
	}

	auto FMonaWidgetRoot::ChangeHover(const FWidgetPath& Next) -> void
	{
		ChangePath(Hover, Next, [](const FMonaArrangedWidget& Node, bool Inside) {
			Node.Widget->bHovered = Inside;
			if (Node.Geometry.IsArranged()) Node.Widget->Invalidate(EMonaInvalidateWidgetReason::Volatility);
			Node.Widget->OnHoverChanged(Inside);
		});
	}

	auto FMonaWidgetRoot::ChangeDragTarget(const FWidgetPath& Next) -> void
	{
		// Layout can change the zone even if the leaf remains the same.
		DragHandler.reset();
		bDragOverDirty = bDragPaintDirty = true;
		ChangePath(DragTarget, Next, [this](const FMonaArrangedWidget& Node, bool Inside) {
			const auto Routed = Session.Event.ForWidget(Node.Geometry);
			if (Inside) Node.Widget->OnDragEnter(Routed);
			else Node.Widget->OnDragLeave(Routed);
		});
	}

	auto FMonaWidgetRoot::Dispatch(FMonaInput Event, std::optional<double> TimeSeconds) -> bool
	{
		return FMonaEventRouter::Route(*this, std::move(Event), TimeSeconds);
	}

	auto FMonaEventRouter::Route(FMonaWidgetRoot& Root, FMonaInput Event, std::optional<double> TimeSeconds) -> bool
	{
		if (Root.bTraversing || Root.bDispatch || Event.Type == EMonaInput::DragDetected || Event.Type == EMonaInput::CaptureLost || Event.Type == EMonaInput::FocusLost
			|| Event.Type == EMonaInput::FocusReceived || Event.Type == EMonaInput::PointerLeave)
			return false;
		if (Event.Type == EMonaInput::Character && (Event.Codepoint > 0x10ffff
			|| (Event.Codepoint >= 0xd800 && Event.Codepoint <= 0xdfff))) return false;
		if (Event.Type == EMonaInput::Action && Event.Action == EMonaAction::None) return false;
		Root.ToolTipInput(Event);
		const bool bFocusRoute = Event.Type == EMonaInput::KeyDown || Event.Type == EMonaInput::KeyUp
			|| Event.Type == EMonaInput::Character || Event.Type == EMonaInput::Action;
		if (!bFocusRoute && (Event.bPointerOccluded || Root.PointerPixels != Event.Position))
		{
			if (Event.bPointerOccluded) Root.PointerPixels.reset();
			else Root.PointerPixels = Event.Position;
			Root.bRefreshHover = true;
		}
		const bool WasDragging = Root.IsDragDropping();
		const bool Down = Event.Type == EMonaInput::Down;
		const bool Up = Event.Type == EMonaInput::Up;
		const auto Position = Event.DesktopPosition.value_or(FVector2d(Event.Position));
		if (Root.GetMenuCount())
		{
			if (Event.Type != EMonaInput::Move || Event.bPointerOccluded || WasDragging) Root.Menus.PendingRow.reset();
			else
			{
				Root.Menus.DeltaX = Position.x - Root.Menus.LastScreenX.value_or(Position.x);
				Root.Menus.LastScreenX = Position.x;
				Root.Menus.MoveTime = TimeSeconds ? *TimeSeconds : FTime::Seconds();
			}
		}
		Event.bDoubleClick = false;
		if (WasDragging || Event.bPointerOccluded || Event.Mods != EKeyModFlags::None
			|| (!Down && !Up && Event.Type != EMonaInput::Move)) Root.Click = {};
		Event.Position = Root.Surface.PixelsToSurface(Event.Position);
		Event.Geometry = Root.Surface;
		if (WasDragging && !bFocusRoute) Root.Session.Event.Pointer = Event;
		const auto BeforeLayout = Root.FocusVersion;
		Root.RefreshLayout();
		if (WasDragging)
		{
			if (Root.IsDragDropping()) Root.RouteDrag(Event);
			return true;
		}
		if (Event.Type == EMonaInput::Move && Root.DragOrigin && Root.DetectDrag(Event)) return true;
		// Recycling may leave no focus. Tab can enter the new visible rows,
		// but a redirect during layout already chose a destination.
		if (bFocusRoute && BeforeLayout != Root.FocusVersion && Root.GetFocus()) return false;
		const auto SourceVersion = Root.FocusVersion;
		const auto OldCapture = Root.GetCapture();
		auto Path = bFocusRoute ? Root.FocusPath() : (OldCapture ? Root.Capture : Root.Hover).Pin();
		if (bFocusRoute && Path.empty() && Root.GetFocus())
		{
			Root.bDispatch = true;
			Root.ChangeFocus({}, EMonaFocusCause::Cancel);
			Root.bDispatch = false;
			Root.FlushEdits();
			return false;
		}
		if (auto Owner = Root.Menus.Host(); Owner && Event.Type == EMonaInput::Down && !std::ranges::contains(Path, Owner, &FMonaArrangedWidget::Widget)
			&& std::ranges::none_of(Path, [&](const auto& Entry) { return Root.Menus.IsPeer(Entry.Widget); })
			&& std::ranges::none_of(Root.Menus.Stack, [&](const auto& Menu) { return Menu.Content->GetArrangedClip().Contains(Event.Position); }))
		{
			Root.Click = {};
			Root.Menus.DismissAll(Root);
			Root.FlushEdits();
			return true;
		}

		// Snapshot the initiating scope before a focused control can redirect activation.
		std::shared_ptr<const FMonaUICommandList> Commands;
		if (Event.Type == EMonaInput::KeyDown && !OldCapture && !Root.GetMenuCount())
		{
			for (const auto& Entry : Path)
				if ((Commands = Entry.Widget->GetCommandList())) break;
			if (Path.empty() && Root.Content) Commands = Root.Content->GetCommandList();
		}
		const auto Current = Commands ? Commands->CaptureTarget() : FMonaUICommandList::FGuard{};
		Root.bDispatch = true;
		FMonaReply Reply;
		// Qualify the second press, but only its original recipient may observe the pair.
		// Root.Capture still owns a normal release. A detected drag revokes the candidate.
		const auto Previous = Down || Up ? Root.Click.Target.lock() : nullptr;
		const bool Eligible = !Event.bPointerOccluded && Event.Mods == EKeyModFlags::None;
		if (Down)
		{
			const auto Now = TimeSeconds ? *TimeSeconds : FTime::Seconds();
			const auto Delta = Position - Root.Click.Position;
			const bool Pair = Eligible && !OldCapture && Previous && Root.Click.Released
				&& Now >= Root.Click.Time && Now - Root.Click.Time <= Root.DoubleClickInterval
				&& std::abs(Delta.x) <= Root.DoubleClickHalfExtent.x && std::abs(Delta.y) <= Root.DoubleClickHalfExtent.y;
			Root.Click = {.Position = Position, .Time = Now, .Double = Pair};
		}
		auto Target = FMonaEventRouter::Bubble(Path, Event, [&](MWidget& Node, FMonaInput Routed) {
			Routed.bDoubleClick = Root.Click.Double && Previous.get() == &Node && Node.IsHovered();
			Reply = Node.OnInput(Routed);
			return Reply.bHandled;
		});
		Path.clear();
		if (Down)
		{
			if (Eligible && !OldCapture) Root.Click.Target = Target;
			Root.Click.Double = Root.Click.Double && Target == Previous;
		}
		else if (Up)
		{
			if (!Root.Click.Double && !Root.Click.Released && Target && Target == Previous && Target->IsHovered()) Root.Click.Released = true;
			else Root.Click = {};
		}

		const bool Detect = Reply.bHandled && Reply.bDetectDrag && Event.Type == EMonaInput::Down;
		if (Detect) Reply.bCapture = true;
		if (Event.Type == EMonaInput::Up || (Reply.bHandled && Reply.bRelease))
		{
			Root.Capture.Assign({});
			Root.DragOrigin.reset();
		}
		// Commit queued tree edits first. A removed requester must not displace live focus.
		if (!Root.Pending.empty())
		{
			const bool bNewCapture = Reply.bCapture && Target != Root.GetCapture();
			Root.Requester = Target;
			Root.bDispatch = false;
			Root.FlushEdits();
			Root.bDispatch = true;
			if (Target && Root.Requester.expired())
			{
				if (bNewCapture) Target->OnInput({.Type = EMonaInput::CaptureLost, .Geometry = Target->GetArrangedGeometry()});
				Target.reset();
			}
			Root.Requester.reset();
		}
		if (Target && Reply.bFocus)
			Root.ChangeFocus(Target, bFocusRoute ? EMonaFocusCause::Direct : EMonaFocusCause::Pointer, Event.Source);
		else if (!Reply.bHandled && Event.Type == EMonaInput::Down && !Root.GetCapture())
			Root.ChangeFocus({}, EMonaFocusCause::Pointer, Event.Source);
		if (Target && Reply.bCapture && Event.Type != EMonaInput::Up && Target != Root.GetCapture())
		{
			auto Previous = Root.GetCapture();
			Root.DragOrigin.reset();
			Root.Capture.Assign(Root.BuildPath(Target, FMonaWidgetRoot::EPathPurpose::Capture));
			if (Previous) Previous->OnInput({.Type = EMonaInput::CaptureLost, .Geometry = Previous->GetArrangedGeometry()});
		}
		if (Detect && Target && Target == Root.GetCapture()) Root.DragOrigin = Event.Position;
		Root.bDispatch = false;
		Root.FlushEdits();
		if (OldCapture != Root.GetCapture()) Root.CaptureChanged(OldCapture);
		// A handled edit, a redirected focus or a captured gesture owns this key.
		if ((Event.Type == EMonaInput::KeyDown || Event.Type == EMonaInput::Action)
			&& !OldCapture && SourceVersion == Root.FocusVersion)
		{
			const auto Direction = Reply.bHandled ? Reply.Navigation : Event.GetNavigation();
			if (Direction != EMonaNavigation::None) return Root.Navigate(Direction, Event.Source) || Reply.bHandled;
			if (!Reply.bHandled && Commands && !Root.GetCapture() && !Root.GetMenuCount())
				return Commands->DispatchChord({Event.Key, Event.Mods}, Event.bRepeat, [&Root, SourceVersion, &Current] {
					return Root.FocusVersion == SourceVersion && !Root.GetCapture() && !Root.GetMenuCount() && !Root.IsDragDropping()
						&& (!Current || Current());
				}) != EMonaCommandResult::Absent;
		}
		return Reply.bHandled;
	}
}
