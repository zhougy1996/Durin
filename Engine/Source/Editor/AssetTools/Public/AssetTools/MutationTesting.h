#pragma once

#include "CoreMinimal.h"
#include "AssetToolsAPI.h"
#include "DObject/AssetPath.h"

#include "Asset/AssetWriteErrors.h"


namespace Durin
{
	// Snapshot of private byte-transform evidence for native characterization only.
	struct FPackageMutationTestResult
	{
		std::expected<void, UnifiedError::FError> Result;
		std::vector<std::filesystem::path> AffectedFiles;
		std::vector<std::filesystem::path> BackupLocations;
	};

	enum class EPackageAliasFixupTestMode : uint8 { RewriteOnly, RewriteAndDelete };
	ASSETTOOLS_API auto FixupPackageFilesForTesting(std::span<const FPackagePath> Paths, EPackageAliasFixupTestMode Mode) -> FPackageMutationTestResult;

	// Invoke the callback after successful staging, immediately before commit validation.
	ASSETTOOLS_API auto FixupPackageFilesWithBeforeCommitForTesting(
		std::span<const FPackagePath> Redirectors,
		EPackageAliasFixupTestMode Mode,
		const std::function<void()>& BeforeCommit, bool bDiscardAfterPrepare = false) -> FPackageMutationTestResult;

	enum class EAssetRedirectorFixupFailurePoint : uint8
	{
		None,
		PreparePackage,
		PrepareStore,
		StageOriginal,
		PublishPackage,
		ApplyStore,
		Verify,
		DeleteRedirector,
		PublishRegistry,
	};

	ASSETTOOLS_API auto SetAssetRedirectorFixupFailurePointForTesting(
		EAssetRedirectorFixupFailurePoint Point,
		uint32 Occurrence = 1
	) -> void;

}
