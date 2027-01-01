#pragma once

#include "Widgets/MEditableText.h"
#include "Workspace/LevelEditorCommands.h"

namespace Durin::LevelEditor
{
	// The draft belongs to the panel. Scrolling can recycle the target row.
	class MLevelRenameEntry final : public MTextEntry
	{
	public:
		struct FArguments {};
		auto Construct(FArguments) -> void { MTextEntry::Construct({}, {}); }
		FLevelRenameTarget Target;
		std::string Original;
		std::function<bool(const std::string&)> Commit;

		auto Start(FLevelRenameTarget InTarget, const std::string& Name) -> void
		{
			Target = InTarget;
			Original = Name;
			BeginText(Name, true);
			RequestFocus();
		}

	private:
		auto AcceptText(const std::string& Text, EMonaTextCommit Reason) -> bool override
		{
			return Reason != EMonaTextCommit::FocusTransfer && Commit(Text);
		}
	};
}
