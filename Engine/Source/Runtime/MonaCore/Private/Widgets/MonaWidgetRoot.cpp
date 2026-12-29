#include "Widgets/MonaWidgetRoot.h"
#include "MonaEventRouter.h"

namespace Durin
{
	auto MWidget::SetToolTipText(std::string_view Text, std::string_view Shortcut) -> void
	{
		if (ToolTip && !ToolTip->MakeContent && ToolTip->Text == Text && ToolTip->Shortcut == Shortcut) return;
		if (Text.find_first_not_of(" \t\r\n") == std::string_view::npos) return SetToolTip({});
		SetToolTip(std::make_shared<FMonaToolTip>(FMonaToolTip{std::string(Text), std::string(Shortcut)}));
	}

	auto MWidget::SetToolTip(std::shared_ptr<const FMonaToolTip> Value) -> void
	{
		if (Value && !Value->MakeContent && Value->Text.empty()) Value.reset();
		if (!CanChange() || ToolTip == Value) return;
		ToolTip = std::move(Value);
		if (Root && Root->bQueryToolTip) Root->bRefreshHover = true;
	}

	auto FMonaWidgetRoot::ToolTipInput(const FMonaInput& Event) -> void
	{
		switch (Event.Type)
		{
		case EMonaInput::Down: PressedButtons |= 1; break;
		case EMonaInput::Up: PressedButtons &= ~1; break;
		case EMonaInput::ContextMenu: PressedButtons |= 2; break;
		case EMonaInput::RightUp: PressedButtons &= ~2; break;
		case EMonaInput::MiddleDown: PressedButtons |= 4; break;
		case EMonaInput::MiddleUp: PressedButtons &= ~4; break;
		case EMonaInput::Move:
			if (!PressedButtons && !Session.IsActive() && !GetCapture() && !Event.bPointerOccluded)
			{
				if (!bQueryToolTip) bRefreshHover = true;
				bQueryToolTip = true;
				return;
			}
			break;
		default: break;
		}
		ClearToolTipTarget();
	}

	auto FMonaWidgetRoot::GetToolTipTarget() const -> std::optional<FToolTipTarget>
	{
		if (GetMenuCount() || !PointerPixels || Session.IsActive() || GetCapture()) return {};
		if (auto Owner = ToolTipTarget.lock(); Owner && Owner->GetToolTip())
			return FToolTipTarget{Owner, ToolTipGeneration, Surface.PixelsToSurface(*PointerPixels), Surface};
		return {};
	}

	FMonaWidgetRoot::~FMonaWidgetRoot()
	{
		LoseOwnership(nullptr);
		if (Content) Content->SetRoot(nullptr);
	}

	auto CalculatePopupWindowPosition(FMonaRect Anchor, FVector2f Desired, FMonaRect Area, EMonaPopupType Type) -> FMonaRect
	{
		const auto Extent = Area.Max - Area.Min;
		if (Extent.x <= 0 || Extent.y <= 0) return {};
		if (Type == EMonaPopupType::SubMenu)
		{
			const float Width = std::clamp(Desired.x, 0.f, Extent.x);
			const float Height = std::clamp(Desired.y, 0.f, Extent.y);
			const float Right = Area.Max.x - Anchor.Max.x;
			const float Left = Anchor.Min.x - Area.Min.x;
			const float Start = Width > Right && Left > Right ? Anchor.Min.x - Width : Anchor.Max.x;
			const float X = std::clamp(Start, Area.Min.x, std::max(Area.Min.x, Area.Max.x - Width));
			const float Y = std::clamp(Anchor.Min.y, Area.Min.y, std::max(Area.Min.y, Area.Max.y - Height));
			return {{X, Y}, {X + Width, Y + Height}};
		}
		const bool Menu = Type == EMonaPopupType::Menu;
		const float Below = Area.Max.y - Anchor.Max.y;
		const float Above = Anchor.Min.y - Area.Min.y;
		const bool Flip = Desired.y > Below && Above > Below;
		const float Width = std::clamp(std::max(Desired.x, Menu ? Anchor.Max.x - Anchor.Min.x : 0.f), 0.f, Extent.x);
		const float Available = Menu ? std::clamp(std::max(Above, Below), 0.f, Extent.y) : Extent.y;
		const float Height = std::clamp(Desired.y, 0.f, Available);
		const float X = std::clamp(Anchor.Min.x, Area.Min.x, std::max(Area.Min.x, Area.Max.x - Width));
		const float Y = std::clamp(Flip ? Anchor.Min.y - Height : Anchor.Max.y, Area.Min.y, std::max(Area.Min.y, Area.Max.y - Height));
		return {{X, Y}, {X + Width, Y + Height}};
	}

