#include "Framework/Application/MenuStack.h"
#include "Widgets/MonaWidgetRoot.h"

namespace Durin
{
	auto FMenuStack::ResolvePresentation() -> void
	{
		const auto Area = ActiveMethod == EPopupMethod::CreateNewWindow ? Owner->PopupWorkArea : std::nullopt;
		if (Area == NativeArea) return;
		NativeArea = Area;
		if (!NativeArea)
		{
			for (auto& Menu : Stack)
			{
				Menu->Layer = {};
				Menu->OwnedWindow.reset();
				Menu->ParentWindow = Owner->HostWindow;
			}
		}
		Owner->Invalidation.Invalidate(EMonaInvalidateWidgetReason::Arrange);
	}

	auto FMenuStack::GetPopupBounds(const FMenu& Menu, FMonaRect Anchor, FVector2f Desired) const -> FMonaRect
	{
		if (Menu.Summon)
		{
			Anchor.Min = FVector2f(Menu.Summon->Location - Owner->DesktopOrigin) / Owner->DesktopScale;
			Anchor.Max = Anchor.Min + FVector2f(Menu.Summon->Size) / Owner->DesktopScale;
		}
		return CalculatePopupWindowPosition(Anchor, Desired, NativeArea.value_or(Owner->Surface.Clip), Menu.Effect.SlideDirection);
	}

	auto FMenuStack::OnWindowCreated(uint64 MenuId, const std::shared_ptr<MWindow>& Window,
		const std::shared_ptr<MWindow>& Parent) -> bool
	{
		auto It = std::ranges::find(Stack, MenuId, &FMenu::Id);
		if (It == Stack.end() || (*It)->GetPopupMethod() != EPopupMethod::CreateNewWindow) return false;
		(*It)->OwnedWindow = Window;
		(*It)->ParentWindow = Parent;
		return true;
	}

	auto FMenuStack::OnWindowCreationFailed(uint64 MenuId) -> void
	{
		// A platform callback may have replaced the branch while creating its window.
		if (!std::ranges::contains(Stack, MenuId, &FMenu::Id)) return;
		ActiveMethod = EPopupMethod::UseCurrentWindow;
		ResolvePresentation();
	}

	auto FMenuStack::Dismiss(uint64 MenuId) -> bool
	{
		if (!Owner) return false;
		auto* Root = Owner;
		const auto Id = MenuId ? MenuId : Stack.front()->Id;
		auto It = std::ranges::find(Stack, Id, &FMenu::Id);
		if (It == Stack.end()) return false;
		if (Root->DefersEdits())
		{
			Root->Pending.emplace_back([this, Id] { Dismiss(Id); });
			return true;
		}
		DismissFrom(*Root, It - Stack.begin());
		Root->FlushEdits();
		return true;
	}

	auto FMenuStack::DismissOutside(FMonaWidgetRoot& Root, std::span<const FMonaArrangedWidget> Path,
		FVector2f Position) -> bool
	{
		if (!Owner) return false;
		if (Owner == &Root)
		{
			if (!Stack.front()->Summon && std::ranges::contains(Path, Host(), &FMonaArrangedWidget::Widget)) return false;
			for (const auto& Entry : Path)
				if (IsPeer(Entry.Widget)) return false;
			for (const auto& Menu : Stack)
				if (Menu->Content->GetArrangedGeometry().Contains(Position)) return false;
		}
		return Dismiss();
	}

	auto FMenuStack::OwnerRemoved(FMonaWidgetRoot& Root, const MWidget* Subtree) -> void
	{
		if (Owner != &Root) return;
		if (!Subtree)
		{
			for (auto& Menu : Stack) Menu->Restore = {};
			return DismissAll(Root);
		}
		for (size_t I = 0; I < Stack.size(); ++I)
			if (Subtree->ContainsWidget(Stack[I]->Anchor.lock())) return DismissFrom(Root, I);
	}

	auto FMenuStack::Find(const MWidget* Anchor) const -> size_t
	{
		for (size_t I = 0; I < Stack.size(); ++I)
			if (Stack[I]->Anchor.lock().get() == Anchor) return I;
		return Stack.size();
	}

