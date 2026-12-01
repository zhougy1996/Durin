#pragma once

#include "CoreMinimal.h"

#include "Delegates/Delegate.h"
#include "LevelEditorSelectionSet.h"
#include "Customizations/ComponentElementSelection.h"
#include "Tools/EditorScriptCall.h"

namespace Durin
{
	enum class EPlayStartLocation : uint8;
	enum class EPlayDestination : uint8;
}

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
	// Shares active world, selection, play, and viewport state across editor panels.
	struct FLevelEditorContext
	{
		DEditorEngine* EditorHost = nullptr;
		auto GetActorEditor() const -> DEditorActorSubsystem*;
		DWorld* World = nullptr;
		DLevel* Level = nullptr;
		bool bReadOnly = false;
		bool bSimulatePhysics = true;
		std::function<void(std::string)> ReportError;
		std::function<bool(std::string_view)> RenameLevel;
		std::function<void(AActor*)> FocusActor;
		std::function<void(EPlayStartLocation, EPlayDestination)> StartPlay;
		std::function<void(bool)> ApplyPlayChanges;
		std::function<bool(std::string_view)> ActivateViewportEditMode;
		std::function<bool()> CancelViewportTransform;
		std::function<bool(const FPackagePath&, std::string&)> RevealAsset;
		std::function<bool(const FPackagePath&, std::string&)> OpenAsset;

		auto Synchronize(DWorld* CurrentWorld) -> void;
		auto SelectActor(AActor* Actor) -> void;
		auto ToggleActorSelection(AActor* Actor) -> void;
		// Reports the actor acted on, including a toggled-off actor. Clear reports nullptr.
		TMulticastDelegate<void(AActor*)> OnActorSelectionApplied;
		auto SetSelectedActors(const std::vector<AActor*>& Actors, AActor* PrimaryActor = nullptr) -> void;
		auto ClearSelection() -> void;
		auto GetSelectionSet() const -> const FLevelEditorSelectionSet& { return SelectionSet; }
		auto IsActorSelected(const AActor* Actor) const -> bool { return SelectionSet.IsActorSelected(Actor); }
		auto GetPrimarySelectedActor() const -> AActor* { return SelectionSet.GetPrimarySelectedActor(); }
		auto GetSelectedActors() const -> const std::vector<TObjectPtr<AActor>>& { return SelectionSet.GetSelectedActors(); }
		auto SelectComponent(DActorComponent* Component) -> void;
		auto GetSelectedComponent() const -> DActorComponent* { return SelectionSet.GetSelectedComponent(); }
		FComponentElementSelection ElementSelection{*this};
		auto SetError(std::string Message) const -> void { if (ReportError) ReportError(std::move(Message)); }

	private:
        std::unique_ptr<FEditorScriptTargetPolicyRegistration> ScriptEditPolicy;
		FLevelEditorSelectionSet SelectionSet;
	};
} // namespace Durin::LevelEditor
