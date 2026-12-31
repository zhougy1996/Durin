#pragma once

#include "CoreMinimal.h"
#include "Backend/RHIValidation.h"
#include "RDG/RDG.h"
#include "RHICommandList.h"
#include "RHIResources.h"

namespace Durin::RDGTest
{
	class FTestRDGAllocator final : public FRDGResourceAllocator
	{
	public:
		bool bAliasResources = false;
		uint32 AllocationCount = 0;
		std::function<void()> OnAllocate;
		std::vector<FRDGAllocationRequest> LastRequests;
		std::vector<FTextureRHIRef> CreatedTextures;
		FTextureRHIRef TextureOverride;
		FBufferRHIRef BufferOverride;
		std::unordered_map<uint32, FTextureRHIRef> TextureOverrides;

		auto AllocateResources(std::span<FRDGAllocation> Allocations) -> std::unique_ptr<FRDGAllocationScope> override
		{
			for (uint32 Index = 0; Index < Allocations.size(); ++Index)
			{
				auto& Backing = Allocations[Index];
				const auto& Request = Backing.Request;
				if (OnAllocate) OnAllocate();
				LastRequests.push_back(Request);
				++AllocationCount;
				Backing.PhysicalAllocationId = AllocationCount;
				Backing.AllocationDisposition = "allocated";
				if (Request.Kind == ERDGResourceKind::Texture)
				{
					FRHITextureCreateDesc Desc = FRHITextureCreateDesc::Create(
						"TestRDG", Request.TextureDesc.Dimension);
					static_cast<FRHITextureDesc&>(Desc) = Request.TextureDesc;
					const auto Override = TextureOverrides.find(Request.ResourceId);
					auto Texture = Override != TextureOverrides.end()
						? Override->second : (TextureOverride
							? TextureOverride : MakeRefCount<FRHITexture>(Desc));
					CreatedTextures.push_back(Texture);
					Backing.Texture = std::move(Texture);
				}
				else
				{
					Backing.Buffer = BufferOverride ? BufferOverride : MakeRefCount<FRHIBuffer>(
						FRHIBufferCreateDesc::Create("TestRDG", Request.BufferDesc));
				}
				if (!bAliasResources) continue;
				// This fixture has a single ordered sequence of identical buffers.
				Backing.Type = Index + 1 == Allocations.size() ? ERDGAllocationType::AliasTail : ERDGAllocationType::Alias;
				if (Index) Backing.Previous = Index - 1;
				Backing.PhysicalAllocationId = Allocations.front().PhysicalAllocationId;
#if ENABLE_RHI_VALIDATION
				Backing.Buffer->GetValidationState().InitTransient(Index ? &Allocations.front().Buffer->GetValidationState() : nullptr);
#endif
			}
			return {};
		}
	};

	inline void Execute(FRDGBuilder& Graph)
	{
		FTestRDGAllocator Allocator;
		FRHICommandListExecutor Executor;
		Graph.Execute(Executor.GetImmediateCommandList(), &Allocator);
	}
}
