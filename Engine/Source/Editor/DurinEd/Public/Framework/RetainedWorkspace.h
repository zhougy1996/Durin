#pragma once

#include "CoreMinimal.h"
#include "Docking/DockLayout.h"

namespace Durin
{
	class MWidget;

	// A new instance starts a new prompt. Hosts report dismissal on that instance only.
	struct FWorkspaceDialog
	{
		std::string Title;
		std::shared_ptr<MWidget> Content;
		std::shared_ptr<MWidget> InitialFocus;
		bool bCancelled = false;
	};

	// The toolkit owns the session. The host owns placement and dialog presentation.
	class IRetainedWorkspace
	{
	public:
		using FOpenPanel = std::function<void(std::string_view)>;
		virtual ~IRetainedWorkspace() = default;
		virtual auto SetPanelOpener(FOpenPanel Open) -> void = 0;
		virtual auto PanelContent(const Dock::FKey& Key) -> std::shared_ptr<MWidget> = 0;
		virtual auto BeginLayoutEdit(bool Detaching) -> std::function<bool()> = 0;
		virtual auto FocusPanel(std::string_view Panel) -> void = 0;
		virtual auto GetDialog() const -> std::shared_ptr<FWorkspaceDialog> = 0;
	};
}
