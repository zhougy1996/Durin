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

		// RenderCore installs the device default before any rendering work.
		static RHI_API FTextureRHIRef DefaultTexture;
		RHI_API auto GetReferencedTexture_RenderThread() const -> FRHITexture*;
		auto IsDefaultTexture() const -> bool { return ReferencedTexture == DefaultTexture; }

	protected:
		~FRHITextureReference() override = default;

	private:
		friend class FDynamicRHI;
		friend class FTextureReference;

		FRHITextureReference()
			: FRHITexture(ERHIResourceType::TextureReference)
			, ReferencedTexture(DefaultTexture)
		{
			require(ReferencedTexture);
		}

		RHI_API auto SetReferencedTexture_RenderThread(
			TRefCountPtr<FRHITexture> InTexture) -> void;

		TRefCountPtr<FRHITexture> ReferencedTexture;
	};
}
