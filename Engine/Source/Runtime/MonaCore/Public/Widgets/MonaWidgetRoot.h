#pragma once

#include "CoreMinimal.h"

#include "Widgets/MonaInvalidationRoot.h"
#include "Application/MonaApplicationBase.h"
#include "Framework/Application/MenuStack.h"

namespace Durin
{
	// Shared by roots in one UI domain. Only the publisher holds mutable access.
	struct FMonaStyleSource
	{
		std::shared_ptr<const FMonaStyleSet> Current;
	};

	enum class EMonaWakeReason : uint32
	{
		Request = 1, Timer = 2, Tick = 4, Sample = 8, Input = 16,
		Geometry = 32, Viewport = 64, Invalidation = 128
	};

	struct FMonaWakeSchedule
	{
		uint32 Causes = 0;
		std::optional<double> Deadline;
		auto Add(EMonaWakeReason Reason) -> void { Causes |= uint32(Reason); }
		auto Has(EMonaWakeReason Reason) const -> bool { return (Causes & uint32(Reason)) != 0; }
		auto Include(double Time) -> void { if (!Deadline || Time < *Deadline) Deadline = Time; }
		auto Merge(const FMonaWakeSchedule& Other) -> void
		{
			Causes |= Other.Causes;
			if (Other.Deadline) Include(*Other.Deadline);
		}
		// Continuous frame work must not turn a throttled host into a polling loop.
		auto LimitWait(double Now, double Budget) const -> double
		{
			return Deadline ? std::clamp(*Deadline - Now, 0., Budget) : Budget;
		}
		auto NeedsUpdate() const -> bool { return (Causes & ~uint32(EMonaWakeReason::Viewport)) != 0; }
	};

