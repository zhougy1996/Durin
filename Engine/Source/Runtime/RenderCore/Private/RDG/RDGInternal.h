#pragma once

#include "CoreMinimal.h"

#include "RDG/RDG.h"
#include "RDGExecutionPlan.h"
#include "RDGPass.h"
#include "RDGResourceState.h"
#include "RDG/RDGParameterStruct.h"
#include "RHICommandList.h"
#include "RHIResources.h"

#include <memory_resource>

namespace Durin
{
	// Reports the retained scheduled interval of one declared resource.
	struct FRDGResourceLifetime final
	{
		uint32 FirstPass = UINT32_MAX;
		uint32 LastPass = UINT32_MAX;
	};

	// Records one exact pointer-free transition at a pass or graph boundary.
	struct FRDGTransition final
	{
		uint32 ResourceId = 0;
		uint32 PassIndex = std::numeric_limits<uint32>::max();
		ERHIAccess Before = ERHIAccess::None;
		ERHIAccess After = ERHIAccess::None;
		FRHITextureSubresourceRange TextureRange{};
		bool bFinal = false;
		bool bDiscardTextureContents = false;
		uint32 Producer = UINT32_MAX;
		bool bTexture = false;
	};

	struct FRDGBufferTransfer final
	{
		uint32 DestinationOffset = 0;
		uint32 SourceOffset = 0;
		uint32 NumBytes = 0;
		std::shared_ptr<const FRHIBufferUploadData> Payload;
	};

	struct FGraphUniformBuffer final
	{
		uint64 Owner;
		FRDGParameterStruct Parameters;
		TRefCountPtr<FRHIUniformBuffer> Native;
		auto CreateRHI(FRHICommandListBase& Commands) -> void;
	};

	// Carries the physical texture and immutable declaration details for one
	// color or depth/stencil attachment parameter.
	struct FRDGAttachmentView final
	{
		FRHITexture* Texture = nullptr;
		FRHITextureSubresourceRange Range{};
		ERHIRenderTargetLoadAction LoadAction =
			ERHIRenderTargetLoadAction::Load;
		ERHIRenderTargetStoreAction StoreAction =
			ERHIRenderTargetStoreAction::Store;
		ERHIAccess Access = ERHIAccess::None;
		FRHITexture* ResolveTexture = nullptr;
		FRHITextureSubresourceRange ResolveRange{};
		ERHIRenderTargetLoadAction StencilLoadAction = ERHIRenderTargetLoadAction::DontCare;
		ERHIRenderTargetStoreAction StencilStoreAction = ERHIRenderTargetStoreAction::DontCare;

	};

	// Retain both parents until BeginRenderPass records the selected ranges.
	struct FRDGNativeAttachmentBinding final
	{
		FTextureRHIRef Texture;
		FRHITextureSubresourceRange Range;
		FRHIAttachmentLayout Layout;
		ERHIAccess Access;
		FTextureRHIRef ResolveTexture;
		FRHITextureSubresourceRange ResolveRange{};
		auto GetColorLayout() const -> FRHIColorAttachmentLayout;
		auto BindColor(FRHIRenderPassInfo& Pass, uint32 Index) const -> void;
		auto BindDepthStencil(FRHIRenderPassInfo& Pass) const -> void;
	};
	auto MakeRDGNativeAttachmentBinding(const FRDGAttachmentView& Attachment)
		-> FRDGNativeAttachmentBinding;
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

		auto PlaceBarrier(FRDGTransition& Event) const -> bool
		{
			if (First == Event.PassIndex) return true;
			if (Event.bTexture && Event.After != ERHIAccess::GraphicsShaderRead) return false;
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
		const void* Address = nullptr;
		uint32 ResourceIndex = UINT32_MAX;
		uint64 ResourceOwner = 0;

		template<ERDGResourceKind ResourceKind>
		void SetResource(const TRDGResource<ResourceKind>* Handle)
		{
			ResourceOwner = Handle ? Handle->Owner : 0;
			ResourceIndex = Handle ? Handle->Index : UINT32_MAX;
		}
		ERHIAccess Access = ERHIAccess::None;
		ERDGResourceKind Kind = ERDGResourceKind::Texture;
		bool bDiscard = false;
		FRHITextureSubresourceRange TextureRange{};
		const FRDGBufferView* BufferView = nullptr;
		const FRDGTextureView* TextureView = nullptr;
		uint32 ColorSlot = UINT32_MAX;
		ERHIRenderTargetLoadAction LoadAction = ERHIRenderTargetLoadAction::Load;
		ERHIRenderTargetStoreAction StoreAction = ERHIRenderTargetStoreAction::Store;

		bool IsValid() const { return ResourceIndex != UINT32_MAX; }
		bool StoresContents() const { return StoreAction == ERHIRenderTargetStoreAction::Store; }
	};

	class FRDGAllocator;

