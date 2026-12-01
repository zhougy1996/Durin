#pragma once

#include "Asset/AssetImportData.h"
#include "SceneAssetImportData.gen.h"

namespace Durin
{
#if DURIN_WITH_EDITORONLY_DATA
	// Retains readable scene-output provenance; this receipt does not authorize
	// source reimport. Family source metadata remains in the common base receipt.
	DCLASS(LegacyNames = "Durin::AssetForge::Builtins::DSceneImportData")
	class DSceneAssetImportData final : public DAssetImportData
	{
		GENERATED_BODY()

	public:
		explicit DSceneAssetImportData(const FObjectInitializer& ObjectInitializer)
			: Super(ObjectInitializer) {}

		DPROPERTY()
		std::string SourceIdentity;

		DPROPERTY()
		std::string OutputIdentity;
	};
#endif
}
