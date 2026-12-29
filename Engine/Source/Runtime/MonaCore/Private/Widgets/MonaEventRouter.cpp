#include "Widgets/MonaWidgetRoot.h"
#include "MonaEventRouter.h"
#include "Misc/Time.h"
#include "Framework/Commands/UICommandList.h"

namespace Durin
{
	auto FMonaWidgetRoot::GetUserFocus(uint32 Index) const -> std::shared_ptr<MWidget>
	{
		auto It = Users.find(Index);
		return It == Users.end() ? nullptr : It->second.Focus.Leaf();
	}

	auto FMonaWidgetRoot::SetUserFocus(uint32 Index, const std::shared_ptr<MWidget>& Target) -> bool
	{
		FInputScope Scope(*this, {Index});
		return SetFocus(Target);
	}

	auto FMonaWidgetRoot::GetPointerCapture(FMonaInputId Id) const -> std::shared_ptr<MWidget>
	{
		auto It = Pointers.find(Id);
		return It == Pointers.end() ? nullptr : It->second.Capture.Leaf();
	}

	auto FMonaWidgetRoot::ReleasePointer(FMonaInputId Id) -> void
	{
		FInputScope Scope(*this, Id);
		LoseCapture();
	}

	auto FMonaWidgetRoot::SetCapturePath(const FWidgetPath& Path) -> bool
	{
		if (!Path.empty())
		{
			if (auto* Other = Session.CaptureRoot(ActiveId); Other && Other != this)
			{
				if (Other->bDispatch || Other->bTraversing) return false;
				Other->ReleasePointer(ActiveId);
				if (Session.CaptureRoot(ActiveId)) return false;
			}
			Session.Captors[ActiveId] = this;
		}
		else if (Session.CaptureRoot(ActiveId) == this) Session.Captors.erase(ActiveId);
		++Pointer().CaptureVersion;
		Pointer().ContextPress = {};
		Pointer().Capture.Assign(Path);
		return true;
	}

