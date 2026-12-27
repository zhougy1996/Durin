#pragma once

#include "CoreMinimal.h"
#include "DObject/PackageCapture.h"
#include "Misc/PackageWriter.h"
#include "Tasks/Task.h"

namespace Durin
{
	namespace PackageSaveErrors
	{
		inline constexpr UnifiedError::FErrorId InvalidPath{"PackageSave", "InvalidPath"};
		inline constexpr UnifiedError::FErrorId InvalidPackageType{"PackageSave", "InvalidPackageType"};
		inline constexpr UnifiedError::FErrorId IoError{"PackageSave", "IoError"};
		inline constexpr UnifiedError::FErrorId StaleData{"PackageSave", "StaleData"};
		inline constexpr UnifiedError::FErrorId TooLarge{"PackageSave", "TooLarge"};
		inline constexpr UnifiedError::FErrorId Busy{"PackageSave", "Busy"};
		inline constexpr UnifiedError::FErrorId ShuttingDown{"PackageSave", "ShuttingDown"};
	}

	namespace PackageSavePrivate
	{
		// Internal detached-work owner shared by file-only and Engine adapters.
		// A valid blocker denotes temporary capacity pressure. Wait only on this completion.
		COREDOBJECT_API auto CheckAsyncAdmission(uint64 Bytes = 0, Tasks::FTask* Blocker = nullptr, const DPackage* Package = nullptr) -> FSavePackageResult;
		COREDOBJECT_API auto PollAsyncSaves() -> void;
		COREDOBJECT_API auto SetAsyncSaveAdmission(bool bAccepting) -> void;
	}
	// Complete captures all selected values. Delta uses the paired defaults.
	enum class EPackageSaveMode : uint8 { Delta, Complete };
	struct FPackageSaveOptions
	{
		// Explicit physical destination; an empty path uses the configured resolver.
		std::filesystem::path Destination;
		EPackageSaveMode Mode = EPackageSaveMode::Delta;
		FPackageCaptureOptions Capture;
		bool bKeepDirty = false;
	};
	struct FSavePackageContext
	{
		FPackageSaveOptions Options;
		std::shared_ptr<IPackageWriter> Writer = GetFilePackageWriter();
		COREDOBJECT_API auto Save(DPackage* Package) const -> FSavePackageResult;
		COREDOBJECT_API auto SaveAsync(DPackage* Package) const
			-> Tasks::TTask<FSavePackageResult>;
		auto Capture(DPackage* Package, ObjectPackage::FLinkerTables& OutLinker,
			std::vector<FObjectKey>* OutExports = nullptr) const
			-> std::expected<void, FPackageCaptureError>
		{
			return CapturePackageLinker(Package, Options.Mode == EPackageSaveMode::Complete
				? EDefaultDeltaMode::NoDelta : EDefaultDeltaMode::Enabled, Options.Capture, OutLinker, OutExports);
		}
		// Detached callers supply file order and recovery paths; ownership transfers.
		auto BeginWrite(std::vector<FPackageWriteFile> Files) const
			-> std::unique_ptr<IPackageWriteOperation>
		{ return (Writer ? Writer : GetFilePackageWriter())->Begin(std::move(Files)); }
	};
	using FPackageDestinationResolver = std::function<std::filesystem::path(const DPackage&)>;
	COREDOBJECT_API auto SetPackageDestinationResolver(FPackageDestinationResolver Resolver) -> void;

}
