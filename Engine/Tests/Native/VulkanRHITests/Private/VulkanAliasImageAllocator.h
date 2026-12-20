#pragma once

#include "CoreMinimal.h"
#include "DynamicRHI.h"
#include "RDG/RDGResourceAllocator.h"
#include "RHICommandList.h"
#include "RHIResources.h"

namespace Durin::VulkanRHI
{
	class FVulkanAliasImageAllocator final : public FRDGResourceAllocator
	{
	public:
		FTextureRHIRef Root;
		std::map<uint32, FTextureRHIRef> Textures;
		auto Acquire(const FRDGAllocationRequest& Request, const FRDGResourceBacking* Source,
			std::shared_ptr<const FRDGAllocationRetirement>, FRDGResourceBacking& Backing, FRDGAllocationStatistics&) -> void override
		{
			auto Desc = FRHITextureCreateDesc::Create("AliasingTest", Request.TextureDesc.Dimension);
			static_cast<FRHITextureDesc&>(Desc) = Request.TextureDesc;
			Desc.Aliasing = ERHITransientAliasing::Enabled;
			if (Source) Backing.Texture = GDynamicRHI->RHICreateAliasedTexture(Desc, Source->Texture);
			else
			{
				if (!Root) Root = GDynamicRHI->RHICreateTexture(FRHICommandListImmediate::Get(), Desc);
				Backing.Texture = Root;
			}
			Textures[Request.ResourceId] = Backing.Texture;
			Backing.PhysicalAllocationId = 1;
			Backing.bAliasRoot = !Source && Request.bHasAliasSuccessor;
			Backing.AliasSourceId = Request.AliasSourceId;
			Backing.AllocationDisposition = "fixture";
		}
	};
}