	auto FMenuStack::IsPeer(const std::shared_ptr<MWidget>& Candidate) const -> bool
	{
		auto Active = Host();
		if (!Active || Active == Candidate) return false;
		auto Bar = Active->GetMenuOwner();
		return Bar && Bar == Candidate->GetMenuOwner() && Candidate->IsEffectivelyEnabled()
			&& Candidate->GetArrangedGeometry().IsArranged();
	}

	auto FMenuStack::InsertionIndex(const std::shared_ptr<MWidget>& Anchor) const -> std::optional<size_t>
	{
		if (Anchor->HasFocus() || IsPeer(Anchor)) return 0;
		for (size_t I = Stack.size(); I > 0; --I)
			if (Stack[I - 1]->Content->ContainsWidget(Anchor)) return I;
		return {};
	}

	auto FMenuStack::Push(const FWidgetPath& OwnerPath, const std::shared_ptr<MWidget>& Content, FVector2d SummonLocation,
		const FPopupTransitionEffect& Effect, bool FocusImmediately, FVector2d SummonLocationSize,
		std::optional<EPopupMethod> Method, bool CollapsedByParent, bool EnablePerPixelTransparency,
		int32 FocusUserIndex) -> std::shared_ptr<IMenu>
	{
		// The renderer already composites alpha for every native popup.
		(void)EnablePerPixelTransparency;
		auto Menu = std::make_shared<FMenu>();
		Menu->Content = Content;
		Menu->Effect = Effect;
		Menu->bCollapsedByParent = CollapsedByParent;
		Menu->Summon = FMenu::FSummon{SummonLocation, SummonLocationSize};
		return Open(OwnerPath, {}, Menu, FocusImmediately ? FindFocus(Content) : nullptr, FocusUserIndex,
			Method.value_or(EPopupMethod::CreateNewWindow));
	}

	auto FMenuStack::Push(const std::shared_ptr<IMenu>& Parent, const std::shared_ptr<MWidget>& Content, FVector2d SummonLocation,
		const FPopupTransitionEffect& Effect, bool FocusImmediately, FVector2d SummonLocationSize,
		bool CollapsedByParent, bool EnablePerPixelTransparency, int32 FocusUserIndex) -> std::shared_ptr<IMenu>
	{
		if (!Parent) return {};
		// The renderer already composites alpha for every native popup.
		(void)EnablePerPixelTransparency;
		auto Menu = std::make_shared<FMenu>();
		Menu->Content = Content;
		Menu->Effect = Effect;
		Menu->bCollapsedByParent = CollapsedByParent;
		Menu->Summon = FMenu::FSummon{SummonLocation, SummonLocationSize};
		return Open({}, Parent, Menu, FocusImmediately ? FindFocus(Content) : nullptr, FocusUserIndex);
	}

	auto FMenuStack::PushHosted(const FWidgetPath& OwnerPath, const std::shared_ptr<IMenuHost>& Host,
		const std::shared_ptr<MWidget>& Content, std::shared_ptr<MWidget>& OutWrappedContent,
		const FPopupTransitionEffect& Effect, EShouldThrottle ShouldThrottle, bool CollapsedByParent) -> std::shared_ptr<IMenu>
	{
		OutWrappedContent.reset();
		if (!Host || !Host->UsingApplicationMenuStack()) return {};
		auto Menu = std::make_shared<FMenu>();
		Menu->Content = Content;
		Menu->Effect = Effect;
		Menu->bCollapsedByParent = CollapsedByParent;
		// The host paints the returned widget and schedules its own frame.
		(void)ShouldThrottle;
		Menu->Host = Host;
		Menu->bHosted = true;
		auto Result = Open(OwnerPath, {}, Menu, {}, -1);
		if (Result) OutWrappedContent = Content;
		return Result;
	}

	auto FMenuStack::PushHosted(const std::shared_ptr<IMenu>& Parent, const std::shared_ptr<IMenuHost>& Host,
		const std::shared_ptr<MWidget>& Content, std::shared_ptr<MWidget>& OutWrappedContent,
		const FPopupTransitionEffect& Effect, EShouldThrottle ShouldThrottle, bool CollapsedByParent) -> std::shared_ptr<IMenu>
	{
		OutWrappedContent.reset();
		if (!Host || !Host->UsingApplicationMenuStack()) return {};
		if (!Parent) return {};
		auto Menu = std::make_shared<FMenu>();
		Menu->Content = Content;
		Menu->Effect = Effect;
		Menu->bCollapsedByParent = CollapsedByParent;
		// The host paints the returned widget and schedules its own frame.
		(void)ShouldThrottle;
		Menu->Host = Host;
		Menu->bHosted = true;
		auto Result = Open({}, Parent, Menu, {}, -1);
		if (Result) OutWrappedContent = Content;
		return Result;
	}

