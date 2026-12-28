#pragma once

#include "Application/MonaUICommandList.h"

namespace Durin { class DClass; }

namespace Durin::MaterialEditor
{
	class MMaterialGraph;

	// Command identities belong to the editor. Each mounted graph gets its own action list.
	struct FMaterialGraphCommands
	{
		FMaterialGraphCommands();
		auto Bind(const std::shared_ptr<MMaterialGraph>& Graph, std::weak_ptr<const FMonaUICommandList> Parent) const
			-> std::shared_ptr<FMonaUICommandList>;

		FMonaInputBindingManager Bindings;
		FMonaUICommand SelectAll, Copy, Cut, Paste, Duplicate, Delete, Backspace, Frame, AddNode, Layout;

	private:
		std::vector<std::pair<FMonaUICommand, DClass*>> Creation;
	};
}
