#pragma once

#include "CoreMinimal.h"

#include "AssetRegistry/Catalog.h"

namespace Durin { class DWorld; }

namespace Durin::LevelEditor
{
	class FLevelEditorWorkspaceSettings;
	struct FLevelEditorContext;
	class FSceneViewportPanel;

	// Extends an Engine Asset move with editor-owned state keyed by asset path.
	// Applies asset moves while keeping open editors and scene references coherent.
	class FEditorAssetMoveCoordinator final
	{
	public:
		FEditorAssetMoveCoordinator(
			FLevelEditorContext& InContext,
			FLevelEditorWorkspaceSettings& InWorkspaceSettings,
			FSceneViewportPanel& InSceneViewportPanel
		);
		~FEditorAssetMoveCoordinator();

		auto RenameLevel(DWorld& World, std::string_view NewName, std::string& OutDiagnostic) -> bool;

	private:
		auto OnAssetRenamed(const FAssetData& Asset, const FSoftObjectPath& Old) -> void;

		FLevelEditorContext& Context;
		FLevelEditorWorkspaceSettings& WorkspaceSettings;
		FSceneViewportPanel& SceneViewportPanel;
		FDelegateHandle RenameHandle;
	};
} // namespace Durin::LevelEditor
