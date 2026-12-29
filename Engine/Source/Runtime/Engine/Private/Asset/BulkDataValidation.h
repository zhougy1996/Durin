#pragma once

#include "CoreMinimal.h"
#include "Asset/PackageResource.h"
#include "Hash/XxHash.h"

namespace Durin::AssetPrivate
{
	// Only whole fields have an independent digest. Raw resource ranges may be arbitrary.
	auto VerifyBulkField(FPackageResourceReadResult Read, uint64 Offset, uint64 Size, FXxHash128 Expected)
		-> FPackageResourceReadResult;
}
