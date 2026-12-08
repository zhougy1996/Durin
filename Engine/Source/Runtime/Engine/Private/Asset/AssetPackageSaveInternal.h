#pragma once

#include "CoreMinimal.h"
#include "Asset/PackageSerialization.h"
#include "Asset/Testing/PackageSaveTesting.h"
#include "AssetRegistry/Publication.h"
#include "DObject/PackagePersistence.h"
#include "DObject/StrongObjectPtr.h"
#include "AssetRegistry/PackageHeader.h"

namespace Durin::AssetPrivate
{
	struct FPackageSaveCommitContext
	{
		Testing::FPackageSaveFault Fault;
		size_t PackageIndex = 0;
	};

	// One owner for the package pin, captured header and physical writer.
	// Encoded bytes transfer directly to the writer during preparation; only the
	// immutable header remains for publication. Destroy on GameThread.
	struct FPreparedPackageSave
	{
		TStrongObjectPtr<DPackage> Package;
		std::vector<FStrongObjectPtr> Exports;
		std::vector<FObjectKey> DiskExports;
		FXxHash128 MainDigest{};
		bool bClearDirtyOnCommit = true;
		FAssetPackageHeader Header;
		std::filesystem::path Destination;
		std::unique_ptr<IPackageWriteOperation> Write;
	};

	auto BuildSavedAssetMetadata(const FAssetPackageHeader& Header,
		const std::filesystem::path& Destination, uintmax_t FileSize,
		std::filesystem::file_time_type LastWriteTime) -> FPackageData;
	auto ToSavePackageResult(FPackageWriteResult Result) -> FSavePackageResult;

	auto ValidatePackageSaveAdmission(const FPackagePath& Path) -> std::expected<void, UnifiedError::FError>;

	auto ValidateAssetCommit(DPackage* Package, const FAssetPackageHeader& Header,
		const FPackageSaveCommitContext& Context) -> std::optional<UnifiedError::FError>;
	auto PublishSavedPackage(DPackage* Package, const FAssetPackageHeader& Header,
		const std::filesystem::path& Destination, const FPackageSaveCommitContext& Context,
		const FAssetRegistryPublication& Expected, const FFilePublicationStamp& Stamp) -> FSavePackageResult;
	auto FinishAssetPublication(FSavePackageResult Registry, FPackageWriteResult Physical) -> FSavePackageResult;
	// Called after staging. Revalidates live-state admission before physical commit,
	// then owns Registry publication, compensation and finalization.
	auto CommitPreparedPackageSave(const FPreparedPackageSave& Prepared,
		const FPackageSaveCommitContext& Context,
		const FAssetRegistryPublication& Expected) -> FSavePackageResult;
}
