#pragma once

#include "CoreMinimal.h"
#include "PreDisplayReadbackTestSupport.h"
#include <glm/gtc/packing.hpp>

namespace Durin::Tests::Water
{
	inline void CaptureWaterNormals(FPassCapture& Reads, FByteBuffer& Pixels)
	{
		Reads.TextureCaptures.push_back({"Water.NormalRoughness", {}, true,
			[&Pixels](FRDGBuilder& Graph, const FRDGTextureParameter& Source, uint32) {
				const TRDGTextureAccess<ERHIAccess::TransferRead> Read{Source.Texture, Source.Range};
				AddEnqueueCopyPass(Graph, RDG_EVENT_NAME("Test.ReadWaterNormals"), std::array{Read},
					[&Pixels](FRHICommandListImmediate& Commands, const auto& Sources) {
						ReadCopySourcePixels(Commands, Sources[0].Texture, Pixels);
					});
			}});
	}

	inline auto ReadWaterNormal(const FByteBuffer& Pixels, uint32 Pixel) -> FVector3
	{
		// Invert EncodeOctahedralNormal on the production RGBA16F attachment.
		uint32 Packed;
		std::memcpy(&Packed, Pixels.data() + Pixel * 8, sizeof(Packed));
		const auto XY = glm::unpackHalf2x16(Packed) * 2.f - 1.f;
		FVector3 N(XY.x, XY.y, 1. - std::abs(XY.x) - std::abs(XY.y));
		if (N.z < 0.)
		{
			N.x = std::copysign(1. - std::abs(XY.y), XY.x);
			N.y = std::copysign(1. - std::abs(XY.x), XY.y);
		}
		return glm::normalize(N);
	}
}
