#pragma once

#include "CoreMinimal.h"

#include "Renderers/DirectionalShadowView.h"
#include "SceneView.h"

namespace Durin
{
	// Indexed by logical projection, shared by depth rendering and receiver sampling.
	struct FDirectionalShadowMapLayout
	{
		uint32 Width = 0;
		uint32 Height = 0;
		std::array<FSceneViewRect, DirectionalShadowCascadeCount> Regions{};

		static auto MaxProjectionSize(uint32 MaxDimension, EDirectionalShadowCandidate Candidate) -> uint32
		{
			return Candidate == EDirectionalShadowCandidate::ThreeCascades ? MaxDimension / 2 : MaxDimension;
		}

		// Equal-size cascades fit tightly in one row. Wrap to a second row
		// only when the device cannot address the full strip.
		static auto MakeAtlas(uint32 Resolution, uint32 Count, uint32 MaxDimension) -> FDirectionalShadowMapLayout
		{
			if (!Resolution || !Count || Count > DirectionalShadowCascadeCount) return {};
			const uint32 Capacity = MaxDimension / Resolution;
			if (!Capacity) return {};
			const uint32 Columns = std::min(Count, Capacity);
			const uint32 Rows = (Count + Columns - 1) / Columns;
			if (Rows > Capacity) return {};
			FDirectionalShadowMapLayout Layout{Columns * Resolution, Rows * Resolution};
			for (uint32 Index = 0; Index < Count; ++Index)
				Layout.Regions[Index] = {
					(Index % Columns) * Resolution, (Index / Columns) * Resolution, Resolution, Resolution};
			return Layout;
		}

		auto IsValidFor(const FPreparedDirectionalShadowView& Shadow) const -> bool
		{
			const uint32 Size = Shadow.Resolution;
			if (!Size || Width < Size || Height < Size || !Shadow.CascadeCount
				|| Shadow.CascadeCount > Regions.size()) return false;
			for (uint32 Index = 0; Index < Shadow.CascadeCount; ++Index)
			{
				const auto& Rect = Regions[Index];
				if (Rect.Width != Size || Rect.Height != Size
					|| Rect.X > Width - Size || Rect.Y > Height - Size) return false;
				for (uint32 Previous = 0; Previous < Index; ++Previous)
				{
					const auto& Other = Regions[Previous];
					if (Rect.X < Other.X + Size && Other.X < Rect.X + Size
						&& Rect.Y < Other.Y + Size && Other.Y < Rect.Y + Size)
						return false;
				}
			}
			return true;
		}
	};
}