	auto FMonaApplicationBase::PushMenu(const std::shared_ptr<MWidget>& ParentWidget, const FWidgetPath& OwnerPath,
		const std::shared_ptr<MWidget>& Content, FVector2d SummonLocation, const FPopupTransitionEffect& Effect,
		bool FocusImmediately, FVector2d SummonLocationSize, std::optional<EPopupMethod> Method,
		bool CollapsedByParent, int32 FocusUserIndex) -> std::shared_ptr<IMenu>
	{
		return GetMenuStack().Push(OwnerPath.empty() ? FWidgetPath{{ParentWidget, {}}} : OwnerPath, Content, SummonLocation, Effect,
			FocusImmediately, SummonLocationSize, Method, CollapsedByParent, false, FocusUserIndex);
	}

	auto FMonaApplicationBase::PushMenu(const std::shared_ptr<IMenu>& Parent, const std::shared_ptr<MWidget>& Content, FVector2d SummonLocation,
		const FPopupTransitionEffect& Effect, bool FocusImmediately, FVector2d SummonLocationSize,
		bool CollapsedByParent, int32 FocusUserIndex) -> std::shared_ptr<IMenu>
	{
		return GetMenuStack().Push(Parent, Content, SummonLocation, Effect, FocusImmediately, SummonLocationSize, CollapsedByParent, false,
			FocusUserIndex);
	}

	auto FMonaApplicationBase::PushHostedMenu(const std::shared_ptr<MWidget>& ParentWidget, const FWidgetPath& OwnerPath,
		const std::shared_ptr<IMenuHost>& Host, const std::shared_ptr<MWidget>& Content,
		std::shared_ptr<MWidget>& OutWrappedContent, const FPopupTransitionEffect& Effect,
		EShouldThrottle ShouldThrottle, bool CollapsedByParent) -> std::shared_ptr<IMenu>
	{
		OutWrappedContent.reset();
		return GetMenuStack().PushHosted(OwnerPath.empty() ? FWidgetPath{{ParentWidget, {}}} : OwnerPath, Host, Content, OutWrappedContent, Effect,
			ShouldThrottle, CollapsedByParent);
	}

	auto FMonaApplicationBase::PushHostedMenu(const std::shared_ptr<IMenu>& Parent, const std::shared_ptr<IMenuHost>& Host,
		const std::shared_ptr<MWidget>& Content, std::shared_ptr<MWidget>& OutWrappedContent,
		const FPopupTransitionEffect& Effect, EShouldThrottle ShouldThrottle, bool CollapsedByParent) -> std::shared_ptr<IMenu>
	{
		return GetMenuStack().PushHosted(Parent, Host, Content, OutWrappedContent, Effect, ShouldThrottle, CollapsedByParent);
	}

	auto FMenuStack::FindFocus(const std::shared_ptr<MWidget>& Content) -> std::shared_ptr<MWidget>
	{
		if (!Content || !Content->IsVisible() || !Content->IsEnabled()) return {};
		if (Content->SupportsKeyboardFocus()) return Content;
		for (const auto& Child : Content->GetChildren())
			if (auto Focus = FindFocus(Child)) return Focus;
		return {};
	}

	auto FMenuStack::ParentOf(const std::shared_ptr<MWidget>& Widget) const -> std::shared_ptr<IMenu>
	{
		for (auto& Menu : Stack | std::views::reverse)
			if (Menu->Content->ContainsWidget(Widget)) return Menu;
		return {};
	}

	auto FMenuStack::DismissFrom(const std::shared_ptr<IMenu>& Menu) -> void
	{
		if (std::ranges::contains(Stack, Menu)) Menu->Dismiss();
	}

	auto FMenuStack::DismissMenuByWidget(const std::shared_ptr<MWidget>& Widget) -> void
	{
		if (auto Menu = ParentOf(Widget)) Menu->Dismiss();
	}

