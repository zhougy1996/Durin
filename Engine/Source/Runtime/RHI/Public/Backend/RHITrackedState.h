#pragma once

#include "RHITransition.h"

namespace Durin
{
	// Backend access to physical state. Ordinary publication goes through the context.
	class FRHITrackedState final
	{
		friend class FRHICommandListBase;
		static void Reset(FRHIViewableResource& Resource);
	public:
		static RHI_API auto Read(const FRHIViewableResource& Resource) -> FRHITrackedAccess;
		static RHI_API void ResetDiscardedBuffer(FRHIBuffer& Buffer);
		static RHI_API void SwapTextureBacking(FRHITexture& A, FRHITexture& B);
		static RHI_API void AcquireImage(FRHITexture& Image, ERHIAccess Access);
	};
}
