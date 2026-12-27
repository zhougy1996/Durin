#pragma once

#include "CoreMinimal.h"

#include "EngineAPI.h"
#include "Asset/AssetWriteErrors.h"
#include "Misc/SavePackageResult.h"
#include "DObject/Archive.h"
#include "DObject/PackageSaveOverrides.h"
#include "DObject/ObjectPtr.h"
#include "DObject/Property.h"
#include "DObject/SoftObjectPtr.h"
#include "DObject/PackagePersistence.h"
#include "Tasks/Task.h"

namespace Durin
{
	// Encoding rules only. Cook preparation and scheduling belong to Asset/Cook.h.
	struct FAssetPackageSerializationOptions
	{
		bool bRetainEditorOnlyData = false;
		std::shared_ptr<const FObjectSaveOverrides> SaveOverrides;
		std::function<bool(const DObject*, const FProperty*)> PropertyFilter;
		EPackageSaveMode Mode = EPackageSaveMode::Delta;
		std::shared_ptr<const FExternalPackageRoots> ExternalPackageRoots;
	};

	// Options shared by synchronous, asynchronous and batch saves.
	struct FAssetPackageSaveArgs
	{
		EPackageSaveMode Mode = EPackageSaveMode::Delta;
		bool bKeepDirty = false;
		std::shared_ptr<const FExternalPackageRoots> ExternalPackageRoots;
	};

	// A cleanup error does not undo a committed write.
	inline auto IsPackageSaveCommitted(const FSavePackageResult& Result) -> bool
	{
		return Result.State == EPackageWriteState::Committed;
	}

	// Every admission outcome is returned through the task, including immediate rejection.
	ENGINE_API auto SavePackageAsync(DPackage* Package, const FAssetPackageSaveArgs& Args = {}) -> Tasks::TTask<FSavePackageResult>;

	ENGINE_API auto SerializeAssetPackageBytes(
		DPackage* Package,
		FByteBuffer& OutBytes,
		const FAssetPackageSerializationOptions& Options = {}
	) -> ObjectPackage::FPackageWriterResult;
	ENGINE_API auto SerializeAssetPackageClosure(
		DPackage* Package,
		FByteBuffer& OutBytes,
		FByteBuffer& OutBulkBytes,
		const FAssetPackageSerializationOptions& Options = {}
	) -> ObjectPackage::FPackageWriterResult;
	struct FAssetPackageOutcome
	{
		FPackagePath Path;
		FSavePackageResult Result;
	};

	struct FAssetBatchSaveResult
	{
		// Input order is independent of disk and callback order. A committed
		// package can still have a cleanup error.
		std::vector<FAssetPackageOutcome> Outcomes;
		auto FirstFailure() const -> const FAssetPackageOutcome*
		{
			for (const auto& Entry : Outcomes)
				if (Entry.Result.Error && !Entry.Result.Error->Is(AssetWriteErrors::Cancelled)) return &Entry;
			return nullptr;
		}
		auto Succeeded() const -> bool
		{
			return std::ranges::all_of(Outcomes, [](const auto& Entry) { return Entry.Result.Succeeded(); });
		}
		explicit operator bool() const { return Succeeded(); }
	};
	// Independent failures do not prevent later packages from saving.
	ENGINE_API auto SavePackages(
		std::span<DPackage* const> Packages,
		const FAssetPackageSaveArgs& Args = {}
	) -> FAssetBatchSaveResult;
	ENGINE_API auto SavePackageDetailed(DPackage* Package, const FAssetPackageSaveArgs& Args = {}) -> FSavePackageResult;
	ENGINE_API auto SavePackage(DPackage* Package, const FAssetPackageSaveArgs& Args = {}) -> bool;
	ENGINE_API auto AdmitAssetPackageToCatalog(
		const FPackagePath& Path
	) -> std::expected<void, UnifiedError::FError>;
} // namespace Durin