	auto FMenuStack::FMenu::Dismiss() -> void
	{
		if (!Stack) return;
		if (bAttached) Stack->Dismiss(Id);
		else Retire();
	}

	auto FMenuStack::FMenu::Retire() -> void
	{
		if (!std::exchange(Stack, nullptr)) return;
		OwnedWindow.reset();
		if (auto Owner = Host.lock()) Owner->OnMenuDismissed();
		OnDismissed.Broadcast(shared_from_this());
	}

	auto FMenuStack::Open(const FWidgetPath& Path, const std::shared_ptr<IMenu>& ExplicitParent,
		const std::shared_ptr<FMenu>& Menu, const std::shared_ptr<MWidget>& InitialFocus,
		int32 FocusUserIndex, EPopupMethod Method) -> std::shared_ptr<IMenu>
	{
		const auto& Content = Menu->Content;
		if (!Content || Content->Root || Content->GetParent() || Content->IsWindow() || FocusUserIndex < -1) return {};
		if (InitialFocus && (!Content->ContainsWidget(InitialFocus) || !InitialFocus->SupportsKeyboardFocus())) return {};
		if (Menu->Summon)
		{
			const auto& [Point, Size] = *Menu->Summon;
			if (!std::isfinite(Point.x) || !std::isfinite(Point.y) || !std::isfinite(Size.x)
				|| !std::isfinite(Size.y) || Size.x < 0 || Size.y < 0) return {};
		}
		auto Anchor = Path.empty() ? nullptr : Path.front().Widget;
		if (ExplicitParent)
		{
			if (!std::ranges::contains(Stack, ExplicitParent)) return {};
			Anchor = ExplicitParent->GetContent();
		}
		if (!Anchor || !Anchor->Root || !Anchor->CanChange() || !Anchor->IsEffectivelyEnabled()) return {};
		auto& Root = *Anchor->Root;
		if (&Root.Menus != this) return {};
		auto Current = Root.BuildPath(Anchor, FMonaWidgetRoot::EPathPurpose::Hit);
		if (Current.empty()) return {};
		auto Parent = ExplicitParent ? ExplicitParent : ParentOf(Anchor);
		if (!Menu->Summon && !Menu->bHosted && !InsertionIndex(Anchor) && FocusUserIndex < 0) return {};
		Menu->User = Root.ActiveId;
		if (FocusUserIndex >= 0) Menu->User.User = uint32(FocusUserIndex);
		Menu->Anchor = Anchor;
		Menu->Stack = this;
		Menu->Id = ++LastMenuId;
		FWeakWidgetPath Mount;
		Mount.Assign(Current);
		auto Commit = [this, &Root, Mount = std::move(Mount), Menu, InitialFocus, Parent, Method, Version = Root.HostVersion] {
			FMonaWidgetRoot::FInputScope Scope(Root, Menu->User);
			auto Live = Mount.Pin();
			if (Menu->Stack && (Version != Root.HostVersion || Live.empty()
				|| !Attach(Root, Menu, Live.front().Widget, InitialFocus, Parent, Method))) Menu->Retire();
		};
		if (Root.DefersEdits()) Root.Pending.emplace_back(std::move(Commit));
		else Commit();
		return Menu->Stack ? Menu : nullptr;
	}

