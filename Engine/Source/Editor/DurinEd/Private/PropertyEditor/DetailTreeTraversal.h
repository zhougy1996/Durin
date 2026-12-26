#pragma once

#include "CoreMinimal.h"
#include "PropertyEditor/IDetailTreeNode.h"

namespace Durin
{
	// Both hosts decide expansion at the node, before visiting its children.
	template<typename Visitor>
	auto WalkDetailTree(FDetailTreeNodes Nodes, const Visitor& Visit) -> void
	{
		for (const auto* Node : Nodes)
			Visit(*Node, [&] { WalkDetailTree(Node->GetChildren(), Visit); });
	}
}
