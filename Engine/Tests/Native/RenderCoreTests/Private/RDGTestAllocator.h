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
		bool bAsync = false;
		bool bReborrowed = false;
		auto SupportsAsyncCompute() const -> bool override { return bAsync; }
		uint32 AllocationCount = 0;
		std::function<void()> OnAllocate;
		std::vector<FRDGAllocationRequest> LastRequests;
		std::vector<FTextureRHIRef> CreatedTextures;
		FTextureRHIRef TextureOverride;
		std::shared_ptr<FRHITextureViewCache> Views;
		FBufferRHIRef BufferOverride;
		std::unordered_map<uint32, FTextureRHIRef> TextureOverrides;

		auto Reserve(std::span<const FRDGAllocationRequest> Requests, FRDGPlacementWriter& Writer)
			-> std::unique_ptr<FRDGReservation> override
		{
			for (uint32 Index = 0; Index < Requests.size(); ++Index)
			{
				const auto& Request = Requests[Index];
				auto& Backing = Writer.Bind(Request.ResourceId);
				if (OnAllocate) OnAllocate();
				Backing.bReborrowed = bReborrowed && Index == 0;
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
					if (TextureOverride)
					{
						Backing.Kind = ERDGBackingKind::Pooled;
						if (!Views) Views = std::make_shared<FRHITextureViewCache>();
						Backing.TextureViews = Views;
					}
					CreatedTextures.push_back(Texture);
					Backing.Texture = std::move(Texture);
				}
				else
				{
					if (BufferOverride) Backing.Kind = ERDGBackingKind::Pooled;
					Backing.Buffer = BufferOverride ? BufferOverride : MakeRefCount<FRHIBuffer>(
						FRHIBufferCreateDesc::Create("TestRDG", Request.BufferDesc));
				}
				if (!bAliasResources) continue;
				// This fixture has a single ordered sequence of identical buffers.
				Backing.Kind = ERDGBackingKind::Transient;
				Backing.AliasRoot = Requests.front().ResourceId;
				const auto& Root = Writer[Backing.AliasRoot];
				Backing.PhysicalAllocationId = Root.PhysicalAllocationId;
#if ENABLE_RHI_VALIDATION
				Backing.Buffer->GetValidationState().InitTransient(Index ? &Root.Buffer->GetValidationState() : nullptr);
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
