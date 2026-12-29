#pragma once

#include "CoreMinimal.h"

#include "AssetRegistry/References.h"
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
		auto CaptureCompanionCandidates(std::span<const std::filesystem::path> NormalizedFiles,
			const std::unordered_set<FPackagePath>& Excluded) const -> FAssetCatalogSnapshot;
		auto GetRegisteredPackageFiles(std::span<const std::string> PhysicalFolders) const -> std::vector<std::string>;
		auto GetDiskRedirectorPackages() const -> std::vector<FPackagePath>;
		auto CaptureCatalog() const -> FAssetCatalogSnapshot;
		auto TryCapturePackagesAtRevision(const std::unordered_set<FPackagePath>& Paths, uint64 ExpectedRevision) const
			-> std::optional<FAssetPackageMap>;
		auto CaptureDependencyClosure(
			const FPackagePath& Root) const -> FAssetDependencyClosureSnapshot;
		auto GetReferenceCounts(const FPackagePath& Target) const -> std::optional<FPackageReferenceCounts>;
		auto GetReferencerPaths(const FPackagePath& Target) const -> std::vector<FPackagePath>;
		auto GetReferencers(const FPackagePath& Target) const -> std::vector<FAssetPackageReferenceEdge>;
		auto RevalidateReferencers(FAssetReferencerQuery& Query) const -> bool;
		auto CaptureReferencers(std::span<const FPackagePath> Targets,
			EAssetReferencerRecords Records, EAssetReferencerScope Scope) const
			-> FAssetReferencerQuery;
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
		friend class Durin::FPackageSourceReadScope;
		mutable std::shared_mutex Mutex;
		uint64 Revision = 1;
		FContentChangeJournal Changes;
		std::unordered_map<FPackagePath, FPackageData> Assets;

		using FCompanionIndex = std::unordered_multimap<std::filesystem::path, FPackagePath>;
		FCompanionIndex Companions;
		auto RemoveCompanion(const FPackageData& Data) -> void;

		// Keep each incoming edge unique and ordered without rescanning a
		// high-fan-in bucket for every source in a batch.
		struct FReferencerLess
		{
			auto operator()(const FAssetPackageReferenceEdge& Left, const FAssetPackageReferenceEdge& Right) const -> bool
			{
				return std::tuple(Left.SourcePackage.GetView(), Left.Kind)
					< std::tuple(Right.SourcePackage.GetView(), Right.Kind);
			}
		};
		using FIncomingIndex = std::unordered_map<FPackagePath, std::set<FAssetPackageReferenceEdge, FReferencerLess>>;
		static auto AddReferences(FIncomingIndex& Index, const FPackageData& Data) -> size_t;
		auto RemoveReferences(const FPackageData& Data) -> void;
		FIncomingIndex Incoming;
		std::unordered_set<FPackagePath> ProjectionFences;
	};

	auto GetAssetRegistryState() -> FAssetRegistryState&;
	auto MarkAssetRegistryCachesDirty() -> void;
}