	auto FMonaWidgetRoot::SetPopupWorkArea(std::optional<FMonaRect> Area) -> void
	{
		if (PopupWorkArea == Area) return;
		PopupWorkArea = Area;
		if (GetMenuCount()) Invalidation.Invalidate(EMonaInvalidateWidgetReason::Arrange);
	}

	auto FMonaWidgetRoot::FMonaMenuStack::Find(const MWidget* Anchor) const -> size_t
	{
		for (size_t I = 0; I < Stack.size(); ++I)
			if (Stack[I].Anchor.lock().get() == Anchor) return I;
		return Stack.size();
	}

	auto FMonaWidgetRoot::FMonaMenuStack::IsPeer(const std::shared_ptr<MWidget>& Candidate) const -> bool
	{
		auto Active = Host();
		if (!Active || Active == Candidate) return false;
		auto Owner = Active->GetMenuOwner();
		return Owner && Owner == Candidate->GetMenuOwner() && Candidate->IsEffectivelyEnabled()
			&& Candidate->GetArrangedGeometry().IsArranged();
	}

	auto FMonaWidgetRoot::FMonaMenuStack::InsertionIndex(const std::shared_ptr<MWidget>& Anchor) const -> std::optional<size_t>
	{
		if (Anchor->HasFocus() || IsPeer(Anchor)) return 0;
		for (size_t I = Stack.size(); I > 0; --I)
			if (Stack[I - 1].Content->ContainsWidget(Anchor)) return I;
		return {};
	}

	auto FMonaWidgetRoot::FMonaMenuStack::Push(FMonaWidgetRoot& Root, const std::shared_ptr<MWidget>& Anchor,
		const std::shared_ptr<MWidget>& Content) -> void
	{
		const auto Index = InsertionIndex(Anchor);
		if (!Index || Anchor->Root != &Root || Content->Root || Content->GetParent()) return;
		// Hover and keyboard switches arrive during dispatch. Transfer focus only
		// after the destination has built a valid menu and still belongs to this bar.
		if (*Index == 0 && !Anchor->HasFocus() && !Root.SetFocus(Anchor)) return;
		DismissFrom(Root, *Index);
		if (Anchor->Root != &Root || InsertionIndex(Anchor) != Index || !Anchor->IsEffectivelyEnabled()) return;
		Root.ClearToolTipTarget();
		PendingRow.reset();
		Stack.push_back({.Anchor = Anchor, .Content = Content, .Id = ++LastMenuId, .HoverOpenedAt = HoverOpenTime});
		Content->SetRoot(&Root);
		Content->Invalidate(EMonaInvalidateWidgetReason::ChildOrder);
	}

	auto FMonaWidgetRoot::FMonaMenuStack::DismissFrom(FMonaWidgetRoot& Root, size_t Depth) -> void
	{
		if (Depth < Stack.size()) PendingRow.reset();
		if (!Depth) LastScreenX.reset();
		while (Stack.size() > Depth)
		{
			auto Old = std::move(Stack.back());
			Stack.pop_back();
			Root.ClearToolTipTarget();
			Root.LoseOwnership(Old.Content.get());
			Old.Content->Invalidate(EMonaInvalidateWidgetReason::ChildOrder);
			Old.Content->SetRoot(nullptr);
			Root.bDispatch = true;
			if (auto Owner = Old.Anchor.lock()) Owner->OnPopupDismissed();
			Root.bDispatch = false;
		}
	}

	auto FMonaWidgetRoot::FMonaMenuStack::RequestToggle(const std::shared_ptr<MWidget>& Row, float PointerX) -> void
	{
		// Decide once on entry. More motion inside the same row must not restart its timer.
		if (PendingRow.lock() == Row) return;
		const auto Index = InsertionIndex(Row);
		if (!Index || !*Index) return;
		constexpr double SubMenuClobberMinLifetime = .5;
		constexpr double SubMenuClobberTime = .5;
		Deadline = MoveTime;
		if (*Index < Stack.size())
		{
			const auto& Open = Stack[*Index];
			if (Open.Anchor.lock() == Row) return;
			const auto Geometry = Open.Content->GetArrangedGeometry();
			const bool Mature = !Open.HoverOpenedAt || MoveTime > *Open.HoverOpenedAt + SubMenuClobberMinLifetime;
			// Slate counts zero horizontal motion as rightward, including after a left flip.
			const bool Toward = (PointerX < Geometry.Bounds.Min.x) == (DeltaX >= 0);
			if (Geometry.IsArranged() && Mature && Toward) Deadline += SubMenuClobberTime;
		}
		PendingRow = Row;
	}

