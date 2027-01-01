#include "Widgets/MTreeViewBase.h"

namespace Durin
{
	auto MTreeViewBase::GuardDrag(std::shared_ptr<FMonaDragDropOperation> Operation, std::function<bool()> Current)
		-> std::shared_ptr<FMonaDragDropOperation>
	{
		if (!Operation || !Current()) return {};
		Operation->SourceGuard = std::move(Current);
		return Operation;
	}
}
