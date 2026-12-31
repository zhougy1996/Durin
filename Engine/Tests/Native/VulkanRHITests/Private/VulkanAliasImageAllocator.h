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
		bool SupportsAsyncCompute() const override { return true; }
		FTextureRHIRef Root;
		auto AllocateResources(std::span<FRDGAllocation> Allocations) -> std::unique_ptr<FRDGAllocationScope> override
		{
			// One cached slot for identical images. Overlap uses independent storage.
			uint32 Tail = UINT32_MAX;
			for (uint32 Index = 0; Index < Allocations.size(); ++Index)
			{
				auto& Allocation = Allocations[Index];
				const auto& Request = Allocation.Request;
				auto Desc = FRHITextureCreateDesc::Create("AliasingTest", Request.TextureDesc.Dimension);
				static_cast<FRHITextureDesc&>(Desc) = Request.TextureDesc;
				if (Allocation.bDiscardAtEnd && (Tail == UINT32_MAX || Allocations[Tail].End < Allocation.Begin))
				{
					Desc.Aliasing = ERHITransientAliasing::Enabled;
					if (!Root) Root = GDynamicRHI->RHITryCreateTransientTextureRoot(FRHICommandListImmediate::Get(), Desc);
					if (Root)
					{
						Allocation.Texture = Tail == UINT32_MAX ? Root : GDynamicRHI->RHICreateAliasedTexture(Desc, Root);
						Allocation.Type = ERDGAllocationType::AliasTail;
						Allocation.Previous = Tail;
						Allocation.PhysicalAllocationId = 1;
						if (Tail != UINT32_MAX) Allocations[Tail].Type = ERDGAllocationType::Alias;
						Tail = Index;
						continue;
					}
					Desc.Aliasing = ERHITransientAliasing::Disabled;
				}
				Allocation.Texture = GDynamicRHI->RHICreateTexture(FRHICommandListImmediate::Get(), Desc);
				Allocation.PhysicalAllocationId = uint64(Index) + 2;
			}
			return {};
		}
	};
}
