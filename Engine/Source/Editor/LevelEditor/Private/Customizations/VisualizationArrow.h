#pragma once

#include "CoreMinimal.h"

namespace Durin::LevelEditor
{
	// An open head stays readable from either side of the arrow.
	inline auto DrawVisualizationArrow(const FVector3& Start, const FVector3& Forward,
		const FVector3& Right, const FVector3& Up, double Length, double HeadLength,
		double HeadRadius, const auto& AddLine) -> void
	{
		const FVector3 Tip = Start + Forward * Length;
		const FVector3 HeadBase = Tip - Forward * HeadLength;
		AddLine(Start, Tip);
		AddLine(Tip, HeadBase + Right * HeadRadius);
		AddLine(Tip, HeadBase - Right * HeadRadius);
		AddLine(Tip, HeadBase + Up * HeadRadius);
		AddLine(Tip, HeadBase - Up * HeadRadius);
	}
}
