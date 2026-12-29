#include "Widgets/MonaWidgetRoot.h"

namespace Durin
{
	auto FMonaWidgetRoot::RequestFullRebuild() -> void
	{
		Invalidation.RequestFullRebuild();
	}

#if !DURIN_BUILD_SHIPPING
	auto FMonaWidgetRoot::Inspect(FVector2f Pixels) -> std::vector<FMonaWidgetInspection>
	{
		std::vector<FMonaWidgetInspection> Result;
		// Inspection includes disabled hits that routing deliberately skips.
		for (auto Node = Pick(Pixels); Node; Node = Node->GetParent())
			Result.emplace_back(Node->GetName(), typeid(*Node).name(), Node->GetArrangedGeometry(),
				Node == GetFocus(), Node == GetCapture());
		return Result;
	}
#endif
}