	// One application-thread surface. Paint snapshots contain no widget references.
	class FMonaWidgetRoot
	{
	public:
		MONACORE_API FMonaWidgetRoot();
		explicit FMonaWidgetRoot(std::function<double()> InClock) : FMonaWidgetRoot() { Clock = std::move(InClock); }
		MONACORE_API auto GetCurrentTime() const -> double;
		auto SetWindowVisible(bool Visible) -> void
		{
			if (std::exchange(bWindowVisible, Visible) != Visible && Visible) Requests.Add(EMonaWakeReason::Geometry);
		}
		MONACORE_API auto GetWakeSchedule(double Now) const -> FMonaWakeSchedule;
		MONACORE_API auto PumpActiveTimers(double Now) -> void;
		MONACORE_API auto ScheduleOnce(MWidget& Owner, double Deadline, std::function<void(double)> Callback)
			-> FMonaActiveTimerHandle;
		explicit FMonaWidgetRoot(FMonaApplicationBase& InSession) : Session(InSession) {}
		DURIN_NONCOPYABLE(FMonaWidgetRoot)
		MONACORE_API ~FMonaWidgetRoot();
		MONACORE_API auto SetContent(std::shared_ptr<MWidget> Widget) -> bool;
		MONACORE_API auto SetSurface(FVector2f LogicalExtent, float PixelScale) -> bool;
		// No external work area means the popup shares this surface.
		MONACORE_API auto SetPopupWorkArea(std::optional<FMonaRect> Area) -> void;
		auto GetPopupWorkArea() const -> std::optional<FMonaRect> { return AllowsNativeMenus() ? PopupWorkArea : std::nullopt; }
		MONACORE_API auto SetDesktopGeometry(const std::shared_ptr<MWindow>& Window, FVector2d Origin, float Scale) -> void;
		auto GetSummonLocation() const -> std::optional<FVector2d>
		{
			if (GetMenuCount() && Menus.Stack.front()->Summon) return Menus.Stack.front()->Summon->Location;
			return {};
		}
		auto AllowsNativeMenus() const -> bool
		{
			return !GetMenuCount() || Menus.Stack.front()->RequestedMethod != EPopupMethod::UseCurrentWindow;
		}
		MONACORE_API auto SetMenuWindow(size_t Depth, const std::shared_ptr<MWindow>& Window) -> void;
		auto GetPopupAnchor() const -> std::shared_ptr<MWidget> { return Menus.Owner == this ? Menus.Host() : nullptr; }
		auto GetMenuCount() const -> size_t { return Menus.Owner == this ? Menus.Stack.size() : 0; }
		auto GetPopupLayer(size_t Depth = 0) const -> FMonaPopupLayer
		{
			return Depth < GetMenuCount() ? Menus.Stack[Depth]->Layer : FMonaPopupLayer{};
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
		MONACORE_API auto Inspect(FVector2f Pixels) -> std::vector<FMonaWidgetInspection>;
#endif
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
		auto GetApplication() -> FMonaApplicationBase& { return Session; }
		MONACORE_API auto DispatchInput(FMonaInputId Id, const FMonaInputPayload& Payload) -> bool;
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
		MONACORE_API auto GetUserFocus(uint32 UserIndex) const -> std::shared_ptr<MWidget>;
		MONACORE_API auto SetUserFocus(uint32 UserIndex, const std::shared_ptr<MWidget>& Target) -> bool;
		MONACORE_API auto GetPointerCapture(FMonaInputId Id) const -> std::shared_ptr<MWidget>;
		MONACORE_API auto ReleasePointer(FMonaInputId Id) -> void;
		auto GetFocusCause() const -> EMonaFocusCause { return User().FocusCause; }
		auto GetFocus() const -> std::shared_ptr<MWidget> { return User().Focus.Leaf(); }
		auto GetCapture() const -> std::shared_ptr<MWidget> { return Pointer().Capture.Leaf(); }

	private:
		friend class MWidget;
		friend class MContainerWidget;
		friend class FMenuStack;
		friend class FMonaUser;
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
		auto LoseOwnership(const MWidget* Subtree) -> void;
		auto RefreshLayout() -> void;
		auto RequestRevealFocus(const FWidgetPath& Path) -> void;
		auto RevealFocus(const FWidgetPath& Path) -> void;
		auto RevealPath(const FWidgetPath& Path, size_t First, FMonaRect Target) -> bool;
		auto FindInScrollOwner(const FWidgetPath& Path, MWidget& Scope, EMonaNavigation Direction, MWidget*& Found) -> bool;
		auto DetectDrag(const FMonaInput& Event) -> bool;
		auto RouteDrag(const FMonaInput& Event) -> void;
		auto ChangeDragTarget(const FWidgetPath& Next) -> void;
		auto FinishDrag(bool Cancelled) -> void;
		std::unique_ptr<FMonaApplicationBase> LocalSession;
		FMonaApplicationBase& Session;
		FWeakWidgetPath DragTarget;
		std::weak_ptr<MWidget> DragHandler;
		FMonaActiveTimerHandle DragTimer;
		auto StartDragTimer() -> void;
		float DragDelta = 0;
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
		std::weak_ptr<MWindow> HostWindow;
		FVector2d DesktopOrigin{};
		float DesktopScale = 1.f;
		FMenuStack& Menus = Session.GetMenuStack();
		auto MenuEntries() const { return std::span(Menus.Stack).first(GetMenuCount()); }
		auto DesktopUser() const -> FMonaUser& { return Session.Users[0]; }
		std::optional<FMonaRect> PopupWorkArea;
		// Never retain a row across recycling.
		struct FClick
		{
			std::weak_ptr<MWidget> Target;
			FVector2d Position{};
			double Time = 0;
			bool Released = false;
			bool Double = false;
		};
		double DoubleClickInterval = .5;
		FVector2f DoubleClickHalfExtent{2.f, 2.f};
		auto ClearToolTipTarget() -> void
		{
			if (DesktopUser().TipOwner == this) DesktopUser().ClearToolTip();
		}
		auto CaptureChanged(const std::shared_ptr<MWidget>& Previous) -> void;
		bool bRefreshHover = false;
		struct FUserState
		{
			uint64 FocusVersion = 0, RevealVersion = 0;
			size_t RevealBudget = 0;
			EMonaFocusCause FocusCause = EMonaFocusCause::Direct;
			FWeakWidgetPath Focus;
		};
		static constexpr float DragTriggerDistance = 5.f;
		struct FPointerState
		{
			FWeakWidgetPath Capture, Hover;
			FClick Click;
			struct FContextPress
			{
				std::weak_ptr<MWidget> Target;
				FVector2f Origin{};
				EKeyModFlags Mods = EKeyModFlags::None;
			} ContextPress;
			std::optional<FVector2f> PointerPixels, DragOrigin;
			uint8 PressedButtons = 0;
			uint64 CaptureVersion = 0;
		};
		FMonaInputId ActiveId{};
		mutable std::map<uint32, FUserState> Users;
		mutable std::map<FMonaInputId, FPointerState> Pointers;
		auto User() const -> FUserState& { return Users[ActiveId.User]; }
		auto Pointer() const -> FPointerState& { return Pointers[ActiveId]; }
		struct FInputScope
		{
			FMonaWidgetRoot& Root;
			FMonaInputId Saved;
			FInputScope(FMonaWidgetRoot& InRoot, FMonaInputId Id) : Root(InRoot), Saved(std::exchange(Root.ActiveId, Id)) {}
			~FInputScope() { Root.ActiveId = Saved; }
		};
		uint64 HostVersion = 0;
		auto SetCapturePath(const FWidgetPath& Path) -> bool;
		auto LoseCurrentOwnership(const MWidget* Subtree) -> void;
		auto RefreshPointer() -> void;
		auto ReleaseInvisibleCaptures(const MWidget& Widget) -> void;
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
				auto Move(size_t Index, FMonaRect Old, FMonaRect New) -> void;
				auto Cell(FVector2f Position) const -> size_t;
			} HitGrid;
		} Arrangement;

		std::function<double()> Clock;
		FMonaWakeSchedule Requests;
		bool bWindowVisible = true;
		using FTimer = FMonaActiveTimerHandle::FTimer;
		auto AddTimer(MWidget* Owner, double Period, double Deadline, FMonaActiveTimerDelegate Callback, bool OneShot = false)
			-> FMonaActiveTimerHandle;
		auto RunTimers(double Now, bool TimedOnly) -> void;
		auto RetireTimers(MWidget& Owner) -> void;

		struct FUpdateDriver
		{
			using FAttributeWidgets = std::vector<FAttachment>;
			FAttributeWidgets* Mounts = nullptr;
			static auto EvaluateAttributes(const FAttributeWidgets& Widgets) -> void;
			auto EditAttributeWidgets() -> FAttributeWidgets&;
			auto Tick(double Now) -> void;
			std::vector<std::shared_ptr<FTimer>> Timers;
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
			bool HasViewport = false;
		} Publisher;

		// Focus requests must be revocable even if the same row is immediately recycled.
		struct FFocusRequest { FMonaInputId Id; FAttachment Target; };
		std::deque<std::variant<std::function<void()>, FFocusRequest>> Pending;
		FMonaGeometry Surface;
		bool bTraversing = false;
		bool bDispatch = false;
		bool bFlushing = false;
	};
}
