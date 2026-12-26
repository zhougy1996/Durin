#pragma once

#include "CoreMinimal.h"

namespace Durin
{
	class MWindow;
	class MWidget;
	class FMonaStyleSet;
}

namespace Durin::MainFrame
{
	// The primary owns application close. Only Tools receives immediate UI callbacks.
	class FEditorHostWindows
	{
	public:
		auto Initialize(std::shared_ptr<MWindow> Startup, std::string Title, FIntPoint Size, bool bMaximize) -> bool;
		auto Show() const -> void;
		auto RevealTools() const -> void;
		auto ResetHandlers() const -> void;

		std::shared_ptr<const FMonaStyleSet> WorkspaceStyle;
		std::shared_ptr<MWidget> StartupContent;
		std::shared_ptr<MWindow> Primary;
		std::shared_ptr<MWindow> Tools;
	};
}
