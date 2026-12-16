#pragma once

#include "CoreMinimal.h"
#include "CoreDObjectAPI.h"
#include "DObject/AssetRegistryTags.h"

namespace Durin
{
	class FBinaryReader;
	class FBinaryWriter;
	struct FPrimaryAssetId;
	struct FAssetBundleData;

	// Package and Registry cache share the same per-asset records.
	COREDOBJECT_API auto WriteAssetRegistryTags(FBinaryWriter& Writer, const FAssetDataTagMap& Tags) -> bool;
	COREDOBJECT_API auto ReadAssetRegistryTags(FBinaryReader& Reader, FAssetDataTagMap& Tags) -> bool;

	COREDOBJECT_API auto WriteAssetManagementMetadata(FBinaryWriter& Writer,
		const FPrimaryAssetId& Id, const FAssetBundleData& Data) -> bool;
	COREDOBJECT_API auto ReadAssetManagementMetadata(FBinaryReader& Reader,
		FPrimaryAssetId& Id, FAssetBundleData& Data) -> bool;
}
