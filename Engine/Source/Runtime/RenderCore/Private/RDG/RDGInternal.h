#pragma once

#include "CoreMinimal.h"

#include "RDG/RDG.h"
#include "RHICommandList.h"
#include "RHIResources.h"

#include <memory_resource>

namespace Durin
{
	struct FGraphUniformBuffer;
}

// Private vocabulary shared by graph authoring, compilation, and execution.
namespace Durin::RDGPrivate
{
	using FRDGCompileResult = std::expected<void, std::string>;
	// Physical owners for a scheduled pass. A standalone pass owns both boundaries.
	struct FRasterPassInterval
	{
		uint32 First;
		uint32 Last;

		auto PlaceBarrier(FRDGTransition& Event, bool bTexture) const -> bool
		{
			if (First == Event.PassIndex) return true;
			if (bTexture && Event.After != ERHIAccess::GraphicsShaderRead) return false;
			Event.PassIndex = First;
			return true;
		}
	};

	inline constexpr uint32 MaxUploadBatchCount = 64;
	inline constexpr uint32 MaxPassesPerSubmission = 8;
	inline constexpr uint64 MaxUploadBatchBytes = 16ull * 1024 * 1024;

	// Transient value for one access. The parameter block owns the declaration.
	struct FLoweredParameter
	{
		const FRDGParameterLayoutElement* Element = nullptr;
		uint32 ResourceIndex = 0;
		ERHIAccess Access = ERHIAccess::None;
		ERHIAccess ResultAccess = ERHIAccess::None;
		ERDGResourceKind Kind = ERDGResourceKind::Texture;
		ERDGUse Use = ERDGUse::Read;
		bool bDiscard = false;
		bool bStore = true;
		bool bPassManagedTransition = false;
		FRHITextureSubresourceRange TextureRange{};
		FRDGBufferParameter BufferBinding;
		const FRDGBufferView* BufferView = nullptr;
		const FRDGTextureView* TextureView = nullptr;
		bool bGraphAttachment = false;
		uint32 ColorSlot = UINT32_MAX;
		ERHIRenderTargetLoadAction LoadAction = ERHIRenderTargetLoadAction::Load;
	};

	struct FGraphExtraction
	{
		ERHIAccess FinalAccess;
		FTextureRHIRef* TextureDestination = nullptr;
		FBufferRHIRef* BufferDestination = nullptr;
	};

	class FRDGAllocator;

	struct FGraphResource
	{
		std::string Name;
		ERDGResourceKind Kind = ERDGResourceKind::Texture;
		std::unique_ptr<FRDGTexture> GraphTexture;
		std::unique_ptr<FRDGBuffer> GraphBuffer;
		FTextureRHIRef Texture;
		std::shared_ptr<FRHITextureViewCache> ExternalViewCache;
		FBufferRHIRef Buffer;
		uint32 ObservationTag = 0;
		auto GetTrackingStates() const -> std::span<FSubresourceTrackingState>
		{
			if (GraphTexture) return GraphTexture->TrackingStates.AsSpan();
			check(GraphBuffer);
			return {&GraphBuffer->TrackingStates, 1};
		}
		auto GetTrackingState(size_t SubresourceIndex) const -> FSubresourceTrackingState&
		{
			const auto States = GetTrackingStates();
			check(SubresourceIndex < States.size());
			return States[SubresourceIndex];
		}
		void InitTrackingStates(FRDGAllocator& Arena, uint32 Count);
		auto GetDeclaredSubresourceCount() const -> uint32
		{
			if (GraphTexture)
				return GraphTexture->LastDeclaredPass != UINT32_MAX ? GraphTexture->GetSubresourceCount() : 0;
			return GraphBuffer && GraphBuffer->LastDeclaredPass != UINT32_MAX ? 1u : 0u;
		}
		auto GetTextureRange(size_t Index) const -> FRHITextureSubresourceRange
		{
			check(Index < GetTrackingStates().size());
			if (GraphTexture) return GraphTexture->GetSubresourceRange(static_cast<uint32>(Index));
			check(GraphBuffer);
			return {};
		}
		ERHIAccess InitialAccess = ERHIAccess::Discard;
		ERHIAccess DeclaredFinalAccess = ERHIAccess::None;
		// All epilogue handoffs join graphics, including unchanged layouts.
		ERHIAccess EpilogueAccess = ERHIAccess::None;
		static constexpr ERHIPipeline EpiloguePipeline = ERHIPipeline::Graphics;
		bool bExternal = false;
		// Caller-owned publication slots are written only after successful execution.
		std::unique_ptr<FGraphExtraction> Extraction;


