#pragma once

#include "CoreMinimal.h"
#include "Widgets/MWidget.h"

namespace Durin
{
	class MTreeViewBase
	{
	public:
		virtual ~MTreeViewBase() = default;
		using FCanExpand = std::function<bool()>;
		enum class EDropPhase { Validate, Drop };
		struct FRowInfo { int32 Depth; bool bHasChildren; int32 ParentIndex; };
		virtual auto GetRowInfoAt(int32 Index) const -> std::optional<FRowInfo> = 0;
		virtual auto IsExpandedAt(int32 Index) const -> bool = 0;
		virtual auto ExpandAt(int32 Index, bool Expand, bool Recursive = false) -> bool = 0;

	protected:
		MONACORE_API static auto GuardDrag(std::shared_ptr<FMonaDragDropOperation> Operation, std::function<bool()> Current)
			-> std::shared_ptr<FMonaDragDropOperation>;
	};
}
