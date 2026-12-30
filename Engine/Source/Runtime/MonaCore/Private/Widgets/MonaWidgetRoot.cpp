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
		if (ToolTip == Value) return;
		ToolTip = std::move(Value);
		if (Root && Root->DesktopUser().TipOwner == Root) Root->QueueSyntheticMoves();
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
		for (auto& [Index, State] : Session.Users)
			for (auto& [Id, PointerState] : State.Pointers) PointerState.Samples.erase(this);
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

	auto FMonaWidgetRoot::SetPopupWorkArea(std::optional<FMonaRect> Area) -> void
	{
		if (PopupWorkArea == Area) return;
		PopupWorkArea = Area;
		if (Menus.Owner == this) Menus.ResolvePresentation();
	}

	auto FMonaWidgetRoot::SetContent(std::shared_ptr<MWidget> Widget) -> bool
	{
		if (Widget == Content) return true;
		if (Widget && (Widget->Root || Widget->GetParent())) return false;
		if (DefersEdits())
		{
			Pending.emplace_back([this, Widget, Mount = Widget ? Widget->MountGeneration : 0] {
				if (!Widget || Widget->MountGeneration == Mount) SetContent(Widget);
			});
			return true;
		}
		{
			const auto Changing = Notify();
			++HostVersion;
			// Reserve the incoming subtree before notifying callbacks on the outgoing tree.
			if (Widget) Widget->SetRoot(this);
			LoseOwnership(nullptr);
			Invalidation.Widgets.Proxies.clear();
			Arrangement.HitGrid.Cells.clear();
			Arrangement.PublishedCount = Arrangement.PopupStart = 0;
			if (Content) Content->SetRoot(nullptr);
			Content = std::move(Widget);
			RequestFullRebuild();
		}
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
			ForEachPointer([](FMonaInputId, auto& State) { State.Click = {}; });
			ClearToolTipTarget();
			Invalidation.Invalidate(Surface.PixelScale != PixelScale
				? EMonaInvalidateWidgetReason::Scale : EMonaInvalidateWidgetReason::Arrange);
			const FMonaRect Bounds{{}, LogicalExtent};
			Surface = {Bounds, Bounds, PixelScale};
		}
		return true;
	}

	auto FMonaWidgetRoot::RefreshLayout(bool ServiceReflow) -> void
	{
		if (DefersEdits() || bFlushing) return;
		for (const auto& Request : DeferredInvalidations)
			if (auto Widget = Request.Widget.Pin())
				Invalidation.Invalidate(Request.Reason, Widget.get());
		DeferredInvalidations.clear();
		if (Style != RequestedStyle())
		{
			Style = RequestedStyle();
			std::vector<FMonaWidgetAttachment> Trees;
			if (Content) Trees.emplace_back(*Content);
			for (auto& Menu : MenuEntries()) if (!Menu->bHosted) Trees.emplace_back(*Menu->Content);
			for (const auto& Entry : Trees)
				if (auto Tree = Entry.Pin()) Tree->RefreshStyle();
		}
		if (Invalidation.NeedsLayout() || !Arrangement.Reveals.empty() || (ServiceReflow && Arrangement.bPendingReflow)) Arrangement.Arrange(*this);
		FlushLosses();
	}

	auto FMonaWidgetRoot::QueueSyntheticMoves() -> void
	{
		ForEachPointer([](FMonaInputId, auto& State) {
			if (State.PointerPixels) State.bSyntheticMove = true;
		});
	}

	auto FMonaWidgetRoot::HasSyntheticMoves() const -> bool
	{
		bool PendingMove = false;
		ForEachPointer([&](FMonaInputId, const auto& State) { PendingMove |= State.bSyntheticMove; });
		return PendingMove;
	}

	auto FMonaWidgetRoot::RefreshPointer() -> void
	{
		Pointer().bSyntheticMove = false;
		const bool Dragging = IsDragDropping() && Session.Drag->Event.Pointer.Id == ActiveId;
		// A covered captor still receives motion, but must withdraw the previous drop path.
		std::shared_ptr<MWidget> Leaf;
		if (Pointer().PointerPixels)
		{
			const auto Position = Surface.PixelsToSurface(*Pointer().PointerPixels);
			if (Dragging)
			{
				Session.Drag->Event.Pointer.Position = Position;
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
			const auto Shared = FMonaEventRouter::CommonLength(Target, Device().Capture.Pin());
			Target.erase(Target.begin(), Target.end() - Shared);
		}
		{
			const auto ScopeGuard = Notify();
			if (Dragging) ChangeDragTarget(Target);
			else ChangeHover(Target);
		}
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
		if (!HasFocusWithin()) return;
		const auto Path = Root->FocusPath();
		const auto Id = Root->ActiveId.User;
		auto& Queue = Root->Arrangement.Reveals;
		Queue.erase(Id);
		for (const auto& Entry : Path)
			if (Entry.Widget->IsVerticalScrollOwner())
				Queue[Id].emplace_back(*Entry.Widget, *Path.front().Widget, Root->User().FocusVersion);
	}

	auto MWidget::ScrollDescendantIntoView(const std::shared_ptr<MWidget>& Target) -> float
	{
		auto Bounds = GetArrangedGeometry().Bounds;
		{
			const auto Traversing = Root->Traverse();
			std::vector<std::shared_ptr<MWidget>> Branch;
			for (auto Node = Target; Node.get() != this; Node = Node->GetParent())
			{
				if (!Node) return 0;
				Branch.push_back(Node);
			}
			auto* Parent = this;
			for (auto& Child : Branch | std::views::reverse)
			{
				std::optional<FMonaRect> ChildBounds;
				Parent->OnArrangeChildren(Bounds, {[&](MWidget&, FMonaRect Rect) { ChildBounds = Rect; }, Child.get()});
				if (!ChildBounds) return 0;
				Bounds = *ChildBounds;
				if (Child->IsVerticalScrollOwner() && !Child->GetArrangedGeometry().IsArranged()) break;
				Parent = Child.get();
			}
		}
		return RevealRect(Bounds);
	}

	auto FMonaWidgetRoot::GetBubblePath(FVector2f Pixels) -> std::vector<FMonaArrangedWidget>
	{
		auto Path = BuildPath(Pick(Pixels), EPathPurpose::Hit);
		if (bTraversing && (Invalidation.Widgets.Published().data() != Invalidation.Widgets.Proxies.data()
			|| Arrangement.PublishedCount != Invalidation.Widgets.Proxies.size()))
		{
			const auto Entries = Invalidation.Widgets.Published().first(Arrangement.PublishedCount);
			for (auto& Node : Path)
			{
				auto It = std::ranges::find_if(Entries, [&](const auto& Entry) { return Entry.Widget.lock() == Node.Widget; });
				Node.Geometry = It == Entries.end() ? FMonaGeometry{} : It->Geometry;
			}
		}
		return Path;
	}

	auto FMonaWidgetRoot::Pick(FVector2f Pixels) -> std::shared_ptr<MWidget>
	{
		if (!InputDepth && !DefersEdits() && !bFlushing)
		{
			RefreshLayout();
			if (Invalidation.NeedsLayout()) return {};
		}
		return Arrangement.Hit(*this, Arrangement.PublishedSurface.PixelsToSurface(Pixels));
	}

	auto FMonaWidgetRoot::FlushEdits() -> void
	{
		if (bFlushing || DefersEdits()) return;
		const TGuardValue Committing(bFlushing, true);
		FlushLosses();
		// Keep the unprocessed entries visible to ownership cancellation. New edits wait for another boundary.
		for (auto Remaining = Pending.size(); Remaining > 0; --Remaining)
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
		FlushLosses();
	}

	auto FMonaWidgetRoot::LoseOwnership(const MWidget* Subtree) -> void
	{
		Menus.OwnerRemoved(*this, Subtree);
		const auto Notifying = Notify();
		auto Take = [Subtree](std::weak_ptr<MWidget>& Owner) {
			if (Subtree && !Subtree->ContainsWidget(Owner.lock())) return false;
			Owner.reset();
			return true;
		};
		if (DesktopUser().TipOwner == this && Take(DesktopUser().ToolTipTarget)) ClearToolTipTarget();
		ForEachPointer([&](FMonaInputId Id, auto& State) {
			FInputScope Scope(*this, Id);
			Take(State.Click.Target);
			Take(State.ContextPress.Target);
			if (IsDragDropping() && Session.Drag->Event.Pointer.Id == Id)
			{
				if (!Subtree) FinishDrag(true);
				else if (Session.Drag->Path.Contains(Subtree)) ChangeDragTarget(BuildPath(Subtree->GetParent(), EPathPurpose::Hit));
			}
			if (!Subtree) ChangeHover({});
			else if (State.Hover.Contains(Subtree)) ChangeHover(BuildPath(Subtree->GetParent(), EPathPurpose::Hit));
			if (GetCapture() && (!Subtree || Device().Capture.Contains(Subtree))) ReleaseCapture();
		});
		for (auto& [Index, State] : Session.Users)
		{
			if (State.FocusRoot() != this || (Subtree && !State.Focus.Contains(Subtree))) continue;
			FInputScope Scope(*this, {Index});
			State.ChangeFocus(*this, {}, EMonaFocusCause::Cancel);
		}
		for (auto& Edit : Pending)
			if (auto* Request = std::get_if<FFocusRequest>(&Edit)) Take(Request->Target.Weak);
	}

	auto FMonaWidgetRoot::ReleaseInvisibleCaptures(const MWidget& Widget) -> void
	{
		ForEachPointer([&](FMonaInputId Id, const auto&) {
			FInputScope Scope(*this, Id);
			if (Widget.GetVisibility() == EMonaVisibility::HitTestInvisible
				? Device().Capture.Contains(&Widget) : Widget.GetVisibility() == EMonaVisibility::SelfHitTestInvisible && GetCapture().get() == &Widget)
				LoseCapture();
		});
	}

	auto FMonaWidgetRoot::PointerLeave() -> void
	{
		if (DefersEdits())
		{
			PendingLosses.emplace_back([this, Id = ActiveId] {
				FInputScope Scope(*this, Id);
				PointerLeave();
			});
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
		{
			const auto ScopeGuard = Notify();
			ChangeHover({});
			if (IsDragDropping() && ActiveId == Session.Drag->Event.Pointer.Id) ChangeDragTarget({});
		}
		FlushEdits();
	}

	auto FMonaWidgetRoot::CaptureChanged(const std::shared_ptr<MWidget>& Previous) -> void
	{
		Pointer().bSyntheticMove = Pointer().PointerPixels.has_value();
		if (Previous && Previous->Root == this) Previous->Invalidate(EMonaInvalidateWidgetReason::PaintSelf);
		if (auto Current = GetCapture()) Current->Invalidate(EMonaInvalidateWidgetReason::PaintSelf);
	}

	auto FMonaWidgetRoot::LoseCapture() -> void
	{
		if (DefersEdits())
		{
			PendingLosses.emplace_back([this, Id = ActiveId, Version = Device().CaptureVersion] {
				FInputScope Scope(*this, Id);
				if (Device().CaptureVersion == Version) LoseCapture();
			});
			return;
		}
		Pointer().Click = {};
		Pointer().ContextPress = {};
		ClearToolTipTarget();
		Pointer().PressedButtons = 0;
		if (IsDragDropping() && ActiveId == Session.Drag->Event.Pointer.Id) return CancelDragDrop();
		Pointer().DragDetection.reset();
		ReleaseCapture();
		FlushEdits();
	}

	auto FMonaWidgetRoot::ReleaseCapture() -> void
	{
		auto Captor = GetCapture();
		if (!Captor) return;
		Device().SetCapture(*this, {});
		CaptureChanged(Captor);
		const auto Notifying = Notify();
		Captor->OnMouseCaptureLost({ActiveId});
	}

	auto FMonaWidgetRoot::CancelInteraction() -> void
	{
		++HostVersion;
		bCancelPending = true;
		FlushEdits();
	}

	auto FMonaWidgetRoot::FlushLosses() -> void
	{
		if (DefersEdits() || (!bCancelPending && PendingLosses.empty())) return;
		const TGuardValue Committing(bFlushing, true);
		auto Losses = std::exchange(PendingLosses, {});
		for (auto& Loss : Losses)
		{
			if (bCancelPending) break;
			Loss();
		}
		if (!bCancelPending) return;
		ForEachPointer([](FMonaInputId, auto& State) {
			State.PointerPixels.reset();
			State.PressedButtons = 0;
		});
		LoseOwnership(nullptr);
		bCancelPending = false;
	}

	auto MWidget::RequestFocus() -> void
	{
		if (!Root) return;
		if (Root->DefersEdits()) Root->Pending.emplace_back(FMonaWidgetRoot::FFocusRequest{Root->ActiveId, FMonaWidgetAttachment(*this)});
		else Root->SetFocus(shared_from_this());
	}

	auto MWidget::ReleaseFocus() -> void
	{
		if (!HasFocus()) return;
		if (Root->DefersEdits())
			Root->Pending.emplace_back([Mount = FMonaWidgetAttachment(*this), Owner = Root, Id = Root->ActiveId, Version = Root->User().FocusVersion] {
				FMonaWidgetRoot::FInputScope Scope(*Owner, Id);
				if (Owner->User().FocusVersion == Version && Mount.Pin()) Owner->SetFocus({});
			});
		else Root->SetFocus({});
	}

	auto FMonaWidgetRoot::SetFocus(const std::shared_ptr<MWidget>& Target) -> bool
	{
		if (DefersEdits()) return false;
		const bool Accepted = User().ChangeFocus(*this, Target, EMonaFocusCause::Direct);
		FlushEdits();
		return Accepted && Target == GetFocus();
	}

	auto FMonaWidgetRoot::DismissMenusOnFocusChange(const std::shared_ptr<MWidget>& Previous, const std::shared_ptr<MWidget>& Next) -> void
	{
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
	}
}