	auto FMonaWidgetRoot::FMonaMenuStack::UpdatePending(FMonaWidgetRoot& Root, double Now) -> void
	{
		if (Now < Deadline) return;
		// Reflow may have moved or recycled the candidate since the last pointer event.
		Root.RefreshLayout();
		auto Row = PendingRow.lock();
		PendingRow.reset();
		if (!Row || Row->Root != &Root || !Row->IsHovered() || !Row->IsEffectivelyEnabled()
			|| Root.GetCapture() || Root.IsDragDropping()) return;
		HoverOpenTime = Now;
		Root.bDispatch = true;
		Row->OnSubMenuToggle();
		Root.bDispatch = false;
		Root.FlushEdits();
		HoverOpenTime.reset();
	}

	auto MWidget::RequestSubMenuToggle() -> void
	{
		if (Root && Root->PointerPixels && IsHovered() && !Root->GetCapture() && !Root->IsDragDropping())
			Root->Menus.RequestToggle(shared_from_this(), Root->Surface.PixelsToSurface(*Root->PointerPixels).x);
	}

	auto MWidget::CancelPendingSubMenu() -> void
	{
		if (Root && Root->Menus.PendingRow.lock().get() == this) Root->Menus.PendingRow.reset();
	}

	auto MWidget::ShowPopup(std::shared_ptr<MWidget> Content) -> bool
	{
		if (!Root || !CanChange() || !Root->Menus.InsertionIndex(shared_from_this()) || !Content || Content->Root
			|| Content->GetParent() || Content->IsWindow()) return false;
		auto Attach = [Owner = Root, Self = shared_from_this(), Content] { Owner->Menus.Push(*Owner, Self, Content); };
		if (Root->bDispatch) Root->Pending.emplace_back(std::move(Attach));
		else Attach();
		return true;
	}

	auto MWidget::GetOpenPopup() const -> std::shared_ptr<MWidget>
	{
		if (!Root) return {};
		const auto Depth = Root->Menus.Find(this);
		return Depth < Root->GetMenuCount() ? Root->Menus.Stack[Depth].Content : nullptr;
	}

	auto MWidget::DismissPopup() -> void
	{
		auto Target = GetOpenPopup();
		if (!Target || !CanChange()) return;
		if (Root->bDispatch)
			Root->Pending.emplace_back([Self = shared_from_this(), Target] {
				if (Self->GetOpenPopup() == Target) Self->DismissPopup();
			});
		else Root->Menus.DismissFrom(*Root, Root->Menus.Find(this));
	}

	auto FMonaWidgetRoot::SetContent(std::shared_ptr<MWidget> Widget) -> bool
	{
		if (bTraversing || bDispatch)
		{
			Pending.emplace_back([this, Widget] { SetContent(Widget); });
			return true;
		}
		if (Widget == Content) return true;
		if (Widget && (Widget->Root || Widget->GetParent())) return false;
		// Reserve the incoming subtree before notifying callbacks on the outgoing tree.
		if (Widget) Widget->SetRoot(this);
		LoseOwnership(nullptr);
		Invalidation.Widgets.BeginArrangement(false);
		Arrangement.PopupStart = 0;
		if (Content) Content->SetRoot(nullptr);
		Content = std::move(Widget);
		RequestFullRebuild();
		FlushEdits();
		return true;
	}

	auto FMonaWidgetRoot::SetSurface(FVector2f LogicalExtent, float PixelScale) -> bool
	{
		if (bTraversing || PixelScale <= 0 || !std::isfinite(PixelScale)
			|| LogicalExtent.x < 0 || LogicalExtent.y < 0
			|| !std::isfinite(LogicalExtent.x) || !std::isfinite(LogicalExtent.y)) return false;
		if (Surface.GetLocalSize() != LogicalExtent || Surface.PixelScale != PixelScale)
		{
			Click = {};
			ClearToolTipTarget();
			Invalidation.Invalidate(Surface.PixelScale != PixelScale
				? EMonaInvalidateWidgetReason::Scale : EMonaInvalidateWidgetReason::Arrange);
			const FMonaRect Bounds{{}, LogicalExtent};
			Surface = {Bounds, Bounds, PixelScale};
		}
		return true;
	}

