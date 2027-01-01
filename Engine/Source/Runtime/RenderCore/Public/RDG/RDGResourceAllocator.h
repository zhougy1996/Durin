#pragma once

#include "CoreMinimal.h"

#include "RDG/RDGDefinitions.h"

namespace Durin
{
	// Describes one retained graph-created resource for execution allocation.
	// Diagnostic names are deliberately absent from allocation identity.
	struct FRDGAllocationRequest final
	{
		uint32 ResourceId = 0;
		ERDGResourceKind Kind = ERDGResourceKind::Texture;
		FRHITextureDesc TextureDesc;
		FRHIBufferDesc BufferDesc;
		uint32 ObservationTag = 0;
		// Export detaches the physical slot before publication. It is never a successor source.
		bool bExtracted = false;
		// Inclusive graphics boundaries in acquisition order, extended for queue transfers.
		uint32 Begin = 0;
		uint32 End = UINT32_MAX;
		bool bAsync = false;
		bool bDiscardAtEnd = false;
	};

	enum class ERDGBackingKind : uint8 { Independent, Pooled, Transient };

	// Physical facts supplied by the allocator. AliasRoot identifies a distinct-object
	// allocation by its first graph resource ID. Only transient objects carry it.
	struct FRDGBacking final
	{
		FTextureRHIRef Texture;
		FBufferRHIRef Buffer;
		std::shared_ptr<FRHITextureViewCache> TextureViews;
		ERDGBackingKind Kind = ERDGBackingKind::Independent;
		uint32 AliasRoot = UINT32_MAX;
		bool bReborrowed = false;
		// Diagnostics only. Neither field establishes object or allocation identity.
		uint64 PhysicalAllocationId = 0;
		const char* AllocationDisposition = "allocated";

		auto HasFixedBacking() const -> bool
		{
			return !Buffer || !EnumHasAnyFlags(Buffer->GetUsage(), EBufferUsageFlags::Dynamic | EBufferUsageFlags::KeepCPUAccessible);
		}

		auto Resource() const -> FRHIViewableResource*
		{
			if (Texture) return Texture.GetReference();
			return Buffer.GetReference();
		}
	};

	// Source of physical state only. No graph-created owner inherits defined contents.
	// PreviousOwner identifies intra-graph state. Across graphs only the terminal
	// owner's whole-resource publication can supply tracked state at ordered replay.
	// A renameable handle must resolve its actual generation, even in the same slot.
	enum class ERDGStateSource : uint8 { Fresh, Reborrowed, PreviousOwner, CurrentGeneration, TransientAcquire };

	struct FRDGPlacement final
	{
		FRDGBacking Backing;
		// Ordinary slots are identified by their first owner in this graph.
		uint32 Slot = UINT32_MAX;
		uint32 PreviousOwner = UINT32_MAX;
		uint32 PreviousAlias = UINT32_MAX;
		bool bTerminal = true;

		auto StateSource() const -> ERDGStateSource
		{
			if (Backing.Kind == ERDGBackingKind::Transient) return ERDGStateSource::TransientAcquire;
			if (!Backing.HasFixedBacking()) return ERDGStateSource::CurrentGeneration;
			if (PreviousOwner != UINT32_MAX) return ERDGStateSource::PreviousOwner;
			return Backing.bReborrowed ? ERDGStateSource::Reborrowed : ERDGStateSource::Fresh;
		}
	};

	// Owns pins independently of the allocator. Dropping an unpublished plan
	// releases them without publishing access or requiring a render-thread callback.
	struct FRDGReservation
	{
		virtual ~FRDGReservation() = default;
	};

	class FRDGPlacementPlan final
	{
	public:
		auto operator[](uint32 ResourceId) const -> const FRDGPlacement&
		{
			require(ResourceId < Entries.size() && Entries[ResourceId].has_value());
			return *Entries[ResourceId];
		}

	private:
		friend class FRDGResourceAllocator;
		std::unique_ptr<FRDGReservation> Reservation;
		std::vector<std::optional<FRDGPlacement>> Entries;
	};

	// Scoped output of Reserve. An allocator can fill physical facts but cannot
	// change ownership links, move the plan or resize its graph ID space.
	class FRDGPlacementWriter final
	{
	public:
		auto Bind(uint32 ResourceId) -> FRDGBacking&
		{
			requiref(ResourceId < Entries.size() && !Entries[ResourceId],
				"Duplicate or out-of-range RDG placement for {}.", ResourceId);
			return Entries[ResourceId].emplace().Backing;
		}

		auto operator[](uint32 ResourceId) const -> const FRDGBacking&
		{
			require(ResourceId < Entries.size() && Entries[ResourceId].has_value());
			return Entries[ResourceId]->Backing;
		}

	private:
		friend class FRDGResourceAllocator;
		explicit FRDGPlacementWriter(std::span<std::optional<FRDGPlacement>> InEntries) : Entries(InEntries) {}
		std::span<std::optional<FRDGPlacement>> Entries;
	};

	class RENDERCORE_API FRDGResourceAllocator
	{
	public:
		virtual ~FRDGResourceAllocator() = default;
		virtual auto SupportsAsyncCompute() const -> bool { return false; }

		// Resolve exactly one backing per retained internal ID. Keep the plan alive
		// through all recording and extraction. Exported slots cannot be reborrowed.
		auto Resolve(std::span<const FRDGAllocationRequest> Requests, size_t ResourceCount) -> FRDGPlacementPlan;

	private:
		// Bind by graph ID. Do not retain the request span or references into the writer.
		virtual auto Reserve(std::span<const FRDGAllocationRequest> Requests, FRDGPlacementWriter& Writer)
			-> std::unique_ptr<FRDGReservation> = 0;
	};
} // namespace Durin