		auto GetExtractionUse(uint32 Index) const -> FLoweredParameter;

		auto IsExported() const -> bool
		{
			return Extraction != nullptr;
		}

		auto GetFinalAccess() const -> ERHIAccess
		{
			return Extraction ? Extraction->FinalAccess : DeclaredFinalAccess;
		}

		auto HasInitialContents() const -> bool
		{
			return bExternal && InitialAccess != ERHIAccess::None
				&& !EnumHasAnyFlags(InitialAccess, ERHIAccess::Discard);
		}
	};

	struct FRDGSentinelPass final : FRDGPass
	{
		FRDGSentinelPass() : FRDGPass({"RDG.Export", ERDGPassType::Graphics, {}, nullptr}, EMode::Sentinel)
		{
			bRoot = true;
		}
		void Execute(FRHICommandList&) const override
		{
			require(false);
		}
	};

	struct FDestroyPass
	{
		void operator()(FRDGPass* Pass) const { std::destroy_at(Pass); }
	};
	using FPassPtr = std::unique_ptr<FRDGPass, FDestroyPass>;

	// One reflected slot may declare two independently tracked resource accesses.
	struct FParameterAccesses
	{
		FLoweredParameter Primary;
		FLoweredParameter Secondary;
	};

	template<class F>
	void EnumerateAccesses(const FRDGParameterStruct& Parameters, F&& Visit)
	{
		Parameters.Enumerate([&](const FRDGParameter& Parameter) {
			FParameterAccesses Uses;
			if (!Parameters.LowerParameter(Parameter, Uses)) return;
			Visit(Parameter, Uses.Primary, false);
			if (Uses.Secondary.Element) Visit(Parameter, Uses.Secondary, true);
		});
	}

	inline auto GetRasterAttachments(const FRDGPass& Pass)
	{
		return std::span(Pass.RasterAttachmentIndices).first(Pass.RasterAttachmentCount) | std::views::transform(
			[&Pass](uint32 Index) {
				const auto& Parameters = Pass.GetParameters();
				FParameterAccesses Uses;
				require(Parameters.GetAccess(Parameters.GetLayout().Elements[Index], Uses));
				return Uses;
			});
	}

	// Borrows frozen builder declarations and a separately owned terminal export.
	// Neither owner may mutate its passes while compiler views are in use.
	struct FGraphPassView final
	{
		std::span<const FPassPtr> Declarations;
		FRDGPass* Export = nullptr;

		auto size() const -> size_t
		{ return Declarations.size() + (Export != nullptr ? 1 : 0); }

		auto operator[](size_t Index) const -> FRDGPass&
		{ return Index < Declarations.size() ? *Declarations[Index] : *Export; }
	};

	// Graph-local CPU storage. The public Durin::FRDGResourceAllocator manages physical GPU resources.
	class FRDGAllocator final
	{
	public:
		auto Alloc(size_t Size, size_t Alignment) -> void*
		{
			return Memory.allocate(Size, Alignment);
		}

		template<typename T, typename... Args>
		auto AllocNoDestruct(Args&&... Values) -> T*
		{
			static_assert(std::is_trivially_destructible_v<T>);
			return std::construct_at(static_cast<T*>(Alloc(sizeof(T), alignof(T))), std::forward<Args>(Values)...);
		}

