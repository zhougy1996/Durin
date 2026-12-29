#pragma once

#include "CoreMinimal.h"
#include "PropertyEditor/IDetailTreeNode.h"

namespace Durin
{
	// The visitor controls descent so it can scope placement identity to the current ancestors.
	template<typename Visitor>
	auto WalkDetailTree(FDetailTreeNodes Nodes, const Visitor& Visit) -> void
	{
		for (const auto* Node : Nodes)
			Visit(*Node, [&] { WalkDetailTree(Node->GetChildren(), Visit); });
	}
}
