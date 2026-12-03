#pragma once

#include "CoreMinimal.h"

#include "Asset/StreamableDelegate.h"
#include "DObject/AssetPath.h"
#include "DObject/DObjectFwd.h"
#include "EngineAPI.h"
#include "Misc/UnifiedError.h"

namespace Durin
{
	class FAssetLoadRequestService;
	class FStreamableManager;
	struct FStreamableItem;
	struct FStreamableManagerState;

	// GameThread-only. Active handles retain their loaded package and selected object.
	// Release/destruction drops only this handle's references, without scheduling GC.
	class FStreamableHandle : public std::enable_shared_from_this<FStreamableHandle>
	{
	public:
		ENGINE_API ~FStreamableHandle();
		FStreamableHandle(const FStreamableHandle&) = delete;
		auto operator=(const FStreamableHandle&) -> FStreamableHandle& = delete;
		ENGINE_API auto IsComplete() const -> bool;
		// Active until released or canceled, including a completed failed load.
		ENGINE_API auto IsActive() const -> bool;
		// Reports whether this handle has observed an in-flight package read.
		ENGINE_API auto HasLoadStarted() const -> bool;
		ENGINE_API auto HasLoadCompleted() const -> bool;
		ENGINE_API auto WasCanceled() const -> bool;
		ENGINE_API auto HasError() const -> bool;
		// The first reported error is kept, including errors received from children during loading.
		ENGINE_API auto GetError() const -> const std::optional<UnifiedError::FError>&;
		// Counts finished load attempts, including failures. A package request counts as one.
		ENGINE_API auto GetLoadedCount(int32& OutLoadedCount, int32& OutRequestedCount) const -> void;
		ENGINE_API auto GetProgress() const -> float;
		auto GetLoadProgress() const -> float { return GetProgress(); }
		ENGINE_API auto GetRequestedAssets() const -> const std::vector<FSoftObjectPath>&;
		// Input ordering and duplicates are preserved, including null failure slots.
		// Appends to the caller's output, matching UE's GetLoadedAssets form.
		ENGINE_API auto GetLoadedAssets(std::vector<DObject*>& OutAssets) const -> void;
		ENGINE_API auto GetLoadedAssets() const -> std::vector<DObject*>;
		ENGINE_API auto GetDebugName() const -> const std::string&;
		// Only active handles report their manager.
		ENGINE_API auto GetOwningManager() const -> FStreamableManager*;
		ENGINE_API auto IsManaged() const -> bool;
		ENGINE_API auto GetLoadedPackage() const -> DPackage*;
		ENGINE_API auto GetLoadedAsset() const -> DObject*;
		// Drops retention at load completion, or immediately if loading has finished.
		// A queued completion still runs and observes assets held by other owners or awaiting GC.
		ENGINE_API auto ReleaseHandle() -> void;
		// Suppresses completion and releases retention; an already released handle is unchanged.
		ENGINE_API auto CancelHandle() -> void;
	private:
		FStreamableHandle();
		auto ReleaseRetention() -> void;
		// Engine policy publication runs at load completion, before parent notification.
		// Public completion delegates remain independently deferred.
		ENGINE_API auto SetLoadCompletedCallback(FStreamableDelegate NewCallback) -> void;
		auto RecordFailure(const UnifiedError::FError& Error) -> void;
		auto DetachFromChildren() -> void;
		auto GetLoadedTarget(size_t Slot) const -> DObject*;
		auto GetRetainedObject(const std::shared_ptr<FStreamableItem>& Item) const -> DObject*;
		auto ForEachRetainedObject(auto&& Visit) const -> void;
		auto RetainTarget(size_t Slot, DObject* Object) -> void;
		auto SetRetainedObjects(std::vector<std::shared_ptr<FStreamableItem>> Items) -> void;
		auto RefreshFromChildren(bool bPublish = true) -> bool;
		auto ShouldCancelAfterChildrenComplete() const -> bool;

		std::optional<UnifiedError::FError> Failure;
		int32 LoadedCount = 0;
		int32 RequestedCount = 0;
		FStreamableDelegate Callback;
		FStreamableDelegate CancelCallback;
		FStreamableDelegate LoadCompletedCallback;
		bool bLoadStarted = false;
		bool bLoadCompleted = false;
		bool bCanceled = false;
		bool bAggregate = false;
		std::weak_ptr<FStreamableManagerState> Manager;
		std::string DebugName;
		std::vector<FSoftObjectPath> Targets;
		std::vector<std::shared_ptr<FStreamableItem>> LoadedTargets;
		std::vector<std::shared_ptr<FStreamableHandle>> Children;
		std::vector<std::weak_ptr<FStreamableHandle>> Parents;
		// Paths remain available after release for nested combinations.
		std::vector<std::shared_ptr<FStreamableItem>> RetainedObjects;
		std::shared_ptr<FStreamableItem> LoadedPackage;
		bool bReleased = false;
		bool bReleaseWhenLoaded = false;

		friend class FAssetLoadRequestService;
		friend class FStreamableManager;
		friend struct FStreamableManagerState;
		friend class DAssetManager;
		friend class FMapChangeHandler;
	};

	// Tools/tests advance one delegate frame per GameThread pump.
	// Budget is checked between completions; object graph application is currently atomic.
	ENGINE_API auto ProcessAsyncLoading(double TimeBudgetMilliseconds = 2.0,
		uint32 MaximumCompletions = 1) -> void;
	// EngineLoop uses the host frame so repeated pumps do not advance delegate delays.
	ENGINE_API auto ProcessAsyncLoadingForFrame(uint64 FrameNumber, double TimeBudgetMilliseconds = 2.0,
		uint32 MaximumCompletions = 1) -> void;
	// New completion delegates use this delay. The minimum and default are one frame.
	ENGINE_API auto SetStreamableDelegateDelayFrames(uint32 DelayFrames) -> void;
	// Cancels all requests/deliveries and drains background reads. Shutdown/tools only;
	// normal UI cancellation uses the individual handle's nonblocking CancelHandle().
	ENGINE_API auto CancelAsyncLoading() -> void;
}
