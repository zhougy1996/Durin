#pragma once

#include "CoreMinimal.h"

#include "AssetRegistry/Publication.h"
#include "AssetRegistry/PackageReadInfo.h"

namespace Durin::AssetPrivate
{
	class FAssetRegistryState
	{
	public:
		FAssetRegistryState();

		auto ValidateParticipants(const FAssetCatalogSnapshot& Expected,
			std::span<const FPackagePath> Participants) const -> FAssetRegistryAdmissionResult;
		auto FindPackageReadInfo(const FPackagePath& Path, std::vector<FPackagePath>* DependencyHints) const
			-> std::optional<FPackageReadInfo>;
		auto FindPackageExact(const FPackagePath& Path) const -> FPackageCatalogEntry;
		auto FindAssetExact(const FTopLevelAssetPath& Path) const
			-> FAssetCatalogEntry;
		auto ResolvePackagePath(const FPackagePath& Path,
			const FAssetPathQueryOptions& Options = {}) const -> FPackagePathResolveResult;
		auto ResolveAssetObjectPath(const FSoftObjectPath& Path,
			const FAssetPathQueryOptions& Options) const -> FObjectPathResolveResult;
		auto CaptureCatalog() const -> FAssetCatalogSnapshot;
		auto TryCapturePackagesAtRevision(const std::unordered_set<FPackagePath>& Paths, uint64 ExpectedRevision) const
			-> std::optional<FAssetCatalogSnapshot>;
		auto CaptureDependencyClosure(
			const FPackagePath& Root) const -> FAssetDependencyClosureSnapshot;
		auto CaptureReferences() const -> FAssetReferenceIndex;
		auto CaptureSnapshot() const -> FAssetRegistrySnapshot;
		auto CapturePublication() const -> FAssetRegistryPublication;
		auto GetRevision() const -> uint64;
		auto CaptureChanges(uint64 FromRevision) const -> FContentChangeBatch;
		auto Publish(FAssetRegistryPublication Publication, bool bFromScan = false) -> FAssetRegistryResult;
		auto AssetsSaved(std::vector<FPackageData> Saved) -> void;
		auto PublishDelta(FAssetRegistryDelta Delta) -> FAssetRegistryResult;
		auto Fence(std::span<const FPackagePath> Paths) -> void;
		auto ClearFence(std::span<const FPackagePath> Paths) -> void;
		auto IsFenced(const FPackagePath& Path) const -> bool;
		auto CaptureFences() const -> std::vector<FPackagePath>;

	private:
		auto ApplyChanges(std::unique_lock<std::shared_mutex> Lock, std::span<FPackageData> Updates,
			std::span<const FPackagePath> Removes = {}, std::span<const FPackagePath> Invalidations = {}) -> void;
		// Caller holds Mutex; full ordering is materialized only for owned snapshots.
		auto CaptureReferenceEdgesLocked() const -> std::vector<FAssetPackageReferenceEdge>;
		friend class Durin::FPackageSourceReadScope;
		mutable std::shared_mutex Mutex;
		uint64 Revision = 1;
		FContentChangeJournal Changes;
		std::unordered_map<FPackagePath, FPackageData> Assets;
		FAssetReferenceIndex References;
		// Source buckets allow publication to replace only the affected packages.
		std::unordered_map<FPackagePath, std::vector<FAssetPackageReferenceEdge>> ReferenceEdgesBySource;
		std::unordered_set<FPackagePath> ProjectionFences;
	};

	auto GetAssetRegistryState() -> FAssetRegistryState&;
	auto MarkAssetRegistryCachesDirty() -> void;
}
