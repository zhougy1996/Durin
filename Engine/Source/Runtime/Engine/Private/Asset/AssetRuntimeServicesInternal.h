#pragma once

#include "CoreMinimal.h"
#include "Misc/UnifiedError.h"
#include "AssetRegistry/Catalog.h"
#include "Asset/LoadErrors.h"

#include "AssetSubsystemFwd.h"
#include "DObject/Internal/ObjectLoading.h"
#include "PackageRead.h"
#include "Asset/Load.h"
#include "AssetRegistryOperationsInternal.h"
#include "DObject/StrongObjectPtr.h"

namespace Durin
{
	// Owns incomplete load components until publication or rollback.
	class FAssetLoadService
	{

	public:
		explicit FAssetLoadService(FAssetRuntimeConfiguration& InRuntimeConfiguration)
			: RuntimeConfiguration(InRuntimeConfiguration)
		{
		}

		auto LoadPackageDetailed(
			const FPackagePath& Path) -> std::expected<DPackage*, Durin::UnifiedError::FError>;
		auto LoadObjectDetailed(
			const FSoftObjectPath& Path,
			const DClass* ExpectedClass) -> std::expected<DObject*, Durin::UnifiedError::FError>;
		using FPackageResult = std::expected<DPackage*, UnifiedError::FError>;
		using FLoadResult = std::expected<DObject*, UnifiedError::FError>;
		// A null success needs a package read. FinalPath is retained by the waiting request.
		auto ResolveTarget(const FSoftObjectPath& Path, const DClass* ExpectedClass,
			FSoftObjectPath& FinalPath) -> FLoadResult;
		auto FinishTarget(const FSoftObjectPath& FinalPath,
			const DClass* ExpectedClass, const FPackageResult& Package) -> FLoadResult;
		// Advance at most one owner event in the active flush context.
		auto Advance(FAssetPackageLoader& Loader,
			std::chrono::steady_clock::time_point Deadline = std::chrono::steady_clock::time_point::max()) -> bool;
		auto FindLoadedObject(const FSoftObjectPath& Path, const DClass* ExpectedClass,
			DObject* Cached) -> DObject*;
		auto FindResidentPackage(const FPackagePath& Path) const -> DPackage*;
		auto IsPackageLoading(const FPackagePath& Path) const -> bool
		{
			return FPackageLoadScope::IsClaimed(Path);
		}

		auto IsIdle() const -> bool
		{
			return FPackageLoadScope::IsIdle();
		}

	private:
		auto FindResidentObject(const FObjectPathResolveResult& Resolution) const -> DObject*;
		auto CheckPackage(const FPackagePath& Path, bool bImport = false, std::string_view Source = {}) const -> FPackageResult;
		using FStepResult = std::expected<void, UnifiedError::FError>;
		auto PrepareSummary(const FPackagePath& Path, FAsyncPackage& Flight, std::vector<FPackagePath>& Dependencies,
			std::chrono::steady_clock::time_point Deadline) -> FStepResult;
		auto ReservePackage(FAsyncPackage& Member) -> FStepResult;
		auto BindImports(FAsyncPackage& Node) -> FStepResult;

		FAssetRuntimeConfiguration& RuntimeConfiguration;

		friend class FAssetMutationCoordinator;
	};

	// Coordinates persistent asset mutations across catalog, residency, and disk.
	class FAssetMutationCoordinator
	{
	public:
		FAssetMutationCoordinator(
			FAssetLoadService& InLoader,
			FAssetRuntimeConfiguration& InRuntimeConfiguration)
			: Loader(InLoader)
			, RuntimeConfiguration(InRuntimeConfiguration)
		{
		}

		auto AdmitAssetPackageToCatalog(const FPackagePath& Path) -> std::expected<void, UnifiedError::FError>;
		auto ReleasePackagesForRemoval(
			std::span<const FPackagePath> Paths, const FAssetPackageMap& Expected, uint64 ExpectedRevision,
			std::span<const TStrongObjectPtr<DObject>* const> ExcludedOwners = {}, bool bAllowDirty = false) -> std::expected<void, UnifiedError::FError>;
		auto PublishPackageRemoval(
			std::span<const FPackagePath> Paths, const FAssetPackageMap& Expected, uint64 ExpectedRevision) -> std::expected<void, UnifiedError::FError>;

	private:
		auto ValidatePackageRemoval(
			std::span<const FPackagePath> Paths, const FAssetPackageMap& Expected, uint64 ExpectedRevision) -> std::expected<void, UnifiedError::FError>;
		auto FindResidentPackage(const FPackagePath& Path) const -> DPackage*
		{
			return Loader.FindResidentPackage(Path);
		}

		FAssetLoadService& Loader;
		FAssetRuntimeConfiguration& RuntimeConfiguration;
	};
}
