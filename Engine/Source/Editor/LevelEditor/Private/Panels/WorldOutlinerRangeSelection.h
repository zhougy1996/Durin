#pragma once

#include "CoreMinimal.h"
#include "DObject/ObjectPtr.h"
#include "LevelEditorSelectionSet.h"

namespace Durin::LevelEditor
{
	// Tracks the Outliner row used for Shift selection, including clicks from other panels.
	class FWorldOutlinerRangeSelection
	{
	public:
		explicit FWorldOutlinerRangeSelection(FLevelEditorSelectionSet& InSelection)
			: Selection(InSelection), Anchor(Selection.GetPrimarySelectedActor())
		{
			SelectionHandle = Selection.OnActorSelectionApplied.AddLambda([this](AActor* Actor) {
				Anchor = Actor;
				PendingTarget = nullptr;
			});
		}

		~FWorldOutlinerRangeSelection() { Selection.OnActorSelectionApplied.Remove(SelectionHandle); }
		FWorldOutlinerRangeSelection(const FWorldOutlinerRangeSelection&) = delete;
		auto operator=(const FWorldOutlinerRangeSelection&) -> FWorldOutlinerRangeSelection& = delete;

		auto PruneAnchor() -> void
		{
			if (Anchor && !Selection.CanSelectActor(Anchor.Get())) Anchor = nullptr;
		}

		auto RequestRange(AActor* Actor) -> void { PendingTarget = Actor; }

		auto ApplyPendingRange(const std::vector<AActor*>& VisibleActors) -> void
		{
			auto* Actor = std::exchange(PendingTarget, nullptr).Get();
			if (!Selection.CanSelectActor(Actor)) return;
			PruneAnchor();
			auto First = std::ranges::find(VisibleActors, Anchor.Get());
			auto Last = std::ranges::find(VisibleActors, Actor);
			if (!Anchor || First == VisibleActors.end() || Last == VisibleActors.end())
			{
				Selection.SelectActor(Actor);
				return;
			}
			if (First > Last) std::swap(First, Last);
			Selection.SetSelectedActors(std::vector<AActor*>(First, Last + 1), Actor);
		}

	private:
		FLevelEditorSelectionSet& Selection;
		TObjectPtr<AActor> Anchor;
		TObjectPtr<AActor> PendingTarget;
		FDelegateHandle SelectionHandle;
	};
}
