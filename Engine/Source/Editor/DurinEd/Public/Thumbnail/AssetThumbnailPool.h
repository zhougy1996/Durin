#pragma once

#include "CoreMinimal.h"
#include "AssetRegistry/Catalog.h"

#include "Thumbnail/AssetThumbnailTypes.h"
#include "Thumbnail/ThumbnailStorage.h"
#include "AssetRegistry/ContentChanges.h"

namespace Durin
{
	namespace ThumbnailPrivate { struct DThumbnailManagerState; }
	class DThumbnailManager;
	class FAssetThumbnail;

	// Reports deterministic generation activity without exposing queue mechanics.
	struct FAssetThumbnailGenerationStats
	{
		uint64 Jobs = 0;
		uint64 Loads = 0;
		uint64 ResourceWaits = 0;
		uint64 DrawCalls = 0;
		uint64 Renders = 0;
		uint64 Readbacks = 0;
		uint64 DiskHits = 0;
		uint64 Failures = 0;
		uint64 Retries = 0;
		uint64 Cancellations = 0;
		uint64 Evictions = 0;
		uint64 CacheWrites = 0;
		uint64 CacheWriteFailures = 0;
		uint64 CacheWritesSkipped = 0;
	};

	// Provides stable lifecycle and budget observations without exposing preview or UI objects.
	struct FAssetThumbnailPoolStats
	{
		FAssetThumbnailGenerationStats Generation;
		uint64 CaptureOutputCreations = 0;
		uint64 CapturesStarted = 0;
		uint64 UploadsQueued = 0;
		uint64 TexturesPublished = 0;
		uint64 UploadFailures = 0;
		uint64 GpuEvictions = 0;
		uint64 LiveGpuTextures = 0;
		uint64 ParkedResourceWaits = 0;
		uint64 PeakParkedResourceWaits = 0;
		uint64 ResourceWaitTimeouts = 0;
		uint64 QueuedJobs = 0;
		uint64 RetainedEntries = 0;
		uint64 PinnedEntries = 0;
		uint64 Referencers = 0;
		uint64 SubmittedDraws = 0;
	};

	// Owns renderer-neutral rendered generation, persistence, capture, upload, and UI texture lifetime.
	class FAssetThumbnailPool
	{
	public:
		// An explicit store root also caches rendered misses across pool lifetimes.
		DURINED_API explicit FAssetThumbnailPool(
			FAssetThumbnailBudgets Budgets = {},
			FThumbnailObjectStoreSettings StoreSettings = {});
		DURINED_API explicit FAssetThumbnailPool(
			DThumbnailManager& Manager,
			FAssetThumbnailBudgets Budgets = {},
			FThumbnailObjectStoreSettings StoreSettings = {});
		DURINED_API ~FAssetThumbnailPool();

		FAssetThumbnailPool(const FAssetThumbnailPool&) = delete;
		FAssetThumbnailPool& operator=(const FAssetThumbnailPool&) = delete;

		// Keeps background generation alive independently of UI referencers.
		DURINED_API auto Prefetch(const FAssetData& Asset,
			uint32 Width = FAssetThumbnailOutputSettings::DefaultSize,
			uint32 Height = FAssetThumbnailOutputSettings::DefaultSize) -> void;
		DURINED_API auto AccessTexture(
			const FAssetData& Asset,
			EAssetThumbnailPriority Priority = EAssetThumbnailPriority::Visible,
			uint32 Width = FAssetThumbnailOutputSettings::DefaultSize,
			uint32 Height = FAssetThumbnailOutputSettings::DefaultSize) -> FAssetThumbnailView;
		DURINED_API auto Find(const FTopLevelAssetPath& AssetPath,
			uint32 Width = FAssetThumbnailOutputSettings::DefaultSize,
			uint32 Height = FAssetThumbnailOutputSettings::DefaultSize) const -> FAssetThumbnailView;
		DURINED_API auto AddReferencer(const FTopLevelAssetPath& AssetPath,
			uint32 Width = FAssetThumbnailOutputSettings::DefaultSize,
			uint32 Height = FAssetThumbnailOutputSettings::DefaultSize) -> void;
		DURINED_API auto RemoveReferencer(const FTopLevelAssetPath& AssetPath,
			uint32 Width = FAssetThumbnailOutputSettings::DefaultSize,
			uint32 Height = FAssetThumbnailOutputSettings::DefaultSize) -> void;
		DURINED_API auto RefreshThumbnail(const FAssetThumbnail& Thumbnail) -> void;
		// Requeue tracked previews for this asset, keeping accepted pixels until replacement.
		DURINED_API auto RefreshThumbnailsFor(const FTopLevelAssetPath& AssetPath) -> void;
		// Invalidates roots and captured dependencies once in the shared resource owner.
		DURINED_API auto ApplyContentChanges(const FContentChangeBatch& Changes) -> void;
		// Existing completions/retirement still progress while required scene work
		// temporarily defers new optional thumbnail admissions.
		DURINED_API auto Tick(bool bAllowNewAdmissions = true) -> void;
		// Withdraws demand and discards pending results; accepted cache writes may finish.
		DURINED_API auto CancelPendingRequests() -> void;
		DURINED_API auto Clear() -> void;
		DURINED_API auto GetStats() const -> FAssetThumbnailPoolStats;

	private:
		friend struct ThumbnailPrivate::DThumbnailManagerState;
		auto OnThumbnailDirtied(const FTopLevelAssetPath& AssetPath) -> void;
		auto InvalidateRenderer(std::string_view AssetClassName) -> void;
		struct FImpl;
		std::unique_ptr<FImpl> Impl;
	};
} // namespace Durin
