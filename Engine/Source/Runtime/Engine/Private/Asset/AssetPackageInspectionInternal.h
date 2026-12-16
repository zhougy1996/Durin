#pragma once

#include "CoreMinimal.h"
#include "Misc/UnifiedError.h"
#include "DObject/AssetPath.h"
#include "Serialization/SharedByteBuffer.h"

namespace Durin::ObjectPackage { class FLinkerTables; }

namespace Durin::AssetPrivate
{
	// The caller holds the package read lock for both the main bytes and companion.
	auto ReadPackageWithCompanion(std::string_view PhysicalPath, const FPackagePath& PackagePath,
		FByteView Main, ObjectPackage::FLinkerTables& Linker, FSharedByteBuffer* OutSegment = nullptr)
		-> std::expected<void, UnifiedError::FError>;
}
