#pragma once

#include "CoreMinimal.h"

#include "RHIAccess.h"
#include "RHIAPI.h"
#include "RHIFwd.h"

namespace Durin
{
	// Describes one exact buffer byte-range handoff.
	struct FRHIBufferTransition
	{
		FRHIBuffer* Buffer = nullptr;
		uint64 Offset = 0;
		uint64 Size = 0;
		ERHIAccess ExpectedBefore = ERHIAccess::None;
		ERHIAccess RequiredAfter = ERHIAccess::None;
		// Contents may be discarded without removing prior access dependencies.
		bool bDiscardContents = false;

		RHI_API static auto Whole(FRHIBuffer* Buffer, ERHIAccess ExpectedBefore,
			ERHIAccess RequiredAfter) -> FRHIBufferTransition;
		auto operator==(const FRHIBufferTransition&) const -> bool = default;
	};

	// Describes one exact texture aspect/mip/layer handoff.
	struct FRHITextureTransition
	{
		FRHITexture* Texture = nullptr;
		FRHITextureSubresourceRange Range{};
		ERHIAccess ExpectedBefore = ERHIAccess::None;
		ERHIAccess RequiredAfter = ERHIAccess::None;
		// Contents may be discarded without removing prior access dependencies.
		bool bDiscardContents = false;

		RHI_API static auto Whole(FRHITexture* Texture, ERHIAccess ExpectedBefore,
			ERHIAccess RequiredAfter) -> FRHITextureTransition;
		auto operator==(const FRHITextureTransition&) const -> bool = default;
	};
}
