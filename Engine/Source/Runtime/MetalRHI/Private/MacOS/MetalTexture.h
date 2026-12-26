#pragma once

#include "CoreMinimal.h"
#include "Backend/RHICreation.h"
#include "MetalResourceDescriptors.h"
#include "MetalBuffer.h"
#include "MetalAutoreleasePool.h"
#include "RHIResources.h"

#include <Metal/Metal.hpp>

namespace Durin
{
	struct FMetalPlacement;
	class FMetalTexture final : public FRHITexture
	{
	public:
		FMetalTexture(const FRHITextureCreateDesc& Desc, NS::SharedPtr<MTL::Texture> InTexture,
			std::shared_ptr<FMetalPlacement> InPlacement = {})
			: FRHITexture(Desc), Texture(std::move(InTexture)), Placement(std::move(InPlacement)) {}
		~FMetalTexture() override
		{
			const FMetalAutoreleasePool Pool;
			Texture.reset();
		}

		auto GetPlacement() const -> const std::shared_ptr<FMetalPlacement>& { return Placement; }
		// Borrows the wrapper's native owner; submissions retain a separate owner.
		auto GetHandle() const -> MTL::Texture* { return Texture.get(); }
		auto GetBackendAllocationBytes() const -> uint64 override
		{ return Texture->allocatedSize(); }

	private:
		NS::SharedPtr<MTL::Texture> Texture;
		std::shared_ptr<FMetalPlacement> Placement;
	};

	template<class Role>
	class TMetalShaderView final : public Role
	{
	public:
		TMetalShaderView(FRHIViewableResource* Resource, const FRHIViewDesc& Desc, const FMetalDeviceProfile& Profile)
			: Role(Resource, Desc)
		{
			const auto& Info = this->GetDesc();
			if (Info.IsBuffer())
			{
				if (Info.Buffer.Type != ERHIBufferViewType::Formatted) return;
				const auto Plan = Profile.ResolveTypedBuffer(Info, this->GetBuffer()->GetSize());
				if (!Plan) RHITerminateOnFailure("Metal typed buffer", Plan.error().data());
				auto* Buffer = static_cast<FMetalBuffer*>(this->GetBuffer())->GetHandle();
				View = MakeMetalTypedBufferView(*Buffer, *Plan);
				if (!View) RHITerminateOnFailure("Metal typed buffer", "native texture creation failed");
				return;
			}
			View = MakeMetalTextureView(static_cast<FMetalTexture*>(this->GetTexture())->GetHandle(), Info.Texture);
			if (!View) RHITerminateOnFailure("Metal shader view", "unsupported view or native creation failed");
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
