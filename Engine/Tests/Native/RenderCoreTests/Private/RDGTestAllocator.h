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
		std::function<void(uint32)> OnRelease;
		auto Release(const FRDGAllocationRequest& Request, const FRDGResourceBacking&) -> void override
		{
			if (OnRelease) OnRelease(Request.ResourceId);
		}
		std::vector<FRDGAllocationRequest> LastRequests;
		std::vector<FTextureRHIRef> CreatedTextures;
		FTextureRHIRef TextureOverride;
		FBufferRHIRef BufferOverride;
		std::unordered_map<uint32, FTextureRHIRef> TextureOverrides;

		auto Acquire(const FRDGAllocationRequest& Request,
			std::shared_ptr<const FRDGAllocationRetirement>, FRDGResourceBacking& Backing) -> void override
		{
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
		}

		auto TryAcquireTransient(const FRDGAllocationRequest& Request, const FRDGResourceBacking* Source,
			std::shared_ptr<const FRDGAllocationRetirement> Retirement, FRDGResourceBacking& Backing) -> bool override
		{
			if (!bAliasResources) return false;
			Acquire(Request, std::move(Retirement), Backing);
			if (Source) Backing.PhysicalAllocationId = Source->PhysicalAllocationId;
#if ENABLE_RHI_VALIDATION
			if (Backing.Buffer) Backing.Buffer->GetValidationState().InitTransient(Source ? &Source->Buffer->GetValidationState() : nullptr);
			else Backing.Texture->GetValidationState().InitTransient(Source ? &Source->Texture->GetValidationState() : nullptr);
#endif
			return true;
		}
	};

	inline void Execute(FRDGBuilder& Graph)
	{
		FTestRDGAllocator Allocator;
		FRHICommandListExecutor Executor;
		Graph.Execute(Executor.GetImmediateCommandList(), &Allocator);
	}
}
