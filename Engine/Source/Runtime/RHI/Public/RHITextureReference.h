#pragma once

#include "CoreMinimal.h"

#include "RHIAPI.h"
#include "RHIResources.h"

namespace Durin
{
	// Provides stable counted indirection to a concrete texture allocation.
	class FRHITextureReference : public FRHITexture
	{
	public:

		auto GetReferencedTexture_RenderThread() const -> FRHITexture*
		{
			return ReferencedTexture.GetReference();
		}

	protected:
		~FRHITextureReference() override = default;

	private:
		friend class FDynamicRHI;
		friend class FTextureReference;

		explicit FRHITextureReference(TRefCountPtr<FRHITexture> InTexture)
			: FRHITexture(ERHIResourceType::TextureReference)
			, ReferencedTexture(std::move(InTexture))
		{
		}

		RHI_API auto SetReferencedTexture_RenderThread(
			TRefCountPtr<FRHITexture> InTexture) -> void;

		TRefCountPtr<FRHITexture> ReferencedTexture;
	};
}