	struct FGraphResource
	{
		std::string Name;
		ERDGResourceKind Kind = ERDGResourceKind::Texture;
		std::unique_ptr<FRDGTexture> GraphTexture;
		std::unique_ptr<FRDGBuffer> GraphBuffer;
		FTextureRHIRef Texture;
		std::shared_ptr<FRHITextureViewCache> ViewCache;
		FBufferRHIRef Buffer;
		uint32 ObservationTag = 0;
		uint32 LastDeclaredPass = UINT32_MAX;
		uint32 PassStateIndex = 0;
		std::span<FSubresourceTrackingState> TrackingStates;

		auto GetTrackingState(size_t SubresourceIndex) const -> FSubresourceTrackingState&
		{
			check(SubresourceIndex < TrackingStates.size());
			return TrackingStates[SubresourceIndex];
		}
		auto GetTextureRange(size_t Index) const -> FRHITextureSubresourceRange
		{
			check(Index < TrackingStates.size());
			if (GraphTexture) return FTextureLayout(*GraphTexture).Range(static_cast<uint32>(Index));
			check(GraphBuffer);
			return {};
		}
		ERHIAccess InitialAccess = ERHIAccess::Discard;
		ERHIAccess FinalAccess = ERHIAccess::None;
		bool bExternal = false;
		bool bExtracted = false;

		auto IsLive(const FRDGResourceLifetime& Lifetime) const -> bool
		{
			// A valid imported resource can be extracted without a single pass.
			return bExtracted || Lifetime.FirstPass != UINT32_MAX;
		}

		auto AllocationRequest(uint32 Id) const -> FRDGAllocationRequest
		{
			return {.ResourceId = Id, .Kind = Kind,
				.TextureDesc = GraphTexture ? GraphTexture->Desc : FRHITextureDesc{},
				.BufferDesc = GraphBuffer ? GraphBuffer->GetDesc() : FRHIBufferDesc{},
				.ObservationTag = ObservationTag, .bExtracted = bExtracted};
		}

		auto HasInitialContents() const -> bool
		{
			return bExternal && InitialAccess != ERHIAccess::None
				&& !EnumHasAnyFlags(InitialAccess, ERHIAccess::Discard);
		}
	};

	struct FDestroyPass
	{
		void operator()(FRDGPass* Pass) const { std::destroy_at(Pass); }
	};
	using FPassPtr = std::unique_ptr<FRDGPass, FDestroyPass>;

	// Only an attachment can also describe a resolve destination or a stencil plane.
	struct FAttachmentAccess
	{
		FLoweredParameter Primary;
		FLoweredParameter Secondary;
	};

	auto GetFieldPath(const FRDGPass& Pass, const void* Address) -> std::string;
	auto ResolveAttachment(const FRDGColorAttachmentBinding& Value, uint32 Slot) -> FAttachmentAccess;
	auto ResolveAttachment(const FRDGDepthStencilAttachmentBinding& Value) -> FAttachmentAccess;
	auto ResolveResource(const FRDGParameterField& Field, ERDGAccessDomain PassType, const void* Data) -> FLoweredParameter;

	inline auto GetRasterAttachments(const FRDGPass& Pass)
	{
		const auto* Slots = Pass.GetParameters().GetRenderTargets();
		return std::views::iota(0u, Slots ? uint32(MaxSimultaneousRenderTargets + 1) : 0u)
			| std::views::filter([Slots](uint32 Index) {
				if (Index == MaxSimultaneousRenderTargets) return Slots->DepthStencil.Texture != nullptr;
				const auto& Color = Slots->Output[Index];
				return Color.Texture || Color.Resolve.Texture;
			})
			| std::views::transform([Slots](uint32 Index) {
				return Index == MaxSimultaneousRenderTargets
					? ResolveAttachment(Slots->DepthStencil)
					: ResolveAttachment(Slots->Output[Index], Index);
			});
	}

	template<class F>
	void EnumerateResources(const FRDGPass& Pass, ERDGResourceKind Kind, F&& Visit)
	{
		const auto Enumerate = [&](const FRDGParameterStruct& Parameters) {
			const auto& Layout = Parameters.GetLayout();
			Parameters.Enumerate(Kind == ERDGResourceKind::Texture ? Layout.Textures : Layout.Buffers,
				[&](const FRDGParameterField& Field, const void* Data) {
					if (auto Use = ResolveResource(Field, Pass.Type, Data); Use.IsValid()) Visit(Use);
				});
		};
		for (const auto* Uniform : Pass.UniformBuffers) Enumerate(Uniform->Parameters);
		Enumerate(Pass.GetParameters());
	}

	// Graph-local CPU storage. The public Durin::FRDGResourceAllocator manages physical GPU resources.
	class FRDGAllocator final
	{
	public:
		auto Alloc(size_t Size, size_t Alignment) -> void*
		{
			return Memory.allocate(Size, Alignment);
		}

		~FRDGAllocator()
		{
			while (!Objects.empty()) Objects.pop_back();
		}

