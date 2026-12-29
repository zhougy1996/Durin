#pragma once

#include "Framework/Commands/UICommandList.h"

namespace Durin { class DClass; }

namespace Durin::MaterialEditor
{
	class MMaterialGraph;

	// Command identities belong to the editor. Each mounted graph gets its own action list.
	struct FMaterialGraphCommands
	{
		FMaterialGraphCommands();
		auto Bind(const std::shared_ptr<MMaterialGraph>& Graph, std::weak_ptr<const FUICommandList> Parent) const
			-> std::shared_ptr<FUICommandList>;

		FInputBindingManager Bindings;
		std::shared_ptr<const FUICommandInfo> SelectAll, Copy, Cut, Paste, Duplicate, Delete, Backspace, Frame, AddNode, Layout;

	private:
		std::vector<std::pair<std::shared_ptr<const FUICommandInfo>, DClass*>> Creation;
	};
}
