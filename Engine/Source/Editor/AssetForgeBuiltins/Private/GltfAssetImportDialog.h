#pragma once

#include "CoreMinimal.h"

#include "Import/ImportDialogSupport.h"
#include "Import/MeshCoordinateImportModel.h"
#include "AssetForge/Builtins/SceneImportDialogState.h"

namespace Durin
{
	// Imports glTF/GLB resources without a LevelEditor workspace.
	class FGltfAssetImportDialog
	{
	public:
		explicit FGltfAssetImportDialog(FImportDialogCallbacks InCallbacks = {});
		auto SetCallbacks(FImportDialogCallbacks InCallbacks) -> void { Callbacks = std::move(InCallbacks); }
		FGltfAssetImportDialog(const FGltfAssetImportDialog&) = delete;
		auto operator=(const FGltfAssetImportDialog&) -> FGltfAssetImportDialog& = delete;

		auto Open(std::string_view DestinationDirectory = {}) -> void;
		auto Draw(bool bAllowAssetMutation) -> void;

	private:
		auto BrowseSource() -> void;
		auto BrowseDestinationDirectory() -> void;
		auto DrawOutputs() -> void;

		FImportDialogCallbacks Callbacks;
		FImportDialogDirectoryModel DestinationDirectory;
		FImportDialogModalState ModalState;
		std::array<char, 512> SourcePathBuffer{};
		FMeshCoordinateImportModel Coordinates;
		AssetForge::Builtins::FAssetImportOptions ImportOptions;
		std::vector<AssetForge::Builtins::FAssetImportSourceMesh> SourceMeshes;
		std::vector<AssetForge::Builtins::FAssetImportSourceScene> SourceScenes;
		AssetForge::Builtins::FSceneImportDialogState Import;
	};
} // namespace Durin
