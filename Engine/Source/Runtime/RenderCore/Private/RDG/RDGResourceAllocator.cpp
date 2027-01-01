#include "RDG/RDGResourceAllocator.h"

#include "RDGInternal.h"
#include "RDGResourceKeys.h"

namespace Durin
{
	using namespace RDGPrivate;

	namespace
	{
		auto CompatibleOwners(const FRDGAllocationRequest& Prior, const FRDGAllocationRequest& Next, bool bAlias) -> bool
		{
			if (Prior.Kind != Next.Kind) return false;
			if (Prior.Kind == ERDGResourceKind::Buffer)
				return BufferDescriptionsEqual(Prior.BufferDesc, Next.BufferDesc);
			if (bAlias) return MakeStorageKey(Prior.TextureDesc, true) == MakeStorageKey(Next.TextureDesc, true);
			return MakeDescriptorKey(Prior.TextureDesc, false) == MakeDescriptorKey(Next.TextureDesc, false);
		}

		auto ValidateBacking(const FRDGAllocationRequest& Request, const FRDGBacking& Backing) -> void
		{
			if (Request.Kind == ERDGResourceKind::Texture)
			{
				requiref(Backing.Texture && !Backing.Buffer, "Missing or invalid RDG texture backing for {}.", Request.ResourceId);
				auto Actual = DescribeTexture(*Backing.Texture);
				const auto Flags = Actual.Flags;
				Actual.Flags = Request.TextureDesc.Flags;
				requiref(EnumHasAllFlags(Flags, Actual.Flags)
					&& MakeDescriptorKey(Actual, false) == MakeDescriptorKey(Request.TextureDesc, false),
					"Incompatible RDG texture backing for {}.", Request.ResourceId);
			}
			else
			{
				requiref(Backing.Buffer && !Backing.Texture && !Backing.TextureViews,
					"Missing or invalid RDG buffer backing for {}.", Request.ResourceId);
				requiref(!Request.bAsync || Backing.Buffer->SupportsQueueHandoffs(),
					"Async RDG allocator returned a queue-restricted buffer for {}.", Request.ResourceId);
				auto Actual = Backing.Buffer->GetDesc();
				const auto Usage = Actual.Usage;
				Actual.Usage = Request.BufferDesc.Usage;
				requiref(EnumHasAllFlags(Usage, Actual.Usage) && BufferDescriptionsEqual(Actual, Request.BufferDesc),
					"Incompatible RDG buffer backing for {}.", Request.ResourceId);
			}
		}
	}

	auto FRDGResourceAllocator::Resolve(std::span<const FRDGAllocationRequest> Requests, size_t ResourceCount)
		-> FRDGPlacementPlan
	{
		FRDGPlacementPlan Plan;
		Plan.Entries.resize(ResourceCount);
		std::vector<const FRDGAllocationRequest*> ById(ResourceCount);
		uint32 LastBegin = 0;
		for (const auto& Request : Requests)
		{
			requiref(Request.ResourceId < ResourceCount && !ById[Request.ResourceId]
				&& LastBegin <= Request.Begin && Request.Begin <= Request.End,
				"Invalid RDG allocation request for {}.", Request.ResourceId);
			ById[Request.ResourceId] = &Request;
			LastBegin = Request.Begin;
		}

		FRDGPlacementWriter Writer(Plan.Entries);
		Plan.Reservation = Reserve(Requests, Writer);
		for (size_t Id = 0; Id < ResourceCount; ++Id)
			requiref(Plan.Entries[Id].has_value() == (ById[Id] != nullptr),
				"Missing or unexpected RDG placement for {}.", Id);

		// Derive ownership only after the allocator has accepted or declined native aliases.
		std::unordered_map<FRHIResource*, uint32> Objects;
		Objects.reserve(Requests.size());
		std::vector<uint32> AliasTails(ResourceCount, UINT32_MAX);
		for (const auto& Request : Requests)
		{
			const uint32 Id = Request.ResourceId;
			auto& Placement = *Plan.Entries[Id];
			const auto& Backing = Placement.Backing;
			ValidateBacking(Request, Backing);
			auto [Object, First] = Objects.try_emplace(Backing.Resource(), Id);
			const bool bAlias = Backing.Kind == ERDGBackingKind::Transient;
			requiref((Backing.AliasRoot != UINT32_MAX) == bAlias
				&& (!Backing.bReborrowed || (First && Backing.Kind == ERDGBackingKind::Pooled)),
				"Invalid RDG backing origin for {}.", Id);
			if (bAlias)
			{
				requiref(First && Request.bDiscardAtEnd && !Request.bExtracted && Backing.AliasRoot < ResourceCount,
					"Invalid RDG alias placement for {}.", Id);
				auto& Tail = AliasTails[Backing.AliasRoot];
				requiref((Tail == UINT32_MAX) == (Backing.AliasRoot == Id),
					"Invalid RDG alias root for {}.", Id);
				Placement.PreviousAlias = std::exchange(Tail, Id);
			}
			else if (First)
			{
				Placement.Slot = Id;
			}
			else
			{
				Placement.PreviousOwner = std::exchange(Object->second, Id);
				const auto& Prior = Plan[Placement.PreviousOwner];
				requiref(Backing.Kind == ERDGBackingKind::Pooled && Prior.Backing.Kind == ERDGBackingKind::Pooled
					&& Prior.Backing.TextureViews == Backing.TextureViews,
					"Invalid RDG shared backing for {}.", Id);
				Placement.Slot = Prior.Slot;
			}

			const uint32 Previous = bAlias ? Placement.PreviousAlias : Placement.PreviousOwner;
			if (Previous == UINT32_MAX) continue;
			const auto& Prior = *ById[Previous];
			requiref(!Prior.bExtracted, "Cannot reuse exported RDG placement {}.", Previous);
			requiref(Prior.End < Request.Begin && CompatibleOwners(Prior, Request, bAlias),
				"Incompatible or overlapping RDG placement {} after {}.", Id, Previous);
			Plan.Entries[Previous]->bTerminal = false;
		}
		return Plan;
	}
} // namespace Durin
