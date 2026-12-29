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
		inline constexpr UnifiedError::FErrorId PublicationFailed{"PackageSave", "PublicationFailed"};
		inline constexpr UnifiedError::FErrorId StaleData{"PackageSave", "StaleData"};
		inline constexpr UnifiedError::FErrorId TooLarge{"PackageSave", "TooLarge"};
		inline constexpr UnifiedError::FErrorId Busy{"PackageSave", "Busy"};
		inline constexpr UnifiedError::FErrorId ShuttingDown{"PackageSave", "ShuttingDown"};
	}

	class IPackageSavePolicy;
	struct FAsyncSaveLimits
	{
		size_t MaxOperations = 64;
		uint64 MaxBytes = 256ull * 1024 * 1024;
	};

	struct FPackageSaveOptions
	{
		// Explicit physical destination; an empty path uses the configured resolver.
		std::filesystem::path Destination;
		EPackageSaveMode Mode = EPackageSaveMode::Delta;
		FPackageCaptureOptions Capture;
		bool bKeepDirty = false;
		// Null selects the default file writer.
		std::shared_ptr<IPackageWriter> Writer;
		std::shared_ptr<IPackageSavePolicy> Policy;
	};
	using FPackageDestinationResolver = std::function<std::filesystem::path(const DPackage&)>;
	COREDOBJECT_API auto SetPackageDestinationResolver(FPackageDestinationResolver Resolver) -> void;

}
