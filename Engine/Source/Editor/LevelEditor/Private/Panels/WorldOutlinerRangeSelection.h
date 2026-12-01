#pragma once

#include "CoreMinimal.h"
#include "DObject/ObjectPtr.h"
#include "Engine/World.h"
#include "Workspace/LevelEditorContext.h"

namespace Durin::LevelEditor
{
	// Tracks the Outliner row used for Shift selection, including clicks from other panels.
	class FWorldOutlinerRangeSelection
	{
	public:
		explicit FWorldOutlinerRangeSelection(FLevelEditorContext& InContext)
			: Context(InContext), Anchor(Context.GetPrimarySelectedActor())
		{
			SelectionHandle = Context.OnActorSelectionApplied.AddLambda([this](AActor* Actor) { Anchor = Actor; });
		}

		~FWorldOutlinerRangeSelection() { Context.OnActorSelectionApplied.Remove(SelectionHandle); }
		FWorldOutlinerRangeSelection(const FWorldOutlinerRangeSelection&) = delete;
		auto operator=(const FWorldOutlinerRangeSelection&) -> FWorldOutlinerRangeSelection& = delete;

		auto PruneAnchor() -> void
		{
			if (Anchor && (!Context.World || !Context.World->ContainsActor(Anchor.Get()))) Anchor = nullptr;
		}

		auto SelectRange(AActor* Actor, const std::vector<AActor*>& VisibleActors) -> void
		{
			if (!Context.World || !Context.World->ContainsActor(Actor)) return;
			PruneAnchor();
			auto First = std::ranges::find(VisibleActors, Anchor.Get());
			auto Last = std::ranges::find(VisibleActors, Actor);
			if (!Anchor || First == VisibleActors.end() || Last == VisibleActors.end())
			{
				Context.SelectActor(Actor);
				return;
			}
			if (First > Last) std::swap(First, Last);
			Context.SetSelectedActors(std::vector<AActor*>(First, Last + 1), Actor);
		}

	private:
		FLevelEditorContext& Context;
		TObjectPtr<AActor> Anchor;
		FDelegateHandle SelectionHandle;
	};
}
