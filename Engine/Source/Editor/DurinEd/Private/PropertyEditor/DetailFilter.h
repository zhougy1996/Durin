#pragma once

#include "PropertyEditor/DetailFilters.h"

namespace Durin
{
	class FDetailItemNode;
	struct FDetailFilter
	{
		const PropertyEditor::FDetailFilters& Options;
		bool Searching;
		bool ShowFunctions;
		uint64 PermissionEpoch;
		std::vector<std::shared_ptr<FDetailItemNode>>& Permissions;
		PropertyEditor::FDetailBindingSet& Watches;
		std::function<void()> ModifiedChanged;
		auto Filtering() const -> bool { return Searching || Options.RestrictsRows(); }
	};
}
