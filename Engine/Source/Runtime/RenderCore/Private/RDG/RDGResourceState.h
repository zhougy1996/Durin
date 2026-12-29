#pragma once

#include "CoreMinimal.h"
#include "RDG/RDGDefinitions.h"
#include "RDGExecutionPlan.h"
#include "RHIResources.h"

namespace Durin::RDGPrivate
{
	// Access history for one logical pipeline, in declaration order.
	struct FRDGProducerState
	{
		uint32 Pass = UINT32_MAX;
		uint32 PassIfReadAccess = UINT32_MAX;
	};

	struct FMergeState;

	struct FDependencyState final
	{
		std::array<FRDGProducerState, 2> LastProducers{};
		ERDGQueueAssignment LastWritePipeline = ERDGQueueAssignment::Graphics;
		bool bProduced = false;

		// Imported contents can be readable before either pipeline has written them.
		auto GetValueProducer() const -> uint32
		{
			return bProduced ? LastProducers[static_cast<size_t>(LastWritePipeline)].Pass : UINT32_MAX;
		}
	};

	// Fresh access history for each traversal of retained passes.
	struct FBarrierState final
	{
		ERHIAccess Access = ERHIAccess::Discard;
		ERHIPipeline Pipelines = ERHIPipeline::Graphics;
		bool bUsed = false;
		std::array<uint32, 2> LastUsers{UINT32_MAX, UINT32_MAX};
	};

	struct FSubresourceTrackingState
	{
		// Dependency analysis finishes before barrier traversal starts.
		union
		{
			FDependencyState Dependency;
			FBarrierState Barrier;
		};
		FMergeState* ActiveMerge = nullptr;
		FSubresourceTrackingState() : Dependency{} {}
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