		template<typename T>
		auto AllocArray(size_t Count) -> T*
		{
			static_assert(std::is_trivially_destructible_v<T>);
			auto* Values = static_cast<T*>(Alloc(sizeof(T) * Count, alignof(T)));
			std::uninitialized_value_construct_n(Values, Count);
			return Values;
		}

		auto GetArrayAllocator() -> FRDGArrayAllocator { return &Memory; }

		auto TrackObject(void* Object, void (*Destroy)(void*)) -> void
		{
			Objects.emplace_back(Object, Destroy);
		}

	private:
		std::pmr::monotonic_buffer_resource Memory{16 * 1024};
		TRDGArray<std::unique_ptr<void, void (*)(void*)>> Objects{&Memory};
	};

	struct FGraphParameterAllocation final
	{
		const FRDGParameterStruct Parameters;
		void (*const Destroy)(const void*);
		bool bConstructed = false;
	};

	struct FGraphParameterStorage final
	{
		explicit FGraphParameterStorage(FRDGAllocator& Root)
			: Allocations(Root.GetArrayAllocator()) {}

		~FGraphParameterStorage()
		{
			// Invalidate outstanding references before invoking user destructors.
			Lifetime.reset();
			for (auto* Allocation : Allocations | std::views::reverse)
				if (Allocation->bConstructed) Allocation->Destroy(Allocation->Parameters.GetContents());
		}

		FGraphParameterStorage(const FGraphParameterStorage&) = delete;
		auto operator=(const FGraphParameterStorage&) -> FGraphParameterStorage& = delete;

		std::shared_ptr<void> Lifetime;
		TRDGArray<FGraphParameterAllocation*> Allocations;
	};

	auto MakeParameterUse(const FRDGParameterMemberMetadata& Member,
		const FRDGParameterLayoutElement& Element) -> FLoweredParameter;

	auto IsWriteUse(ERDGUse Use) -> bool;

	auto NeedsRangeBarrier(const FBarrierState& History, ERHIAccess Access, bool bDiscard) -> bool;

	auto DescribeTexture(const FRHITexture& Texture) -> FRHITextureDesc;

	auto TextureDescriptionsEqual(const FRHITextureDesc& Left,
		const FRHITextureDesc& Right) -> bool;

	auto BufferDescriptionsEqual(const FRHIBufferDesc& Left,
		const FRHIBufferDesc& Right) -> bool;


	// Resource indices, kinds and shapes remain stable after declaration.
	// Resource final states and graph topology are validated separately.
	auto IsExportAccessAllowed(ERDGResourceKind Kind, ERHIAccess Access) -> bool;

	auto SafetyLimit(std::string_view Dimension, size_t Actual, size_t Limit) -> std::string;

	using FSubresourceState = FRDGPass::FSubresourceState;

	// Coalesce layers before mips. Both the resource index and the compact
	// pass slot remain mip-contiguous, even for a partial selection.
	template<typename F>
	bool EnumerateBarrierSubresources(const FRDGTexture& Texture,
		const FRHITextureSubresourceRange& Range, F&& Visit)
	{
		const auto Layout = Texture.GetSubresourceLayout();
		uint32 PlaneBase = 0;
		for (auto Bits = static_cast<uint32>(Range.Aspects); Bits; Bits &= Bits - 1)
		{
			const auto Aspect = static_cast<ERHITextureAspect>(1u << std::countr_zero(Bits));
			const uint32 First = Texture.GetSubresourceIndex(Aspect, Range.FirstMip, Range.FirstArrayLayer);
			for (uint32 Mip = 0; Mip < Range.NumMips; ++Mip)
				for (uint32 Layer = 0; Layer < Range.NumArrayLayers; ++Layer)
					if (!Visit(First + Mip + Layer * Layout.NumMips,
						PlaneBase + Mip + Layer * Range.NumMips)) return false;
			PlaneBase += Range.NumMips * Range.NumArrayLayers;
		}
		return true;
	}

