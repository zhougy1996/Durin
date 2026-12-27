#pragma once

#include "CoreMinimal.h"

#include "Framework/RetainedWorkspace.h"

namespace Durin { class FPackagePath; class MEditableText; class MLabel; }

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

	// Input only queues a choice. The owning toolkit resolves it on its next update.
	class FLevelSaveDialog final : public FWorkspaceDialog
	{
	public:
		static auto Create(std::string UnsavedMessage = {}) -> std::shared_ptr<FLevelSaveDialog>;
		auto SetError(std::string Message) -> void;
		auto TakeDecision() -> EUnsavedLevelDialogDecision;
		auto ReadPath(FPackagePath& Path) -> bool;
		auto IsSaveAs() const -> bool { return Field != nullptr; }

	private:
		std::shared_ptr<MEditableText> Field;
		std::shared_ptr<MLabel> Error;
		std::string RejectedPath;
		EUnsavedLevelDialogDecision Decision = EUnsavedLevelDialogDecision::None;
	};
}
