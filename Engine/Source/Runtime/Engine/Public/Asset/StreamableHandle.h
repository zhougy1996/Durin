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
	enum class EAssetLoadState : uint8 { Pending, Loading, Succeeded, Failed, Cancelled };

	// GameThread-only. Active handles retain their loaded package and selected object.
	// Release/destruction drops only this handle's references, without scheduling GC.
	class FStreamableHandle : public std::enable_shared_from_this<FStreamableHandle>
	{
	public:
		ENGINE_API ~FStreamableHandle();
		FStreamableHandle(const FStreamableHandle&) = delete;
		auto operator=(const FStreamableHandle&) -> FStreamableHandle& = delete;
		ENGINE_API auto GetState() const -> EAssetLoadState;
		ENGINE_API auto IsComplete() const -> bool;
		// Active until released or canceled, including a completed failed load.
		ENGINE_API auto IsActive() const -> bool;
		ENGINE_API auto HasLoadCompleted() const -> bool;
		ENGINE_API auto WasCanceled() const -> bool;
		ENGINE_API auto HasError() const -> bool;
		// Cancellation adds no error. Aggregate errors are selected from failed input slots first.
		ENGINE_API auto GetError() const -> const std::optional<UnifiedError::FError>&;
		// Counts finished load attempts, including failures. A package request counts as one.
		ENGINE_API auto GetLoadedCount(int32& LoadedCount, int32& RequestedCount) const -> void;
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
		// During loading or queued completion, release is deferred until callback delivery.
		ENGINE_API auto ReleaseHandle() -> void;
		// Suppresses completion and releases retention; an already released handle is unchanged.
		ENGINE_API auto CancelHandle() -> void;
	private:
		FStreamableHandle();
		auto ReleaseRetention() -> void;
		// Engine policy publication runs at load completion, before parent notification.
		// Public completion delegates remain independently deferred.
		ENGINE_API auto SetLoadCompletedCallback(FStreamableDelegate Callback) -> void;
		struct FImpl;
		std::unique_ptr<FImpl> Impl;
		friend class FAssetLoadRequestService;
		friend class FStreamableManager;
		friend class DAssetManager;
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
