#pragma once

#include "CoreMinimal.h"

#include "Widgets/MonaInvalidationRoot.h"

namespace Durin
{
	// Shared by roots in one UI domain. Only the publisher holds mutable access.
	struct FMonaStyleSource
	{
		std::shared_ptr<const FMonaStyleSet> Current;
	};

	// Pinned for one route. Weak paths store only widget identity.
	struct FMonaArrangedWidget
	{
		std::shared_ptr<MWidget> Widget;
		FMonaGeometry Geometry;
	};

	// One gesture per primary pointer. The host outlives its participating roots.
	class FMonaDragDropSession
	{
	public:
		FMonaDragDropSession() = default;
		DURIN_NONCOPYABLE(FMonaDragDropSession)
		auto IsActive() const -> bool { return Event.Operation != nullptr; }

	private:
		friend class FMonaWidgetRoot;
		friend struct FMonaEventRouter;
		FMonaDragDropEvent Event;
		const FMonaWidgetRoot* Target = nullptr; // Identity only. Never dereferenced.
	};

	enum class EMonaPopupType { Menu, SubMenu, ToolTip };

	// Bounds are owner-local. Draw elements are relative to the popup client origin.
	struct FMonaPopupLayer
	{
		FMonaRect Bounds;
		std::shared_ptr<const FMonaWindowElementList> Elements;
		// Stable across paints, unique per menu push within a root. Zero for hints.
		uint64 MenuId = 0;
	};

	MONACORE_API auto CalculatePopupWindowPosition(FMonaRect Anchor, FVector2f Desired,
		FMonaRect WorkArea, EMonaPopupType Type) -> FMonaRect;

