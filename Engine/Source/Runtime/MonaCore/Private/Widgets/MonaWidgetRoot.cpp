#include "Widgets/MonaWidgetRoot.h"
#include "MonaEventRouter.h"
#include "Misc/Time.h"
#include "Application/MonaUICommandList.h"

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
		if (Surface.GetLocalSize() != LogicalExtent || Surface.PixelScale != PixelScale)
		{
			Click = {};
			if (Surface.PixelScale != PixelScale) bMeasure = true;
			const FMonaRect Bounds{{}, LogicalExtent};
			Surface = {Bounds, Bounds, PixelScale};
			bPaint = bLayout = true;
		}
		return true;
	}

	auto FMonaWidgetRoot::Arrange(MWidget& Widget, FMonaGeometry Geometry) -> void
	{
		if (Widget.bCollapsed) return;
		const auto Policy = Widget.GetClipping();
		const auto Size = Geometry.GetLocalSize();
		const bool Overflow = Policy == EMonaClipping::OnDemand
			&& (Widget.Desired.x > Size.x || Widget.Desired.y > Size.y);
		if (Policy == EMonaClipping::ClipToBounds || Overflow || Popup.get() == &Widget)
			Geometry.PaintClip = Geometry.Clip;

		// An inheriting container outside its own hit area can still arrange a
		// visible descendant. Only an empty clipping zone prunes the subtree.
		if (Geometry.PaintClip.Min.x >= Geometry.PaintClip.Max.x || Geometry.PaintClip.Min.y >= Geometry.PaintClip.Max.y) return;
		if (Geometry.IsArranged())
		{
			Widget.ArrangementIndex = Entries.size();
			Entries.push_back({Widget.weak_from_this(), Geometry});
		}
		Widget.OnArrangeChildren(Geometry.Bounds, {[&](MWidget& Child, FMonaRect ChildBounds) {
			if (Child.GetParent().get() == &Widget) Arrange(Child, Geometry.MakeChild(ChildBounds));
		}});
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
		if (!Path.empty() && Path.back().Widget != Content && (Purpose == EPathPurpose::Focus || Path.back().Widget != Popup))
			return {};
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
		bPaint = true;
		FMonaEventRouter::Transition(Previous, Next, Notify);
	}

	auto FMonaWidgetRoot::ChangeHover(const FWidgetPath& Next) -> void
	{
		ChangePath(Hover, Next, [](const FMonaArrangedWidget& Node, bool Inside) {
			Node.Widget->bHovered = Inside;
			Node.Widget->OnHoverChanged(Inside);
		});
	}

	auto FMonaWidgetRoot::ChangeDragTarget(const FWidgetPath& Next) -> void
	{
		// Layout can change the zone even if the leaf remains the same.
		DragHandler.reset();
		bDragOverDirty = true;
		ChangePath(DragTarget, Next, [this](const FMonaArrangedWidget& Node, bool Inside) {
			const auto Routed = Session.Event.ForWidget(Node.Geometry);
			if (Inside) Node.Widget->OnDragEnter(Routed);
			else Node.Widget->OnDragLeave(Routed);
		});
	}

	auto FMonaWidgetRoot::RefreshLayout() -> void
	{
		do
		{
			if (Style != RequestedStyle())
			{
				Style = RequestedStyle();
				if (Content) Content->RefreshStyle();
				if (Popup) Popup->RefreshStyle();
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
		} while (bLayout || !DirtyLeaves.empty() || bRefreshHover || Style != RequestedStyle());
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
		if (bLayout) return;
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
		while (bLayout || !DirtyLeaves.empty())
		{
			bTraversing = true;
			Measure();
			if (!bLayout)
			{
				bTraversing = false;
				return;
			}

			Entries.clear();
			if (Content) Arrange(*Content, Surface);
			if (auto Owner = Anchor.lock(); Owner && Popup)
			{
				const auto AnchorGeometry = Owner->GetArrangedGeometry();
				if (AnchorGeometry.IsArranged())
					Arrange(*Popup, Surface.MakeChild(PlacePopup(AnchorGeometry.Clip, Popup->Desired, Surface.GetLocalSize())));
			}
			HitGrid.Rebuild(Surface.GetLocalSize(), Entries);
			bRefreshHover = true;
			bLayout = false;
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
			if (!bLayout && Popup && !Popup->GetArrangedGeometry().IsArranged()) ClosePopup();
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

	auto FMonaWidgetRoot::Update() -> std::shared_ptr<const FMonaWindowElementList>
	{
		float DeltaSeconds = 0;
		if (IsDragDropping())
			DeltaSeconds = std::chrono::duration<float>(std::chrono::steady_clock::now() - LastDragUpdate).count();
		return Update(DeltaSeconds);
	}

	auto FMonaWidgetRoot::Update(float DeltaSeconds) -> std::shared_ptr<const FMonaWindowElementList>
	{
		if (bTraversing || bDispatch) return Snapshot;
		LastPaint = {};
		if (!bPaint && Style == RequestedStyle() && !IsDragDropping()) return Snapshot;
		RefreshLayout();
		if (IsDragDropping()) UpdateDrag(DeltaSeconds);
		if (!bPaint) return Snapshot;
		bTraversing = true;
		auto Output = std::make_shared<FMonaWindowElementList>();
		if (Snapshot) Output->reserve(Snapshot->size());
		LastPaint = {Entries.size(), 0, true};
		for (const auto& Entry : Entries)
			if (auto Widget = Entry.Widget.lock())
			{
				++LastPaint.Painted;
				Widget->OnPaint(*Output, Entry.Geometry.Bounds, Entry.Geometry.PaintClip);
			}
		if (auto Handler = DragHandler.lock())
		{
			const auto Geometry = Handler->GetArrangedGeometry();
			Handler->OnPaintDragOver(*Output, Geometry.Bounds, Geometry.Clip);
		}
		if (IsDragDropping() && PointerPixels)
			Session.Event.Operation->OnPaint(*Output, Session.Event.Pointer.Position, Surface.Clip);
		Snapshot = std::move(Output);
		bPaint = false;
		bTraversing = false;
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

	auto FMonaWidgetRoot::FHitTestGrid::Rebuild(FVector2f Extent, std::span<const FEntry> Layout) -> void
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
			for (auto It = Entries.rbegin(); It != Entries.rend(); ++It)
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
		Take(Click.Target);
		auto Captor = Capture.Take(Subtree);
		auto Focused = Focus.Take(Subtree);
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
			else if (DragTarget.Contains(Subtree)) ChangeDragTarget(BuildPath(Subtree->GetParent(), EPathPurpose::Hit));
		}
		if (!Subtree) ChangeHover({});
		else if (Hover.Contains(Subtree)) ChangeHover(BuildPath(Subtree->GetParent(), EPathPurpose::Hit));
		if (Captor) bRefreshHover = bPaint = true;
		if (Captor) Captor->OnInput({.Type = EMonaInput::CaptureLost, .Geometry = Captor->GetArrangedGeometry()});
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
		Click = {};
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
		Click = {};
		if (IsDragDropping()) return CancelDragDrop();
		DragOrigin.reset();
		auto Captor = GetCapture();
		if (!Captor) return;
		Capture.Assign({});
		bRefreshHover = bPaint = true;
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
		if (Previous == Next) return true;
		if (Click.Released || Click.Double) Click = {};
		const auto Version = ++FocusVersion;
		FocusCause = Cause;
		Focus.Assign(NextPath);
		bPaint = true;
		if (Previous && Previous == Anchor.lock()) Previous->DismissPopup();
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
		if (auto Owner = Anchor.lock(); Owner && Event.Type == EMonaInput::Down && !std::ranges::contains(Path, Owner, &FMonaArrangedWidget::Widget)
			&& !Popup->GetArrangedClip().Contains(Event.Position))
		{
			Click = {};
			ClosePopup();
			FlushEdits();
			return true;
		}

		// Snapshot the initiating scope before a focused control can redirect activation.
		std::shared_ptr<const FMonaUICommandList> Commands;
		if (Event.Type == EMonaInput::KeyDown && !OldCapture && !Popup)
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
		if (OldCapture != GetCapture()) bRefreshHover = bPaint = true;
		// A handled edit, a redirected focus or a captured gesture owns this key.
		if ((Event.Type == EMonaInput::KeyDown || Event.Type == EMonaInput::Action)
			&& !OldCapture && SourceVersion == FocusVersion)
		{
			const auto Direction = Reply.bHandled ? Reply.Navigation : Event.GetNavigation();
			if (Direction != EMonaNavigation::None) return Navigate(Direction, Event.Source) || Reply.bHandled;
			if (!Reply.bHandled && Commands && !GetCapture() && !Popup)
				return Commands->DispatchChord({Event.Key, Event.Mods}, Event.bRepeat, [this, SourceVersion, &Current] {
					return FocusVersion == SourceVersion && !GetCapture() && !Popup && !IsDragDropping()
						&& (!Current || Current());
				}) != EMonaCommandResult::Absent;
		}
		return Reply.bHandled;
	}
}
