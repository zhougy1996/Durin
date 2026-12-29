#include "Application/MonaMenuStack.h"
#include "Widgets/MonaWidgetRoot.h"

namespace Durin
{
	auto FMonaMenuStack::Dismiss(uint64 MenuId) -> bool
	{
		if (!Owner || Owner->bTraversing) return false;
		auto* Root = Owner;
		const auto Id = MenuId ? MenuId : Stack.front().Id;
		auto It = std::ranges::find(Stack, Id, &FMenu::Id);
		if (It == Stack.end()) return false;
		if (Root->bDispatch)
		{
			Root->Pending.emplace_back([this, Id] { Dismiss(Id); });
			return true;
		}
		DismissFrom(*Root, It - Stack.begin());
		Root->FlushEdits();
		return true;
	}

	auto FMonaMenuStack::DismissOutside(FMonaWidgetRoot& Root, std::span<const FMonaArrangedWidget> Path,
		FVector2f Position) -> bool
	{
		if (!Owner) return false;
		if (Owner == &Root)
		{
			if (std::ranges::contains(Path, Host(), &FMonaArrangedWidget::Widget)) return false;
			for (const auto& Entry : Path)
				if (IsPeer(Entry.Widget)) return false;
			for (const auto& Menu : Stack)
				if (Menu.Content->GetArrangedGeometry().Contains(Position)) return false;
		}
		return Dismiss();
	}

	auto FMonaMenuStack::OwnerRemoved(FMonaWidgetRoot& Root, const MWidget* Subtree) -> void
	{
		if (Owner != &Root) return;
		if (!Subtree) return DismissAll(Root);
		for (size_t I = 0; I < Stack.size(); ++I)
			if (Subtree->ContainsWidget(Stack[I].Anchor.lock())) return DismissFrom(Root, I);
	}

	auto FMonaMenuStack::Find(const MWidget* Anchor) const -> size_t
	{
		for (size_t I = 0; I < Stack.size(); ++I)
			if (Stack[I].Anchor.lock().get() == Anchor) return I;
		return Stack.size();
	}

	auto FMonaMenuStack::IsPeer(const std::shared_ptr<MWidget>& Candidate) const -> bool
	{
		auto Active = Host();
		if (!Active || Active == Candidate) return false;
		auto Bar = Active->GetMenuOwner();
		return Bar && Bar == Candidate->GetMenuOwner() && Candidate->IsEffectivelyEnabled()
			&& Candidate->GetArrangedGeometry().IsArranged();
	}

	auto FMonaMenuStack::InsertionIndex(const std::shared_ptr<MWidget>& Anchor) const -> std::optional<size_t>
	{
		if (Anchor->HasFocus() || IsPeer(Anchor)) return 0;
		for (size_t I = Stack.size(); I > 0; --I)
			if (Stack[I - 1].Content->ContainsWidget(Anchor)) return I;
		return {};
	}

	auto FMonaMenuStack::Push(FMonaWidgetRoot& Root, const std::shared_ptr<MWidget>& Anchor,
		const std::shared_ptr<MWidget>& Content, const std::shared_ptr<MWidget>& InitialFocus) -> void
	{
		const auto Index = InsertionIndex(Anchor);
		if (!Index || Anchor->Root != &Root || Content->Root || Content->GetParent()) return;
		// Hover and keyboard switches arrive during dispatch. Transfer focus only
		// after the destination has built a valid menu and still belongs to this bar.
		if (InitialFocus && (*Index || !Content->ContainsWidget(InitialFocus))) return;
		if (*Index == 0 && !Anchor->HasFocus() && !Root.SetFocus(Anchor)) return;
		if (Owner && Owner != &Root)
		{
			if (*Index || !Dismiss() || Owner) return;
		}
		DismissFrom(Root, *Index);
		if ((Owner && Owner != &Root) || Anchor->Root != &Root || InsertionIndex(Anchor) != Index || !Anchor->IsEffectivelyEnabled()) return;
		Root.DesktopUser().ClearToolTip();
		Owner = &Root;
		CancelPending();
		Stack.push_back({.Anchor = Anchor, .Content = Content, .Id = ++LastMenuId,
			.bFocusable = bool(InitialFocus), .HoverOpenedAt = HoverOpenTime});
		Content->SetRoot(&Root);
		Content->Invalidate(EMonaInvalidateWidgetReason::ChildOrder);
		if (InitialFocus && !Root.SetFocus(InitialFocus) && Anchor->GetOpenPopup() == Content) Anchor->DismissPopup();
	}

	auto FMonaMenuStack::DismissFrom(FMonaWidgetRoot& Root, size_t Depth) -> void
	{
		if (Owner != &Root || Depth >= Stack.size()) return;
		CancelPending();
		if (!Depth) LastScreenX.reset();
		while (Owner == &Root && Stack.size() > Depth)
		{
			auto Old = std::move(Stack.back());
			Stack.pop_back();
			if (Stack.empty()) Owner = nullptr;
			Root.ClearToolTipTarget();
			Root.LoseOwnership(Old.Content.get());
			Old.Content->Invalidate(EMonaInvalidateWidgetReason::ChildOrder);
			Old.Content->SetRoot(nullptr);
			Root.bDispatch = true;
			if (auto Anchor = Old.Anchor.lock()) Anchor->OnPopupDismissed();
			Root.bDispatch = false;
		}
	}

	auto FMonaMenuStack::RequestToggle(const std::shared_ptr<MWidget>& Row, float PointerX) -> void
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
			const auto& Open = Stack[*Index];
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

	auto FMonaMenuStack::UpdatePending(FMonaWidgetRoot& Root, double Now) -> void
	{
		// Reflow may have moved or recycled the candidate since the last pointer event.
		Root.RefreshLayout();
		auto Row = PendingRow.lock();
		CancelPending();
		if (Owner != &Root || !Row || Row->Root != &Root || !Row->IsHovered() || !Row->IsEffectivelyEnabled()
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
		if (Root && Root->Pointer().PointerPixels && IsHovered() && !Root->GetCapture() && !Root->IsDragDropping())
			Root->Menus.RequestToggle(shared_from_this(), Root->Surface.PixelsToSurface(*Root->Pointer().PointerPixels).x);
	}

	auto MWidget::CancelPendingSubMenu() -> void
	{
		if (Root && Root->Menus.PendingRow.lock().get() == this) Root->Menus.CancelPending();
	}

	auto MWidget::ShowPopup(std::shared_ptr<MWidget> Content, std::shared_ptr<MWidget> InitialFocus) -> bool
	{
		if (!Root || !CanChange() || !Root->Menus.InsertionIndex(shared_from_this()) || !Content || Content->Root
			|| Content->GetParent() || Content->IsWindow()) return false;
		if (InitialFocus && (!Content->ContainsWidget(InitialFocus) || !InitialFocus->SupportsKeyboardFocus())) return false;
		auto Attach = [Owner = Root, Anchor = FMonaWidgetRoot::FAttachment(*this), Content, InitialFocus,
			Id = Root->ActiveId, Host = Root->HostVersion] {
			FMonaWidgetRoot::FInputScope Scope(*Owner, Id);
			if (auto Self = Anchor.Pin(); Self && Host == Owner->HostVersion)
				Owner->Menus.Push(*Owner, Self, Content, InitialFocus);
		};
		if (Root->bDispatch) Root->Pending.emplace_back(std::move(Attach));
		else Attach();
		return true;
	}

	auto MWidget::GetOpenPopup() const -> std::shared_ptr<MWidget>
	{
		if (!Root || !Root->GetMenuCount()) return {};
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

}