	// One application-thread surface. Paint snapshots contain no widget references.
	class FMonaWidgetRoot
	{
	public:
		FMonaWidgetRoot() = default;
		explicit FMonaWidgetRoot(FMonaDragDropSession& InSession) : Session(InSession) {}
		DURIN_NONCOPYABLE(FMonaWidgetRoot)
		MONACORE_API ~FMonaWidgetRoot();
		MONACORE_API auto SetContent(std::shared_ptr<MWidget> Widget) -> bool;
		MONACORE_API auto SetSurface(FVector2f LogicalExtent, float PixelScale) -> bool;
		// No external work area means the popup shares this surface.
		MONACORE_API auto SetPopupWorkArea(std::optional<FMonaRect> Area) -> void;
		auto GetPopupWorkArea() const -> std::optional<FMonaRect> { return PopupWorkArea; }
		auto GetPopupAnchor() const -> std::shared_ptr<MWidget> { return Menus.Host(); }
		auto GetMenuCount() const -> size_t { return Menus.Stack.size(); }
		auto GetPopupLayer(size_t Depth = 0) const -> FMonaPopupLayer
		{
			return Depth < GetMenuCount() ? Menus.Stack[Depth].Layer : FMonaPopupLayer{};
		}
		// Coalesce requests until the next layout or publication boundary.
		auto SetStyleSet(std::shared_ptr<const FMonaStyleSet> Value) -> void
		{
			SetStyleSource(Value ? std::make_shared<FMonaStyleSource>(std::move(Value)) : nullptr);
		}
		auto SetStyleSource(std::shared_ptr<const FMonaStyleSource> Source) -> void { StyleSource = std::move(Source); }
		// A frame can require several layout/paint updates but only one widget tick.
		MONACORE_API auto TickWidgets() -> void;
		MONACORE_API auto Update() -> std::shared_ptr<const FMonaWindowElementList>;
		// TimeSeconds shares the monotonic clock used by Dispatch. DeltaSeconds drives drag scrolling.
		MONACORE_API auto Update(float DeltaSeconds, std::optional<double> TimeSeconds = {}) -> std::shared_ptr<const FMonaWindowElementList>;
		// Differential reference. Request before Update, outside traversal or dispatch.
		MONACORE_API auto RequestFullRebuild() -> void;
#if !DURIN_BUILD_SHIPPING
		MONACORE_API auto EnableTracing(bool Enabled) -> void;
		MONACORE_API auto TakeTrace() -> std::deque<FMonaTraceEntry>;
		MONACORE_API auto Inspect(FVector2f Pixels) -> std::vector<FMonaWidgetInspection>;
#endif
		auto GetInvalidationFallbackCount() const -> uint64 { return Invalidation.GetFallbackCount(); }
		auto GetLastPaintStats() const -> FMonaPaintStats { return Publisher.LastPaint; }
		// Borrowed until the next update. Composited lists do not share the root's ranges.
		auto GetCachedElementLists(const FMonaWindowElementList& List) const -> std::span<const FMonaCachedElementList>
		{
			if (&List != Publisher.CachedElements.Snapshot.get()) return {};
			return Publisher.CachedElements.Lists;
		}
		auto GetSnapshot() const -> std::shared_ptr<const FMonaWindowElementList> { return Publisher.CachedElements.Snapshot; }
		auto GetPublishedStyle() const -> const FMonaStyleSet* { return Style.get(); }
		auto GetStyleSource() const -> const std::shared_ptr<const FMonaStyleSource>& { return StyleSource; }
		struct FToolTipTarget
		{
			std::shared_ptr<MWidget> Widget;
			uint64 Generation;
			FVector2f Position;
			FMonaGeometry Surface;
		};
		MONACORE_API auto GetToolTipTarget() const -> std::optional<FToolTipTarget>;
		// Visible entries from the last arrangement, including the root and popup.
		auto GetArrangedWidgetCount() const -> size_t { return Invalidation.Widgets.Proxies.size(); }
		MONACORE_API auto Pick(FVector2f Pixels) -> std::shared_ptr<MWidget>;
		// Eligible leaf first. The returned snapshot is independent of pointer capture.
		MONACORE_API auto GetBubblePath(FVector2f Pixels) -> std::vector<FMonaArrangedWidget>;
		// Pointer positions enter in physical pixels and reach widgets in logical units.
		// The host supplies desktop units. Direct dispatch uses pixels and a monotonic clock.
		auto SetDoubleClickSettings(double Interval, FVector2f HalfExtent) -> void
		{
			DoubleClickInterval = Interval;
			DoubleClickHalfExtent = HalfExtent;
		}
		MONACORE_API auto Dispatch(FMonaInput Event, std::optional<double> TimeSeconds = {}) -> bool;
		MONACORE_API auto Navigate(EMonaNavigation Direction, EMonaInputSource Source = EMonaInputSource::Direct) -> bool;
		MONACORE_API auto PointerLeave() -> void;
		MONACORE_API auto LoseCapture() -> void;
		auto IsDragDropping() const -> bool { return Session.Target == this; }
		// Withdraw the old path before the destination processes its first pointer sample.
		MONACORE_API auto TransferDragTo(FMonaWidgetRoot& Destination, FMonaInput Leaving) -> bool;
		MONACORE_API auto CancelDragDrop() -> void;
		MONACORE_API auto CancelInteraction() -> void;
		MONACORE_API auto SetFocus(const std::shared_ptr<MWidget>& Target) -> bool;
		auto GetFocusCause() const -> EMonaFocusCause { return FocusCause; }
		auto GetFocus() const -> std::shared_ptr<MWidget> { return Focus.Leaf(); }
		auto GetCapture() const -> std::shared_ptr<MWidget> { return Capture.Leaf(); }

