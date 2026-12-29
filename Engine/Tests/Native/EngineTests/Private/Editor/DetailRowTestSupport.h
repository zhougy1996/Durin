#pragma once

#include "PropertyEditor/DetailLayoutBuilder.h"
#include "PropertyEditor/RetainedPropertyLayout.h"

namespace Durin::Tests
{
	// Keep the layout alive for as long as its handles are in use.
	inline auto PropertyRows(std::span<const std::shared_ptr<IDetailLayoutBuilder>> Layouts) -> std::vector<PropertyEditor::FRetainedPropertyRow>
	{
		std::vector<PropertyEditor::FRetainedPropertyRow> Rows;
		auto Visit = [&](const auto& Self, FDetailTreeNodes Nodes) -> void {
			for (const auto* Node : Nodes)
			{
				if (auto* Row = Node->GetPropertyEditor()) Rows.push_back(*Row);
				Self(Self, Node->GetChildren());
			}
		};
		Visit(Visit, GenerateDetailNodes(Layouts));
		return Rows;
	}

	inline auto PropertyRows(const std::shared_ptr<IDetailLayoutBuilder>& Layout) -> std::vector<PropertyEditor::FRetainedPropertyRow>
	{
		return PropertyRows(std::array{Layout});
	}
}
