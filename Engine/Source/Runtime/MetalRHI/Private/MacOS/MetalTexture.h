#pragma once

#include "CoreMinimal.h"
#include "Backend/RHICreation.h"
#include "MetalResourceDescriptors.h"
#include "MetalAutoreleasePool.h"
#include "RHIResources.h"

#include <Metal/Metal.hpp>

namespace Durin
{
	class FMetalTexture final : public FRHITexture
	{
	public:
		FMetalTexture(const FRHITextureCreateDesc& Desc, NS::SharedPtr<MTL::Texture> InTexture)
			: FRHITexture(Desc), Texture(std::move(InTexture)) {}
		~FMetalTexture() override
		{
			const FMetalAutoreleasePool Pool;
			Texture.reset();
		}

		// Borrows the wrapper's native owner; submissions retain a separate owner.
		auto GetHandle() const -> MTL::Texture* { return Texture.get(); }
		auto GetBackendAllocationBytes() const -> uint64 override
		{ return Texture->allocatedSize(); }

	private:
		NS::SharedPtr<MTL::Texture> Texture;
	};

	template<class Role>
	class TMetalShaderView final : public Role
	{
	public:
		TMetalShaderView(FRHIViewableResource* Resource, const FRHIViewDesc& Desc)
			: Role(Resource, Desc)
		{
			const auto& Info = this->GetDesc();
			if (Info.IsBuffer())
			{
				if (Info.Buffer.Type == ERHIBufferViewType::Formatted)
					RHITerminateOnFailure("Metal shader view", "formatted buffers are unsupported");
				return;
			}
			if (Info.Texture.Range.Aspects == ERHITextureAspect::Stencil
				|| Info.Texture.Dimension == ERHITextureViewDimension::TextureCubeArray
				|| (!Info.IsSRV() && Info.Texture.Dimension != ERHITextureViewDimension::Texture2D))
				RHITerminateOnFailure("Metal shader view", "unsupported plane or dimension");
			View = MakeMetalTextureView(static_cast<FMetalTexture*>(this->GetTexture())->GetHandle(), Info.Texture);
			if (!View) RHITerminateOnFailure("Metal shader view", "native creation failed");
		}
		~TMetalShaderView() override
		{
			const FMetalAutoreleasePool Pool;
			View.reset();
		}
		auto GetHandle() const -> MTL::Texture* { return View.get(); }

	private:
		NS::SharedPtr<MTL::Texture> View;
	};
}