	private:
		friend class MWidget;
		friend class MContainerWidget;
		friend struct FMonaEventRouter;
		// An object can be remounted on the same surface before a callback returns.
		struct FAttachment
		{
			explicit FAttachment(MWidget& Widget) : Weak(Widget.weak_from_this()), Generation(Widget.MountGeneration) {}
			auto Pin() const -> std::shared_ptr<MWidget>
			{
				auto Widget = Weak.lock();
				return Widget && Widget->MountGeneration == Generation ? Widget : nullptr;
			}
			std::weak_ptr<MWidget> Weak;
			uint64 Generation;
		};
		auto FlushEdits() -> void;
		// Leaf first, valid only while the current tree is stable.
		using FWidgetPath = std::vector<FMonaArrangedWidget>;
		// Subtree edits revoke these paths before reparenting, even on immediate row reuse.
		struct FWeakWidgetPath
		{
			std::vector<FAttachment> Nodes;
			auto Leaf() const -> std::shared_ptr<MWidget> { return Nodes.empty() ? nullptr : Nodes.front().Pin(); }
			auto Contains(const MWidget* Widget) const -> bool;
			auto Assign(const FWidgetPath& Path) -> void;
			auto Pin() const -> FWidgetPath;
			auto Take(const MWidget* Subtree) -> std::shared_ptr<MWidget>;
		};
		enum class EPathPurpose : uint8 { Hit, Focus, Capture };
		auto BuildPath(const std::shared_ptr<MWidget>& Target, EPathPurpose Purpose) const -> FWidgetPath;
		auto FocusPath() const -> FWidgetPath;
		auto ChangePath(FWeakWidgetPath& Current, const FWidgetPath& Next, auto&& Notify) -> void;
		auto FindSequential(const FWidgetPath& Path, MWidget& Scope, bool Reverse, bool Wrap) const -> MWidget*;
		auto FindDirectional(MWidget& Source, MWidget& Scope, EMonaNavigation Direction, bool Wrap) const -> MWidget*;
		auto ChangeFocus(const std::shared_ptr<MWidget>& Next, EMonaFocusCause Cause,
			EMonaInputSource Source = EMonaInputSource::Direct) -> bool;
		// One active ancestor chain per focus root, shared by both presentation methods.
		struct FMonaMenuStack
		{
			struct FMenu
			{
				std::weak_ptr<MWidget> Anchor;
				std::shared_ptr<MWidget> Content;
				uint64 Id = 0;
				size_t Start = 0;
				FMonaPopupLayer Layer;
				std::optional<double> HoverOpenedAt;
			};
			std::vector<FMenu> Stack;
			uint64 LastMenuId = 0;
			std::weak_ptr<MWidget> PendingRow;
			double Deadline = 0;
			std::optional<double> LastScreenX;
			double DeltaX = 0;
			double MoveTime = 0;
			std::optional<double> HoverOpenTime;
			auto RequestToggle(const std::shared_ptr<MWidget>& Row, float PointerX) -> void;
			auto UpdatePending(FMonaWidgetRoot& Root, double Now) -> void;
			auto Host() const -> std::shared_ptr<MWidget> { return Stack.empty() ? nullptr : Stack.front().Anchor.lock(); }
			auto Find(const MWidget* Anchor) const -> size_t;
			auto IsPeer(const std::shared_ptr<MWidget>& Candidate) const -> bool;
			auto InsertionIndex(const std::shared_ptr<MWidget>& Anchor) const -> std::optional<size_t>;
			auto Push(FMonaWidgetRoot& Root, const std::shared_ptr<MWidget>& Anchor, const std::shared_ptr<MWidget>& Content) -> void;
			auto DismissFrom(FMonaWidgetRoot& Root, size_t Depth) -> void;
			auto DismissAll(FMonaWidgetRoot& Root) -> void { DismissFrom(Root, 0); }
		};
		auto LoseOwnership(const MWidget* Subtree) -> void;
		auto RefreshLayout() -> void;
		auto RequestRevealFocus(const FWidgetPath& Path) -> void;
		auto RevealFocus(const FWidgetPath& Path) -> void;
		auto RevealPath(const FWidgetPath& Path, size_t First, FMonaRect Target) -> bool;
		auto FindVertical(const FWidgetPath& Path, MWidget& Scope, EMonaNavigation Direction, MWidget*& Found) -> bool;
		uint64 RevealVersion = 0;
		size_t RevealBudget = 0;
		auto DetectDrag(const FMonaInput& Event) -> bool;
		auto RouteDrag(const FMonaInput& Event) -> void;
		auto ChangeDragTarget(const FWidgetPath& Next) -> void;
		auto FinishDrag(bool Cancelled) -> void;
		std::optional<FVector2f> DragOrigin;
		FMonaDragDropSession LocalSession;
		FMonaDragDropSession& Session = LocalSession;
		FWeakWidgetPath DragTarget;
		std::weak_ptr<MWidget> DragHandler;
		std::chrono::steady_clock::time_point LastDragUpdate{};
		bool bDragOverDirty = false;
		bool bDragPaintDirty = false;
		auto UpdateDrag(float DeltaSeconds) -> void;
		auto ChangeHover(const FWidgetPath& Next) -> void;

