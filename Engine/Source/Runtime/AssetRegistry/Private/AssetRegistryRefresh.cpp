#include "AssetRegistry/Publication.h"
#include "AssetRegistry/Scan.h"
#include "AssetRegistryStateInternal.h"
#include "AssetRegistryScanInternal.h"

namespace Durin
{
	namespace
	{
		struct FCacheOperationalState
		{
			std::mutex Mutex;
			bool bCatalogDirty = false;
		};

		auto GetCacheOperationalState() -> FCacheOperationalState&
		{
			static FCacheOperationalState State;
			return State;
		}
	}

	auto RefreshAssetRegistry(EAssetRegistryScanMode Mode)
		-> FAssetCatalogRefreshResult
	{
		const auto Started = std::chrono::steady_clock::now();
		const uint64 PriorRevision = AssetPrivate::GetAssetRegistryState().GetRevision();
		AssetPrivate::FAssetRegistryScanCandidate Candidate;
		AssetPrivate::ScanMountedAssetMetadata(Mode, Candidate);
		const std::vector<std::string> MountManifest = AssetPrivate::GetMountManifest();

		Candidate.Stats.DurationMilliseconds =
			std::chrono::duration<double, std::milli>(
				std::chrono::steady_clock::now() - Started).count();
		FAssetCatalogRefreshResult Refresh{
			.Mode = Mode,
			.bCatalogComplete = Candidate.Errors.empty(),
			.bReferenceIndexComplete = true,
			.bRetainedPriorRevision = !Candidate.Errors.empty(),
			.PriorRevision = PriorRevision,
			.ResultingRevision = PriorRevision,
			.CatalogStats = Candidate.Stats,
			.Errors = Candidate.Errors,
			.CatalogCacheWarning = Candidate.CacheWarning};
		if (!Refresh.Succeeded()) return Refresh;

		FAssetRegistryResult PublishResult = AssetPrivate::GetAssetRegistryState().Publish({
			.ExpectedRevision = PriorRevision,
			.Assets = Candidate.Assets}, /*bFromScan=*/true);
		if (!PublishResult)
		{
			Refresh.bCatalogComplete = PublishResult.Context.Reason == EAssetRegistryFailure::ScanReferenceLimit;
			Refresh.bReferenceIndexComplete = false;
			Refresh.bRetainedPriorRevision = true;
			Refresh.Errors.push_back(std::move(PublishResult));
			return Refresh;
		}
		Refresh.bPublished = true;
		Refresh.bRetainedPriorRevision = false;
		Refresh.ResultingRevision = GetAssetCatalogRevision();
		const uint64 PublishedRevision = Refresh.ResultingRevision;
		Refresh.bCatalogCacheDirty = !AssetPrivate::WriteRegistryCache(
			MountManifest, std::move(Candidate.CacheEntries),
			Refresh.CatalogCacheWarning);
		{
			FCacheOperationalState& Operational = GetCacheOperationalState();
			std::lock_guard Lock(Operational.Mutex);
			Operational.bCatalogDirty = Refresh.bCatalogCacheDirty || GetAssetCatalogRevision() != PublishedRevision;
		}
		AssetPrivate::QueueRescannedAssetUpdates(Candidate);
		return Refresh;
	}

	auto AssetPrivate::MarkAssetRegistryCachesDirty() -> void
	{
		FCacheOperationalState& Operational = GetCacheOperationalState();
		std::lock_guard Lock(Operational.Mutex);
		Operational.bCatalogDirty = true;
	}

	auto FlushAssetRegistryCaches() -> void
	{
		FCacheOperationalState& Operational = GetCacheOperationalState();
		std::lock_guard Lock(Operational.Mutex);
		if (!Operational.bCatalogDirty) return;

		auto Catalog = CaptureAssetCatalogSnapshot();
		std::vector<AssetPrivate::FRegistryCacheEntry> Entries;
		std::string Warning;
		if (AssetPrivate::BuildRegistryCacheEntries(std::move(Catalog.Assets), Entries, Warning)
			&& AssetPrivate::WriteRegistryCache(AssetPrivate::GetMountManifest(), std::move(Entries), Warning))
			Operational.bCatalogDirty = false;
	}
}
