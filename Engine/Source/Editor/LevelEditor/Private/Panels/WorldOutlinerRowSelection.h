#pragma once

#include "CoreMinimal.h"
#include "Delegates/Delegate.h"
#include "LevelEditorSelectionSet.h"
#include "Misc/Guid.h"

namespace Durin::LevelEditor
{
	// Level and folder rows are local to the Outliner. Actor selection stays shared.
	class FWorldOutlinerRowSelection
	{
	public:
		struct FLevelRoot {};
		using FRow = std::variant<std::monostate, FLevelRoot, FGuid>;

		explicit FWorldOutlinerRowSelection(FLevelEditorSelectionSet& InActorSelection)
			: ActorSelection(InActorSelection)
		{
			SelectionHandle = ActorSelection.OnActorSelectionApplied.AddLambda([this](AActor*) { Reset(); });
		}

		~FWorldOutlinerRowSelection() { ActorSelection.OnActorSelectionApplied.Remove(SelectionHandle); }
		FWorldOutlinerRowSelection(const FWorldOutlinerRowSelection&) = delete;
		auto operator=(const FWorldOutlinerRowSelection&) -> FWorldOutlinerRowSelection& = delete;

		auto Select(FRow Row) -> void
		{
			ActorSelection.ClearSelection();
			SelectedRow = Row;
		}

		auto Reset() -> void { SelectedRow = {}; }
		auto IsLevelSelected() const -> bool { return std::holds_alternative<FLevelRoot>(SelectedRow); }
		auto GetSelectedFolder() const -> FGuid
		{
			const auto* FolderId = std::get_if<FGuid>(&SelectedRow);
			return FolderId ? *FolderId : FGuid{};
		}

	private:
		FLevelEditorSelectionSet& ActorSelection;
		FDelegateHandle SelectionHandle;
		FRow SelectedRow;
	};
}
