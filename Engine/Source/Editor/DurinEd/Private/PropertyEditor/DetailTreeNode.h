#pragma once

#include "PropertyEditor/DetailGroup.h"
#include "PropertyEditor/RetainedPropertyLayout.h"

namespace Durin::PropertyEditor
{
	class MDetailsRows;
	class MDetailGroupRow;
	struct FDetailRowProjection;
	struct FDetailRowInstance;

	// Stack-scoped during generation. A group is mounted only when a descendant survives
	// permissions, view filters and custom widget creation.
	struct FDetailRowContext
	{
		MDetailsRows& List;
		const FDetailRowProjection& Args;
		std::vector<std::string> Path;
		FDetailRowContext* Parent = nullptr;
		const FDetailGroup* Group = nullptr;
		// A category starts at zero. Each nested group indents its contents one step.
		size_t Depth = Parent && Parent->Group ? Parent->Depth + 1 : 0;
		std::shared_ptr<MDetailGroupRow> Section;

		bool Mounted = false;
		std::shared_ptr<MWidget> HeaderActions;
		std::vector<std::shared_ptr<MWidget>> Order;

		auto Mount(bool Starred = false) -> void;
		auto AddItem(const std::shared_ptr<FDetailRowInstance>& Instance, bool Header = false) -> void;
	};
}
