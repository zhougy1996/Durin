#pragma once

#include "CoreMinimal.h"
#include "RHITransition.h"
#include "DynamicRHI.h"
#include <gtest/gtest.h>
#include "RHICommandList.h"

namespace Durin::Tests
{
	// RDG owns the source transition. Only the private staging texture changes state here.
	inline auto ReadCopySourcePixels(FRHICommandListImmediate& Commands, FRHITexture* Source, FByteBuffer& Pixels) -> void
	{
		const auto Readback = GDynamicRHI->RHICreateTexture(Commands,
			FRHITextureCreateDesc::Create2D("ColorReadback", Source->GetSizeX(), Source->GetSizeY(), Source->GetFormat())
				.SetFlags(ETextureCreateFlags::DestinationCopy | ETextureCreateFlags::CPUReadback | ETextureCreateFlags::ShaderResource));
		ASSERT_NE(Readback, nullptr);
		const FRHITextureSubresourceRange Range{ERHITextureAspect::Color, 0, 1, 0, 1};
		Commands.TransitionTextures(std::array{FRHITextureTransition{Readback, Range, ERHIAccess::Discard, ERHIAccess::TransferWrite}});
		Commands.CopyTexture(Source, Readback, std::array{FRHITextureCopyRegion{.Extent = {Source->GetSizeX(), Source->GetSizeY(), 1}}});
		Commands.TransitionTextures(std::array{FRHITextureTransition{Readback, Range, ERHIAccess::TransferWrite, ERHIAccess::GraphicsShaderRead}});
		ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(Commands, Readback, 0, 0, Pixels));
	}
}
