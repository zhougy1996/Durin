#pragma once

#include "CoreMinimal.h"

#include "LevelEditorSelectionSet.h"
#include "ComponentElementSelection.h"
#include "Documents/LevelDocumentState.h"
#include "Viewport/LevelViewportActions.h"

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
	// Coordinates shared selection for editor modes and panels observing the active document.
	struct FLevelEditorContext
	{
		DEditorEngine* EditorHost = nullptr;
		auto GetActorEditor() const -> DEditorActorSubsystem*;
		auto GetWorld() const -> DWorld* { return Document ? Document->GetWorld() : nullptr; }
		auto GetLevel() const -> DLevel* { return Document ? Document->GetLevel() : nullptr; }
		auto IsReadOnly() const -> bool { return Document && Document->IsReadOnly(); }
		const FLevelViewportActions* Viewport = nullptr;
		std::function<void(std::string)> ReportError;

		auto GetMutableSelectionSet() -> FLevelEditorSelectionSet& { return SelectionSet; }
		auto GetSelectionSet() const -> const FLevelEditorSelectionSet& { return SelectionSet; }
		auto IsActorSelected(const AActor* Actor) const -> bool { return SelectionSet.IsActorSelected(Actor); }
		auto GetPrimarySelectedActor() const -> AActor* { return SelectionSet.GetPrimarySelectedActor(); }
		auto GetSelectedActors() const -> const std::vector<TObjectPtr<AActor>>& { return SelectionSet.GetSelectedActors(); }
		auto GetSelectedComponent() const -> DActorComponent* { return SelectionSet.GetSelectedComponent(); }
		auto SetError(std::string Message) const -> void { if (ReportError) ReportError(std::move(Message)); }

	private:
		friend class FLevelDocumentState;
		const FLevelDocumentState* Document = nullptr;
		auto SynchronizeSelection(bool bDocumentChanged) -> void;
		FLevelEditorSelectionSet SelectionSet{[this] { return GetWorld(); }, [this] { ElementSelection.Clear(); }};

	public:
		FComponentElementSelection ElementSelection{SelectionSet};
	};
} // namespace Durin::LevelEditor
