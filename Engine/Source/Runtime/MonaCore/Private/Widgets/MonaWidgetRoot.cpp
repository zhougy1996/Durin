#include "Widgets/MonaWidgetRoot.h"

namespace Durin
{
	FMonaWidgetRoot::~FMonaWidgetRoot()
	{
		LoseOwnership(nullptr);
		if (Content) Content->SetRoot(nullptr);
	}

	auto MWidget::ShowPopup(std::shared_ptr<MWidget> Content, FPlacement Place) -> bool
	{
		if (!Root || !CanChange() || !HasFocus() || !Content || !Place || Content->Root || Content->GetParent()
			|| Content->IsWindow() || !Content->CanMount()) return false;
		auto Attach = [Owner = Root, Self = shared_from_this(), Content, Place] {
			if (Self->Root != Owner || !Self->HasFocus() || Content->Root || Content->GetParent()) return;
			Owner->ClosePopup();
			Owner->Popup = Content;
			Owner->Anchor = Self;
			Owner->PlacePopup = Place;
			Content->SetRoot(Owner);
			Content->Invalidate(EMonaDirty::Layout);
		};
		if (Root->bDispatch) Root->Pending.emplace_back(std::move(Attach));
		else Attach();
		return true;
	}

	auto MWidget::DismissPopup() -> void
	{
		if (!Root || Root->Anchor.lock().get() != this || !CanChange()) return;
		if (Root->bDispatch) Root->Pending.emplace_back([Self = shared_from_this()] { Self->DismissPopup(); });
		else Root->ClosePopup();
	}

	auto FMonaWidgetRoot::ClosePopup() -> void
	{
		if (!Popup) return;
		auto Old = std::move(Popup);
		auto Owner = Anchor.lock();
		Anchor.reset();
		PlacePopup = nullptr;
		LoseOwnership(Old.get());
		Old->Invalidate(EMonaDirty::Layout);
		Old->SetRoot(nullptr);
		bDispatch = true;
		if (Owner) Owner->OnPopupDismissed();
		bDispatch = false;
	}

	auto FMonaWidgetRoot::SetContent(std::shared_ptr<MWidget> Widget) -> bool
	{
		if (bTraversing) return false;
		if (bDispatch)
		{
			Pending.emplace_back([this, Widget] { SetContent(Widget); });
			return true;
		}
		if (Widget == Content) return true;
		if (Widget && (Widget->Root || Widget->GetParent() || !Widget->CanMount())) return false;
		// Reserve the incoming subtree before notifying callbacks on the outgoing tree.
		if (Widget) Widget->SetRoot(this);
		LoseOwnership(nullptr);
		Entries.clear();
		DirtyLeaves.clear();
		if (Content) Content->SetRoot(nullptr);
		Content = std::move(Widget);
		bPaint = bLayout = bMeasure = true;
		FlushEdits();
		return true;
	}

	auto FMonaWidgetRoot::SetSurface(FVector2f LogicalExtent, float PixelScale) -> bool
	{
		if (bTraversing || PixelScale <= 0 || !std::isfinite(PixelScale)
			|| LogicalExtent.x < 0 || LogicalExtent.y < 0
			|| !std::isfinite(LogicalExtent.x) || !std::isfinite(LogicalExtent.y)) return false;
		if (Extent != LogicalExtent || Scale != PixelScale)
		{
			Extent = LogicalExtent;
			Scale = PixelScale;
			bPaint = bLayout = bMeasure = true;
		}
		return true;
	}

	auto FMonaWidgetRoot::Arrange(MWidget& Widget, FMonaRect Bounds, FMonaRect ParentClip) -> void
	{
		if (Widget.bCollapsed) return;
		FMonaRect Clip{
			{std::max(Bounds.Min.x, ParentClip.Min.x), std::max(Bounds.Min.y, ParentClip.Min.y)},
			{std::min(Bounds.Max.x, ParentClip.Max.x), std::min(Bounds.Max.y, ParentClip.Max.y)}
		};
		if (Clip.Min.x >= Clip.Max.x || Clip.Min.y >= Clip.Max.y) return;
		Widget.ArrangedBounds = Bounds;
		Widget.ArrangedClip = Clip;
		Entries.push_back({&Widget, Bounds, Clip});
		Widget.OnArrangeChildren(Bounds, [&](MWidget& Child, FMonaRect ChildBounds) {
			if (Child.GetParent().get() == &Widget) Arrange(Child, ChildBounds, Clip);
		});
	}

