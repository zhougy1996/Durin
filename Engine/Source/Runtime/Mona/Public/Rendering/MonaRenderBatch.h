#pragma once

#include "CoreMinimal.h"

#include "Rendering/MonaDrawElements.h"

namespace Durin::Mona
{
	// One instance per quad. The vertex shader chooses endpoints by vertex ID.
	struct FMonaQuadInstance
	{
		FMonaRect Position;
		FMonaRect UV;
		uint32 Color;
		// Matches the non-interpolated selector in MonaSurface.slang.
		static constexpr float Solid = 0, Mask = 1, Image = 2;
		float Source;
		FVector2f HalfExtent;
		FMonaBoxShape Shape;
		// Opposite corners AC and BD, followed by their coordinates in the unclipped quad.
		FMonaRect Sides;
		FMonaRect FractionsAC, FractionsBD;
	};

	using FMonaScissorRect = std::array<int32, 4>;

	struct FMonaRenderBatch
	{
		uint32 First;
		uint32 Count;
		FMonaScissorRect Scissor;
		static constexpr uint32 Unbound = UINT32_MAX;
		uint32 Mask = Unbound, Image = Unbound;
		bool External = false;
		uint32 ReceiptIndex = Unbound;
		int32 LayerId = 0;
	};

	// Ordered instance ranges. Slot numbers are local to the submission.
	struct FMonaBatchData
	{
		std::shared_ptr<const std::vector<FMonaQuadInstance>> Instances;
		auto GetQuads() const -> const std::vector<FMonaQuadInstance>&
		{
			static const std::vector<FMonaQuadInstance> Empty;
			return Instances ? *Instances : Empty;
		}
		std::vector<FMonaRenderBatch> Batches;
	};
}
