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
		ERDGBackingKind Kind = ERDGBackingKind::Transient;
		FTextureRHIRef Root;
		auto Reserve(std::span<const FRDGAllocationRequest> Requests, FRDGPlacementWriter& Writer)
			-> std::unique_ptr<FRDGReservation> override
		{
			// One cached slot for identical images. Overlap uses independent storage.
			uint32 Tail = UINT32_MAX;
			uint32 RootId = UINT32_MAX;
			for (uint32 Index = 0; Index < Requests.size(); ++Index)
			{
				const auto& Request = Requests[Index];
				auto& Allocation = Writer.Bind(Request.ResourceId);
				auto Desc = FRHITextureCreateDesc::Create("AliasingTest", Request.TextureDesc.Dimension);
				static_cast<FRHITextureDesc&>(Desc) = Request.TextureDesc;
				const bool Available = Tail == UINT32_MAX || Requests[Tail].End < Request.Begin;
				if (Available && Kind == ERDGBackingKind::Pooled)
				{
					Allocation.Kind = Kind;
					Allocation.bReborrowed = Tail == UINT32_MAX && Root != nullptr;
					if (!Root) Root = GDynamicRHI->RHICreateTexture(FRHICommandListImmediate::Get(), Desc);
					Allocation.Texture = Root;
					Tail = Index;
					continue;
				}
				if (Available && Kind == ERDGBackingKind::Transient && Request.bDiscardAtEnd)
				{
					Desc.Aliasing = ERHITransientAliasing::Enabled;
					if (!Root) Root = GDynamicRHI->RHITryCreateTransientTextureRoot(FRHICommandListImmediate::Get(), Desc);
					if (Root)
					{
						Allocation.Texture = Tail == UINT32_MAX ? Root : GDynamicRHI->RHICreateAliasedTexture(Desc, Root);
						if (Tail == UINT32_MAX) RootId = Request.ResourceId;
						Allocation.Kind = ERDGBackingKind::Transient;
						Allocation.AliasRoot = RootId;
						Allocation.PhysicalAllocationId = 1;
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
