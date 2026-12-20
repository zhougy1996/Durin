#pragma once

#include "CoreMinimal.h"
#include "Misc/UnifiedError.h"
#include "Asset/LoadErrors.h"
#include "Asset/CookedAsset.h"
#include "DObject/AssetPath.h"
#include "Hash/XxHash.h"

namespace Durin::AssetPrivate
{
	struct FCookedPackageIdentity
	{
		FXxHash128 Digest;
		EPackageExtension Extension;
	};
	using FCookedPackageIndex = std::unordered_map<FPackagePath, FCookedPackageIdentity>;

	// Publishes the complete catalog before handing its package identities to the loader.
	auto InitializeCookedAssetRegistry(const FAssetRuntimeConfiguration& Configuration, std::shared_ptr<const FCookedPackageIndex>& OutPackageIndex) -> std::expected<void, Durin::UnifiedError::FError>;
}