	// Enumerate (pass slot, resource-local subresource) independently of merge-state storage.
	template<typename FBegin>
	bool EnumeratePassSubresources(const FRDGPass::FTextureState& Entry, FBegin&& Begin)
	{
		const auto& State = Entry.State;
		if (Entry.Texture->GetSubresourceCount() == 1)
		{
			auto Visit = Begin(Entry, 1);
			return Visit(0, 0, State, true);
		}
		if (!Entry.PassSubresources.empty())
		{
			auto Visit = Begin(Entry, Entry.PassSubresources.size());
			size_t PassSlot = 0;
			for (const auto& Subresource : Entry.PassSubresources)
				if (!Visit(PassSlot++, Subresource.SubresourceIndex, Subresource.State, Subresource.bFirstInRange)) return false;
			return true;
		}
		const auto& Range = Entry.Range;
		const size_t Count = size_t(Range.NumMips) * Range.NumArrayLayers
			* std::popcount(static_cast<uint32>(Range.Aspects));
		auto Visit = Begin(Entry, Count);
		return EnumerateBarrierSubresources(*Entry.Texture, Range, [&](uint32 SubresourceIndex, uint32 PassSlot) {
			return Visit(PassSlot, SubresourceIndex, State, PassSlot == 0);
		});
	}

	template<typename F, typename FResource = std::nullptr_t>
	bool VisitPass(const FRDGPass& Pass, F&& Visit, FResource OnResource = nullptr)
	{
		auto Begin = [&](const auto& Entry, size_t Count) {
			if constexpr (!std::is_same_v<FResource, std::nullptr_t>)
			{
				Entry.SubresourceMerges = OnResource(Entry.State, Entry.ReferenceCount, Count);
			}
			auto* Slots = Count == 1 ? &Entry.MergeState : Entry.SubresourceMerges;
			return [Slots, Count, &Visit](size_t PassSlot, size_t SubresourceIndex, const FSubresourceState& State,
				bool bFirst) {
				check(PassSlot < Count);
				return Visit(State, SubresourceIndex, bFirst, Slots ? Slots + PassSlot : nullptr);
			};
		};
		for (const auto& Texture : Pass.TextureStates)
			if (!EnumeratePassSubresources(Texture, Begin)) return false;
		for (const auto& Buffer : Pass.BufferStates)
		{
			const auto& State = Buffer.State;
			if constexpr (!std::is_same_v<FResource, std::nullptr_t>) OnResource(State, Buffer.ReferenceCount, 1);
			if (!Visit(State, 0, true, &Buffer.MergeState)) return false;
		}
		return true;
	}

