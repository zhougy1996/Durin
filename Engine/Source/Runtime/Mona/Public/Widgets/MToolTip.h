#pragma once

#include "CoreMinimal.h"
#include "MonaAPI.h"
#include "Widgets/MonaWidgetRoot.h"

namespace Durin
{
	// The owner supplies placement bounds. Both presentation methods ignore pointer input.
	class FMonaToolTipPresenter
	{
	public:
		using FSnapshot = std::shared_ptr<const FMonaWindowElementList>;
		MONA_API auto Update(FMonaWidgetRoot& Owner, double Now) -> FSnapshot;
		auto GetPopupLayer() const -> const FMonaPopupLayer& { return PopupLayer; }
		auto Close() -> void { Delay.Cancel(); Target.reset(); Active.reset(); PopupLayer = {}; }

	private:
		struct FPresentation
		{
			std::weak_ptr<const FMonaToolTip> Source;
			std::shared_ptr<MWidget> Content;
			FMonaWidgetRoot Layer;
			FMonaRect Bounds{};
			bool bExternal = false;
			FSnapshot Base, Foreground, Combined;
		};
		FMonaPopupLayer PopupLayer;
		std::weak_ptr<MWidget> Target;
		uint64 Generation = 0;
		FMonaActiveTimerHandle Delay;
		double OpenAt = 0;
		FVector2f Anchor{};
		std::unique_ptr<FPresentation> Active;
	};
}
