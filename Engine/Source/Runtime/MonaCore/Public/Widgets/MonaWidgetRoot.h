#pragma once

#include "CoreMinimal.h"
#include "Templates/GuardValue.h"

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
		auto GetPopupWorkArea() const -> std::optional<FMonaRect> { return PopupWorkArea; }
		MONACORE_API auto SetDesktopGeometry(const std::shared_ptr<MWindow>& Window, FVector2d Origin, float Scale) -> void;
		auto GetSummonLocation() const -> std::optional<FVector2d>
		{
			if (GetMenuCount() && Menus.Stack.front()->Summon) return Menus.Stack.front()->Summon->Location;
			return {};
		}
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
		MONACORE_API auto Dispatch(FMonaInput Event, std::optional<double> TimeSeconds = {}) -> bool;
		MONACORE_API auto Navigate(EMonaNavigation Direction, EMonaInputSource Source = EMonaInputSource::Direct) -> bool;
		MONACORE_API auto PointerLeave() -> void;
		MONACORE_API auto LoseCapture() -> void;
		auto IsDragDropping() const -> bool { return Session.Drag && Session.Drag->Surface == this; }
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
		auto GetFocus() const -> std::shared_ptr<MWidget> { return GetUserFocus(ActiveId.User); }
		auto GetCapture() const -> std::shared_ptr<MWidget> { return GetPointerCapture(ActiveId); }

	private:
		friend class MWidget;
		friend class MContainerWidget;
		friend class MCompoundWidget;
		friend class FMenuStack;
		friend class FMonaUser;
		friend struct FMonaEventRouter;
		auto IsTreeLocked() const -> bool { return bTraversing || bNotifying; }
		auto Traverse() { return TGuardValue(bTraversing, true); }
		auto Notify() { return TGuardValue(bNotifying, true); }
		auto BeginInput() { return TGuardValue(InputDepth, InputDepth + 1); }
		auto FlushLosses() -> void;
		auto FlushEdits() -> void;
		enum class EPathPurpose : uint8 { Hit, Focus, Capture };
		auto BuildPath(const std::shared_ptr<MWidget>& Target, EPathPurpose Purpose) const -> FWidgetPath;
		auto FocusPath() const -> FWidgetPath;
		auto ChangePath(FWeakWidgetPath& Current, const FWidgetPath& Next, auto&& Notify) -> void;
		auto FindSequential(const FWidgetPath& Path, MWidget& Scope, bool Reverse, bool Wrap) const -> MWidget*;
		auto FindDirectional(MWidget& Source, MWidget& Scope, EMonaNavigation Direction, bool Wrap) const -> MWidget*;
		auto DismissMenusOnFocusChange(const std::shared_ptr<MWidget>& Previous, const std::shared_ptr<MWidget>& Next) -> void;
		auto LoseOwnership(const MWidget* Subtree) -> void;
		auto RefreshLayout(bool ServiceReflow = false) -> void;
		auto RevealPath(const FWidgetPath& Path, size_t First, FMonaRect Target) -> bool;
		auto FindInScrollOwner(FWidgetPath& Path, MWidget& Scope, EMonaNavigation Direction, MWidget*& Found) -> bool;
		auto DetectDrag(const FMonaPointerEvent& Event) -> bool;
		auto RouteDrag(bool Dropping) -> void;
		auto ChangeDragTarget(const FWidgetPath& Next) -> void;
		auto FinishDrag(bool Cancelled) -> void;
		std::unique_ptr<FMonaApplicationBase> LocalSession;
		FMonaApplicationBase& Session;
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
		double DoubleClickInterval = .5;
		FVector2f DoubleClickHalfExtent{2.f, 2.f};
		auto ClearToolTipTarget() -> void
		{
			if (DesktopUser().TipOwner == this) DesktopUser().ClearToolTip();
		}
		auto ReleaseCapture() -> void;
		auto CaptureChanged(const std::shared_ptr<MWidget>& Previous) -> void;
		auto QueueSyntheticMoves() -> void;
		auto HasSyntheticMoves() const -> bool;
		static constexpr float DragTriggerDistance = 5.f;
		FMonaInputId ActiveId{};
		auto User() const -> FMonaUser& { return Session.Users[ActiveId.User]; }
		auto Device() const -> FMonaUser::FPointerState& { return User().Pointers[ActiveId]; }
		auto Pointer() const -> FMonaUser::FSurfaceSample& { return Device().Samples[this]; }
		auto FindSample(FMonaInputId Id) const -> FMonaUser::FSurfaceSample*
		{
			auto& Devices = Session.Users[Id.User].Pointers;
			auto It = Devices.find(Id);
			if (It == Devices.end()) return nullptr;
			auto Sample = It->second.Samples.find(this);
			return Sample == It->second.Samples.end() ? nullptr : &Sample->second;
		}
		auto ForEachPointer(auto&& Visit) const -> void
		{
			for (auto& [Index, State] : Session.Users)
				for (auto& [Id, DeviceState] : State.Pointers)
					if (auto It = DeviceState.Samples.find(this); It != DeviceState.Samples.end())
						Visit(Id, It->second);
		}
		struct FInputScope
		{
			FMonaWidgetRoot& Root;
			FMonaInputId Saved;
			FInputScope(FMonaWidgetRoot& InRoot, FMonaInputId Id) : Root(InRoot), Saved(std::exchange(Root.ActiveId, Id)) {}
			~FInputScope() { Root.ActiveId = Saved; }
		};
		uint64 HostVersion = 0;
		auto RefreshPointer() -> void;
		auto ReleaseInvisibleCaptures(const MWidget& Widget) -> void;
		FMonaInvalidationRoot Invalidation;
		// A callback may invalidate its own measurement. Consume once per layout boundary.
		struct FDeferredInvalidation
		{
			FMonaWidgetAttachment Widget;
			EMonaInvalidateWidgetReason Reason;
		};
		std::vector<FDeferredInvalidation> DeferredInvalidations;
		struct FArrangement
		{
			auto Arrange(FMonaWidgetRoot& Root) -> void;
			auto UpdateGeometry(FMonaWidgetRoot& Root) -> void;
			auto UpdateDynamicChildren(FMonaWidgetRoot& Root) -> void;
			bool bPendingReflow = false;
			auto Hit(const FMonaWidgetRoot& Root, FVector2f Position) const -> std::shared_ptr<MWidget>;
			size_t PopupStart = 0;
			size_t PublishedCount = 0;
			FMonaGeometry PublishedSurface;
			std::vector<FMonaWidgetAttachment> DynamicParents;
			struct FReveal
			{
				FReveal(MWidget& Owner, MWidget& Target, uint64 Version) : Owner(Owner), Target(Target), Version(Version) {}
				FMonaWidgetAttachment Owner, Target;
				uint64 Version;
			};
			std::map<uint32, std::vector<FReveal>> Reveals;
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
			using FAttributeWidgets = std::vector<FMonaWidgetAttachment>;
			FAttributeWidgets* Mounts = nullptr;
			static auto EvaluateAttributes(const FAttributeWidgets& Widgets) -> void;
			auto EditAttributeWidgets() -> FAttributeWidgets&;
			auto Tick(double Now) -> void;
			std::vector<std::shared_ptr<FTimer>> Timers;
			auto Evaluate() -> void;
			auto Update(FMonaWidgetRoot& Root, float DeltaSeconds, double Now) -> std::shared_ptr<const FMonaWindowElementList>;
			std::vector<FMonaWidgetAttachment> TickableWidgets;
			std::vector<FMonaWidgetAttachment> RefreshRequests;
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
		struct FFocusRequest { FMonaInputId Id; FMonaWidgetAttachment Target; };
		std::deque<std::variant<std::function<void()>, FFocusRequest>> Pending;
		FMonaGeometry Surface;
		bool bTraversing = false;
		uint32 InputDepth = 0;
		bool bNotifying = false;
		bool bCancelPending = false;
		std::deque<std::function<void()>> PendingLosses;
		bool bFlushing = false;
	};
}
