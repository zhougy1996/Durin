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
		// A cached root can be borrowed again only after its graph retires.
		bool SupportsAsyncCompute() const override { return true; }
		FTextureRHIRef Root;
		std::shared_ptr<const FRDGAllocationRetirement> Prior;
		std::map<uint32, FTextureRHIRef> Textures;
		auto Acquire(const FRDGAllocationRequest& Request, const FRDGResourceBacking* Source,
			std::shared_ptr<const FRDGAllocationRetirement> Retirement, FRDGResourceBacking& Backing, FRDGAllocationStatistics&) -> void override
		{
			auto Desc = FRHITextureCreateDesc::Create("AliasingTest", Request.TextureDesc.Dimension);
			static_cast<FRHITextureDesc&>(Desc) = Request.TextureDesc;
			// Only alias chains receive graph acquire/discard commands.
			if (Source || Request.bHasAliasSuccessor) Desc.Aliasing = ERHITransientAliasing::Enabled;
			if (Source) Backing.Texture = GDynamicRHI->RHICreateAliasedTexture(Desc, Source->Texture);
			else if (!Request.bHasAliasSuccessor)
				Backing.Texture = GDynamicRHI->RHICreateTexture(FRHICommandListImmediate::Get(), Desc);
			else
			{
				if (!Root || (Prior && !Prior->IsReusable()))
					Root = GDynamicRHI->RHITryCreateTransientTextureRoot(FRHICommandListImmediate::Get(), Desc);
				Prior = std::move(Retirement);
				Backing.Texture = Root;
			}
			Textures[Request.ResourceId] = Backing.Texture;
			Backing.PhysicalAllocationId = Source ? Source->PhysicalAllocationId : uint64(Request.ResourceId) + 1;
			Backing.bAliasRoot = !Source && Request.bHasAliasSuccessor;
			Backing.AliasSourceId = Request.AliasSourceId;
			Backing.AllocationDisposition = "fixture";
		}
	};
}
