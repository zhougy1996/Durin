#pragma once

#include "CoreMinimal.h"
#include "DObject/ObjectKey.h"

#include "Import/ImportDialogSupport.h"
#include "Import/MeshCoordinateImportModel.h"
#include "AssetForge/Builtins/SceneImportDialogState.h"

namespace Durin { class DLevel; }

namespace Durin::LevelEditor
{
	struct FLevelEditorContext;
	// Imports one supported Scene source into a typed multi-asset directory.
	class FSceneImportDialog
	{
	public:
		explicit FSceneImportDialog(FImportDialogCallbacks InCallbacks);
		FSceneImportDialog(const FSceneImportDialog&) = delete;
		auto operator=(const FSceneImportDialog&) -> FSceneImportDialog& = delete;

		auto Open(std::string_view DestinationDirectory = {}) -> void;
		auto Draw(FLevelEditorContext& Context, bool bAllowAssetMutation) -> void;

	private:
		auto BrowseSource() -> void;
		auto BrowseDestinationDirectory() -> void;

		FImportDialogCallbacks Callbacks;
		FImportDialogDirectoryModel DestinationDirectory;
		FImportDialogModalState ModalState;
		std::array<char, 512> SourcePathBuffer{};
		FMeshCoordinateImportModel Coordinates;
		AssetForge::Builtins::FSceneImportDialogState Import;
		bool bIntoLevel = false;
		bool bBistroSurface = false;
		AssetForge::Builtins::FSceneGeometryOptions Geometry;
		TObjectKey<DLevel> TargetLevel;
		std::vector<AssetForge::Builtins::FSceneMeshInstance> Instances;
		std::string LayoutError;
		bool bCloseWhenFinished = false;
	};
} // namespace Durin::LevelEditor