	auto FMenuStack::Attach(FMonaWidgetRoot& Root, const std::shared_ptr<FMenu>& Menu,
		const std::shared_ptr<MWidget>& Anchor, const std::shared_ptr<MWidget>& InitialFocus,
		const std::shared_ptr<IMenu>& Parent, EPopupMethod Method) -> bool
	{
		const auto& Content = Menu->Content;
		const bool Anchored = !Menu->Summon && !Menu->bHosted;
		auto Valid = [&] {
			return Menu->Stack && Anchor->Root == &Root && Anchor->IsEffectivelyEnabled()
				&& !Anchor->IsEffectivelyCollapsed() && !Content->Root && !Content->GetParent()
				&& (!Menu->bHosted || !Menu->Host.expired());
		};
		if (!Valid()) return false;
		size_t Depth = 0;
		if (Parent)
		{
			auto It = std::ranges::find(Stack, Parent);
			if (It == Stack.end() || Owner != &Root) return false;
			Depth = size_t(It - Stack.begin()) + 1;
		}
		else if (Anchored && !Anchor->HasFocus() && !Root.SetFocus(Anchor)) return false;
		if (Owner && Owner != &Root && (!Dismiss() || Owner)) return false;
		// Replacement inherits the return target without briefly focusing the old invoker.
		if (Depth < Stack.size() && InitialFocus && Menu->Summon && Stack[Depth]->bFocusable)
			Menu->Restore = std::exchange(Stack[Depth]->Restore, {});
		else if (InitialFocus) Menu->Restore = FMonaFocusReturn(Root.GetFocus() ? Root.GetFocus() : Anchor);
		DismissFrom(Root, Depth);
		if (!Valid() || Depth != Stack.size() || (Depth && Stack.back() != Parent)) return false;
		Root.DesktopUser().ClearToolTip();
		Owner = &Root;
		CancelPending();
		Menu->bAttached = true;
		Menu->bFocusable = bool(InitialFocus);
		Menu->HoverOpenedAt = HoverOpenTime;
		Menu->ParentWindow = Depth && Parent->GetOwnedWindow() ? Parent->GetOwnedWindow() : Root.HostWindow.lock();
		if (!Depth)
		{
			ActiveMethod = Menu->bHosted ? EPopupMethod::UseCurrentWindow : Method;
			ResolvePresentation();
		}
		Stack.push_back(Menu);
		if (Menu->bHosted)
		{
			Root.Invalidation.Invalidate(EMonaInvalidateWidgetReason::Arrange);
			return true;
		}
		Content->SetRoot(&Root);
		Content->Invalidate(EMonaInvalidateWidgetReason::ChildOrder);
		if (InitialFocus && !Root.SetFocus(InitialFocus)) Menu->Dismiss();
		if (Menu->Stack && Anchored) Anchor->OnPopupOpened();
		return bool(Menu->Stack);
	}

	auto FMenuStack::DismissFrom(FMonaWidgetRoot& Root, size_t Depth) -> void
	{
		if (Owner != &Root || Depth >= Stack.size()) return;
		CancelPending();
		if (!Depth) LastScreenX.reset();
		while (Owner == &Root && Stack.size() > Depth)
		{
			auto Old = std::move(Stack.back());
			Stack.pop_back();
			if (Stack.empty())
			{
				NativeArea.reset();
				Owner = nullptr;
			}
			FMonaWidgetRoot::FInputScope Scope(Root, Old->User);
			const bool Restore = Old->Content->ContainsWidget(Root.GetFocus()) || (!Root.GetFocus() && Stack.size() == Depth);
			Root.ClearToolTipTarget();
			if (!Old->bHosted)
			{
				Root.LoseOwnership(Old->Content.get());
				Old->Content->Invalidate(EMonaInvalidateWidgetReason::ChildOrder);
				Old->Content->SetRoot(nullptr);
			}
			const auto Notifying = Root.Notify();
			if (!Old->Summon && !Old->bHosted)
				if (auto Anchor = Old->Anchor.lock()) Anchor->OnPopupDismissed();
			if (Restore) Old->Restore.Restore();
			Old->Retire();
		}
	}

	auto FMenuStack::RequestToggle(const std::shared_ptr<MWidget>& Row, float PointerX) -> void
	{
		// Decide once on entry. More motion inside the same row must not restart its timer.
		if (PendingRow.lock() == Row) return;
		const auto Index = InsertionIndex(Row);
		if (!Index || !*Index) return;
		constexpr double SubMenuClobberMinLifetime = .5;
		constexpr double SubMenuClobberTime = .5;
		double Deadline = MoveTime;
		if (*Index < Stack.size())
		{
			const auto& Open = *Stack[*Index];
			if (Open.Anchor.lock() == Row) return;
			const auto Geometry = Open.Content->GetArrangedGeometry();
			const bool Mature = !Open.HoverOpenedAt || MoveTime > *Open.HoverOpenedAt + SubMenuClobberMinLifetime;
			// Slate counts zero horizontal motion as rightward, including after a left flip.
			const bool Toward = (PointerX < Geometry.Bounds.Min.x) == (DeltaX >= 0);
			if (Geometry.IsArranged() && Mature && Toward) Deadline += SubMenuClobberTime;
		}
		CancelPending();
		PendingRow = Row;
		ToggleTimer = Row->Root->ScheduleOnce(*Row, Deadline, [this, Root = Row->Root](double Now) {
			UpdatePending(*Root, Now);
		});
	}

