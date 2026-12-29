#include "Widgets/MonaWidgetRoot.h"
#include "MonaEventRouter.h"
#include "Application/MonaHeadlessApplication.h"

namespace Durin
{
	FMonaWidgetRoot::FMonaWidgetRoot()
		: LocalSession(std::make_unique<FMonaHeadlessApplication>()), Session(*LocalSession) {}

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
		if (Root && Root->DesktopUser().TipOwner == Root) Root->bRefreshHover = true;
	}

	auto FMonaWidgetRoot::GetToolTipTarget() const -> std::optional<FToolTipTarget>
	{
		if (DesktopUser().TipOwner != this || GetMenuCount() || !Pointer().PointerPixels || Session.IsDragDropping() || GetCapture()) return {};
		if (auto Owner = DesktopUser().ToolTipTarget.lock(); Owner && Owner->GetToolTip())
			return FToolTipTarget{Owner, DesktopUser().ToolTipGeneration, Surface.PixelsToSurface(*Pointer().PointerPixels), Surface};
		return {};
	}

	FMonaWidgetRoot::~FMonaWidgetRoot()
	{
		LoseOwnership(nullptr);
		if (Content) Content->SetRoot(nullptr);
	}

	auto CalculatePopupWindowPosition(FMonaRect Anchor, FVector2f Desired, FMonaRect Area, FPopupTransitionEffect::ESlideDirection Type) -> FMonaRect
	{
		const auto Extent = Area.Max - Area.Min;
		if (Extent.x <= 0 || Extent.y <= 0) return {};
		if (Type == FPopupTransitionEffect::SubMenu)
		{
			const float Width = std::clamp(Desired.x, 0.f, Extent.x);
			const float Height = std::clamp(Desired.y, 0.f, .8f * Extent.y);
			const float Right = Area.Max.x - Anchor.Max.x;
			const float Left = Anchor.Min.x - Area.Min.x;
			const float Start = Width > Right && Left > Right ? Anchor.Min.x - Width : Anchor.Max.x;
			const float X = std::clamp(Start, Area.Min.x, std::max(Area.Min.x, Area.Max.x - Width));
			const float Y = std::clamp(Anchor.Min.y, Area.Min.y, std::max(Area.Min.y, Area.Max.y - Height));
			return {{X, Y}, {X + Width, Y + Height}};
		}
		const bool Combo = Type == FPopupTransitionEffect::ComboButton;
		const bool Menu = Type != FPopupTransitionEffect::None;
		if (Menu) Desired.y = std::min(Desired.y, .8f * Extent.y);
		const float Below = Area.Max.y - Anchor.Max.y;
		const float Above = Anchor.Min.y - Area.Min.y;
		const bool Flip = Desired.y > Below && Above > Below;
		const float Width = std::clamp(std::max(Desired.x, Combo ? Anchor.Max.x - Anchor.Min.x : 0.f), 0.f, Extent.x);
		const float Available = Combo ? std::clamp(std::max(Above, Below), 0.f, Extent.y) : Extent.y;
		const float Height = std::clamp(Desired.y, 0.f, Available);
		const float X = std::clamp(Anchor.Min.x, Area.Min.x, std::max(Area.Min.x, Area.Max.x - Width));
		const float Y = std::clamp(Flip ? Anchor.Min.y - Height : Anchor.Max.y, Area.Min.y, std::max(Area.Min.y, Area.Max.y - Height));
		return {{X, Y}, {X + Width, Y + Height}};
	}

	auto FMonaWidgetRoot::SetDesktopGeometry(const std::shared_ptr<MWindow>& Window, FVector2d Origin, float Scale) -> void
	{
		HostWindow = Window;
		if (!std::isfinite(Scale) || Scale <= 0 || (DesktopOrigin == Origin && DesktopScale == Scale)) return;
		DesktopOrigin = Origin;
		DesktopScale = Scale;
		if (GetSummonLocation()) Invalidation.Invalidate(EMonaInvalidateWidgetReason::Arrange);
	}

	auto FMonaWidgetRoot::SetMenuWindow(size_t Depth, const std::shared_ptr<MWindow>& Window) -> void
	{
		if (Depth >= GetMenuCount()) return;
		auto& Menu = *Menus.Stack[Depth];
		Menu.OwnedWindow = Window;
		Menu.ParentWindow = Depth ? Menus.Stack[Depth - 1]->OwnedWindow : HostWindow;
	}

	auto FMonaWidgetRoot::SetPopupWorkArea(std::optional<FMonaRect> Area) -> void
	{
		if (PopupWorkArea == Area) return;
		PopupWorkArea = Area;
		if (GetMenuCount()) Invalidation.Invalidate(EMonaInvalidateWidgetReason::Arrange);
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
			Requests.Add(EMonaWakeReason::Geometry);
			for (auto& [Id, State] : Pointers) State.Click = {};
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
				for (auto& Menu : MenuEntries()) if (!Menu->bHosted) Menu->Content->RefreshStyle();
			}
			Arrangement.Arrange(*this);
			if (!std::exchange(bRefreshHover, false)) return;
			for (auto& [Id, State] : Pointers)
			{
				FInputScope Scope(*this, Id);
				RefreshPointer();
			}
		} while (Invalidation.NeedsLayout() || bRefreshHover || Style != RequestedStyle());
	}

	auto FMonaWidgetRoot::RefreshPointer() -> void
	{
		const bool Dragging = IsDragDropping() && Session.Event.Pointer.Id == ActiveId;
		// A covered captor still receives motion, but must withdraw the previous drop path.
		std::shared_ptr<MWidget> Leaf;
		if (Pointer().PointerPixels)
		{
			const auto Position = Surface.PixelsToSurface(*Pointer().PointerPixels);
			if (Dragging)
			{
				Session.Event.Pointer.Position = Position;
				Session.Event.Pointer.Geometry = Surface;
			}
			Leaf = Arrangement.Hit(*this, Position);
		}
		// A stable hover path survives motion within the same leaf. Drag feedback
		// still depends on the pointer's zone, even when the path is unchanged.
		if (DesktopUser().TipOwner == this && ActiveId == FMonaInputId{})
		{
			// Resolve before routing filters disabled children out of the bubble path.
			auto Source = Leaf;
			while (Source && !Source->GetToolTip()) Source = Source->GetParent();
			DesktopUser().ToolTipTarget = Source;
		}
		const auto Captor = GetCapture();
		if (!Dragging && !Captor && Leaf == Pointer().Hover.Leaf()) return;
		auto Target = BuildPath(Leaf, EPathPurpose::Hit);
		if (Captor && Captor != Leaf && !Target.empty())
		{
			const auto Shared = FMonaEventRouter::CommonLength(Target, Pointer().Capture.Pin());
			Target.erase(Target.begin(), Target.end() - Shared);
		}
		bDispatch = true;
		if (Dragging) ChangeDragTarget(Target);
		else ChangeHover(Target);
		bDispatch = false;
		FlushEdits();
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
		User().RevealVersion = User().FocusVersion;
		User().RevealBudget = 2 * std::ranges::count_if(Path, [](const auto& Node) {
			return Node.Widget->IsVerticalScrollOwner();
		});
		if (User().RevealBudget) RevealFocus(Path);
	}

	auto FMonaWidgetRoot::RevealFocus(const FWidgetPath& Path) -> void
	{
		if (Path.empty() || User().RevealVersion != User().FocusVersion || !User().RevealBudget)
		{
			User().RevealBudget = 0;
			return;
		}
		if (Invalidation.NeedsLayout()) return;
		--User().RevealBudget;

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
		User().RevealBudget = 0;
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
			else
			{
				auto& Request = std::get<FFocusRequest>(Edit);
				FInputScope Scope(*this, Request.Id);
				if (auto Target = Request.Target.Pin()) SetFocus(Target);
			}
		}
		bFlushing = false;
	}

	auto FMonaWidgetRoot::LoseOwnership(const MWidget* Subtree) -> void
	{
		if (!Subtree) ++HostVersion;
		Menus.OwnerRemoved(*this, Subtree);
		// Focus can exist before a user's first pointer sample.
		for (const auto& [Index, State] : Users)
			if (State.Focus.Leaf()) Pointers.try_emplace(FMonaInputId{Index});
		Pointers.try_emplace(FMonaInputId{});
		for (auto& [Id, State] : Pointers)
		{
			FInputScope Scope(*this, Id);
			LoseCurrentOwnership(Subtree);
		}
	}

	auto FMonaWidgetRoot::ReleaseInvisibleCaptures(const MWidget& Widget) -> void
	{
		for (const auto& [Id, State] : Pointers)
			if (Widget.GetVisibility() == EMonaVisibility::HitTestInvisible
				? State.Capture.Contains(&Widget) : Widget.GetVisibility() == EMonaVisibility::SelfHitTestInvisible && State.Capture.Leaf().get() == &Widget)
				ReleasePointer(Id);
	}

	auto FMonaWidgetRoot::LoseCurrentOwnership(const MWidget* Subtree) -> void
	{
		auto Take = [Subtree](std::weak_ptr<MWidget>& Owner) -> std::shared_ptr<MWidget> {
			auto Target = Owner.lock();
			if (Subtree && !Subtree->ContainsWidget(Target)) return {};
			Owner.reset();
			return Target;
		};
		Take(Requester);
		if (ActiveId == FMonaInputId{} && (!Subtree || Take(DesktopUser().ToolTipTarget))) ClearToolTipTarget();
		Take(Pointer().Click.Target);
		Take(Pointer().ContextPress.Target);
		auto Captor = Pointer().Capture.Take(Subtree);
		auto Focused = ActiveId.Device == 0 && ActiveId.Pointer == 0 ? User().Focus.Take(Subtree) : nullptr;
		if (Focused)
		{
			Session.Users[ActiveId.User].FocusOwner = nullptr;
			++User().FocusVersion;
			User().FocusCause = EMonaFocusCause::Cancel;
			Invalidation.RequestFullPaint();
		}
		bDispatch = true;
		if (Captor)
		{
			SetCapturePath({});
			Pointer().DragOrigin.reset();
		}
		if (IsDragDropping() && Session.Event.Pointer.Id == ActiveId)
		{
			if (!Subtree) FinishDrag(true);
			else if (DragTarget.Contains(Subtree)) ChangeDragTarget(BuildPath(Subtree->GetParent(), EPathPurpose::Hit));
		}
		if (!Subtree) ChangeHover({});
		else if (Pointer().Hover.Contains(Subtree)) ChangeHover(BuildPath(Subtree->GetParent(), EPathPurpose::Hit));
		if (Captor) CaptureChanged(Captor);
		if (Captor) Captor->OnInput({.Type = EMonaInput::CaptureLost, .Geometry = Captor->GetArrangedGeometry(), .Id = ActiveId});
		if (!Subtree)
			for (auto Widget = Focused; Widget; Widget = Widget->GetParent())
				Widget->OnFocusChanging(Focused, {});
		if (Focused) Focused->OnInput({.Type = EMonaInput::FocusLost, .FocusCause = EMonaFocusCause::Cancel,
			.Geometry = Focused->GetArrangedGeometry(), .Id = ActiveId});
		for (auto& Edit : Pending)
			if (auto* Request = std::get_if<FFocusRequest>(&Edit)) Take(Request->Target.Weak);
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
		Pointer().PointerPixels.reset();
		if (GetMenuCount())
		{
			Menus.CancelPending();
			Menus.LastScreenX.reset();
		}
		ClearToolTipTarget();
		Pointer().PressedButtons = 0;
		Pointer().Click = {};
		Pointer().ContextPress = {};
		bDispatch = true;
		ChangeHover({});
		if (IsDragDropping() && ActiveId == Session.Event.Pointer.Id) ChangeDragTarget({});
		bDispatch = false;
		FlushEdits();
	}

	auto FMonaWidgetRoot::CaptureChanged(const std::shared_ptr<MWidget>& Previous) -> void
	{
		bRefreshHover = true;
		if (Previous && Previous->Root == this) Previous->Invalidate(EMonaInvalidateWidgetReason::PaintSelf);
		if (auto Current = GetCapture()) Current->Invalidate(EMonaInvalidateWidgetReason::PaintSelf);
	}

	auto FMonaWidgetRoot::LoseCapture() -> void
	{
		if (bTraversing) return;
		if (bDispatch)
		{
			Pending.emplace_back([this, Id = ActiveId] { ReleasePointer(Id); });
			return;
		}
		Pointer().Click = {};
		Pointer().ContextPress = {};
		ClearToolTipTarget();
		Pointer().PressedButtons = 0;
		if (IsDragDropping() && ActiveId == Session.Event.Pointer.Id) return CancelDragDrop();
		Pointer().DragOrigin.reset();
		auto Captor = GetCapture();
		SetCapturePath({});
		if (!Captor) return;
		CaptureChanged(Captor);
		bDispatch = true;
		Captor->OnInput({.Type = EMonaInput::CaptureLost, .Geometry = Captor->GetArrangedGeometry(), .Id = ActiveId});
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
		for (auto& [Id, State] : Pointers)
		{
			State.PointerPixels.reset();
			State.PressedButtons = 0;
		}
		LoseOwnership(nullptr);
		FlushEdits();
	}

	auto MWidget::RequestFocus() -> void
	{
		if (!Root || !CanChange()) return;
		if (Root->bDispatch) Root->Pending.emplace_back(FMonaWidgetRoot::FFocusRequest{Root->ActiveId, FMonaWidgetRoot::FAttachment(*this)});
		else Root->SetFocus(shared_from_this());
	}

	auto MWidget::ReleaseFocus() -> void
	{
		if (!HasFocus() || !CanChange()) return;
		if (Root->bDispatch)
			Root->Pending.emplace_back([Self = shared_from_this(), Owner = Root, Id = Root->ActiveId] {
				FMonaWidgetRoot::FInputScope Scope(*Owner, Id);
				if (Self->Root == Owner) Self->ReleaseFocus();
			});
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
		auto NextPath = BuildPath(Next, EPathPurpose::Focus);
		if (Next && !NextPath.empty())
		{
			if (auto* Other = Session.FocusRoot(ActiveId.User); Other && Other != this)
			{
				const FAttachment Mount(*Next);
				if (!Other->SetUserFocus(ActiveId.User, {}) || Session.FocusRoot(ActiveId.User) || !Mount.Pin()) return false;
				NextPath = BuildPath(Next, EPathPurpose::Focus);
			}
		}
		if (Next && NextPath.empty()) return false;
		auto Previous = GetFocus();
		if (Previous == Next)
		{
			// Clicking a keyboard-focused control changes its focus cue without a focus transfer.
			if (Next && Cause == EMonaFocusCause::Pointer && User().FocusCause != Cause)
			{
				User().FocusCause = Cause;
				Invalidation.RequestFullPaint();
			}
			return true;
		}
		for (auto& [Id, State] : Pointers)
			if (Id.User == ActiveId.User && (State.Click.Released || State.Click.Double)) State.Click = {};
		const auto Version = ++User().FocusVersion;
		User().FocusCause = Cause;
		const auto PreviousPath = User().Focus.Pin();
		Session.Users[ActiveId.User].FocusOwner = Next ? this : nullptr;
		User().Focus.Assign(NextPath);
		const auto Common = FMonaEventRouter::CommonLength(PreviousPath, NextPath);
		for (size_t I = 0; I < PreviousPath.size() - Common; ++I)
			PreviousPath[I].Widget->OnFocusChanging(Previous, Next);
		for (const auto& Entry : NextPath) Entry.Widget->OnFocusChanging(Previous, Next);
		Invalidation.RequestFullPaint();
		if (auto Anchor = GetPopupAnchor(); Anchor && Previous)
		{
			if (auto Active = Menus.ParentOf(Next))
			{
				auto Child = std::ranges::find(Menus.Stack, Active) + 1;
				for (; Child != Menus.Stack.end(); ++Child)
					if ((*Child)->bCollapsedByParent)
					{
						(*Child)->Dismiss();
						break;
					}
			}
			else if (Previous == Anchor || Menus.ParentOf(Previous)) Menus.DismissAll();
		}
		if (Previous) Previous->OnInput({.Type = EMonaInput::FocusLost, .FocusCause = Cause, .Source = Source,
			.Geometry = Previous->GetArrangedGeometry(), .Id = ActiveId});
		if (!Next) return true;
		// Loss handlers may remove the new target before it receives focus.
		Pending.emplace_back([this, Cause, Version, Source, Id = ActiveId] {
			FInputScope Scope(*this, Id);
			if (User().FocusVersion != Version) return;
			const auto Path = FocusPath();
			bDispatch = true;
			if (Path.empty()) ChangeFocus({}, EMonaFocusCause::Cancel);
			else
			{
				if (Cause != EMonaFocusCause::Pointer) RequestRevealFocus(Path);
				Path.front().Widget->OnInput({.Type = EMonaInput::FocusReceived, .FocusCause = Cause, .Source = Source, .Geometry = Path.front().Geometry, .Id = ActiveId});
			}
			bDispatch = false;
		});
		return true;
	}
}