	auto FMonaWidgetRoot::RefreshLayout() -> void
	{
		if (!Pending.empty()) FlushEdits();
		for (const auto& Request : DeferredInvalidations)
			if (auto Widget = Request.Widget.Pin())
				Invalidation.Invalidate(Request.Reason, Widget.get());
		DeferredInvalidations.clear();
		do
		{
			if (Style != RequestedStyle())
			{
				Style = RequestedStyle();
				if (Content) Content->RefreshStyle();
				for (auto& Menu : Menus.Stack) Menu.Content->RefreshStyle();
			}
			Arrangement.Arrange(*this);
			if (!std::exchange(bRefreshHover, false)) return;
			// A covered captor still receives motion, but must withdraw the previous drop path.
			std::shared_ptr<MWidget> Leaf;
			if (PointerPixels)
			{
				const auto Position = Surface.PixelsToSurface(*PointerPixels);
				if (IsDragDropping())
				{
					Session.Event.Pointer.Position = Position;
					Session.Event.Pointer.Geometry = Surface;
				}
				Leaf = Arrangement.Hit(*this, Position);
			}
			// A stable hover path survives motion within the same leaf. Drag feedback
			// still depends on the pointer's zone, even when the path is unchanged.
			if (bQueryToolTip)
			{
				// Resolve before routing filters disabled children out of the bubble path.
				auto Source = Leaf;
				while (Source && !Source->GetToolTip()) Source = Source->GetParent();
				ToolTipTarget = Source;
			}
			const auto Captor = GetCapture();
			if (!IsDragDropping() && !Captor && Leaf == Hover.Leaf()) continue;
			auto Target = BuildPath(Leaf, EPathPurpose::Hit);
			if (Captor && Captor != Leaf && !Target.empty())
			{
				const auto Shared = FMonaEventRouter::CommonLength(Target, Capture.Pin());
				Target.erase(Target.begin(), Target.end() - Shared);
			}
			bDispatch = true;
			if (IsDragDropping()) ChangeDragTarget(Target);
			else ChangeHover(Target);
			bDispatch = false;
			FlushEdits();
		} while (Invalidation.NeedsLayout() || bRefreshHover || Style != RequestedStyle());
	}

	auto FMonaWidgetRoot::RevealPath(const FWidgetPath& Path, size_t First, FMonaRect Target) -> bool
	{
		bool Moved = false;
		for (size_t I = First; I < Path.size(); ++I)
		{
			if (!Path[I].Widget->IsVerticalScrollOwner()) continue;
			const float Delta = Path[I].Widget->RevealRect(Target);
			Target.Min.y -= Delta;
			Target.Max.y -= Delta;
			Moved |= Delta != 0;
		}
		return Moved;
	}

	auto MWidget::RequestRevealFocus() -> void
	{
		if (HasFocusWithin()) Root->RequestRevealFocus(Root->FocusPath());
	}

	auto FMonaWidgetRoot::RequestRevealFocus(const FWidgetPath& Path) -> void
	{
		RevealVersion = FocusVersion;
		RevealBudget = 2 * std::ranges::count_if(Path, [](const auto& Node) {
			return Node.Widget->IsVerticalScrollOwner();
		});
		if (RevealBudget) RevealFocus(Path);
	}

	auto FMonaWidgetRoot::RevealFocus(const FWidgetPath& Path) -> void
	{
		if (Path.empty() || RevealVersion != FocusVersion || !RevealBudget)
		{
			RevealBudget = 0;
			return;
		}
		if (Invalidation.NeedsLayout()) return;
		--RevealBudget;

		// Project from the nearest arranged ancestor when the leaf is clipped.
		size_t First = 0;
		while (First < Path.size() && !Path[First].Geometry.IsArranged())
			++First;
		if (First < Path.size())
		{
			auto Bounds = Path[First].Geometry.Bounds;
			bTraversing = true;
			for (size_t I = First; I; --I)
			{
				// An unarranged inner viewport needs a real layout before it can scroll.
				if (I != First && Path[I].Widget->IsVerticalScrollOwner()) break;
				std::optional<FMonaRect> ChildBounds;
				Path[I].Widget->OnArrangeChildren(Bounds, {[&](MWidget&, FMonaRect Rect) {
					ChildBounds = Rect;
				}, Path[I - 1].Widget.get()});
				if (!ChildBounds) break;
				Bounds = *ChildBounds;
			}
			bTraversing = false;
			if (RevealPath(Path, std::max(size_t{1}, First), Bounds)) return;
		}
		RevealBudget = 0;
	}

