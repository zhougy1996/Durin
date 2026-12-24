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
			if (Scale != PixelScale) bMeasure = true;
			Extent = LogicalExtent;
			Scale = PixelScale;
			bPaint = bLayout = true;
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
		Widget.OnArrangeChildren(Bounds, {[&](MWidget& Child, FMonaRect ChildBounds) {
			if (Child.GetParent().get() == &Widget) Arrange(Child, ChildBounds, Clip);
		}});
	}

	auto FMonaWidgetRoot::EligibleHit(FVector2f Position) const -> std::shared_ptr<MWidget>
	{
		auto Target = Hit(Position);
		// Trim the disabled branch of the top hit. Never look through it to a sibling.
		for (auto Node = Target; Node; Node = Node->GetParent())
			if (!Node->IsEnabled()) Target = Node->GetParent();
		return Target;
	}

	auto FMonaWidgetRoot::ChangeHover(std::shared_ptr<MWidget> Next) -> void
	{
		auto Previous = Hover.lock();
		if (Previous == Next) return;
		auto Common = Next;
		while (Common && !Common->IsHovered()) Common = Common->GetParent();
		Hover = Next;
		bPaint = true;
		for (auto Node = Previous; Node && Node != Common; Node = Node->GetParent())
		{
			Node->bHovered = false;
			Node->OnHoverChanged(false);
		}
		for (auto Node = Next; Node && Node != Common; Node = Node->GetParent())
		{
			Node->bHovered = true;
			Node->OnHoverChanged(true);
		}
	}

	static auto CommonAncestor(std::shared_ptr<MWidget> Hit, std::shared_ptr<MWidget> Captor) -> std::shared_ptr<MWidget>
	{
		// Traverse both parent chains in opposite order to offset their depth difference.
		auto A = Hit;
		auto B = Captor;
		while (A != B)
		{
			A = A ? A->GetParent() : Captor;
			B = B ? B->GetParent() : Hit;
		}
		return A;
	}

	auto FMonaWidgetRoot::ChangeDragTarget(std::shared_ptr<MWidget> Next) -> void
	{
		// Layout can change the zone even if the leaf remains the same.
		DragHandler.reset();
		bDragOverDirty = true;
		auto Previous = DragTarget.lock();
		if (Previous == Next) return;
		const auto Common = Previous && Next ? CommonAncestor(Previous, Next) : nullptr;
		DragTarget = Next;
		bPaint = true;
		for (auto Node = Previous; Node != Common; Node = Node->GetParent()) Node->OnDragLeave(Drag);
		for (auto Node = Next; Node != Common; Node = Node->GetParent()) Node->OnDragEnter(Drag);
	}

	auto FMonaWidgetRoot::RefreshLayout() -> void
	{
		do
		{
			if (Style != RequestedStyle)
			{
				Style = RequestedStyle;
				if (Content) Content->RefreshStyle();
				if (Popup) Popup->RefreshStyle();
			}
			ArrangeTree();
			if (!std::exchange(bRefreshHover, false) || !PointerPixels) return;
			auto Target = EligibleHit(*PointerPixels / Scale);
			if (auto Captor = GetCapture(); Captor && Target) Target = CommonAncestor(Target, Captor);
			bDispatch = true;
			if (IsDragDropping()) ChangeDragTarget(Target);
			else ChangeHover(Target);
			bDispatch = false;
			FlushEdits();
		} while (bLayout || !DirtyLeaves.empty() || bRefreshHover || Style != RequestedStyle);
	}

	auto FMonaWidgetRoot::RevealPath(const FFocusPath& Path, size_t First, FMonaRect Target) -> bool
	{
		bool Moved = false;
		for (size_t I = First; I < Path.size(); ++I)
		{
			if (!Path[I]->IsVerticalScrollOwner()) continue;
			const float Delta = Path[I]->RevealRect(Target);
			Target.Min.y -= Delta;
			Target.Max.y -= Delta;
			Moved |= Delta != 0;
		}
		return Moved;
	}

	auto FMonaWidgetRoot::RevealFocus(const FFocusPath& Path) -> void
	{
		if (Path.empty() || RevealVersion != FocusVersion || !RevealBudget)
		{
			RevealBudget = 0;
			return;
		}
		if (bLayout) return;
		--RevealBudget;

		// Project from the nearest arranged ancestor. Clipped widgets can
		// still hold bounds from an earlier layout.
		size_t First = 0;
		while (First < Path.size() && std::ranges::find(Entries, Path[First].get(), &FEntry::Widget) == Entries.end())
			++First;
		if (First < Path.size())
		{
			auto Bounds = Path[First]->ArrangedBounds;
			bTraversing = true;
			for (size_t I = First; I; --I)
			{
				// An unarranged inner viewport needs a real layout before it can scroll.
				if (I != First && Path[I]->IsVerticalScrollOwner()) break;
				std::optional<FMonaRect> ChildBounds;
				Path[I]->OnArrangeChildren(Bounds, {[&](MWidget&, FMonaRect Rect) {
					ChildBounds = Rect;
				}, Path[I - 1].get()});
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
			bRefreshHover = true;
			bLayout = false;
			bTraversing = false;
			if (auto Captor = GetCapture(); Captor && !Captor->IsCaptureGeometryValid()) LoseCapture();
			if (Popup && Popup->ArrangedClip.Min.y >= Popup->ArrangedClip.Max.y) ClosePopup();

			bFlushing = true;
			// Updating one parent can detach other dynamic parents.
			const auto Parents = DynamicParents;
			for (const auto& Parent : Parents)
				if (Parent->Root == this) Parent->UpdateChildrenAfterLayout();
			bFlushing = false;
			FlushEdits();
			if (RevealBudget) RevealFocus(ResolveFocusPath(GetFocus()));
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
		float DeltaSeconds = 0;
		if (IsDragDropping())
			DeltaSeconds = std::chrono::duration<float>(std::chrono::steady_clock::now() - LastDragUpdate).count();
		return Update(DeltaSeconds);
	}

	auto FMonaWidgetRoot::Update(float DeltaSeconds) -> std::shared_ptr<const FMonaPaintList>
	{
		if (bTraversing || bDispatch || (!bPaint && Style == RequestedStyle && !IsDragDropping())) return Snapshot;
		RefreshLayout();
		if (IsDragDropping()) UpdateDrag(DeltaSeconds);
		if (!bPaint) return Snapshot;
		bTraversing = true;
		auto Output = std::make_shared<FMonaPaintList>();
		if (Snapshot) Output->reserve(Snapshot->size());
		for (const auto& Entry : Entries)
			Entry.Widget->Paint(*Output, Entry.Bounds, Entry.Clip);
		if (auto Handler = DragHandler.lock())
			Handler->OnPaintDragOver(*Output, Handler->ArrangedBounds, Handler->ArrangedClip);
		if (IsDragDropping() && PointerPixels)
			Drag.Operation->OnPaint(*Output, Drag.Pointer.Position, {{}, Extent});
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
		auto Captor = Take(Capture);
		auto Focused = Take(Focus);
		if (Popup && (!Subtree || (Focused && Focused == Anchor.lock()))) ClosePopup();
		if (Focused)
		{
			++FocusVersion;
			FocusCause = EMonaFocusCause::Cancel;
			bPaint = true;
		}
		bDispatch = true;
		if (Captor) DragOrigin.reset();
		if (IsDragDropping())
		{
			if (!Subtree) FinishDrag(true);
			else if (Subtree->ContainsWidget(DragTarget.lock())) ChangeDragTarget(Subtree->GetParent());
		}
		if (!Subtree || Subtree->ContainsWidget(Hover.lock()))
			ChangeHover(Subtree ? Subtree->GetParent() : nullptr);
		if (Captor) bRefreshHover = bPaint = true;
		if (Captor) Captor->OnInput({EMonaInput::CaptureLost});
		if (Focused) Focused->OnInput({.Type = EMonaInput::FocusLost, .FocusCause = EMonaFocusCause::Cancel});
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
		bDispatch = true;
		ChangeHover({});
		if (IsDragDropping()) ChangeDragTarget({});
		bPaint = true;
		bDispatch = false;
		FlushEdits();
	}

	auto FMonaWidgetRoot::LoseCapture() -> void
	{
		if (bTraversing) return;
		if (bDispatch)
		{
			Pending.emplace_back([this] { LoseCapture(); });
			return;
		}
		if (IsDragDropping()) return CancelDragDrop();
		DragOrigin.reset();
		auto Captor = GetCapture();
		if (!Captor) return;
		Capture.reset();
		bRefreshHover = bPaint = true;
		bDispatch = true;
		Captor->OnInput({EMonaInput::CaptureLost});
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

	auto FMonaWidgetRoot::ResolveFocusPath(const std::shared_ptr<MWidget>& Target) const -> FFocusPath
	{
		FFocusPath Path;
		if (!Target || !Target->SupportsKeyboardFocus()) return {};
		for (auto Node = Target; Node; Node = Node->GetParent())
		{
			if (Node->Root != this || Node->IsCollapsed() || !Node->IsEnabled()) return {};
			Path.push_back(Node);
		}
		// Popups keep keyboard focus on the anchor, outside their pointer tree.
		if (Path.back() != Content) return {};
		return Path;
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
		if (Next && ResolveFocusPath(Next).empty()) return false;
		auto Previous = GetFocus();
		if (Previous == Next) return true;
		const auto Version = ++FocusVersion;
		FocusCause = Cause;
		Focus = Next;
		bPaint = true;
		if (Previous && Previous == Anchor.lock()) Previous->DismissPopup();
		if (Previous) Previous->OnInput({.Type = EMonaInput::FocusLost, .FocusCause = Cause, .Source = Source});
		if (!Next) return true;
		// Loss handlers may remove the new target before it receives focus.
		Pending.emplace_back([this, Cause, Version, Source] {
			if (FocusVersion != Version) return;
			const auto Path = ResolveFocusPath(GetFocus());
			bDispatch = true;
			if (Path.empty()) ChangeFocus({}, EMonaFocusCause::Cancel);
			else
			{
				if (Cause != EMonaFocusCause::Pointer)
				{
					RevealVersion = Version;
					RevealBudget = 2 * std::ranges::count_if(Path, [](const auto& Node) {
						return Node->IsVerticalScrollOwner();
					});
					if (RevealBudget) RevealFocus(Path);
				}
				Path.front()->OnInput({.Type = EMonaInput::FocusReceived, .FocusCause = Cause, .Source = Source});
			}
			bDispatch = false;
		});
		return true;
	}

	auto FMonaWidgetRoot::Dispatch(FMonaInput Event) -> bool
	{
		if (bTraversing || bDispatch || Event.Type == EMonaInput::DragDetected || Event.Type == EMonaInput::CaptureLost || Event.Type == EMonaInput::FocusLost
			|| Event.Type == EMonaInput::FocusReceived || Event.Type == EMonaInput::PointerLeave)
			return false;
		if (Event.Type == EMonaInput::Character && (Event.Codepoint > 0x10ffff
			|| (Event.Codepoint >= 0xd800 && Event.Codepoint <= 0xdfff))) return false;
		if (Event.Type == EMonaInput::Action && Event.Action == EMonaAction::None) return false;
		const bool bFocusRoute = Event.Type == EMonaInput::KeyDown || Event.Type == EMonaInput::KeyUp
			|| Event.Type == EMonaInput::Character || Event.Type == EMonaInput::Action;
		if (!bFocusRoute && PointerPixels != Event.Position)
		{
			PointerPixels = Event.Position;
			bRefreshHover = true;
		}
		const bool WasDragging = IsDragDropping();
		Event.Position /= Scale;
		if (WasDragging && !bFocusRoute) Drag.Pointer = Event;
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
		auto Path = bFocusRoute ? ResolveFocusPath(GetFocus()) : FFocusPath{};
		if (bFocusRoute && Path.empty() && GetFocus())
		{
			bDispatch = true;
			ChangeFocus({}, EMonaFocusCause::Cancel);
			bDispatch = false;
			FlushEdits();
			return false;
		}
		auto Target = bFocusRoute ? (Path.empty() ? nullptr : Path.front()) : OldCapture;
		// Without capture the reconciled hover leaf is the eligible hit.
		if (!Target && !bFocusRoute) Target = Hover.lock();
		if (auto Owner = Anchor.lock(); Owner && Event.Type == EMonaInput::Down && !Owner->ContainsWidget(Target)
			&& !Popup->ArrangedClip.Contains(Event.Position))
		{
			ClosePopup();
			FlushEdits();
			return true;
		}

		bDispatch = true;
		FMonaReply Reply;
		size_t Index = 0;
		while (Target)
		{
			Reply = Target->OnInput(Event);
			if (Reply.bHandled) break;
			if (bFocusRoute) Target = ++Index < Path.size() ? Path[Index] : nullptr;
			else Target = Target->GetParent();
		}
		Path.clear();

		const bool Detect = Reply.bHandled && Reply.bDetectDrag && Event.Type == EMonaInput::Down;
		if (Detect) Reply.bCapture = true;
		if (Event.Type == EMonaInput::Up || (Reply.bHandled && Reply.bRelease))
		{
			Capture.reset();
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
				if (bNewCapture) Target->OnInput({EMonaInput::CaptureLost});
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
			Capture = Target;
			if (Previous) Previous->OnInput({EMonaInput::CaptureLost});
		}
		if (Detect && Target && Target == GetCapture()) DragOrigin = Event.Position;
		bDispatch = false;
		FlushEdits();
		if (OldCapture != GetCapture()) bRefreshHover = bPaint = true;
		// A handled edit, a redirected focus or a captured gesture owns this key.
		if ((Event.Type == EMonaInput::KeyDown || Event.Type == EMonaInput::Action)
			&& !OldCapture && SourceVersion == FocusVersion)
		{
			const auto Direction = Reply.bHandled ? Reply.Navigation : Event.GetNavigation();
			if (Direction != EMonaNavigation::None) return Navigate(Direction, Event.Source) || Reply.bHandled;
		}
		return Reply.bHandled;
	}
}
