#pragma once

#include "PropertyEditor/DetailLayoutBuilder.h"
#include "PropertyEditor/RetainedPropertyLayout.h"

namespace Durin::Tests
{
	// Keep the layout alive for as long as its handles are in use.
	inline auto PropertyRows(const std::shared_ptr<IDetailLayoutBuilder>& Layout) -> std::vector<PropertyEditor::FRetainedPropertyRow>
	{
		std::vector<PropertyEditor::FRetainedPropertyRow> Rows;
		for (auto& Row : PropertyEditor::BuildDetailRows(std::array{Layout}))
			if (auto* Field = std::get_if<PropertyEditor::FRetainedPropertyRow>(&Row))
				Rows.push_back(std::move(*Field));
		return Rows;
	}
}