	auto FMonaWidgetRoot::DispatchInput(FMonaInputId Id, const FMonaInputPayload& Payload) -> bool
	{
		auto Event = std::visit([](const auto& Data) { return Data.Input(); }, Payload);
		if (std::holds_alternative<FMonaPointerEvent>(Payload)
			&& FMonaInput::DefaultSource(Event.Type) != EMonaInputSource::Pointer) return false;
		Event.Id = Id;
		return Dispatch(Event);
	}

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
			if (Node->Root != this || !Node->IsVisible() || !Node->RenderTransform.Inverse()) return {};
			if (Purpose == EPathPurpose::Capture && (Node->GetVisibility() == EMonaVisibility::HitTestInvisible
				|| (Target == Node && Node->GetVisibility() == EMonaVisibility::SelfHitTestInvisible))) return {};
			if (!Node->IsEnabled())
			{
				// Disabled hits occlude siblings. Only their enabled ancestors can handle input.
				if (Purpose != EPathPurpose::Hit) return {};
				Path.clear();
			}
			else Path.push_back({Node, Node->GetArrangedGeometry()});
		}
		// Only popups opened with an initial focus target accept keyboard focus.
		if (!Path.empty() && Path.back().Widget != Content)
		{
			const auto MenusHere = MenuEntries();
			const auto Menu = std::ranges::find(MenusHere, Path.back().Widget, &FMenuStack::FMenu::Content);
			if (Menu == MenusHere.end() || (Purpose == EPathPurpose::Focus && !(*Menu)->bFocusable)) return {};
		}
		return Path;
	}

	auto FMonaWidgetRoot::FocusPath() const -> FWidgetPath
	{
		auto Target = GetFocus();
		return Target && Target->SupportsKeyboardFocus() ? User().Focus.Pin() : FWidgetPath{};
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
		ChangePath(Pointer().Hover, Next, [this](const FMonaArrangedWidget& Node, bool Inside) {
			// A second pointer can still be over the same widget.
			const bool Hovered = Inside || std::ranges::any_of(Pointers, [&](const auto& Pair) {
				return Pair.second.Hover.Contains(Node.Widget.get());
			});
			if (Node.Widget->bHovered == Hovered) return;
			Node.Widget->bHovered = Hovered;
			if (Node.Geometry.IsArranged()) Node.Widget->Invalidate(EMonaInvalidateWidgetReason::PaintSelf);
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
		if (Event.Type == EMonaInput::Action && Event.Action == EMonaAction::None && Event.Direction == EMonaNavigation::None) return false;
		FMonaWidgetRoot::FInputScope Scope(Root, Event.Id);
		const auto Host = Root.HostVersion;
		auto& Pointer = Root.Pointer();
		Root.Requests.Add(EMonaWakeReason::Input);
		if (Event.Id == FMonaInputId{}) Root.DesktopUser().ToolTipInput(Root, Event);
		const bool bFocusRoute = Event.Type == EMonaInput::KeyDown || Event.Type == EMonaInput::KeyUp
			|| Event.Type == EMonaInput::Character || Event.Type == EMonaInput::Action;
		if (!bFocusRoute && (Event.bPointerOccluded || Pointer.PointerPixels != Event.Position))
		{
			if (Event.bPointerOccluded) Pointer.PointerPixels.reset();
			else Pointer.PointerPixels = Event.Position;
			Root.bRefreshHover = true;
		}
		const auto DragId = Root.Session.Event.Pointer.Id;
		const bool WasDragging = Root.IsDragDropping() && (bFocusRoute ? DragId.User == Event.Id.User : DragId == Event.Id);
		const bool Down = Event.Type == EMonaInput::Down;
		const bool Up = Event.Type == EMonaInput::Up;
		const auto Position = Event.DesktopPosition.value_or(FVector2d(Event.Position));
		if (Root.GetMenuCount())
		{
			if (Event.Type != EMonaInput::Move || Event.bPointerOccluded || WasDragging) Root.Menus.CancelPending();
			else
			{
				Root.Menus.DeltaX = Position.x - Root.Menus.LastScreenX.value_or(Position.x);
				Root.Menus.LastScreenX = Position.x;
				Root.Menus.MoveTime = TimeSeconds ? *TimeSeconds : Root.GetCurrentTime();
			}
		}
		Event.bDoubleClick = false;
		if (WasDragging || Event.bPointerOccluded || Event.Mods != EKeyModFlags::None
			|| (!Down && !Up && Event.Type != EMonaInput::Move)) Pointer.Click = {};
		Event.Position = Root.Surface.PixelsToSurface(Event.Position);
		Event.Geometry = Root.Surface;
		auto& Press = Pointer.ContextPress;
		const auto DeltaFromPress = Event.Position - Press.Origin;
		constexpr auto Threshold = FMonaWidgetRoot::DragTriggerDistance;
		if (WasDragging || Event.bPointerOccluded || (!bFocusRoute && Event.Type != EMonaInput::Move && Event.Type != EMonaInput::RightUp)
			|| (Event.Type == EMonaInput::KeyDown && Event.Key == EKey::Escape)
			|| (!bFocusRoute && DeltaFromPress.x * DeltaFromPress.x + DeltaFromPress.y * DeltaFromPress.y >= Threshold * Threshold))
			Press = {};
		if (WasDragging && !bFocusRoute) Root.Session.Event.Pointer = Event;
		const auto BeforeLayout = Root.User().FocusVersion;
		Root.RefreshLayout();
		if (Host != Root.HostVersion) return true;
		if (WasDragging)
		{
			if (Root.IsDragDropping()) Root.RouteDrag(Event);
			return true;
		}
		if (Event.Type == EMonaInput::Move && Root.Pointer().DragOrigin && Root.DetectDrag(Event)) return true;
		// Recycling may leave no focus. Tab can enter the new visible rows,
		// but a redirect during layout already chose a destination.
		if (bFocusRoute && BeforeLayout != Root.User().FocusVersion && Root.GetFocus()) return false;
		const auto SourceVersion = Root.User().FocusVersion;
		const auto OldCapture = Root.GetCapture();
		const auto SourceCapture = Pointer.CaptureVersion;
		auto Path = bFocusRoute ? Root.FocusPath() : (OldCapture ? Pointer.Capture : Pointer.Hover).Pin();
		if (bFocusRoute && Path.empty() && Root.GetFocus())
		{
			Root.bDispatch = true;
			Root.ChangeFocus({}, EMonaFocusCause::Cancel);
			Root.bDispatch = false;
			Root.FlushEdits();
			return false;
		}
		if ((Event.Type == EMonaInput::Down || Event.Type == EMonaInput::RightDown || Event.Type == EMonaInput::ContextMenu || Event.Type == EMonaInput::MiddleDown)
			&& Root.Menus.DismissOutside(Root, Path, Event.Position))
		{
			Pointer.Click = {};
			if (Event.Type != EMonaInput::RightDown || Host != Root.HostVersion) return true;
			Root.RefreshLayout();
			Path = Pointer.Hover.Pin();
		}

		// Snapshot the initiating scope before a focused control can redirect activation.
		std::shared_ptr<const FUICommandList> Commands;
		if (Event.Type == EMonaInput::KeyDown && !OldCapture && !Root.GetMenuCount())
		{
			for (const auto& Entry : Path)
				if ((Commands = Entry.Widget->GetCommandList())) break;
			if (Path.empty() && Root.Content) Commands = Root.Content->GetCommandList();
		}
		const auto Current = Commands ? Commands->CaptureTarget() : FUICommandList::FGuard{};
		if (Event.Type == EMonaInput::RightDown && !OldCapture && !Path.empty() && !Event.bPointerOccluded)
			Press = {Path.front().Widget, Event.Position, Event.Mods};
		const bool RightRelease = Event.Type == EMonaInput::RightUp;
		if (RightRelease) Event.Mods |= Press.Mods;
		Root.bDispatch = true;
		FMonaReply Reply;
		// Qualify the second press, but only its original recipient may observe the pair.
		// The captor still owns a normal release. A detected drag revokes the candidate.
		const auto Previous = Down || Up ? Pointer.Click.Target.lock() : nullptr;
		const bool Eligible = !Event.bPointerOccluded && Event.Mods == EKeyModFlags::None;
		if (Down)
		{
			const auto Now = TimeSeconds ? *TimeSeconds : Root.GetCurrentTime();
			const auto Delta = Position - Pointer.Click.Position;
			const bool Pair = Eligible && !OldCapture && Previous && Pointer.Click.Released
				&& Now >= Pointer.Click.Time && Now - Pointer.Click.Time <= Root.DoubleClickInterval
				&& std::abs(Delta.x) <= Root.DoubleClickHalfExtent.x && std::abs(Delta.y) <= Root.DoubleClickHalfExtent.y;
			Pointer.Click = {.Position = Position, .Time = Now, .Double = Pair};
		}
		auto Target = Tunnel(Path, Event, [&](MWidget& Node, const FMonaInput& Routed) {
			Reply = Node.OnPreviewInput(Routed);
			return Reply.bHandled;
		});
		if (!Target) Target = Bubble(Path, Event, [&](MWidget& Node, FMonaInput Routed) {
			Routed.bDoubleClick = Pointer.Click.Double && Previous.get() == &Node && Pointer.Hover.Contains(&Node);
			Reply = Node.OnInput(Routed);
			return Reply.bHandled;
		});
		// Raw handlers (notably viewport capture) own their entire gesture.
		if (Event.Type == EMonaInput::RightDown && Target) Press = {};
		const bool ContextClick = RightRelease && !OldCapture && !Path.empty() && Press.Target.lock() == Path.front().Widget;
		if (RightRelease) Press = {};
		const bool ContextKey = Event.Type == EMonaInput::KeyDown && Event.Key == EKey::F10 && Event.Mods == EKeyModFlags::Shift
			&& !Event.bRepeat && !OldCapture && !Path.empty();
		if (!Target && (ContextClick || ContextKey))
		{
			Event.Type = EMonaInput::ContextMenu;
			if (ContextKey)
			{
				const auto& Bounds = Path.front().Geometry.Bounds;
				Event.Position = (Bounds.Min + Bounds.Max) * .5f;
			}
			Target = Bubble(Path, Event, [&](MWidget& Node, FMonaInput Routed) {
				Reply = Node.OnInput(Routed);
				return Reply.bHandled;
			});
		}
		if (!Target && Event.IsCancel() && Root.GetMenuCount())
		{
			Root.Menus.Stack.back()->Dismiss();
			Reply.bHandled = true;
		}
		Path.clear();
		if (Down)
		{
			if (Eligible && !OldCapture) Pointer.Click.Target = Target;
			Pointer.Click.Double = Pointer.Click.Double && Target == Previous;
		}
		else if (Up)
		{
			if (!Pointer.Click.Double && !Pointer.Click.Released && Target && Target == Previous && Pointer.Hover.Contains(Target.get())) Pointer.Click.Released = true;
			else Pointer.Click = {};
		}

		ProcessReply(Root, Event, Target, Reply, SourceVersion, SourceCapture, Host);
		if (Host != Root.HostVersion) return true;
		// A handled edit, a redirected focus or a captured gesture owns this key.
		if ((Event.Type == EMonaInput::KeyDown || Event.Type == EMonaInput::Action)
			&& !OldCapture && SourceVersion == Root.User().FocusVersion)
		{
			const auto Direction = Reply.bHandled ? Reply.Navigation : Event.GetNavigation();
			if (Direction != EMonaNavigation::None) return Root.Navigate(Direction, Event.Source) || Reply.bHandled;
			if (!Reply.bHandled && Commands && !Root.GetCapture() && !Root.GetMenuCount())
				return Commands->DispatchChord({Event.Key, Event.Mods}, Event.bRepeat, [&Root, SourceVersion, &Current] {
					return Root.User().FocusVersion == SourceVersion && !Root.GetCapture() && !Root.GetMenuCount() && !Root.IsDragDropping()
						&& (!Current || Current());
				}) != EMonaCommandResult::Absent;
		}
		return Reply.bHandled;
	}

	auto FMonaEventRouter::ProcessReply(FMonaWidgetRoot& Root, const FMonaInput& Event,
		const std::shared_ptr<MWidget>& Handler, const FMonaReply& Reply, uint64 FocusVersion, uint64 CaptureVersion, uint64 Host) -> void
	{
		using EPurpose = FMonaWidgetRoot::EPathPurpose;
		const auto OldCapture = Root.GetCapture();
		// Drag detection is direct to the captor. Transfer the gesture before source recycling.
		if (Event.Type == EMonaInput::DragDetected && Reply.bHandled && Reply.DragDrop && Handler == OldCapture
			&& Root.HostVersion == Host && Root.Pointer().CaptureVersion == CaptureVersion && !Root.Session.IsDragDropping())
		{
			auto Move = Event.ForWidget(Root.Surface);
			Move.Type = EMonaInput::Move;
			Root.Session.Event = {Move, Reply.DragDrop};
			Root.Session.Target = &Root;
			Root.StartDragTimer();
			Root.SetCapturePath({});
			Root.ChangeHover({});
			Root.CaptureChanged(Handler);
			Handler->OnInput({.Type = EMonaInput::CaptureLost, .Geometry = Handler->GetArrangedGeometry(), .Id = Event.Id});
			Root.bDispatch = false;
			Root.FlushEdits();
			return;
		}
		const bool Detect = Reply.bHandled && Reply.bDetectDrag && Event.Type == EMonaInput::Down;
		const bool Release = Event.Type == EMonaInput::Up || (Reply.bHandled && Reply.bRelease);
		const bool Capture = Reply.bHandled && !Release && (Detect || Reply.bCapture || Reply.CaptureTarget);
		const auto FocusTarget = Reply.FocusTarget ? Reply.FocusTarget : Handler;
		const auto CaptureTarget = Reply.CaptureTarget ? Reply.CaptureTarget : Handler;
		// Snapshot each mount independently. A queued edit may recycle a row at the same address.
		auto Mount = [&](const std::shared_ptr<MWidget>& Widget) -> std::optional<FMonaWidgetRoot::FAttachment> {
			if (!Widget || Widget->Root != &Root) return {};
			return FMonaWidgetRoot::FAttachment(*Widget);
		};
		const auto Request = Mount(Handler), Focus = Mount(FocusTarget), Captor = Mount(CaptureTarget);
		if (Release && Root.Pointer().CaptureVersion == CaptureVersion)
		{
			Root.SetCapturePath({});
			Root.Pointer().DragOrigin.reset();
		}
		Root.bDispatch = false;
		Root.FlushEdits();
		auto Live = [&] {
			return Root.HostVersion == Host && Request && Request->Pin() && Handler->Root == &Root
				&& Handler->IsEffectivelyEnabled() && Handler->IsVisible();
		};
		if (Root.HostVersion == Host && FocusVersion == Root.User().FocusVersion)
		{
			Root.bDispatch = true;
			if (Live() && Reply.bHandled && (Reply.bFocus || Reply.FocusTarget) && Focus && Focus->Pin())
				Root.ChangeFocus(FocusTarget, FMonaInput::DefaultSource(Event.Type) == EMonaInputSource::Pointer
					? EMonaFocusCause::Pointer : EMonaFocusCause::Direct, Event.Source);
			else if (!Reply.bHandled && Event.Type == EMonaInput::Down && !Root.GetCapture())
				Root.ChangeFocus({}, EMonaFocusCause::Pointer, Event.Source);
			Root.bDispatch = false;
			Root.FlushEdits();
		}
		if (Capture)
		{
			Root.bDispatch = true;
			if (Live() && Captor && Captor->Pin() && Root.Pointer().CaptureVersion == CaptureVersion)
			{
				auto Path = Root.BuildPath(CaptureTarget, EPurpose::Capture);
				if (!Path.empty() && CaptureTarget != Root.GetCapture() && Root.SetCapturePath(Path))
				{
					Root.Pointer().DragOrigin.reset();
					if (OldCapture) OldCapture->OnInput({.Type = EMonaInput::CaptureLost, .Geometry = OldCapture->GetArrangedGeometry(), .Id = Event.Id});
				}
				if (Detect && CaptureTarget == Root.GetCapture()) Root.Pointer().DragOrigin = Event.Position;
			}
			if (CaptureTarget && CaptureTarget == Handler && CaptureTarget != OldCapture && CaptureTarget != Root.GetCapture())
				CaptureTarget->OnInput({.Type = EMonaInput::CaptureLost, .Geometry = CaptureTarget->GetArrangedGeometry(), .Id = Event.Id});
			Root.bDispatch = false;
			Root.FlushEdits();
		}
		if (OldCapture != Root.GetCapture()) Root.CaptureChanged(OldCapture);
	}
}