		std::shared_ptr<MWidget> Content;
		std::shared_ptr<const FMonaStyleSet> Style;
		std::shared_ptr<const FMonaStyleSource> StyleSource;
		auto RequestedStyle() const -> const std::shared_ptr<const FMonaStyleSet>&
		{
			static const std::shared_ptr<const FMonaStyleSet> Empty;
			return StyleSource ? StyleSource->Current : Empty;
		}
		FMonaMenuStack Menus;
		std::optional<FMonaRect> PopupWorkArea;
		// One primary pointer per root. Never retain a row across recycling.
		struct FClick
		{
			std::weak_ptr<MWidget> Target;
			FVector2d Position{};
			double Time = 0;
			bool Released = false;
			bool Double = false;
		};
		FClick Click;
		double DoubleClickInterval = .5;
		FVector2f DoubleClickHalfExtent{2.f, 2.f};
		FWeakWidgetPath Hover;
		std::weak_ptr<MWidget> ToolTipTarget;
		uint64 ToolTipGeneration = 0;
		bool bQueryToolTip = false;
		auto ClearToolTipTarget() -> void
		{
			ToolTipTarget.reset();
			bQueryToolTip = false;
			++ToolTipGeneration;
		}
		uint8 PressedButtons = 0;
		auto ToolTipInput(const FMonaInput& Event) -> void;
		std::optional<FVector2f> PointerPixels;
		auto CaptureChanged(const std::shared_ptr<MWidget>& Previous) -> void;
		bool bRefreshHover = false;
		uint64 FocusVersion = 0;
		EMonaFocusCause FocusCause = EMonaFocusCause::Direct;
		FWeakWidgetPath Focus;
		FWeakWidgetPath Capture;
		// Track invalidation across deferred detach, reattach and host cancellation.
		std::weak_ptr<MWidget> Requester;
		FMonaInvalidationRoot Invalidation;
		// A callback may invalidate its own measurement. Consume once per layout boundary.
		struct FDeferredInvalidation
		{
			FAttachment Widget;
			EMonaInvalidateWidgetReason Reason;
		};
		std::vector<FDeferredInvalidation> DeferredInvalidations;
		struct FArrangement
		{
			auto Arrange(FMonaWidgetRoot& Root) -> void;
			auto Hit(const FMonaWidgetRoot& Root, FVector2f Position) const -> std::shared_ptr<MWidget>;
			size_t PopupStart = 0;
			std::vector<FAttachment> DynamicParents;
			// Cells contain indices in paint order, never widget owners.
			struct FHitTestGrid
			{
				std::vector<std::vector<size_t>> Cells;
				size_t Columns = 0;
				auto Rebuild(FVector2f Extent, std::span<const FMonaWidgetProxy> Layout) -> void;
				auto Cell(FVector2f Position) const -> size_t;
			} HitGrid;
		} Arrangement;

		struct FUpdateDriver
		{
			using FAttributeWidgets = std::vector<FAttachment>;
			auto EditAttributeWidgets() -> FAttributeWidgets&;
			auto Tick() -> void;
			auto Evaluate() -> void;
			std::vector<FAttachment> TickableWidgets;
			std::vector<FAttachment> RefreshRequests;
			std::shared_ptr<FAttributeWidgets> AttributeWidgets = std::make_shared<FAttributeWidgets>();
			std::optional<double> LastTick;
			bool bTicking = false;
			bool bUpdatingWidgets = false;
		} Driver;

		struct FPaintPublisher
		{
			auto Publish(FMonaWidgetRoot& Root) -> std::shared_ptr<const FMonaWindowElementList>;
			FMonaCachedElementData CachedElements;
			FMonaPaintStats LastPaint;
		} Publisher;

		// Focus requests must be revocable even if the same row is immediately recycled.
		std::deque<std::variant<std::function<void()>, std::weak_ptr<MWidget>>> Pending;
		FMonaGeometry Surface;
		bool bTraversing = false;
		bool bDispatch = false;
		bool bFlushing = false;
	};
}