	auto FMonaWidgetRoot::GetBubblePath(FVector2f Pixels) -> std::vector<FMonaArrangedWidget>
	{
		return BuildPath(Pick(Pixels), EPathPurpose::Hit);
	}

	auto FMonaWidgetRoot::Pick(FVector2f Pixels) -> std::shared_ptr<MWidget>
	{
		if (bTraversing || bDispatch) return {};
		RefreshLayout();
		return Arrangement.Hit(*this, Surface.PixelsToSurface(Pixels));
	}

	auto FMonaWidgetRoot::FlushEdits() -> void
	{
		if (bFlushing) return;
		bFlushing = true;
		while (!Pending.empty())
		{
			auto Edit = std::move(Pending.front());
			Pending.pop_front();
			if (auto* Apply = std::get_if<std::function<void()>>(&Edit)) (*Apply)();
			else if (auto Target = std::get<std::weak_ptr<MWidget>>(Edit).lock()) SetFocus(Target);
		}
		bFlushing = false;
	}

	auto FMonaWidgetRoot::LoseOwnership(const MWidget* Subtree) -> void
	{
		auto Take = [Subtree](std::weak_ptr<MWidget>& Owner) -> std::shared_ptr<MWidget> {
			auto Target = Owner.lock();
			if (Subtree && !Subtree->ContainsWidget(Target)) return {};
			Owner.reset();
			return Target;
		};
		Take(Requester);
		if (!Subtree || Take(ToolTipTarget)) ClearToolTipTarget();
		Take(Click.Target);
		auto Captor = Capture.Take(Subtree);
		auto Focused = Focus.Take(Subtree);
		if (!Subtree) Menus.DismissAll(*this);
		else
		{
			for (size_t I = 0; I < GetMenuCount(); ++I)
				if (Subtree->ContainsWidget(Menus.Stack[I].Anchor.lock()))
				{
					Menus.DismissFrom(*this, I);
					break;
				}
		}
		if (Focused)
		{
			++FocusVersion;
			FocusCause = EMonaFocusCause::Cancel;
			Invalidation.RequestFullPaint();
		}
		bDispatch = true;
		if (Captor) DragOrigin.reset();
		if (IsDragDropping())
		{
			if (!Subtree) FinishDrag(true);
			else if (DragTarget.Contains(Subtree)) ChangeDragTarget(BuildPath(Subtree->GetParent(), EPathPurpose::Hit));
		}
		if (!Subtree) ChangeHover({});
		else if (Hover.Contains(Subtree)) ChangeHover(BuildPath(Subtree->GetParent(), EPathPurpose::Hit));
		if (Captor) CaptureChanged(Captor);
		if (Captor) Captor->OnInput({.Type = EMonaInput::CaptureLost, .Geometry = Captor->GetArrangedGeometry()});
		if (!Subtree)
			for (auto Widget = Focused; Widget; Widget = Widget->GetParent())
				Widget->OnFocusChanging(Focused, {});
		if (Focused) Focused->OnInput({.Type = EMonaInput::FocusLost, .FocusCause = EMonaFocusCause::Cancel,
			.Geometry = Focused->GetArrangedGeometry()});
		for (auto& Edit : Pending)
			if (auto* Request = std::get_if<std::weak_ptr<MWidget>>(&Edit)) Take(*Request);
		bDispatch = false;
	}

	auto FMonaWidgetRoot::PointerLeave() -> void
	{
		if (bTraversing) return;
		if (bDispatch)
		{
			Pending.emplace_back([this] { PointerLeave(); });
			return;
		}
		PointerPixels.reset();
		Menus.PendingRow.reset();
		Menus.LastScreenX.reset();
		ClearToolTipTarget();
		PressedButtons = 0;
		Click = {};
		bDispatch = true;
		ChangeHover({});
		if (IsDragDropping()) ChangeDragTarget({});
		bDispatch = false;
		FlushEdits();
	}