		template<typename T>
		auto AllocArray(size_t Count) -> T*
		{
			static_assert(std::is_trivially_destructible_v<T>);
			require(Count <= std::numeric_limits<size_t>::max() / sizeof(T));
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


	auto NeedsRangeBarrier(const FBarrierState& History, ERHIAccess Access) -> bool;

	auto DescribeTexture(const FRHITexture& Texture) -> FRHITextureDesc;

	auto TextureDescriptionsEqual(const FRHITextureDesc& Left,
		const FRHITextureDesc& Right) -> bool;

	auto BufferDescriptionsEqual(const FRHIBufferDesc& Left,
		const FRHIBufferDesc& Right) -> bool;


	// Resource indices, kinds and shapes remain stable after declaration.
	// Resource final states and graph topology are validated separately.

	using FSubresourceState = FRDGPass::FSubresourceState;

	// Coalesce layers before mips. Both the resource index and the compact
	// pass slot remain mip-contiguous, even for a partial selection.
	template<typename F>
	bool EnumerateBarrierSubresources(const FRDGTexture& Texture,
		const FRHITextureSubresourceRange& Range, F&& Visit)
	{
		const FTextureLayout Layout(Texture);
		uint32 PlaneBase = 0;
		for (auto Bits = static_cast<uint32>(Range.Aspects); Bits; Bits &= Bits - 1)
		{
			const auto Aspect = static_cast<ERHITextureAspect>(1u << std::countr_zero(Bits));
			const uint32 First = Layout.Index(Aspect, Range.FirstMip, Range.FirstArrayLayer);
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
		if (FTextureLayout(*Entry.Texture).Count() == 1)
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
	auto TraverseExecutionStates(std::span<FGraphResource> Resources, std::span<const FPassPtr> Passes,
		std::span<const FRDGCompiledPass> ScheduledPasses,
		std::span<const FRDGResourceLifetime> Lifetimes,
		FTransitionVisitor&& OnTransition,
		FUseBeginVisitor&& OnUseBegin) -> void
	{
		for (uint32 Id = 0; Id < Resources.size(); ++Id)
		{
			auto& Resource = Resources[Id];
			if (!Resource.IsLive(Lifetimes[Id])) continue;
			for (auto& State : Resource.TrackingStates)
				State.Barrier = FBarrierState{.Access = Resource.InitialAccess};
		}

		for (uint32 PassIndex = 0; PassIndex < ScheduledPasses.size(); ++PassIndex)
		{
			const uint32 DeclarationIndex = ScheduledPasses[PassIndex].DeclarationIndex;
			const auto& Pass = *Passes[DeclarationIndex];
			const auto Queue = Pass.RequestedQueue;
			VisitPass(Pass, [&](const FSubresourceState& Use, size_t SubresourceIndex,
				bool bFirstSubresource, const FMergeState* MergeState) {
					auto& Resource = Resources[Use.ResourceIndex];
					auto& History = Resource.GetTrackingState(SubresourceIndex).Barrier;
					check(MergeState);
					const auto* Local = MergeState->Local;
					if (bFirstSubresource) OnUseBegin();
					const auto Access = Local ? Local->Access : Use.Access;
					check(EnumHasAllFlags(Access, Use.Access));
					if (NeedsRangeBarrier(History, Access) || History.Owner != Queue)
					{
						const auto Range = Resource.GetTextureRange(SubresourceIndex);
						OnTransition(FRDGTransition{Use.ResourceIndex, PassIndex, History.Access, Access,
							Range, false, Use.Kind == ERDGResourceKind::Texture && Use.bDiscard && History.Access != ERHIAccess::Tracked,
							History.LastPass, Use.Kind == ERDGResourceKind::Texture});
					}
					History.Access = Access;
					History.Owner = Queue;
					History.LastPass = PassIndex;
					return true;
				});
		}
		for (uint32 Id = 0; Id < Resources.size(); ++Id)
		{
			auto& Resource = Resources[Id];
			if (!Resource.IsLive(Lifetimes[Id])) continue;
			// Pool-only lifetimes end in discard. Return queue ownership but never
			// publish an access that could overwrite the next use of the backing.
			const auto FinalAccess = Resource.FinalAccess;
			const auto EmitFinal = [&](size_t I) {
				const auto& History = Resource.GetTrackingState(I).Barrier;
				if (History.Owner == ERDGQueueAssignment::Graphics
					&& (FinalAccess == ERHIAccess::None || !NeedsRangeBarrier(History, FinalAccess))) return;
				const auto Range = Resource.GetTextureRange(I);
				OnTransition(FRDGTransition{Id, UINT32_MAX, History.Access,
					FinalAccess == ERHIAccess::None ? History.Access : FinalAccess,
					Range, true, false,
					History.LastPass, Resource.Kind == ERDGResourceKind::Texture});
			};
			if (Resource.GraphTexture && Resource.TrackingStates.size() > 1)
			{
				const auto& Texture = *Resource.GraphTexture;
				EnumerateBarrierSubresources(Texture, FTextureLayout(Texture).Whole(),
					[&](uint32 Index, uint32) { EmitFinal(Index); return true; });
			}
			else EmitFinal(0);
		}
	}

}
