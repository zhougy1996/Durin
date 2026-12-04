#pragma once

#include "CoreMinimal.h"

namespace Durin::LevelEditor
{
	// Identifies the user decision returned by the unsaved-level modal.
	enum class EUnsavedLevelDialogDecision : uint8
	{
		None,
		Save,
		Discard,
		Cancel
	};

	// Presents the unsaved-level modal and reports a decision without owning level transitions.
	class FUnsavedLevelDialogPresenter
	{
	public:
		using FResolve = std::function<bool(EUnsavedLevelDialogDecision)>;

		auto Draw(bool bActive, bool bRequestOpen, std::string_view Message, std::string_view Error, const FResolve& Resolve)
			-> void;
	};
} // namespace Durin::LevelEditor
