#pragma once

#include "PropertyEditor/DetailLayoutBuilder.h"
#include "PropertyEditor/RetainedPropertyLayout.h"

namespace Durin::Tests
{
	// Keep the layout alive for as long as its handles are in use.
	inline auto PropertyRows(std::span<const std::shared_ptr<IDetailLayoutBuilder>> Layouts) -> std::vector<PropertyEditor::FDetailPropertyBinding>
	{
		std::vector<PropertyEditor::FDetailPropertyBinding> Rows;
		auto Visit = [&](const auto& Self, const FDetailNodeList& Nodes) -> void {
			for (const auto& Node : Nodes)
			{
				if (!Node->MatchesSearch()) continue;
				if (auto* Row = Node->GetPropertyBinding()) Rows.push_back(*Row);
				FDetailNodeList Children;
				Node->GetChildren(Children, true);
				Self(Self, Children);
			}
		};
		FDetailLayoutData Data{{Layouts.begin(), Layouts.end()}};
		Visit(Visit, Data.GetRootTreeNodes());
		return Rows;
	}

	inline auto PropertyRows(const std::shared_ptr<IDetailLayoutBuilder>& Layout) -> std::vector<PropertyEditor::FDetailPropertyBinding>
	{
		return PropertyRows(std::array{Layout});
	}
}
