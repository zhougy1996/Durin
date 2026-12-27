#pragma once

#include "CoreMinimal.h"
#include "DObject/AssetPath.h"
#include "Editor/EditorSubsystem.h"
#include "LevelEditorAPI.h"
#include "LevelEditorSubsystem.gen.h"

namespace Durin
{
	struct FLevelEditorHostContext;
	// Per-host scripting entrypoints; the editor engine owns the actual PIE lifetime.
	DCLASS()
	class DLevelEditorSubsystem : public DEditorSubsystem
	{
		GENERATED_BODY()
	public:
		LEVELEDITOR_API explicit DLevelEditorSubsystem(const FObjectInitializer& Initializer);
		LEVELEDITOR_API auto Initialize(FSubsystemCollection& Collection) -> void override;
		LEVELEDITOR_API auto Deinitialize() noexcept -> void override;
		// Interactive request. Acceptance includes a pending save decision.
		LEVELEDITOR_API auto RequestOpenLevel(const FSoftObjectPath& Path) -> bool;
		// Synchronously loads without a save prompt; true means the requested map is active.
		DFUNCTION(Category = "Level")
		LEVELEDITOR_API auto LoadLevel(const std::string& AssetPath) -> bool;
		DFUNCTION(Category = "Play in Editor")
		LEVELEDITOR_API auto IsInPlayInEditor() const -> bool;
		DFUNCTION(Category = "Play in Editor")
		LEVELEDITOR_API auto EditorRequestBeginPlay() -> void;
		DFUNCTION(Category = "Play in Editor")
		LEVELEDITOR_API auto EditorRequestEndPlay() -> void;
		DFUNCTION(Category = "Play in Editor")
		LEVELEDITOR_API auto SetPlaySessionPaused(bool bPaused) -> bool;
		DFUNCTION(Category = "Play in Editor")
		LEVELEDITOR_API auto IsPlaySessionPaused() const -> bool;
		auto SetHostContext(std::shared_ptr<FLevelEditorHostContext> Context) -> void { HostContext = std::move(Context); }
		auto GetHostContext() const -> std::shared_ptr<FLevelEditorHostContext> { return HostContext; }
	private:
		std::shared_ptr<FLevelEditorHostContext> HostContext;
		auto GetActiveEditor() const -> DEditorEngine*;
	};
}
