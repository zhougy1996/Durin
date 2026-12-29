#pragma once

#include "CoreMinimal.h"
#include "Widgets/MWidget.h"

namespace Durin
{
	class FMonaUser
	{
		friend class MWidget;
		friend class FMonaWidgetRoot;
		friend class FMonaMenuStack;
		friend class FMonaApplicationBase;
		friend struct FMonaEventRouter;
		FMonaWidgetRoot* FocusOwner = nullptr;
		FMonaWidgetRoot* TipOwner = nullptr;
		std::weak_ptr<MWidget> ToolTipTarget;
		uint64 ToolTipGeneration = 0;
		auto ToolTipInput(FMonaWidgetRoot& Root, const FMonaInput& Event) -> void;
		auto ClearToolTip() -> void
		{
			ToolTipTarget.reset();
			TipOwner = nullptr;
			++ToolTipGeneration;
		}
	};
}
