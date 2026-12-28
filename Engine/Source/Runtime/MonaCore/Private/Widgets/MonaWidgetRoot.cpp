#include "Widgets/MonaWidgetRoot.h"
#include "MonaEventRouter.h"
#include "Misc/Time.h"
#include "Templates/GuardValue.h"
#include "Application/MonaUICommandList.h"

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
		PopupStart = 0;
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

	auto FMonaWidgetRoot::FWeakWidgetPath::Contains(const MWidget* Widget) const -> bool
	{
		return std::ranges::any_of(Nodes, [Widget](const auto& Node) { return Node.lock().get() == Widget; });
	}

	auto FMonaWidgetRoot::FWeakWidgetPath::Assign(const FWidgetPath& Path) -> void
	{
		Nodes.clear();
		Nodes.reserve(Path.size());
		for (const auto& Node : Path) Nodes.emplace_back(Node.Widget);
	}

	auto FMonaWidgetRoot::FWeakWidgetPath::Pin() const -> FWidgetPath
	{
		// Parent links cannot change without LoseOwnership. Never skip a missing node.
		FWidgetPath Path;
		Path.reserve(Nodes.size());
		for (const auto& Node : Nodes)
		{
			auto Widget = Node.lock();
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

	auto FMonaWidgetRoot::RefreshLayout() -> void
	{
		if (!Pending.empty()) FlushEdits();
		for (const auto& Request : DeferredInvalidations)
			if (auto Widget = Request.Widget.lock(); Widget && Widget->Root == this)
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
			ArrangeTree();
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
				Leaf = Hit(Position);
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

	auto FMonaWidgetRoot::ArrangeTree() -> void
	{
		while (Invalidation.NeedsLayout())
		{
			bTraversing = true;
			const auto Work = Invalidation.ProcessLayout();
			if (Work.bMeasure)
			{
				if (Content) Content->Measure();
				for (auto& Menu : Menus.Stack) Menu.Content->Measure();
			}
			if (!Work.bArrange)
			{
				bTraversing = false;
				FlushEdits();
				continue;
			}

			auto& Widgets = Invalidation.Widgets;
			auto& Entries = Widgets.Proxies;

			Widgets.BeginArrangement(Work.bPreservePaint);
			if (Content) Widgets.Arrange(*Content, {Surface});
			PopupStart = Entries.size();
			for (auto& Menu : Menus.Stack)
			{
				Menu.Start = Entries.size();
				auto Owner = Menu.Anchor.lock();
				if (!Owner || !Owner->GetArrangedGeometry().IsArranged()) continue;
				const auto Type = &Menu == &Menus.Stack.front() ? EMonaPopupType::Menu : EMonaPopupType::SubMenu;
				const auto Bounds = CalculatePopupWindowPosition(Owner->GetArrangedClip(), Menu.Content->Desired,
					PopupWorkArea.value_or(Surface.Clip), Type);
				Widgets.Arrange(*Menu.Content, {{Bounds, Bounds, Surface.PixelScale}});
			}
			Widgets.EndArrangement();
			HitGrid.Rebuild(Surface.GetLocalSize(), std::span(Entries).first(PopupStart));
			bRefreshHover = true;
			bTraversing = false;
			if (auto Captor = GetCapture(); Captor && !Captor->IsCaptureGeometryValid()) LoseCapture();

			bFlushing = true;
			// Updating one parent can detach other dynamic parents.
			const auto Parents = DynamicParents;
			for (const auto& Parent : Parents)
				if (Parent->Root == this) Parent->UpdateChildrenAfterLayout();
			bFlushing = false;
			FlushEdits();
			if (RevealBudget) RevealFocus(FocusPath());
			// A reflow can temporarily clip the anchor while its scroll owner catches up.
			if (!Invalidation.NeedsLayout())
				for (size_t I = 0; I < GetMenuCount(); ++I)
					if (!Menus.Stack[I].Content->GetArrangedGeometry().IsArranged())
					{
						Menus.DismissFrom(*this, I);
						break;
					}
		}
	}

	auto FMonaWidgetRoot::TickWidgets() -> void
	{
		if (bTicking || bDispatch || bTraversing || TickableWidgets.empty()) return;
		const TGuardValue Ticking(bTicking, true);
		const double Now = FTime::Seconds();
		const float Delta = static_cast<float>(Now - LastTick.value_or(Now));
		LastTick = Now;
		// Callbacks may remove siblings or mount new widgets. New entries wait for the next frame.
		const auto Widgets = TickableWidgets;
		for (const auto& Widget : Widgets)
		{
			if (Widget->Root == this && !Widget->IsEffectivelyCollapsed())
				Widget->Tick(Widget->GetArrangedGeometry(), Now, Delta);
		}
	}

	auto FMonaWidgetRoot::Update() -> std::shared_ptr<const FMonaWindowElementList>
	{
		float DeltaSeconds = 0;
		if (IsDragDropping())
			DeltaSeconds = std::chrono::duration<float>(std::chrono::steady_clock::now() - LastDragUpdate).count();
		return Update(DeltaSeconds);
	}

	auto FMonaWidgetRoot::EditAttributeWidgets() -> FAttributeWidgets&
	{
		// Copy only when a binding changes membership during evaluation.
		if (AttributeWidgets.use_count() > 1) AttributeWidgets = std::make_shared<FAttributeWidgets>(*AttributeWidgets);
		return *AttributeWidgets;
	}

	auto FMonaWidgetRoot::Update(float DeltaSeconds, std::optional<double> TimeSeconds) -> std::shared_ptr<const FMonaWindowElementList>
	{
		const auto& Snapshot = CachedElements.Snapshot;
		if (bTraversing || bDispatch || bUpdatingWidgets) return Snapshot;
		if (!RefreshRequests.empty())
		{
			const TGuardValue Updating(bUpdatingWidgets, true);
			for (auto& Weak : std::exchange(RefreshRequests, {}))
				if (auto Widget = Weak.lock(); Widget && Widget->Root == this) Widget->OnWidgetUpdate();
		}
		// Resolve visibility before evaluating content or reusing the paint snapshot.
		// Hold a stable list because change handlers can replace entire subtrees.
		if (!AttributeWidgets->empty())
		{
			const TGuardValue Updating(bUpdatingWidgets, true);
			const auto Widgets = AttributeWidgets;
			for (const auto& Widget : *Widgets)
			{
				if (Widget->Root != this) continue;
				const auto Parent = Widget->GetParent();
				if (!Parent || !Parent->IsEffectivelyCollapsed()) Widget->UpdateAttributes();
			}
		}
		LastPaint = {};
		if (!Menus.PendingRow.expired()) Menus.UpdatePending(*this, TimeSeconds ? *TimeSeconds : FTime::Seconds());
		if (Pending.empty() && DeferredInvalidations.empty() && Invalidation.Widgets.Volatile.empty()
			&& !bDragPaintDirty && !Invalidation.NeedsPaint()
			&& !bRefreshHover && Style == RequestedStyle() && !IsDragDropping()) return Snapshot;
		RefreshLayout();
		if (IsDragDropping()) UpdateDrag(DeltaSeconds);
		if (!Invalidation.Widgets.Volatile.empty())
		{
			bTraversing = true;
			Invalidation.UpdateVolatilePaint(TimeSeconds ? *TimeSeconds : FTime::Seconds());
			bTraversing = false;
			FlushEdits();
			if (Invalidation.NeedsLayout()) RefreshLayout();
		}
		if (!std::exchange(bDragPaintDirty, false) && !Invalidation.NeedsPaint()) return Snapshot;
		bTraversing = true;
		auto Output = std::make_shared<FMonaWindowElementList>();
		if (Snapshot) Output->reserve(Snapshot->size());

		// Revisions identify a publication across roots without retaining widgets or snapshots.
		static std::atomic<uint64> NextRevision{1};
		const auto Revision = NextRevision.fetch_add(1, std::memory_order_relaxed);
		const bool Retain = !GetMenuCount();
		auto& Entries = Invalidation.Widgets.Proxies;
		const bool Full = Invalidation.ConsumeFullPaint() || !Retain || !CachedElements.bRetained;
		LastPaint = {Entries.size(), 0, Full};
		FMonaCachedElementData Next;
		Next.bRetained = Retain;
		if (Retain) Next.Lists.reserve(Full ? PopupStart : CachedElements.Lists.size());

		// Build each phase independently, then pack it into the new snapshot. Only
		// offsets survive publication, so clean lists never pin an older window.
		FMonaWindowElementList Scratch;
		size_t CopyFrom = 0, CopyCount = 0;
		auto FlushCopy = [&] {
			if (!CopyCount) return;
			const auto Begin = Snapshot->begin() + CopyFrom;
			Output->insert(Output->end(), Begin, Begin + CopyCount);
			CopyCount = 0;
		};
		auto PaintPhase = [&](FMonaWidgetProxy& Entry, FMonaWindowElementList& Out, bool Repaint, bool After) {
			auto& Index = After ? Entry.After : Entry.Before;
			if (!Repaint)
			{
				if (Index == SIZE_MAX) return;
				const auto& Previous = CachedElements.Lists[Index];
				if (CopyFrom + CopyCount != Previous.First) FlushCopy();
				if (!CopyCount) CopyFrom = Previous.First;
				Index = Next.Lists.size();
				Next.Lists.push_back({Previous.Handle, Out.size() + CopyCount, Previous.Count});
				CopyCount += Previous.Count;
				return;
			}
			Index = SIZE_MAX;
			auto Widget = Entry.Widget.lock();
			if (!Widget) return;
			Scratch.clear();
			const auto& Geometry = Entry.Geometry;
			if (After) Widget->OnPaintAfterChildren(Scratch, Geometry.Bounds, Geometry.PaintClip);
			else
			{
				++LastPaint.Painted;
				Widget->OnPaint(Scratch, Geometry.Bounds, Geometry.PaintClip);
			}
			if (Scratch.empty()) return;
			FlushCopy();
			const auto First = Out.size();
			Out.insert(Out.end(), std::make_move_iterator(Scratch.begin()), std::make_move_iterator(Scratch.end()));
			if (Retain)
			{
				Index = Next.Lists.size();
				Next.Lists.push_back({{Index, Revision}, First, Scratch.size()});
			}
		};

		// A dirty ancestor affects inherited state. A dirty child leaves both
		// phases of a clean parent intact, even if its output changes length.
		auto PaintTree = [&](auto&& Self, size_t I, size_t End, FMonaWindowElementList& Out, bool Inherited) -> void {
			while (I < End)
			{
				auto& Entry = Entries[I];
				const auto Work = std::exchange(Entry.Work, EMonaWidgetUpdateFlags::None);
				const bool Repaint = Inherited || Work != EMonaWidgetUpdateFlags::None;
				PaintPhase(Entry, Out, Repaint, false);
				if (I + 1 < Entry.SubtreeEnd)
					Self(Self, I + 1, Entry.SubtreeEnd, Out, Inherited || Work == EMonaWidgetUpdateFlags::Paint);
				PaintPhase(Entry, Out, Repaint, true);
				I = Entry.SubtreeEnd;
			}
		};
		PaintTree(PaintTree, 0, PopupStart, *Output, Full);
		FlushCopy();
		for (size_t I = 0; I < GetMenuCount(); ++I)
		{
			auto& Menu = Menus.Stack[I];
			const auto End = I + 1 < GetMenuCount() ? Menus.Stack[I + 1].Start : Entries.size();
			Menu.Layer = {};
			if (!PopupWorkArea)
			{
				PaintTree(PaintTree, Menu.Start, End, *Output, true);
				continue;
			}
			auto Layer = std::make_shared<FMonaWindowElementList>();
			PaintTree(PaintTree, Menu.Start, End, *Layer, true);
			const auto Bounds = Menu.Content->GetArrangedClip();
			for (auto& Element : *Layer)
			{
				Element.Bounds.Min -= Bounds.Min;
				Element.Bounds.Max -= Bounds.Min;
				Element.Clip.Min -= Bounds.Min;
				Element.Clip.Max -= Bounds.Min;
			}
			Menu.Layer = {Bounds, std::move(Layer), Menu.Id};
		}
		const auto FeedbackStart = Output->size();
		if (auto Handler = DragHandler.lock())
		{
			const auto Geometry = Handler->GetArrangedGeometry();
			Handler->OnPaintDragOver(*Output, Geometry.Bounds, Geometry.Clip);
		}
		if (IsDragDropping() && PointerPixels)
			Session.Event.Operation->OnPaint(*Output, Session.Event.Pointer.Position, Surface.Clip);
		if (Retain && Output->size() != FeedbackStart)
			Next.Lists.push_back({{Next.Lists.size(), Revision}, FeedbackStart, Output->size() - FeedbackStart});
		Next.Snapshot = std::move(Output);
		CachedElements = std::move(Next);
		bTraversing = false;
		FlushEdits();
		return Snapshot;
	}

	namespace
	{
		// Keep very large surfaces and deeply overlapping layouts bounded.
		auto GridCoordinate(float Position) -> size_t
		{
			return static_cast<size_t>(std::clamp(Position / 128.f, 0.f, 31.f));
		}
	}

	auto FMonaWidgetRoot::FHitTestGrid::Cell(FVector2f Position) const -> size_t
	{
		return GridCoordinate(Position.y) * Columns + GridCoordinate(Position.x);
	}

	auto FMonaWidgetRoot::FHitTestGrid::Rebuild(FVector2f Extent, std::span<const FMonaWidgetProxy> Layout) -> void
	{
		if (Layout.size() < 32)
		{
			Cells.clear();
			return;
		}
		Columns = GridCoordinate(Extent.x) + 1;
		Cells.resize(Columns * (GridCoordinate(Extent.y) + 1));
		for (auto& Bucket : Cells) Bucket.clear();
		size_t Budget = Cells.size() * 4 + Layout.size() * 8;
		for (size_t I = 0; I < Layout.size(); ++I)
		{
			const auto& Clip = Layout[I].Geometry.Clip;
			const auto MinX = GridCoordinate(Clip.Min.x), MaxX = GridCoordinate(Clip.Max.x);
			const auto MinY = GridCoordinate(Clip.Min.y), MaxY = GridCoordinate(Clip.Max.y);
			const auto Cost = (MaxX - MinX + 1) * (MaxY - MinY + 1);
			if (Cost > Budget)
			{
				Cells.clear();
				return;
			}
			Budget -= Cost;
			for (size_t Y = MinY; Y <= MaxY; ++Y)
				for (size_t X = MinX; X <= MaxX; ++X)
					Cells[Y * Columns + X].push_back(I);
		}
	}

	auto FMonaWidgetRoot::Hit(FVector2f Position) const -> std::shared_ptr<MWidget>
	{
		const auto& Entries = Invalidation.Widgets.Proxies;
		// Popup entries may have negative coordinates and never index the owner grid.
		for (size_t I = Entries.size(); I > PopupStart; --I)
			if (Entries[I - 1].Geometry.Clip.Contains(Position))
				if (auto Widget = Entries[I - 1].Widget.lock(); Widget && Widget->IsSelfHitTestVisible()) return Widget;
		if (!Surface.Clip.Contains(Position)) return {};
		if (!HitGrid.Cells.empty())
		{
			const auto& Bucket = HitGrid.Cells[HitGrid.Cell(Position)];
			for (auto It = Bucket.rbegin(); It != Bucket.rend(); ++It)
				if (Entries[*It].Geometry.Clip.Contains(Position))
					if (auto Widget = Entries[*It].Widget.lock(); Widget && Widget->IsSelfHitTestVisible()) return Widget;
		}
		else
		{
			for (auto It = std::make_reverse_iterator(Entries.begin() + PopupStart); It != Entries.rend(); ++It)
				if (It->Geometry.Clip.Contains(Position))
					if (auto Widget = It->Widget.lock(); Widget && Widget->IsSelfHitTestVisible()) return Widget;
		}
		return {};
	}

	auto FMonaWidgetRoot::GetBubblePath(FVector2f Pixels) -> std::vector<FMonaArrangedWidget>
	{
		return BuildPath(Pick(Pixels), EPathPurpose::Hit);
	}

	auto FMonaWidgetRoot::Pick(FVector2f Pixels) -> std::shared_ptr<MWidget>
	{
		if (bTraversing || bDispatch) return {};
		RefreshLayout();
		return Hit(Surface.PixelsToSurface(Pixels));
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

	auto FMonaWidgetRoot::Dispatch(FMonaInput Event, std::optional<double> TimeSeconds) -> bool
	{
		if (bTraversing || bDispatch || Event.Type == EMonaInput::DragDetected || Event.Type == EMonaInput::CaptureLost || Event.Type == EMonaInput::FocusLost
			|| Event.Type == EMonaInput::FocusReceived || Event.Type == EMonaInput::PointerLeave)
			return false;
		if (Event.Type == EMonaInput::Character && (Event.Codepoint > 0x10ffff
			|| (Event.Codepoint >= 0xd800 && Event.Codepoint <= 0xdfff))) return false;
		if (Event.Type == EMonaInput::Action && Event.Action == EMonaAction::None) return false;
		ToolTipInput(Event);
		const bool bFocusRoute = Event.Type == EMonaInput::KeyDown || Event.Type == EMonaInput::KeyUp
			|| Event.Type == EMonaInput::Character || Event.Type == EMonaInput::Action;
		if (!bFocusRoute && (Event.bPointerOccluded || PointerPixels != Event.Position))
		{
			if (Event.bPointerOccluded) PointerPixels.reset();
			else PointerPixels = Event.Position;
			bRefreshHover = true;
		}
		const bool WasDragging = IsDragDropping();
		const bool Down = Event.Type == EMonaInput::Down;
		const bool Up = Event.Type == EMonaInput::Up;
		const auto Position = Event.DesktopPosition.value_or(FVector2d(Event.Position));
		if (GetMenuCount())
		{
			if (Event.Type != EMonaInput::Move || Event.bPointerOccluded || WasDragging) Menus.PendingRow.reset();
			else
			{
				Menus.DeltaX = Position.x - Menus.LastScreenX.value_or(Position.x);
				Menus.LastScreenX = Position.x;
				Menus.MoveTime = TimeSeconds ? *TimeSeconds : FTime::Seconds();
			}
		}
		Event.bDoubleClick = false;
		if (WasDragging || Event.bPointerOccluded || Event.Mods != EKeyModFlags::None
			|| (!Down && !Up && Event.Type != EMonaInput::Move)) Click = {};
		Event.Position = Surface.PixelsToSurface(Event.Position);
		Event.Geometry = Surface;
		if (WasDragging && !bFocusRoute) Session.Event.Pointer = Event;
		const auto BeforeLayout = FocusVersion;
		RefreshLayout();
		if (WasDragging)
		{
			if (IsDragDropping()) RouteDrag(Event);
			return true;
		}
		if (Event.Type == EMonaInput::Move && DragOrigin && DetectDrag(Event)) return true;
		// Recycling may leave no focus. Tab can enter the new visible rows,
		// but a redirect during layout already chose a destination.
		if (bFocusRoute && BeforeLayout != FocusVersion && GetFocus()) return false;
		const auto SourceVersion = FocusVersion;
		const auto OldCapture = GetCapture();
		auto Path = bFocusRoute ? FocusPath() : (OldCapture ? Capture : Hover).Pin();
		if (bFocusRoute && Path.empty() && GetFocus())
		{
			bDispatch = true;
			ChangeFocus({}, EMonaFocusCause::Cancel);
			bDispatch = false;
			FlushEdits();
			return false;
		}
		if (auto Owner = Menus.Host(); Owner && Event.Type == EMonaInput::Down && !std::ranges::contains(Path, Owner, &FMonaArrangedWidget::Widget)
			&& std::ranges::none_of(Path, [&](const auto& Entry) { return Menus.IsPeer(Entry.Widget); })
			&& std::ranges::none_of(Menus.Stack, [&](const auto& Menu) { return Menu.Content->GetArrangedClip().Contains(Event.Position); }))
		{
			Click = {};
			Menus.DismissAll(*this);
			FlushEdits();
			return true;
		}

		// Snapshot the initiating scope before a focused control can redirect activation.
		std::shared_ptr<const FMonaUICommandList> Commands;
		if (Event.Type == EMonaInput::KeyDown && !OldCapture && !GetMenuCount())
		{
			for (const auto& Entry : Path)
				if ((Commands = Entry.Widget->GetCommandList())) break;
			if (Path.empty() && Content) Commands = Content->GetCommandList();
		}
		const auto Current = Commands ? Commands->CaptureTarget() : FMonaUICommandList::FGuard{};
		bDispatch = true;
		FMonaReply Reply;
		// Qualify the second press, but only its original recipient may observe the pair.
		// Capture still owns a normal release. A detected drag revokes the candidate.
		const auto Previous = Down || Up ? Click.Target.lock() : nullptr;
		const bool Eligible = !Event.bPointerOccluded && Event.Mods == EKeyModFlags::None;
		if (Down)
		{
			const auto Now = TimeSeconds ? *TimeSeconds : FTime::Seconds();
			const auto Delta = Position - Click.Position;
			const bool Pair = Eligible && !OldCapture && Previous && Click.Released
				&& Now >= Click.Time && Now - Click.Time <= DoubleClickInterval
				&& std::abs(Delta.x) <= DoubleClickHalfExtent.x && std::abs(Delta.y) <= DoubleClickHalfExtent.y;
			Click = {.Position = Position, .Time = Now, .Double = Pair};
		}
		auto Target = FMonaEventRouter::Bubble(Path, Event, [&](MWidget& Node, FMonaInput Routed) {
			Routed.bDoubleClick = Click.Double && Previous.get() == &Node && Node.IsHovered();
			Reply = Node.OnInput(Routed);
			return Reply.bHandled;
		});
		Path.clear();
		if (Down)
		{
			if (Eligible && !OldCapture) Click.Target = Target;
			Click.Double = Click.Double && Target == Previous;
		}
		else if (Up)
		{
			if (!Click.Double && !Click.Released && Target && Target == Previous && Target->IsHovered()) Click.Released = true;
			else Click = {};
		}

		const bool Detect = Reply.bHandled && Reply.bDetectDrag && Event.Type == EMonaInput::Down;
		if (Detect) Reply.bCapture = true;
		if (Event.Type == EMonaInput::Up || (Reply.bHandled && Reply.bRelease))
		{
			Capture.Assign({});
			DragOrigin.reset();
		}
		// Commit queued tree edits first. A removed requester must not displace live focus.
		if (!Pending.empty())
		{
			const bool bNewCapture = Reply.bCapture && Target != GetCapture();
			Requester = Target;
			bDispatch = false;
			FlushEdits();
			bDispatch = true;
			if (Target && Requester.expired())
			{
				if (bNewCapture) Target->OnInput({.Type = EMonaInput::CaptureLost, .Geometry = Target->GetArrangedGeometry()});
				Target.reset();
			}
			Requester.reset();
		}
		if (Target && Reply.bFocus)
			ChangeFocus(Target, bFocusRoute ? EMonaFocusCause::Direct : EMonaFocusCause::Pointer, Event.Source);
		else if (!Reply.bHandled && Event.Type == EMonaInput::Down && !GetCapture())
			ChangeFocus({}, EMonaFocusCause::Pointer, Event.Source);
		if (Target && Reply.bCapture && Event.Type != EMonaInput::Up && Target != GetCapture())
		{
			auto Previous = GetCapture();
			DragOrigin.reset();
			Capture.Assign(BuildPath(Target, EPathPurpose::Capture));
			if (Previous) Previous->OnInput({.Type = EMonaInput::CaptureLost, .Geometry = Previous->GetArrangedGeometry()});
		}
		if (Detect && Target && Target == GetCapture()) DragOrigin = Event.Position;
		bDispatch = false;
		FlushEdits();
		if (OldCapture != GetCapture()) CaptureChanged(OldCapture);
		// A handled edit, a redirected focus or a captured gesture owns this key.
		if ((Event.Type == EMonaInput::KeyDown || Event.Type == EMonaInput::Action)
			&& !OldCapture && SourceVersion == FocusVersion)
		{
			const auto Direction = Reply.bHandled ? Reply.Navigation : Event.GetNavigation();
			if (Direction != EMonaNavigation::None) return Navigate(Direction, Event.Source) || Reply.bHandled;
			if (!Reply.bHandled && Commands && !GetCapture() && !GetMenuCount())
				return Commands->DispatchChord({Event.Key, Event.Mods}, Event.bRepeat, [this, SourceVersion, &Current] {
					return FocusVersion == SourceVersion && !GetCapture() && !GetMenuCount() && !IsDragDropping()
						&& (!Current || Current());
				}) != EMonaCommandResult::Absent;
		}
		return Reply.bHandled;
	}
}
