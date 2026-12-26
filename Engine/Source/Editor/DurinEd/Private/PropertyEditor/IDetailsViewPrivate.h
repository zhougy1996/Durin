#pragma once

#include "CoreMinimal.h"
#include "PropertyEditor/DetailLayoutBuilder.h"
#include "PropertyEditor/MonaDetailsView.h"

namespace Durin
{
	// Drain actions before touching cached layouts or validating roots.
	class IDetailsViewPrivate : public IMonaDetailsView
	{
	public:
		auto InvalidateLayoutCache() -> void final { bRefreshRequested = true; }
		auto EnqueueDeferredAction(std::function<void()> Action) -> void final
		{
			if (Action) DeferredActions.push_back(std::move(Action));
		}

	protected:
		auto RunDeferredActions() -> void
		{
			while (!DeferredActions.empty())
			{
				auto Action = std::move(DeferredActions.front());
				DeferredActions.pop_front();
				Action();
			}
		}
		auto ClearDeferredActions() -> void { DeferredActions.clear(); }
		auto ConsumeRefreshRequest() -> bool { return std::exchange(bRefreshRequested, false); }
		static auto IsLayoutCurrent(const IDetailLayoutBuilder& Layout) -> bool
		{
			return Layout.AreCustomizationsCurrent() && Layout.IsCacheValid();
		}

	private:
		bool bRefreshRequested = true;
		std::deque<std::function<void()>> DeferredActions;
	};
}
