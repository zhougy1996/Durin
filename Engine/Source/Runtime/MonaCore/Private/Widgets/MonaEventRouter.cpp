#include "Widgets/MonaWidgetRoot.h"
#include "MonaEventRouter.h"
#include "Misc/Time.h"
#include "Framework/Commands/UICommandList.h"

namespace Durin
{
	auto FMonaWidgetRoot::GetUserFocus(uint32 Index) const -> std::shared_ptr<MWidget>
	{
		auto Target = Session.GetUserFocusedWidget(Index);
		return Target && Target->Root == this ? Target : nullptr;
	}

	auto FMonaWidgetRoot::SetUserFocus(uint32 Index, const std::shared_ptr<MWidget>& Target) -> bool
	{
		FInputScope Scope(*this, {Index});
		return SetFocus(Target);
	}

	auto FMonaWidgetRoot::GetPointerCapture(FMonaInputId Id) const -> std::shared_ptr<MWidget>
	{
		auto User = Session.Users.find(Id.User);
		if (User == Session.Users.end()) return {};
		auto Device = User->second.Pointers.find(Id);
		if (Device == User->second.Pointers.end()) return {};
		auto Target = Device->second.Capture.Leaf();
		return Target && Target->Root == this ? Target : nullptr;
	}

	auto FMonaWidgetRoot::ReleasePointer(FMonaInputId Id) -> void
	{
		FInputScope Scope(*this, Id);
		LoseCapture();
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
			bool Hovered = Inside;
			ForEachPointer([&](FMonaInputId, const auto& State) {
				Hovered |= State.Hover.Contains(Node.Widget.get());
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
		Session.Drag->Handler.reset();
		bDragOverDirty = bDragPaintDirty = true;
		ChangePath(Session.Drag->Path, Next, [this](const FMonaArrangedWidget& Node, bool Inside) {
			const auto& Routed = Session.Drag->Event;
			if (Inside) Node.Widget->OnDragEnter(Node.Geometry, Routed);
			else Node.Widget->OnDragLeave(Routed);
		});
	}

	auto FMonaWidgetRoot::Dispatch(FMonaInput Event, std::optional<double> TimeSeconds) -> bool
	{
		return FMonaEventRouter::Route(*this, std::move(Event), TimeSeconds);
	}

	auto FMonaEventRouter::SynthesizeMove(FMonaWidgetRoot& Root) -> void
	{
		auto& Pointer = Root.Pointer();
		const auto Host = Root.HostVersion;
		Root.RefreshPointer();
		// Captured motion and drag detection require a physical sample. A moved target waits for fresh geometry.
		if (!Pointer.PointerPixels || Host != Root.HostVersion || Root.Invalidation.NeedsLayout()
			|| Root.GetCapture() || Root.IsDragDropping()) return;
		const auto Path = Pointer.Hover.Pin();
		if (Path.empty()) return;
		const FReplyContext Context(Root, EMonaInputSource::Pointer);
		const FMonaPointerEvent Move{.Position = Root.Surface.PixelsToSurface(*Pointer.PointerPixels),
			.Mods = Pointer.Mods, .Id = Root.ActiveId};
		const auto Input = Root.BeginInput();
		const FMonaWidgetAttachment Leaf(*Path.front().Widget);
		auto Revoked = [&] {
			return !Leaf.Pin() || !Context.CanCapture() || !Context.CanFocus();
		};
		auto Reply = FMonaReply::Unhandled();
		auto Target = Bubble(Path, [&](const FMonaArrangedWidget& Node) {
			Reply = Node.Widget->OnMouseMove(Node.Geometry, Move);
			return Reply.IsEventHandled() || Revoked();
		});
		if (Revoked()) return;
		ProcessReply(Context, Target, Reply);
	}

	auto FMonaEventRouter::Route(FMonaWidgetRoot& Root, FMonaInput Event, std::optional<double> TimeSeconds) -> bool
	{
		if (Root.IsTreeLocked() || Root.bFlushing) return false;
		if (Event.Type == EMonaInput::Character && (Event.Codepoint > 0x10ffff
			|| (Event.Codepoint >= 0xd800 && Event.Codepoint <= 0xdfff))) return false;
		if (Event.Type == EMonaInput::Action && Event.Action == EMonaAction::None && Event.Direction == EMonaNavigation::None) return false;
		const auto Input = Root.BeginInput();
		FMonaWidgetRoot::FInputScope Scope(Root, Event.Id);
		const auto Host = Root.HostVersion;
		Root.Requests.Add(EMonaWakeReason::Input);
		if (Event.Id == FMonaInputId{}) Root.DesktopUser().ToolTipInput(Root, Event);
		const bool bFocusRoute = Event.Type == EMonaInput::KeyDown || Event.Type == EMonaInput::KeyUp
			|| Event.Type == EMonaInput::Character || Event.Type == EMonaInput::Action;
		FMonaUser::FSurfaceSample Keyboard;
		auto* Sample = bFocusRoute ? Root.FindSample(Event.Id) : &Root.Pointer();
		auto& Pointer = Sample ? *Sample : Keyboard;
		if (!bFocusRoute)
		{
			Pointer.Mods = Event.Mods;
			if (Event.bPointerOccluded) Pointer.PointerPixels.reset();
			else Pointer.PointerPixels = Event.Position;
		}
		const auto DragId = Root.IsDragDropping() ? Root.Session.Drag->Event.Pointer.Id : FMonaInputId{};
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
		if (WasDragging || Event.bPointerOccluded || Event.Mods != EKeyModFlags::None
			|| (!Down && !Up && Event.Type != EMonaInput::Move)) Pointer.Click = {};
		Event.Position = Root.Surface.PixelsToSurface(Event.Position);
		auto& Press = Pointer.ContextPress;
		const auto DeltaFromPress = Event.Position - Press.Origin;
		constexpr auto Threshold = FMonaWidgetRoot::DragTriggerDistance;
		if (WasDragging || Event.bPointerOccluded || (!bFocusRoute && Event.Type != EMonaInput::Move && Event.Type != EMonaInput::RightUp)
			|| (Event.Type == EMonaInput::KeyDown && Event.Key == EKey::Escape)
			|| (!bFocusRoute && DeltaFromPress.x * DeltaFromPress.x + DeltaFromPress.y * DeltaFromPress.y >= Threshold * Threshold))
			Press = {};
		const bool Pressed = Down || Event.Type == EMonaInput::MiddleDown || Event.Type == EMonaInput::RightDown;
		const bool Released = Up || Event.Type == EMonaInput::MiddleUp || Event.Type == EMonaInput::RightUp;
		auto Mouse = bFocusRoute ? FMonaPointerEvent{} : Event.AsPointer();
		const bool Drop = WasDragging && Released && Mouse.Button == Root.Session.Drag->Button;
		if (WasDragging && (Drop || Event.Type == EMonaInput::Move)) Root.Session.Drag->Event.Pointer = Mouse;
		const auto BeforeLayout = Root.User().FocusVersion;
		// Finish pending viewport correction before choosing a target that may be recycled.
		Root.RefreshLayout(true);
		if (!bFocusRoute && Host == Root.HostVersion)
		{
			Root.RefreshPointer();
			if (Root.Invalidation.NeedsLayout()) Root.RefreshLayout();
		}
		if (Host != Root.HostVersion) return true;
		if (WasDragging)
		{
			if (Root.IsDragDropping())
			{
				if ((Event.Type == EMonaInput::KeyDown || Event.Type == EMonaInput::Action) && Event.AsKey().IsCancel())
					Root.CancelDragDrop();
				else if (Event.Type == EMonaInput::Move || Drop) Root.RouteDrag(Drop);
			}
			return true;
		}
		if ((Pressed || Released) && Pointer.DragDetection && Mouse.Button == Pointer.DragDetection->Button)
			Pointer.DragDetection.reset();
		if (Event.Type == EMonaInput::Move && Pointer.DragDetection && Root.DetectDrag(Mouse)) return true;
		// Recycling may leave no focus. Tab can enter the new visible rows,
		// but a redirect during layout already chose a destination.
		if (bFocusRoute && BeforeLayout != Root.User().FocusVersion && Root.GetFocus()) return true;
		FReplyContext Context(Root, Event.Source, Pressed ? EDelivery::ButtonPress : EDelivery::Input);
		const auto OldCapture = Root.GetCapture();
		// Hover can detach or move the hit widget. Route the physical sample against the live grid.
		auto HitPath = [&]() -> FWidgetPath {
			if (!Pointer.PointerPixels || Root.Invalidation.NeedsLayout()) return {};
			return Root.BuildPath(Root.Arrangement.Hit(Root, Event.Position), FMonaWidgetRoot::EPathPurpose::Hit);
		};
		auto Path = bFocusRoute ? Root.FocusPath() : OldCapture ? Root.Device().Capture.Pin() : HitPath();
		if (bFocusRoute && Path.empty() && Root.GetFocus())
		{
			Root.User().ChangeFocus(Root, {}, EMonaFocusCause::Cancel);
			Root.FlushEdits();
			return false;
		}
		if (Pressed && Root.Menus.DismissOutside(Root, Path, Event.Position))
		{
			Pointer.Click = {};
			if (Event.Type != EMonaInput::RightDown || Host != Root.HostVersion) return true;
			Root.RefreshLayout();
			Path = HitPath();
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
		if (RightRelease) Mouse.Mods |= Press.Mods;
		// The path owns the original recipients. Detachment revokes the leaf even on same-address reuse.
		const auto Leaf = Path.empty() ? std::nullopt : std::optional(FMonaWidgetAttachment(*Path.front().Widget));
		auto Revoked = [&] {
			return (Leaf && (!Leaf->Pin() || !Path.front().Widget->IsEffectivelyEnabled() || !Path.front().Widget->IsVisible()))
				|| !Context.CanCapture() || (bFocusRoute && !Context.CanFocus());
		};
		auto Reply = FMonaReply::Unhandled();
		// Qualify the second press against the previous handler on the hover path.
		// The captor still owns a normal release. A detected drag revokes the candidate.
		const auto Previous = Down || Up ? Pointer.Click.Target.lock() : nullptr;
		const bool Eligible = !Event.bPointerOccluded && Event.Mods == EKeyModFlags::None;
		bool DoubleClick = false;
		if (Down)
		{
			const auto Now = TimeSeconds ? *TimeSeconds : Root.GetCurrentTime();
			const auto Delta = Position - Pointer.Click.Position;
			DoubleClick = Eligible && !OldCapture && Previous && Pointer.Click.Released && Pointer.Hover.Contains(Previous.get())
				&& Now >= Pointer.Click.Time && Now - Pointer.Click.Time <= Root.DoubleClickInterval
				&& std::abs(Delta.x) <= Root.DoubleClickHalfExtent.x && std::abs(Delta.y) <= Root.DoubleClickHalfExtent.y;
			Pointer.Click = {.Position = Position, .Time = Now};
		}
		// Captured buttons and motion go directly to the captor. Wheel events still bubble.
		FPath Recipients = Path;
		if (OldCapture && !bFocusRoute && Event.Type != EMonaInput::Wheel && !Recipients.IsEmpty())
			Recipients = Recipients.Slice(0, 1);
		auto Deliver = [&](auto Method, const auto& Data, bool Preview = false) {
			auto Invoke = [&](const FMonaArrangedWidget& Node) {
				Reply = ((*Node.Widget).*Method)(Node.Geometry, Data);
				return Reply.IsEventHandled() || Revoked();
			};
			return Preview ? Tunnel(Recipients, Invoke) : Bubble(Recipients, Invoke);
		};
		std::shared_ptr<MWidget> Target;
		const bool KeyDown = Event.Type == EMonaInput::KeyDown || Event.Type == EMonaInput::Action;
		if (KeyDown || Event.Type == EMonaInput::KeyUp)
		{
			const auto Key = Event.AsKey();
			if (KeyDown)
			{
				Context.Fallback = Key.GetNavigation();
				Target = Deliver(&MWidget::OnPreviewKeyDown, Key, true);
				if (!Target) Target = Deliver(&MWidget::OnKeyDown, Key);
			}
			else Target = Deliver(&MWidget::OnKeyUp, Key);
		}
		else if (Event.Type == EMonaInput::Character)
			Target = Deliver(&MWidget::OnKeyChar, FMonaTextEvent{Event.Codepoint, Event.Mods, Event.Id});
		else
		{
			switch (Event.Type)
			{
			case EMonaInput::Move: Target = Deliver(&MWidget::OnMouseMove, Mouse); break;
			case EMonaInput::Wheel: Target = Deliver(&MWidget::OnMouseWheel, Mouse); break;
			case EMonaInput::Down:
			case EMonaInput::MiddleDown:
			case EMonaInput::RightDown:
				if (DoubleClick) Target = Deliver(&MWidget::OnMouseButtonDoubleClick, Mouse);
				else
				{
					Target = Deliver(&MWidget::OnPreviewMouseButtonDown, Mouse, true);
					if (!Target) Target = Deliver(&MWidget::OnMouseButtonDown, Mouse);
				}
				break;
			default: Target = Deliver(&MWidget::OnMouseButtonUp, Mouse); break;
			}
		}
		// Raw handlers (notably viewport capture) own their entire gesture.
		if (Event.Type == EMonaInput::RightDown && Target) Press = {};
		const bool ContextClick = RightRelease && !OldCapture && !Path.empty() && Press.Target.lock() == Path.front().Widget;
		if (RightRelease) Press = {};
		const bool ContextKey = Event.Type == EMonaInput::KeyDown && Event.Key == EKey::F10 && Event.Mods == EKeyModFlags::Shift
			&& !Event.bRepeat && !OldCapture && !Path.empty();
		if (!Target && (ContextClick || ContextKey))
		{
			if (ContextKey)
			{
				const auto& Bounds = Path.front().Geometry.Bounds;
				Event.Position = (Bounds.Min + Bounds.Max) * .5f;
			}
			Target = Deliver(&MWidget::OnContextMenu, ContextKey ? Event.AsPointer() : Mouse);
		}
		if (!Target && KeyDown && Event.AsKey().IsCancel() && Root.GetMenuCount())
		{
			Root.Menus.Stack.back()->Dismiss();
			Reply = FMonaReply::Handled();
		}
		if (Revoked()) return true;
		Path.clear();
		if (Down)
		{
			if (Eligible && !OldCapture && !DoubleClick) Pointer.Click.Target = Target;
		}
		else if (Up)
		{
			if (!Pointer.Click.Released && Previous && Pointer.Hover.Contains(Previous.get())) Pointer.Click.Released = true;
			else Pointer.Click = {};
		}

		if (ProcessReply(Context, Target, Reply, Pressed ? &Mouse : nullptr)) return true;
		if (!Commands || Root.GetCapture() || Root.GetMenuCount() || Root.IsDragDropping()) return false;
		return Commands->DispatchChord({Event.Key, Event.Mods}, Event.bRepeat, [&Root, &Context, &Current] {
			return Context.CanFocus() && !Root.GetCapture() && !Root.GetMenuCount() && !Root.IsDragDropping() && (!Current || Current());
		}) != EMonaCommandResult::Absent;
	}

	auto FMonaEventRouter::ProcessReply(const FReplyContext& Context, const std::shared_ptr<MWidget>& Handler,
		const FMonaReply& Reply, const FMonaPointerEvent* Pointer) -> bool
	{
		auto& Root = Context.Root;
		auto& User = Root.User();
		const auto Id = Root.ActiveId;
		const auto OldCapture = Root.GetCapture();
		const auto* Operation = std::get_if<std::shared_ptr<FMonaDragDropOperation>>(&Reply.Drag);
		const auto* Detect = std::get_if<FMonaReply::FDetectDrag>(&Reply.Drag);
		const auto* Capture = std::get_if<std::shared_ptr<MWidget>>(&Reply.Capture);
		const bool StartDrag = Pointer && Pointer->Button && Reply.IsEventHandled() && Operation && *Operation
			&& Handler && !Root.Session.IsDragDropping();
		const bool Release = Reply.IsEventHandled() && std::holds_alternative<FMonaReply::FRelease>(Reply.Capture);
		const auto& FocusTarget = Reply.FocusTarget;
		const auto CaptureTarget = Capture && Reply.IsEventHandled() ? *Capture : nullptr;
		auto Mount = [&](const std::shared_ptr<MWidget>& Widget) -> std::optional<FMonaWidgetAttachment> {
			if (!Widget || Widget->Root != &Root) return {};
			return FMonaWidgetAttachment(*Widget);
		};
		const auto Request = Mount(Handler);
		const auto Focus = Mount(FocusTarget);
		const auto Captor = Mount(CaptureTarget);
		auto Live = [&] {
			return Root.HostVersion == Context.Host && Request && Request->Pin() && Handler->IsEffectivelyEnabled() && Handler->IsVisible();
		};
		if (Context.CanCapture())
		{
			if (StartDrag)
			{
				User.Drag.Event = {*Pointer, *Operation};
				User.Drag.Button = *Pointer->Button;
				User.Drag.Surface = &Root;
				Root.Session.Drag = &User.Drag;
				Root.StartDragTimer();
				{
					const auto Notifying = Root.Notify();
					Root.ChangeHover({});
					Root.ReleaseCapture();
				}
			}
			else if (Release && OldCapture) Root.ReleaseCapture();
			else if (Captor && Live())
			{
				auto Path = Root.BuildPath(CaptureTarget, FMonaWidgetRoot::EPathPurpose::Capture);
				if (!Path.empty() && CaptureTarget != OldCapture)
				{
					if (auto* Other = Root.Session.CaptureRoot(Id))
					{
						if (Other->IsTreeLocked()) return true;
						Other->ReleasePointer(Id);
						if (!Live() || !Captor->Pin() || User.CaptureVersion(Id) != Context.Capture + 1) return true;
						Path = Root.BuildPath(CaptureTarget, FMonaWidgetRoot::EPathPurpose::Capture);
					}
					if (!Path.empty() && Root.Device().SetCapture(Root, Path)) Root.CaptureChanged({});
				}
			}
			if (Detect && Reply.IsEventHandled() && Context.Delivery == EDelivery::ButtonPress && Pointer->Button == Detect->Button && Live())
				if (auto Target = Mount(Detect->Target))
					Root.Pointer().DragDetection.emplace(*Target, Pointer->Position, Detect->Button);
			if (Reply.IsEventHandled() && std::holds_alternative<FMonaReply::FEndDrag>(Reply.Drag)) Root.CancelDragDrop();
		}
		Root.FlushEdits();
		if (StartDrag || !Context.CanFocus()) return true;
		if (!OldCapture && !Root.GetCapture())
		{
			const auto Direction = Reply.IsEventHandled() ? Reply.Navigation : Context.Fallback;
			if (Direction != EMonaNavigation::None && Root.Navigate(Direction, Context.Source)) return true;
			if (!Context.CanFocus()) return true;
		}
		if (Reply.IsEventHandled() && Focus && Focus->Pin() && Live())
		{
			if (Context.Delivery == EDelivery::FocusReceived)
			{
				if (FocusTarget != Handler) Root.Pending.emplace_back(FMonaWidgetRoot::FFocusRequest{Id, *Focus});
			}
			else User.ChangeFocus(Root, FocusTarget, Context.Source == EMonaInputSource::Pointer
				? EMonaFocusCause::Pointer : EMonaFocusCause::Direct, Context.Source);
		}
		else if (!Reply.IsEventHandled() && Context.Delivery == EDelivery::ButtonPress && Pointer->Button == EMouseButton::Left && !Root.GetCapture())
			User.ChangeFocus(Root, {}, EMonaFocusCause::Pointer, Context.Source);
		Root.FlushEdits();
		return Reply.IsEventHandled() || !Context.CanFocus();
	}
}
