#pragma once

#include "CoreMinimal.h"
#include "RDG/RDGDefinitions.h"
#include "RDGExecutionPlan.h"
#include "RHIAccess.h"
#include "RHIResources.h"

namespace Durin::RDGPrivate
{
	struct FMergeState;

	// Fresh access history for each traversal of retained passes.
	struct FBarrierState final
	{
		ERHIAccess Access = ERHIAccess::Discard;
		ERDGQueueAssignment Owner = ERDGQueueAssignment::Graphics;
		uint32 LastPass = UINT32_MAX;

		auto NeedsTransition(ERHIAccess Next, ERDGQueueAssignment Queue) const -> bool
		{
			// Ownership changes even for identical reads or an unpublished pool return.
			if (Owner != Queue) return true;
			// Equal writable accesses still need a memory dependency.
			return Next != ERHIAccess::None && (Access != Next || IsWritableAccess(Access));
		}
	};

	struct FSubresourceTrackingState
	{
		FBarrierState Barrier;
		bool bNeeded = false;
		bool bProduced = false;
		FMergeState* ActiveMerge = nullptr;

		void MergeAccess(FMergeState& State, ERDGResourceKind Kind, ERHIAccess Access, ERDGQueueAssignment Queue);
	};

	// Only the compiler assigns linear indices to texture subresources.
	struct FTextureLayout final
	{
		explicit FTextureLayout(const FRDGTexture& Texture)
			: NumMips(Texture.Desc.NumMips), Layers(Texture.Desc.ArraySize),
			  Aspects(GetTextureAspects(Texture.Desc.Format)) {}

		auto Count() const -> uint32
		{
			return NumMips * Layers * std::popcount(static_cast<uint32>(Aspects));
		}

		auto Index(ERHITextureAspect Aspect, uint32 Mip, uint32 Layer) const -> uint32
		{
			const auto Bit = static_cast<uint32>(Aspect);
			check(std::has_single_bit(Bit) && EnumHasAllFlags(Aspects, Aspect));
			check(Mip < NumMips && Layer < Layers);
			const uint32 Plane = std::popcount(static_cast<uint32>(Aspects) & (Bit - 1));
			return Mip + NumMips * (Layer + Layers * Plane);
		}

		auto Range(uint32 Index) const -> FRHITextureSubresourceRange
		{
			check(Index < Count());
			const uint32 Slice = Index / NumMips;
			auto Planes = static_cast<uint32>(Aspects);
			for (uint32 Plane = Slice / Layers; Plane; --Plane) Planes &= Planes - 1;
			const auto Aspect = static_cast<ERHITextureAspect>(1u << std::countr_zero(Planes));
			return {Aspect, Index % NumMips, 1, Slice % Layers, 1};
		}

		auto Whole() const -> FRHITextureSubresourceRange { return {Aspects, 0, NumMips, 0, Layers}; }

		uint32 NumMips;
		uint32 Layers;
		ERHITextureAspect Aspects;
	};
}
