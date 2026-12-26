#pragma once

#include "CoreMinimal.h"
#include "Misc/UnifiedError.h"
#include "Asset/LoadErrors.h"

#include "AssetSubsystemFwd.h"
#include "PackageRead.h"
#include "Asset/Load.h"
#include "AssetRegistryOperationsInternal.h"
#include "DObject/StrongObjectPtr.h"

namespace Durin
{
	// Owns incomplete load components until publication or rollback.
	class FAssetLoadService
	{
		struct FPendingLoad;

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
		auto ApplyPackage(const FPackagePath& Path, FPackageLoadInputs& Inputs,
			FPendingLoad* Owner = nullptr) -> FPackageResult;
		auto FindLoadedObject(const FSoftObjectPath& Path, const DClass* ExpectedClass,
			DObject* Cached) -> DObject*;
		auto FindResidentPackage(const FPackagePath& Path) const -> DPackage*;
		auto IsPackageLoading(const FPackagePath& Path) const -> bool
		{
			return PendingLoads.contains(Path);
		}

		auto IsIdle() const -> bool
		{
			return LoadDepth == 0 && PendingLoads.empty();
		}

	private:
		auto FindResidentObject(const FObjectPathResolveResult& Resolution) const -> DObject*;
		auto CheckPackage(const FPackagePath& Path, FPendingLoad* Owner = nullptr) const -> FPackageResult;
		enum class ELoadPhase : uint8
		{
			Constructing, Skeleton, ValuesRestored, PostLoading, Failed
		};
		struct FPendingLoad
		{
			FPackagePath Path;
			TStrongObjectPtr<DPackage> Package;
			bool bRestoring = false;
			std::unordered_set<DObject*> ExistingObjects;
			ELoadPhase Phase = ELoadPhase::Constructing;
			uint64 Index = 0;
			uint64 LowLink = 0;
			std::function<std::expected<void, Durin::UnifiedError::FError>()> Validate;
			std::function<void()> PostLoad;
		};
		auto ResolveDependencyPackage(FPendingLoad& Owner, FPackageLoadInputs& Inputs,
			const FPackagePath& Path, DPackage*& OutPackage) -> std::expected<void, Durin::UnifiedError::FError>;
		auto ResolveDependencyObject(FPendingLoad& Owner, FPackageLoadInputs& Inputs,
			const FSoftObjectPath& Path, DObject*& OutObject) -> std::expected<void, Durin::UnifiedError::FError>;
		auto CompleteComponent(FPendingLoad& Root) -> std::expected<void, Durin::UnifiedError::FError>;
		auto DiscardIncomplete(uint64 FirstIndex) noexcept -> void;
		auto LoadPackageInternal(FPendingLoad& Record, FPackageLoadInputs& Inputs)
			-> std::expected<void, UnifiedError::FError>;

		FAssetRuntimeConfiguration& RuntimeConfiguration;
		std::unordered_map<FPackagePath, std::shared_ptr<FPendingLoad>> PendingLoads;
		std::vector<std::shared_ptr<FPendingLoad>> CompletionStack;
		uint64 NextLoadIndex = 0;
		uint32 LoadDepth = 0;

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

		auto SavePackage(DPackage* Package, const FAssetPackageSaveArgs& Args) -> FSavePackageResult;
		auto SavePackages(
			std::span<DPackage* const> Packages,
			const FAssetPackageSaveArgs& Options) -> FAssetBatchSaveResult;
		auto AdmitAssetPackageToCatalog(const FPackagePath& Path) -> std::expected<void, UnifiedError::FError>;
		auto ReleasePackagesForRemoval(
			std::span<const FPackageData> Entries, uint64 ExpectedRevision,
			std::span<const TStrongObjectPtr<DObject>* const> ExcludedOwners = {}, bool bAllowDirty = false) -> std::expected<void, UnifiedError::FError>;
		auto PublishPackageRemoval(
			std::span<const FPackageData> Entries, uint64 ExpectedRevision) -> std::expected<void, UnifiedError::FError>;

	private:
		auto ValidatePackageRemoval(
			std::span<const FPackageData> Entries, uint64 ExpectedRevision) -> std::expected<void, UnifiedError::FError>;
		auto FindResidentPackage(const FPackagePath& Path) const -> DPackage*
		{
			return Loader.FindResidentPackage(Path);
		}

		FAssetLoadService& Loader;
		FAssetRuntimeConfiguration& RuntimeConfiguration;
	};
}
