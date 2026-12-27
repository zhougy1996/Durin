#pragma once

#include "CoreMinimal.h"

#include "LevelEditorSelectionSet.h"
#include "ComponentElementSelection.h"
#include "Tools/EditorScriptCall.h"

namespace Durin
{
	class AActor;
	class DActorComponent;
	class DWorld;
	class DLevel;
	class DPackage;
	class FPackagePath;
	class DEditorEngine;
	class DEditorActorSubsystem;
}

namespace Durin::LevelEditor
{
	class FEditorRenameDialog;
	enum class EActorSelectionEdit { Copy, Paste, Duplicate, Delete };

	auto EditActorSelection(EActorSelectionEdit Edit, DEditorActorSubsystem* Editor, DLevel& Level, FLevelEditorSelectionSet& Selection) -> bool;

	// Tracks the displayed world, level, and shared selection for the workspace.
	struct FLevelEditorContext
	{
		DEditorEngine* EditorHost = nullptr;
		std::shared_ptr<FEditorRenameDialog> RenameDialog;
		auto GetActorEditor() const -> DEditorActorSubsystem*;
		// Native input can precede this frame's workspace synchronization.
		auto IsCurrentLevel(const DLevel* Expected) const -> bool;
		auto SynchronizeActiveWorld() -> void;
		auto SynchronizeWorld(DWorld* CurrentWorld) -> void;
		auto GetWorld() const -> DWorld* { return World; }
		auto GetLevel() const -> DLevel* { return Level; }
		auto IsReadOnly() const -> bool { return bReadOnly; }
		std::function<void(std::string)> ReportError;

		auto GetMutableSelectionSet() -> FLevelEditorSelectionSet& { return SelectionSet; }
		auto GetSelectionSet() const -> const FLevelEditorSelectionSet& { return SelectionSet; }
		auto IsActorSelected(const AActor* Actor) const -> bool { return SelectionSet.IsActorSelected(Actor); }
		auto GetPrimarySelectedActor() const -> AActor* { return SelectionSet.GetPrimarySelectedActor(); }
		auto GetSelectedActors() const -> const std::vector<TObjectPtr<AActor>>& { return SelectionSet.GetSelectedActors(); }
		auto GetSelectedComponent() const -> DActorComponent* { return SelectionSet.GetSelectedComponent(); }
		auto SetError(std::string Message) const -> void { if (ReportError) ReportError(std::move(Message)); }

	private:
		DWorld* World = nullptr;
		DLevel* Level = nullptr;
		bool bReadOnly = false;
		FLevelEditorSelectionSet SelectionSet{[this] { return GetWorld(); }, [this] { ElementSelection.Clear(); }};

	public:
		FComponentElementSelection ElementSelection{SelectionSet};

	private:
		std::optional<FEditorScriptTargetPolicyRegistration> ScriptEditPolicy;
	};
} // namespace Durin::LevelEditor