	auto FMonaWidgetRoot::RefreshLayout() -> void
	{
		while (bLayout || !DirtyLeaves.empty())
		{
			bTraversing = true;
			Measure();
			if (!bLayout)
			{
				bTraversing = false;
				return;
			}

			// A clipped ancestor may skip an entire subtree during arrangement.
			if (auto Captor = GetCapture()) Captor->ArrangedClip = {};
			for (const auto& Parent : DynamicParents) Parent->ArrangedClip = {};
			Entries.clear();
			const FMonaRect Bounds{{}, Extent};
			auto Owner = Anchor.lock();
			if (Owner) Owner->ArrangedClip = {};
			if (Content) Arrange(*Content, Bounds, Bounds);
			const bool Visible = Owner && Owner->ArrangedClip.Min.x < Owner->ArrangedClip.Max.x
				&& Owner->ArrangedClip.Min.y < Owner->ArrangedClip.Max.y;
			if (Popup) Popup->ArrangedClip = {};
			if (Popup && Visible)
				Arrange(*Popup, PlacePopup(Owner->ArrangedClip, Popup->Desired, Extent), Bounds);
			bLayout = false;
			bTraversing = false;
			if (Popup && Popup->ArrangedClip.Min.y >= Popup->ArrangedClip.Max.y) ClosePopup();

			bFlushing = true;
			// Updating one parent can detach other dynamic parents.
			const auto Parents = DynamicParents;
			for (const auto& Parent : Parents)
				if (Parent->Root == this) Parent->UpdateChildrenAfterLayout();
			bFlushing = false;
			FlushEdits();
		}
	}

	auto FMonaWidgetRoot::Measure() -> void
	{
		if (!bMeasure)
		{
			for (auto* Leaf : DirtyLeaves)
			{
				const auto Previous = Leaf->Desired;
				Leaf->Measure();
				if (Leaf->Desired != Previous)
				{
					bLayout = bMeasure = true;
					break;
				}
			}
		}
		DirtyLeaves.clear();
		if (bMeasure && Content) Content->Measure();
		if (bMeasure && Popup) Popup->Measure();
		bMeasure = false;
	}

	auto FMonaWidgetRoot::Update() -> std::shared_ptr<const FMonaPaintList>
	{
		if (!bPaint || bTraversing || bDispatch) return Snapshot;
		RefreshLayout();
		bTraversing = true;
		auto Output = std::make_shared<FMonaPaintList>();
		if (Snapshot) Output->reserve(Snapshot->size());
		for (const auto& Entry : Entries)
			Entry.Widget->Paint(*Output, Entry.Bounds, Entry.Clip);
		Snapshot = std::move(Output);
		bPaint = false;
		bTraversing = false;
		return Snapshot;
	}

	auto FMonaWidgetRoot::Hit(FVector2f Position) const -> std::shared_ptr<MWidget>
	{
		for (auto It = Entries.rbegin(); It != Entries.rend(); ++It)
			if (It->Clip.Contains(Position)) return It->Widget->shared_from_this();
		return {};
	}

	auto FMonaWidgetRoot::Pick(FVector2f Pixels) -> std::shared_ptr<MWidget>
	{
		if (bTraversing || bDispatch) return {};
		RefreshLayout();
		return Hit(Pixels / Scale);
	}

	auto FMonaWidgetRoot::FlushEdits() -> void
	{
		if (bFlushing) return;
		bFlushing = true;
		while (!Pending.empty())
		{
			auto Edit = std::move(Pending.front());
			Pending.pop_front();
			Edit();
		}
		bFlushing = false;
	}

	auto FMonaWidgetRoot::LoseOwnership(const MWidget* Subtree) -> void
	{
		auto Take = [Subtree](std::weak_ptr<MWidget>& Owner) -> std::shared_ptr<MWidget> {
			auto Target = Owner.lock();
			for (auto Node = Target; Node; Node = Node->GetParent())
			{
				if (!Subtree || Node.get() == Subtree)
				{
					Owner.reset();
					return Target;
				}
			}
			return {};
		};
		Take(Requester);
		auto Captor = Take(Capture);
		auto Focused = Take(Focus);
		if (Popup && (!Subtree || (Focused && Focused == Anchor.lock()))) ClosePopup();
		if (Focused) bPaint = true;
		bDispatch = true;
		if (Captor) Captor->OnInput({EMonaInput::CaptureLost});
		if (Focused) Focused->OnInput({.Type = EMonaInput::FocusLost, .FocusCause = EMonaFocusCause::Cancel});
		bDispatch = false;
	}

	auto FMonaWidgetRoot::CancelInteraction() -> void
	{
		if (bTraversing) return;
		if (bDispatch)
		{
			Pending.emplace_back([this] { CancelInteraction(); });
			return;
		}
		LoseOwnership(nullptr);
		FlushEdits();
	}

	auto MWidget::RequestFocus() -> void
	{
		if (!Root || !CanChange()) return;
		if (Root->bDispatch)
		{
			Root->Pending.emplace_back([Owner = Root, Self = shared_from_this()] {
				if (Self->Root == Owner) Owner->SetFocus(Self);
			});
		}
		else Root->SetFocus(shared_from_this());
	}

