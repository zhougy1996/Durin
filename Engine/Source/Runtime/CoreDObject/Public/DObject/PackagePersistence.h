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
		// Required physical destination.
		std::filesystem::path Destination;
		EPackageSaveMode Mode = EPackageSaveMode::Delta;
		FPackageCaptureOptions Capture;
		bool bKeepDirty = false;
		std::shared_ptr<IPackageSavePolicy> Policy;
	};
}