	template <typename FTransitionVisitor, typename FUseBeginVisitor>
	auto TraverseExecutionStates(std::span<FGraphResource> Resources, const FGraphPassView& Passes,
		std::span<const FRDGCompiledPass> ScheduledPasses,
		std::span<const FRDGResourceLifetime> Lifetimes, bool bAsyncEnabled,
		FTransitionVisitor&& OnTransition,
		FUseBeginVisitor&& OnUseBegin) -> bool
	{
		for (uint32 Id = 0; Id < Resources.size(); ++Id)
		{
			if (Lifetimes[Id].IsCulled()) continue;
			auto& Resource = Resources[Id];
			for (auto& State : Resource.GetTrackingStates())
				std::construct_at(&State.Barrier, FBarrierState{.Access = Resource.InitialAccess});
		}

		for (uint32 PassIndex = 0; PassIndex < ScheduledPasses.size(); ++PassIndex)
		{
			const uint32 DeclarationIndex = ScheduledPasses[PassIndex].DeclarationIndex;
			const auto& Pass = Passes[DeclarationIndex];
			const auto Queue = bAsyncEnabled && Pass.bAsyncComputeEligible
				? ERDGQueueAssignment::AsyncCompute : ERDGQueueAssignment::Graphics;
			if (!VisitPass(Pass, [&](const FSubresourceState& Use, size_t SubresourceIndex,
				bool bFirstSubresource, const FMergeState* MergeState) {
					auto& Resource = Resources[Use.ResourceIndex];
					auto& History = Resource.GetTrackingState(SubresourceIndex).Barrier;
					check(MergeState);
					const auto* Local = MergeState->Local;
					const auto* Interval = Local ? Local->Interval : nullptr;
					if (Interval && Interval->bRejected) Interval = nullptr;
					if (bFirstSubresource && !OnUseBegin(DeclarationIndex)) return false;
					// Consume the whole interval once. Later declarations remain visible
					// for hazards, lifetimes and capture, but cannot transfer ownership.
					if (Interval && PassIndex != std::min(Interval->First[0], Interval->First[1])) return true;
					const auto Access = Interval ? Interval->Access : Local ? Local->Access : Use.Access;
					const auto Pipelines = Interval ? ERHIPipeline::All : RDGLogicalPipeline(Queue);
					check(EnumHasAllFlags(Access, Use.Access));
					if (NeedsRangeBarrier(History, Access, Use.bDiscard) || History.Pipelines != Pipelines)
					{
						const auto Range = Resource.GetTextureRange(SubresourceIndex);
						if (!OnTransition(FRDGTransition{Use.ResourceIndex, PassIndex, History.Access, Access,
							Range, false, Use.bDiscard && History.Access != ERHIAccess::Tracked,
							History.Pipelines, Pipelines}, History.LastUsers, Interval)) return false;
					}
					History.Access = Use.bPassManagedTransition ? Use.ResultAccess : Access;
					if (Interval) History.LastUsers = Interval->Last;
					else
					{
						if (History.Pipelines == ERHIPipeline::All) History.LastUsers.fill(UINT32_MAX);
						History.LastUsers[size_t(Queue)] = PassIndex;
					}
					History.Pipelines = Pipelines;
					History.bUsed = true;
					return true;
				})) return false;
		}
		for (uint32 Id = 0; Id < Resources.size(); ++Id)
		{
			auto& Resource = Resources[Id];
			if (Lifetimes[Id].IsCulled()) continue;
			// Pool-only lifetimes end in discard. Return queue ownership but never
			// publish an access that could overwrite the next use of the backing.
			auto& FinalAccess = Resource.EpilogueAccess;
			FinalAccess = Resource.GetFinalAccess();
			if (Resource.bExternal && FinalAccess == ERHIAccess::None)
			{
				// Reuse a legal final use rather than imposing SRV usage on copy-only images.
				for (const auto& State : Resource.GetTrackingStates())
					if (State.Barrier.bUsed)
					{
						FinalAccess = State.Barrier.Access;
						break;
					}
			}
			const auto EmitFinal = [&](size_t I) {
				const auto& History = Resource.GetTrackingState(I).Barrier;
				if (History.Pipelines == ERHIPipeline::Graphics
					&& (FinalAccess == ERHIAccess::None || FinalAccess == History.Access)) return true;
				const auto Range = Resource.GetTextureRange(I);
				return OnTransition(FRDGTransition{Id, UINT32_MAX, History.Access,
					FinalAccess == ERHIAccess::None ? History.Access : FinalAccess,
					Range, true, false,
					History.Pipelines, ERHIPipeline::Graphics}, History.LastUsers, nullptr);
			};
			if (Resource.GraphTexture && Resource.GetTrackingStates().size() > 1)
			{
				const auto& Texture = *Resource.GraphTexture;
				if (!EnumerateBarrierSubresources(Texture, Texture.GetSubresourceRange(),
					[&](uint32 Index, uint32) { return EmitFinal(Index); })) return false;
			}
			else if (!EmitFinal(0)) return false;
		}
		return true;
	}


}
