#pragma once

#include "CoreMinimal.h"

#include "Widgets/MWidget.h"

namespace Durin
{
	// One application-thread surface. Paint snapshots contain no widget references.
	class FMonaWidgetRoot
	{
	public:
		FMonaWidgetRoot() = default;
		DURIN_NONCOPYABLE(FMonaWidgetRoot)
		MONACORE_API ~FMonaWidgetRoot();
		MONACORE_API auto SetContent(std::shared_ptr<MWidget> Widget) -> bool;
		MONACORE_API auto SetSurface(FVector2f LogicalExtent, float PixelScale) -> bool;
		// Coalesce requests until the next layout or publication boundary.
		auto SetStyleSet(std::shared_ptr<const FMonaStyleSet> Value) -> void { RequestedStyle = std::move(Value); }
		MONACORE_API auto Update() -> std::shared_ptr<const FMonaPaintList>;
		// Hosts with a frame clock can supply elapsed seconds explicitly.
		MONACORE_API auto Update(float DeltaSeconds) -> std::shared_ptr<const FMonaPaintList>;
		auto GetSnapshot() const -> std::shared_ptr<const FMonaPaintList> { return Snapshot; }
		// Visible entries from the last arrangement, including the root and popup.
		auto GetArrangedWidgetCount() const -> size_t { return Entries.size(); }
		MONACORE_API auto Pick(FVector2f Pixels) -> std::shared_ptr<MWidget>;
		// Pointer positions enter in physical pixels and reach widgets in logical units.
		MONACORE_API auto Dispatch(FMonaInput Event) -> bool;
		MONACORE_API auto Navigate(EMonaNavigation Direction, EMonaInputSource Source = EMonaInputSource::Direct) -> bool;
		MONACORE_API auto PointerLeave() -> void;
		MONACORE_API auto LoseCapture() -> void;
		auto IsDragDropping() const -> bool { return Drag.Operation != nullptr; }
		MONACORE_API auto CancelDragDrop() -> void;
		MONACORE_API auto CancelInteraction() -> void;
		MONACORE_API auto SetFocus(const std::shared_ptr<MWidget>& Target) -> bool;
		auto GetFocusCause() const -> EMonaFocusCause { return FocusCause; }
		auto GetFocus() const -> std::shared_ptr<MWidget> { return Focus.lock(); }
		auto GetCapture() const -> std::shared_ptr<MWidget> { return Capture.lock(); }

	private:
		friend class MWidget;
		struct FEntry
		{
			MWidget* Widget;
			FMonaRect Bounds;
			FMonaRect Clip;
		};

		auto FlushEdits() -> void;
		// Leaf first, valid only while the current tree is stable.
		using FFocusPath = std::vector<std::shared_ptr<MWidget>>;
		auto ResolveFocusPath(const std::shared_ptr<MWidget>& Target) const -> FFocusPath;
		auto FindSequential(const FFocusPath& Path, MWidget& Scope, bool Reverse, bool Wrap) const -> MWidget*;
		auto FindDirectional(MWidget& Source, MWidget& Scope, EMonaNavigation Direction, bool Wrap) const -> MWidget*;
		auto ChangeFocus(const std::shared_ptr<MWidget>& Next, EMonaFocusCause Cause,
			EMonaInputSource Source = EMonaInputSource::Direct) -> bool;
		auto ClosePopup() -> void;
		auto LoseOwnership(const MWidget* Subtree) -> void;
		auto RefreshLayout() -> void;
		auto ArrangeTree() -> void;
		auto RevealFocus(const FFocusPath& Path) -> void;
		auto RevealPath(const FFocusPath& Path, size_t First, FMonaRect Target) -> bool;
		auto FindVertical(const FFocusPath& Path, MWidget& Scope, EMonaNavigation Direction, MWidget*& Found) -> bool;
		uint64 RevealVersion = 0;
		size_t RevealBudget = 0;
		auto DetectDrag(const FMonaInput& Event) -> bool;
		auto RouteDrag(const FMonaInput& Event) -> void;
		auto ChangeDragTarget(std::shared_ptr<MWidget> Next) -> void;
		auto FinishDrag(bool Cancelled) -> void;
		std::optional<FVector2f> DragOrigin;
		FMonaDragDropEvent Drag;
		std::weak_ptr<MWidget> DragTarget, DragHandler;
		std::chrono::steady_clock::time_point LastDragUpdate{};
		bool bDragOverDirty = false;
		auto UpdateDrag(float DeltaSeconds) -> void;
		auto ChangeHover(std::shared_ptr<MWidget> Next) -> void;
		auto EligibleHit(FVector2f Position) const -> std::shared_ptr<MWidget>;
		auto Measure() -> void;
		auto Arrange(MWidget& Widget, FMonaRect Bounds, FMonaRect ParentClip) -> void;
		auto Hit(FVector2f Position) const -> std::shared_ptr<MWidget>;

		std::shared_ptr<MWidget> Content;
		std::shared_ptr<const FMonaStyleSet> Style, RequestedStyle;
		std::shared_ptr<MWidget> Popup;
		std::weak_ptr<MWidget> Anchor;
		MWidget::FPlacement PlacePopup = nullptr;
		std::weak_ptr<MWidget> Hover;
		std::optional<FVector2f> PointerPixels;
		bool bRefreshHover = false;
		uint64 FocusVersion = 0;
		EMonaFocusCause FocusCause = EMonaFocusCause::Direct;
		std::weak_ptr<MWidget> Focus;
		std::weak_ptr<MWidget> Capture;
		// Track invalidation across deferred detach, reattach and host cancellation.
		std::weak_ptr<MWidget> Requester;
		std::vector<FEntry> Entries;
		std::vector<std::shared_ptr<MWidget>> DynamicParents;
		std::vector<MWidget*> DirtyLeaves;
		std::shared_ptr<const FMonaPaintList> Snapshot;
		// Focus requests must be revocable even if the same row is immediately recycled.
		std::deque<std::variant<std::function<void()>, std::weak_ptr<MWidget>>> Pending;
		FVector2f Extent{};
		float Scale = 1;
		bool bLayout = true;
		bool bMeasure = true;
		bool bPaint = true;
		bool bTraversing = false;
		bool bDispatch = false;
		bool bFlushing = false;
	};
}
