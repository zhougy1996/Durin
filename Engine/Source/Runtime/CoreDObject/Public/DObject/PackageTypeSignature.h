#pragma once

#include "CoreMinimal.h"
#include "CoreDObjectAPI.h"
#include "DObject/PropertyTypeName.h"

namespace Durin
{
	struct FArchiveLogicalTypeDescriptor;
	class FProperty;
	enum class EPackageCaptureReason : uint8;

	namespace PackagePrivate
	{
		COREDOBJECT_API auto MakePackageType(const FArchiveLogicalTypeDescriptor& Type)
			-> std::expected<ObjectPackage::FPropertyTypeName, EPackageCaptureReason>;
		// An empty result denotes a property that cannot bind to a package field.
		COREDOBJECT_API auto MakePackageType(FProperty& Property) -> ObjectPackage::FPropertyTypeName;
	}
}
