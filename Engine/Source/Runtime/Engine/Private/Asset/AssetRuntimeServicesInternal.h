#pragma once

#include "CoreMinimal.h"
#include "Misc/UnifiedError.h"
#include "Asset/LoadErrors.h"

#include "AssetSubsystemFwd.h"
#include "Asset/Load.h"
#include "AssetRegistryOperationsInternal.h"
#include "DObject/StrongObjectPtr.h"

namespace Durin
{
	class FStrongObjectPtr;
	struct FAsyncPackageInput;
	class FAssetLoadRequestService;
	// Owns incomplete load components and coordinates completed package residency.
	class FAssetLoadService
	{
	public:
		FAssetLoadService(
			FAssetRuntimeConfiguration& InRuntimeConfiguration,
			bool& bInAcceptingRequests)
			: RuntimeConfiguration(InRuntimeConfiguration)
			, bAcceptingRequests(bInAcceptingRequests)
		{
		}

		auto LoadPackageDetailed(
			const FPackagePath& Path,
			FAssetLoadReport* OutReport = nullptr) -> std::expected<DPackage*, Durin::UnifiedError::FError>;
		auto LoadObjectDetailed(
			const FSoftObjectPath& Path,
			const DClass* ExpectedClass,
			FAssetLoadReport* OutReport = nullptr) -> std::expected<DObject*, Durin::UnifiedError::FError>;
		auto FindLoadedObject(const FSoftObjectPath& Path, const DClass* ExpectedClass,
			DObject* Cached) -> DObject*;
		auto FindResidentPackage(const FPackagePath& Path) const -> DPackage*;
		auto ReleasePackages(std::span<const TWeakObjectPtr<DPackage>> Packages,
			std::span<const TWeakObjectPtr<DPackage>> IgnoreSavedDependencies = {}) -> std::expected<void, Durin::UnifiedError::FError>;

		auto IsPackageLoading(const FPackagePath& Path) const -> bool
		{
			return PendingLoads.contains(Path);
		}

		auto IsIdle() const -> bool
		{
			return LoadDepth == 0 && PendingLoads.empty();
		}
		auto Reset() -> void
		{
			PendingLoads.clear();
			CompletionStack.clear();
			NextLoadIndex = 0;
			LoadDepth = 0;
		}

	private:
		enum class ELoadPhase : uint8
		{
			Constructing, Skeleton, ValuesRestored, Validated, PostLoading, Ready, Failed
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
			bool bOwnResource = false;
			std::function<std::expected<void, Durin::UnifiedError::FError>()> Validate;
			std::function<void()> PostLoad;
		};
		auto ResolveDependencyPackage(FPendingLoad& Owner, const FPackagePath& Path,
			DPackage*& OutPackage) -> std::expected<void, Durin::UnifiedError::FError>;
		auto ResolveDependencyObject(FPendingLoad& Owner, const FSoftObjectPath& Path,
			DObject*& OutObject) -> std::expected<void, Durin::UnifiedError::FError>;
		auto CompleteComponent(FPendingLoad& Root) -> std::expected<void, Durin::UnifiedError::FError>;
		auto DiscardIncomplete(uint64 FirstIndex) noexcept -> void;
		auto LoadPackageFromPhysicalPath(
			const FPackagePath& Path,
			std::string_view PhysicalPath,
			DPackage*& OutPackage,
			FAssetLoadReport* OutReport = nullptr) -> std::expected<void, Durin::UnifiedError::FError>;
		auto LoadPackageInternal(
			const FPackagePath& Path,
			std::string_view PhysicalPath,
			DPackage*& OutPackage,
			FAssetLoadReport* OutReport = nullptr) -> std::expected<void, Durin::UnifiedError::FError>;

		FAssetRuntimeConfiguration& RuntimeConfiguration;
		bool& bAcceptingRequests;
		std::unordered_map<FPackagePath, std::shared_ptr<FPendingLoad>> PendingLoads;
		std::vector<std::shared_ptr<FPendingLoad>> CompletionStack;
		uint64 NextLoadIndex = 0;
		uint32 LoadDepth = 0;
		const std::unordered_map<FPackagePath, FAsyncPackageInput>* AsyncInputs = nullptr;

		friend class FAssetMutationCoordinator;
		friend class FAssetLoadRequestService;
	};

	// Coordinates persistent asset mutations across catalog, residency, and disk.
	class FAssetMutationCoordinator
	{
	public:
		FAssetMutationCoordinator(
			FAssetLoadService& InLoader,
			FAssetRuntimeConfiguration& InRuntimeConfiguration,
			bool& bInAcceptingRequests)
			: Loader(InLoader)
			, RuntimeConfiguration(InRuntimeConfiguration)
			, bAcceptingRequests(bInAcceptingRequests)
		{
		}

		auto SavePackage(DPackage* Package, const FAssetPackageSaveArgs& Args) -> FSavePackageResult;
		auto SavePackages(
			std::span<DPackage* const> Packages,
			const FAssetPackageSaveArgs& Options) -> FAssetBatchSaveResult;
		auto AdmitAssetPackageToCatalog(const FPackagePath& Path) -> std::expected<void, UnifiedError::FError>;
		auto ReleasePackagesForRemoval(
			std::span<const FPackageData> Entries, uint64 ExpectedRevision,
			std::span<const FStrongObjectPtr* const> ExcludedOwners = {}, bool bAllowDirty = false) -> std::expected<void, UnifiedError::FError>;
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
		bool& bAcceptingRequests;
	};
}
