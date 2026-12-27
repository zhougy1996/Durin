#pragma once

#include "Framework/RetainedWorkspace.h"
#include "Workspace/LevelEditorCommands.h"

namespace Durin { class MLabel; }

namespace Durin::LevelEditor
{
	class MNameField;

	class FEditorRenameDialog final : public FWorkspaceDialog
	{
	public:
		static auto Open(FLevelEditorContext& Context, FLevelRenameTarget Target) -> bool;
		static auto Update(FLevelEditorContext& Context, const FLevelEditorCommands& Commands) -> void;

	private:
		FLevelRenameTarget Target;
		std::string Original;
		std::shared_ptr<MNameField> Field;
		std::shared_ptr<MLabel> Error;
	};
}