	auto FMonaWidgetRoot::CaptureChanged(const std::shared_ptr<MWidget>& Previous) -> void
	{
		bRefreshHover = true;
		if (Previous && Previous->Root == this) Previous->Invalidate(EMonaInvalidateWidgetReason::Volatility);
		if (auto Current = GetCapture()) Current->Invalidate(EMonaInvalidateWidgetReason::Volatility);
	}

	auto FMonaWidgetRoot::LoseCapture() -> void
	{
		if (bTraversing) return;
		if (bDispatch)
		{
			Pending.emplace_back([this] { LoseCapture(); });
			return;
		}
		Click = {};
		ClearToolTipTarget();
		PressedButtons = 0;
		if (IsDragDropping()) return CancelDragDrop();
		DragOrigin.reset();
		auto Captor = GetCapture();
		if (!Captor) return;
		Capture.Assign({});
		CaptureChanged(Captor);
		bDispatch = true;
		Captor->OnInput({.Type = EMonaInput::CaptureLost, .Geometry = Captor->GetArrangedGeometry()});
		bDispatch = false;
		FlushEdits();
	}

	auto FMonaWidgetRoot::CancelInteraction() -> void
	{
		if (bTraversing) return;
		if (bDispatch)
		{
			Pending.emplace_back([this] { CancelInteraction(); });
			return;
		}
		PointerPixels.reset();
		PressedButtons = 0;
		LoseOwnership(nullptr);
		FlushEdits();
	}

	auto MWidget::RequestFocus() -> void
	{
		if (!Root || !CanChange()) return;
		if (Root->bDispatch) Root->Pending.emplace_back(weak_from_this());
		else Root->SetFocus(shared_from_this());
	}

	auto MWidget::ReleaseFocus() -> void
	{
		if (!HasFocus() || !CanChange()) return;
		if (Root->bDispatch)
			Root->Pending.emplace_back([Self = shared_from_this()] { Self->ReleaseFocus(); });
		else Root->SetFocus({});
	}

	auto FMonaWidgetRoot::SetFocus(const std::shared_ptr<MWidget>& Target) -> bool
	{
		if (bTraversing || bDispatch) return false;
		bDispatch = true;
		const bool Accepted = ChangeFocus(Target, EMonaFocusCause::Direct);
		bDispatch = false;
		FlushEdits();
		return Accepted && Target == GetFocus();
	}

	auto FMonaWidgetRoot::ChangeFocus(const std::shared_ptr<MWidget>& Next, EMonaFocusCause Cause,
		EMonaInputSource Source) -> bool
	{
		const auto NextPath = BuildPath(Next, EPathPurpose::Focus);
		if (Next && NextPath.empty()) return false;
		auto Previous = GetFocus();
		if (Previous == Next)
		{
			// Clicking a keyboard-focused control changes its focus cue without a focus transfer.
			if (Next && Cause == EMonaFocusCause::Pointer && FocusCause != Cause)
			{
				FocusCause = Cause;
				Invalidation.RequestFullPaint();
			}
			return true;
		}
		if (Click.Released || Click.Double) Click = {};
		const auto Version = ++FocusVersion;
		FocusCause = Cause;
		const auto PreviousPath = Focus.Pin();
		Focus.Assign(NextPath);
		const auto Common = FMonaEventRouter::CommonLength(PreviousPath, NextPath);
		for (size_t I = 0; I < PreviousPath.size() - Common; ++I)
			PreviousPath[I].Widget->OnFocusChanging(Previous, Next);
		for (const auto& Entry : NextPath) Entry.Widget->OnFocusChanging(Previous, Next);
		Invalidation.RequestFullPaint();
		if (Previous && Previous == Menus.Host()) Previous->DismissPopup();
		if (Previous) Previous->OnInput({.Type = EMonaInput::FocusLost, .FocusCause = Cause, .Source = Source,
			.Geometry = Previous->GetArrangedGeometry()});
		if (!Next) return true;
		// Loss handlers may remove the new target before it receives focus.
		Pending.emplace_back([this, Cause, Version, Source] {
			if (FocusVersion != Version) return;
			const auto Path = FocusPath();
			bDispatch = true;
			if (Path.empty()) ChangeFocus({}, EMonaFocusCause::Cancel);
			else
			{
				if (Cause != EMonaFocusCause::Pointer) RequestRevealFocus(Path);
				Path.front().Widget->OnInput({.Type = EMonaInput::FocusReceived, .FocusCause = Cause, .Source = Source, .Geometry = Path.front().Geometry});
			}
			bDispatch = false;
		});
		return true;
	}
}
