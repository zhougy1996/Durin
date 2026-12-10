#pragma once

#include "CoreMinimal.h"

namespace Durin { class FPackagePath; }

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

	// Owns the presentation state of the level save dialogs. The toolkit owns the request.
	class FLevelSaveDialogs
	{
	public:
		using FResolve = std::function<bool(EUnsavedLevelDialogDecision)>;
		using FSubmitPath = std::function<bool(const FPackagePath&)>;

		auto PrepareUnsavedPrompt(std::string InMessage) -> void;
		auto ResetSaveAsForm() -> void;
		auto SetError(std::string InError) -> void { Error = std::move(InError); }
		auto DrawUnsaved(bool bActive, const FResolve& Resolve) -> void;
		auto DrawSaveAs(bool bActive, const FSubmitPath& Submit, const std::function<void()>& Cancel) -> void;

	private:
		std::string Message;
		std::string Error;
		std::array<char, 512> PathInput{};
	};
} // namespace Durin::LevelEditor