	auto FMonaWidgetRoot::SetFocus(const std::shared_ptr<MWidget>& Target) -> bool
	{
		if (bTraversing || bDispatch) return false;
		if (Target)
		{
			if (Target->Root != this || !Target->SupportsKeyboardFocus()) return false;
			for (auto Node = Target; Node; Node = Node->GetParent())
				if (Node->IsCollapsed()) return false;
		}
		bDispatch = true;
		ChangeFocus(Target, EMonaFocusCause::Direct);
		bDispatch = false;
		FlushEdits();
		return Target == GetFocus();
	}

	auto FMonaWidgetRoot::ChangeFocus(const std::shared_ptr<MWidget>& Next, EMonaFocusCause Cause) -> void
	{
		auto Previous = GetFocus();
		if (Previous == Next) return;
		Focus = Next;
		bPaint = true;
		if (Previous && Previous == Anchor.lock()) Previous->DismissPopup();
		if (Previous) Previous->OnInput({.Type = EMonaInput::FocusLost, .FocusCause = Cause});
		if (!Next) return;
		// Loss handlers may remove the new target before it receives focus.
		Pending.emplace_back([this, Next, Cause] {
			if (GetFocus() != Next) return;
			bDispatch = true;
			if (Cause != EMonaFocusCause::Pointer)
				for (auto Child = Next; auto Parent = Child->GetParent(); Child = Parent)
					Parent->RevealChild(*Child);
			Next->OnInput({.Type = EMonaInput::FocusReceived, .FocusCause = Cause});
			bDispatch = false;
		});
	}

	auto FMonaWidgetRoot::Dispatch(FMonaInput Event) -> bool
	{
		if (bTraversing || bDispatch || Event.Type == EMonaInput::CaptureLost || Event.Type == EMonaInput::FocusLost
			|| Event.Type == EMonaInput::FocusReceived)
			return false;
		if (Event.Type == EMonaInput::Character && (Event.Codepoint > 0x10ffff
			|| (Event.Codepoint >= 0xd800 && Event.Codepoint <= 0xdfff))) return false;
		RefreshLayout();
		Event.Position /= Scale;
		const bool bKey = Event.Type == EMonaInput::KeyDown || Event.Type == EMonaInput::KeyUp || Event.Type == EMonaInput::Character;
		if (Event.Type == EMonaInput::KeyDown && Event.Key == EKey::Tab && Content && !GetCapture())
		{
			std::vector<MWidget*> Order;
			auto Collect = [&](auto& Self, MWidget& Widget) -> void {
				if (Widget.IsCollapsed()) return;
				if (Widget.SupportsKeyboardFocus()) Order.push_back(&Widget);
				for (const auto& Child : Widget.Children) Self(Self, *Child);
			};
			Collect(Collect, *Content);
			if (Order.empty()) return false;
			if (Event.Has(EKeyModFlags::Shift)) std::ranges::reverse(Order);
			auto Previous = GetFocus();
			auto It = std::ranges::find(Order, Previous.get());
			if (It == Order.end() || ++It == Order.end()) It = Order.begin();
			auto Next = (*It)->shared_from_this();
			bDispatch = true;
			ChangeFocus(Next, EMonaFocusCause::Navigation);
			bDispatch = false;
			FlushEdits();
			return true;
		}
		auto Target = bKey ? GetFocus() : GetCapture();
		if (!Target && !bKey) Target = Hit(Event.Position);
		if (Popup && Event.Type == EMonaInput::Down && Target != Anchor.lock()
			&& !Popup->ArrangedClip.Contains(Event.Position))
		{
			ClosePopup();
			FlushEdits();
			return true;
		}

		bDispatch = true;
		FMonaReply Reply;
		for (; Target; Target = Target->GetParent())
		{
			Reply = Target->OnInput(Event);
			if (Reply.bHandled) break;
		}

		if (Event.Type == EMonaInput::Up || (Reply.bHandled && Reply.bRelease)) Capture.reset();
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
				if (bNewCapture) Target->OnInput({EMonaInput::CaptureLost});
				Target.reset();
			}
			Requester.reset();
		}
		if (Target && Reply.bFocus) ChangeFocus(Target, bKey ? EMonaFocusCause::Direct : EMonaFocusCause::Pointer);
		else if (!Reply.bHandled && Event.Type == EMonaInput::Down && !GetCapture())
			ChangeFocus({}, EMonaFocusCause::Pointer);
		if (Target && Reply.bCapture && Event.Type != EMonaInput::Up && Target != GetCapture())
		{
			auto Previous = GetCapture();
			Capture = Target;
			if (Previous) Previous->OnInput({EMonaInput::CaptureLost});
		}
		bDispatch = false;
		FlushEdits();
		return Reply.bHandled;
	}
}
