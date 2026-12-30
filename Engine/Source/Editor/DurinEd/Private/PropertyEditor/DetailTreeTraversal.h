#pragma once

#include "CoreMinimal.h"
#include "PropertyEditor/DetailTreeNode.h"

namespace Durin
{
	// The visitor controls descent so it can scope placement identity to the current ancestors.
	template<typename Visitor>
	auto WalkDetailTree(const FDetailNodeList& Nodes, const Visitor& Visit) -> void
	{
		for (const auto& Node : Nodes)
			if (Node->MatchesSearch())
				Visit(*Node, [&] { WalkDetailTree(Node->GetAllChildren(), Visit); });
	}
}
