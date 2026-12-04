#include "Assets/EditorAssetMoveCoordinator.h"

#include "AssetRenameData.h"
#include "DObject/Package.h"

#include "AssetTools/IAssetTools.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "Misc/FeedbackContext.h"
#include "Settings/LevelEditorWorkspaceSettings.h"
#include "Workspace/LevelEditorContext.h"
#include "Panels/SceneViewportPanel.h"

namespace Durin::LevelEditor
{
	FEditorAssetMoveCoordinator::FEditorAssetMoveCoordinator(
		FLevelEditorContext& InContext,
		FLevelEditorWorkspaceSettings& InWorkspaceSettings,
		FSceneViewportPanel& InSceneViewportPanel
	)
		: Context(InContext)
		, WorkspaceSettings(InWorkspaceSettings)
		, SceneViewportPanel(InSceneViewportPanel)
	{
		RenameHandle = Durin::OnAssetRenamed().AddLambda([this](const FAssetData& Asset, const FSoftObjectPath& Old) { OnAssetRenamed(Asset, Old); });
	}

	FEditorAssetMoveCoordinator::~FEditorAssetMoveCoordinator()
	{
		Durin::OnAssetRenamed().Remove(RenameHandle);
	}

	auto FEditorAssetMoveCoordinator::RenameLevel(DWorld& World, std::string_view NewName, std::string& OutDiagnostic) -> bool
	{
		OutDiagnostic.clear();
		if (NewName.empty())
		{
			OutDiagnostic = "Level name cannot be empty.";
			return false;
		}
		if (NewName.find_first_of("/\\") != std::string_view::npos)
		{
			OutDiagnostic = "Level name cannot contain path separators.";
			return false;
		}

		const auto* Package = World.GetPackage();
		const auto& PackagePath = Package->GetPackagePathIdentity();
		const auto Source = PackagePath.GetView();
		const auto Directory = Source.substr(0, Source.find_last_of('/'));
		FPackagePath Destination;
		if (const auto Validation = FPackagePath::TryCreateWithDiagnostic(
			std::string(Directory) + "/" + std::string(NewName), Destination); !Validation)
		{
			OutDiagnostic = ToString(Validation.error());
			return false;
		}

		if (Context.GetWorld() == &World) WorkspaceSettings.CaptureViewportState(Context, SceneViewportPanel);
		const FAssetRenameData Rename{TWeakObjectPtr<DObject>(&World), Directory, NewName};
		auto& FallbackFeedback = FFeedbackContext::Get();
		FFeedbackContext ResultFeedback({}, [&](ELogLevel Level, std::string_view Message) {
			if (Level >= ELogLevel::Error)
			{
				if (!OutDiagnostic.empty()) OutDiagnostic += "\n";
				OutDiagnostic += Message;
			}
			FallbackFeedback.Serialize(Level, Message);
		});
		FScopedFeedbackContext FeedbackScope(ResultFeedback);
		return IAssetTools::Get().RenameAssets(std::span{&Rename, 1});
	}

	auto FEditorAssetMoveCoordinator::OnAssetRenamed(const FAssetData& Asset, const FSoftObjectPath& Old) -> void
	{
		if (!Context.GetLevel() || !Context.GetLevel()->GetWorld() || Asset.AssetPath.ToString() != Context.GetLevel()->GetWorld()->GetObjectPath()) return;
		WorkspaceSettings.MoveViewportState(Old.GetPackagePath().ToString(), Asset.AssetPath.GetPackagePath().ToString());
		if (!WorkspaceSettings.Save(&SceneViewportPanel)) DURIN_WARN_CATEGORY("LevelEditor", "Could not persist viewport state after asset rename.");
	}
}
