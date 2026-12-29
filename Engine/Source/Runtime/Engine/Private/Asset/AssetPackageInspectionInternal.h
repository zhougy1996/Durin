#pragma once

#include "CoreMinimal.h"
#include "Misc/UnifiedError.h"
#include "DObject/AssetPath.h"
#include "DObject/PackageBulkStorage.h"

namespace Durin::ObjectPackage { class FLinkerTables; }

namespace Durin::AssetPrivate
{
	// The caller holds the package read lock for both the main bytes and companion.
	// External bytes are verified but retained only as requested storage slices.
	auto ReadPackageWithCompanion(std::string_view PhysicalPath, const FPackagePath& PackagePath,
		FByteView Main, ObjectPackage::FLinkerTables& Linker, std::vector<FPackageBulkStoragePayload>* OutStorage = nullptr)
		-> std::expected<void, UnifiedError::FError>;
}
