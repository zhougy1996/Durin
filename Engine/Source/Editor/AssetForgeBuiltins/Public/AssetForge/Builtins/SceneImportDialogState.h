#pragma once

#include "CoreMinimal.h"
#include "AssetForge/Builtins/AssetImport.h"
#include "AssetForgeBuiltinsAPI.h"

namespace Durin
{
	struct FImportDialogCallbacks;
}

namespace Durin::AssetForge::Builtins
{
	struct FSceneImportDialogState
	{
		ASSETFORGEBUILTINS_API ~FSceneImportDialogState();
		ASSETFORGEBUILTINS_API auto TryOpen() -> bool;
		ASSETFORGEBUILTINS_API auto ResetSession() -> void;
		ASSETFORGEBUILTINS_API auto Tick() -> FAssetImportStatus*;
		ASSETFORGEBUILTINS_API auto DrawMaterials(const FPackagePath& Directory, bool bCanPreview,
			bool bAllowExisting, const FImportDialogCallbacks& Callbacks) -> void;
		ASSETFORGEBUILTINS_API auto Submit(const FPackagePath& Directory, const FImportDialogCallbacks& Callbacks) -> void;

		FSceneMaterialImportOptions MaterialOptions;
		FAssetImportPreview OutputPreview;
		bool bPreviewDirty = true;
		std::unique_ptr<FSceneImportPreview> Session;
		std::shared_ptr<FImportResult> Execution;
		bool bCompletionPending = false;

	private:
		std::array<char, 128> MaterialSearch{};
	};
}