	auto FMenuStack::UpdatePending(FMonaWidgetRoot& Root, double Now) -> void
	{
		// Reflow may have moved or recycled the candidate since the last pointer event.
		Root.RefreshLayout();
		if (Root.Pointer().bSyntheticMove) Root.RefreshPointer();
		auto Row = PendingRow.lock();
		CancelPending();
		if (Owner != &Root || !Row || Row->Root != &Root || !Row->IsHovered() || !Row->IsEffectivelyEnabled()
			|| Root.GetCapture() || Root.IsDragDropping()) return;
		HoverOpenTime = Now;
		{
			const auto ScopeGuard = Root.Notify();
			Row->OnSubMenuToggle();
		}
		Root.FlushEdits();
		HoverOpenTime.reset();
	}

	auto MWidget::RequestSubMenuToggle() -> void
	{
		if (Root && Root->Pointer().PointerPixels && IsHovered() && !Root->GetCapture() && !Root->IsDragDropping())
			Root->Menus.RequestToggle(shared_from_this(), Root->Surface.PixelsToSurface(*Root->Pointer().PointerPixels).x);
	}

	auto MWidget::CancelPendingSubMenu() -> void
	{
		if (Root && Root->Menus.PendingRow.lock().get() == this) Root->Menus.CancelPending();
	}

	auto MWidget::PushMenu(const std::shared_ptr<MWidget>& Content, FVector2f Position, FPopupTransitionEffect Effect)
		-> std::shared_ptr<IMenu>
	{
		if (!Root || !Content) return {};
		return Root->Session.PushMenu(shared_from_this(), {}, Content,
			Root->DesktopOrigin + FVector2d(Position) * double(Root->DesktopScale), Effect);
	}

	auto MWidget::ShowPopup(std::shared_ptr<MWidget> Content, std::shared_ptr<MWidget> InitialFocus, int32 FocusUserIndex) -> bool
	{
		if (!Root) return false;
		auto Menu = std::make_shared<FMenuStack::FMenu>();
		Menu->Content = std::move(Content);
		Menu->Effect = GetOpenPopupEffect();
		return bool(Root->Menus.Open({{shared_from_this(), {}}}, {}, Menu, InitialFocus, FocusUserIndex));
	}

	auto MWidget::GetOpenPopup() const -> std::shared_ptr<MWidget>
	{
		if (!Root || !Root->GetMenuCount()) return {};
		const auto Depth = Root->Menus.Find(this);
		return Depth < Root->GetMenuCount() && !Root->Menus.Stack[Depth]->Summon && !Root->Menus.Stack[Depth]->bHosted
			? Root->Menus.Stack[Depth]->Content : nullptr;
	}

	auto MWidget::FinishMenuAction(bool CloseSelfOnly, std::function<void()> Execute) -> void
	{
		if (!Root || !Root->GetMenuCount()) return;
		auto Target = CloseSelfOnly ? Root->Menus.ParentOf(shared_from_this()) : Root->Menus.Stack.front();
		if (!Target) return;
		// Dismissal queues focus restoration. Run after those edits so the command can safely own the next popup.
		auto Finish = [Owner = Root, Target, Execute = std::move(Execute), Version = Root->HostVersion]() mutable {
			if (!std::ranges::contains(Owner->Menus.Stack, Target)) return;
			Target->Dismiss();
			if (Execute) Owner->Pending.emplace_back([Owner, Version, Run = std::move(Execute)] {
				if (Owner->HostVersion == Version) Run();
			});
		};
		if (Root->DefersEdits()) Root->Pending.emplace_back(std::move(Finish));
		else
		{
			auto* Owner = Root;
			Finish();
			Owner->FlushEdits();
		}
	}

	auto MWidget::DismissPopup() -> void
	{
		if (CanChange() && GetOpenPopup()) Root->Menus.Stack[Root->Menus.Find(this)]->Dismiss();
	}

}
