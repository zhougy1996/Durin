#pragma once

#include "CoreMinimal.h"
#include "Math/Vector.h"

namespace Durin
{
	class MWidget;
	class FMonaNamedStyleSet;

	// One local player's retained tree. Game code receives values, never a render target.
	class IGameLayer
	{
	public:
		virtual ~IGameLayer() = default;
		virtual auto Content() const -> std::shared_ptr<MWidget> = 0;
		virtual auto StyleSet() const -> std::shared_ptr<const FMonaNamedStyleSet> { return {}; }
		virtual auto UpdatePosition(std::optional<FVector3> Position) -> void = 0;
		virtual auto ShowMenu(bool bShow) -> void = 0;
		virtual auto TakeResumeRequest() -> bool = 0;
	};
}
