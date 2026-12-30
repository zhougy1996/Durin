#pragma once

#include "CoreMinimal.h"
#include "CoreDObjectAPI.h"
#include "DObject/AssetRegistryTags.h"

namespace Durin
{
	class FMemoryReader;
	class FMemoryWriter;
	struct FPrimaryAssetId;
	struct FAssetBundleData;

	// Package and Registry cache share the same per-asset records.
	COREDOBJECT_API auto WriteAssetRegistryTags(FMemoryWriter& Writer, const FAssetDataTagMap& Tags) -> bool;
	COREDOBJECT_API auto ReadAssetRegistryTags(FMemoryReader& Reader, FAssetDataTagMap& Tags) -> bool;

	COREDOBJECT_API auto WriteAssetManagementMetadata(FMemoryWriter& Writer,
		const FPrimaryAssetId& Id, const FAssetBundleData& Data) -> bool;
	COREDOBJECT_API auto ReadAssetManagementMetadata(FMemoryReader& Reader,
		FPrimaryAssetId& Id, FAssetBundleData& Data) -> bool;
}
