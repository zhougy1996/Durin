#pragma once

#include "CoreMinimal.h"

#include "RDG/RDG.h"
#include "RHICommandList.h"
#include "RHIQueueTransfer.h"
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

		auto PlaceBarrier(FRDGTransitionCapture& Event, bool bTexture) const -> void
		{
			if (First == Event.PassIndex || Event.Kind != ERDGTransitionKind::RHIBarrier) return;
			if (bTexture && Event.After != ERHIAccess::GraphicsShaderRead)
				Event.Kind = ERDGTransitionKind::RasterOrdered;
			else
				Event.PassIndex = First;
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
		uint64 BufferOffset = 0;
		uint64 BufferSize = 0;
		const FRDGBufferView* BufferView = nullptr;
		const FRDGTextureView* TextureView = nullptr;
		bool bGraphAttachment = false;
		uint32 ColorSlot = UINT32_MAX;
		ERHIRenderTargetLoadAction LoadAction = ERHIRenderTargetLoadAction::Load;
	};

	inline FPassDeclaredResources::FPassDeclaredResources(FRDGArrayAllocator Allocator)
		: TextureStates(Allocator), BufferStates(Allocator), Tokens(Allocator),
		  TextureViews(Allocator), BufferViews(Allocator), UniformBuffers(Allocator) {}

#if DO_CHECK
	inline auto HashParameters(const FRDGParameterStruct& Parameters) -> size_t
	{
		return std::hash<std::string_view>{}({static_cast<const char*>(Parameters.GetContents()),
			Parameters.GetMetadata()->StructSize});
	}
#endif

	struct FGraphExtraction
	{
		ERHIAccess FinalAccess;
		FTextureRHIRef* TextureDestination = nullptr;
		FBufferRHIRef* BufferDestination = nullptr;
	};

	using FMergeState = FPassDeclaredResources::FMergeState;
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
		// Declaration order only. Scheduled lifetimes are tracked separately.
		uint32 LastPass = UINT32_MAX;
		uint32 PassStateIndex = 0;
		// Current read union per resource-local cell. Single-cell resources
		// need no arena storage. Tokens never participate in access merging.
		union
		{
			FMergeState* MergeState = nullptr;
			FMergeState** SubresourceMerges;
		};
		void InitMergeStates(FRDGAllocator& Arena);
		auto GetMergeState(size_t Index) -> FMergeState*&
		{
			check(Index < CellCount);
			return CellCount == 1 ? MergeState : SubresourceMerges[Index];
		}
		// The range of global state indices is assigned after all declarations.
		uint32 FirstCell = 0;
		uint32 CellCount = 0;
		ERHIAccess InitialAccess = ERHIAccess::Discard;
		ERHIAccess DeclaredFinalAccess = ERHIAccess::None;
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
			RootReason = "graph output";
		}
		void Execute(FRHICommandList&, std::shared_ptr<const FRHIParallelRenderPassInfo>) const override
		{
			require(false);
		}
	};

	struct FDestroyPass
	{
		void operator()(FRDGPass* Pass) const { std::destroy_at(Pass); }
	};
	using FPassPtr = std::unique_ptr<FRDGPass, FDestroyPass>;

	inline auto GetRasterAttachments(const FRDGPass& Pass)
	{
		return std::span(Pass.RasterAttachmentIndices).first(Pass.RasterAttachmentCount) | std::views::transform(
			[&Pass](uint32 Index) {
				const auto& Parameters = Pass.GetParameters();
				FLoweredParameter Use;
				require(Parameters.GetAccess(Parameters.GetLayout().Elements[Index], Use));
				return Use;
			});
	}

	// Borrows frozen builder declarations and a separately owned terminal export.
	// Neither owner may mutate its passes while compiler views are in use.
	struct FGraphPassView final
	{
		std::span<const FPassPtr> Declarations;
		const FRDGPass* Export = nullptr;

		auto size() const -> size_t
		{ return Declarations.size() + (Export != nullptr ? 1 : 0); }

		auto operator[](size_t Index) const -> const FRDGPass&
		{ return Index < Declarations.size() ? *Declarations[Index] : *Export; }
	};

	// Graph-local CPU storage. The public Durin::FRDGAllocator manages physical GPU resources.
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

	// Reconstructed only for transitions and explicit diagnostics.
	struct FRangeCell final
	{
		FRHITextureSubresourceRange TextureRange{};
		uint64 BufferOffset = 0;
		uint64 BufferSize = 0;
	};

	// Fresh access history for each traversal of retained passes.
	struct FBarrierCellState final
	{
		ERHIAccess Access = ERHIAccess::Discard;
		ERDGQueueAssignment Queue = ERDGQueueAssignment::Graphics;
		bool bUsed = false;
	};

	auto MakeParameterUse(const FRDGParameterMemberMetadata& Member,
		const FRDGParameterLayoutElement& Element) -> FLoweredParameter;

	auto IsWriteUse(ERDGUse Use) -> bool;

	auto NeedsRangeBarrier(const FBarrierCellState& Cell, ERHIAccess Access, bool bDiscard) -> bool;

	auto DescribeTexture(const FRHITexture& Texture) -> FRHITextureDesc;

	auto TextureDescriptionsEqual(const FRHITextureDesc& Left,
		const FRHITextureDesc& Right) -> bool;

	auto BufferDescriptionsEqual(const FRHIBufferDesc& Left,
		const FRHIBufferDesc& Right) -> bool;


	// Resource indices, kinds and shapes remain stable after declaration.
	// Resource final states and graph topology are validated separately.
	auto IsExportAccessAllowed(ERDGResourceKind Kind, ERHIAccess Access) -> bool;

	auto SafetyLimit(std::string_view Dimension, size_t Actual, size_t Limit) -> std::string;

	using FSubresourceState = FPassDeclaredResources::FSubresourceState;

	struct FTrackingLayout final
	{
		std::span<const FGraphResource> GraphResources;
		size_t CellCount = 0;

		auto GetRange(uint32 Id, size_t Cell) const -> FRangeCell
		{
			const auto& Resource = GraphResources[Id];
			const auto Relative = Cell - Resource.FirstCell;
			check(Relative < Resource.CellCount);
			if (Resource.GraphTexture)
				return {Resource.GraphTexture->GetSubresourceRange(static_cast<uint32>(Relative))};
			if (Resource.GraphBuffer) return {{}, 0, Resource.GraphBuffer->Desc.Size};
			return {};
		}

		// Coalesce layers before mips. Both the graph index and the compact
		// pass slot remain mip-contiguous, even for a partial selection.
		template<typename F>
		static bool EnumerateBarrierSubresources(const FRDGTexture& Texture,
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

		// Enumerate (pass slot, graph cell) independently of merge-state storage.
		template<typename FBegin>
		bool EnumeratePassCells(const FPassDeclaredResources::FTextureState& Entry, FBegin&& Begin) const
		{
			const auto& State = Entry.State;
			const auto& Resource = GraphResources[State.ResourceIndex];
			if (Resource.CellCount == 1)
			{
				auto Visit = Begin(Entry, 1);
				return Visit(0, Resource.FirstCell, State, State.bDiscard, true);
			}
			if (!Entry.Cells.empty())
			{
				auto Visit = Begin(Entry, Entry.Cells.size());
				size_t Slot = 0;
				for (const auto& Cell : Entry.Cells)
					if (!Visit(Slot++, Resource.FirstCell + Cell.Index, Cell.State, Cell.State.bDiscard, Cell.bFirst)) return false;
				return true;
			}
			const auto& Range = Entry.Range;
			const size_t Count = size_t(Range.NumMips) * Range.NumArrayLayers
				* std::popcount(static_cast<uint32>(Range.Aspects));
			auto Visit = Begin(Entry, Count);
			return EnumerateBarrierSubresources(*Entry.Texture, Range, [&](uint32 Index, uint32 I) {
				return Visit(I, Resource.FirstCell + Index, State, State.bDiscard, I == 0);
			});
		}

		template<typename F, typename FResource = std::nullptr_t>
		bool VisitPass(const FRDGPass& Pass, F&& Visit, FResource OnResource = nullptr) const
		{
			const auto& Declared = Pass.DeclaredResources;
			auto Begin = [&](const auto& Entry, size_t Count) {
				if constexpr (!std::is_same_v<FResource, std::nullptr_t>)
				{
					Entry.SubresourceMerges = OnResource(Entry.State, Entry.ReferenceCount, Count);
				}
				auto* Slots = Count == 1 ? &Entry.MergeState : Entry.SubresourceMerges;
				return [Slots, Count, &Visit](size_t Slot, size_t Cell, const FSubresourceState& State,
					bool bDiscard, bool bFirst) {
					check(Slot < Count);
					return Visit(State, Cell, bDiscard, bFirst, Slots ? Slots + Slot : nullptr);
				};
			};
			for (const auto& Texture : Declared.TextureStates)
				if (!EnumeratePassCells(Texture, Begin)) return false;
			for (const auto& Buffer : Declared.BufferStates)
			{
				const auto& State = Buffer.State;
				if constexpr (!std::is_same_v<FResource, std::nullptr_t>) OnResource(State, Buffer.ReferenceCount, 1);
				if (!Visit(State, GraphResources[State.ResourceIndex].FirstCell, State.bDiscard, true, &Buffer.MergeState)) return false;
			}
			for (const auto& Token : Declared.Tokens)
			{
				if constexpr (!std::is_same_v<FResource, std::nullptr_t>) OnResource(Token, 0u, 0);
				if (!Visit(Token, GraphResources[Token.ResourceIndex].FirstCell, Token.bDiscard, true, nullptr)) return false;
			}
			return true;
		}
	};

	template <bool bMerged = true, typename FTransitionVisitor, typename FUseVisitor, typename FUseBeginVisitor>
	auto TraverseExecutionStates(const FTrackingLayout& Cells,
		std::span<const FGraphResource> Resources, const FGraphPassView& Passes,
		std::span<const FRDGCompiledPass> ScheduledPasses,
		std::span<const FRDGResourceLifetime> Lifetimes, bool bAsyncEnabled,
		FTransitionVisitor&& OnTransition, FUseVisitor&& OnUse,
		FUseBeginVisitor&& OnUseBegin) -> bool
	{
		std::vector<FBarrierCellState> States(Cells.CellCount);
		for (const auto& Resource : Resources)
			for (size_t I = 0; I < Resource.CellCount; ++I)
				States[Resource.FirstCell + I].Access = Resource.InitialAccess;

		for (uint32 PassIndex = 0; PassIndex < ScheduledPasses.size(); ++PassIndex)
		{
			const uint32 DeclarationIndex = ScheduledPasses[PassIndex].DeclarationIndex;
			const auto Queue = bAsyncEnabled && Passes[DeclarationIndex].bAsyncComputeEligible
				? ERDGQueueAssignment::AsyncCompute : ERDGQueueAssignment::Graphics;
			if (!Cells.VisitPass(Passes[DeclarationIndex], [&](const FSubresourceState& Use, size_t CellIndex,
				bool bDiscard, bool bFirstCell, const FMergeState* MergeState) {
					auto& Cell = States[CellIndex];
					check(MergeState || Use.Kind == ERDGResourceKind::Token);
					const auto Access = bMerged && MergeState && MergeState->Shared ? MergeState->Shared->Access : Use.Access;
					check(EnumHasAllFlags(Access, Use.Access));
					if (bFirstCell && !OnUseBegin(DeclarationIndex)) return false;
					auto Emit = [&](ERHIAccess Before, ERHIAccess After,
						ERDGTransitionKind Kind, bool bDiscardBefore) -> bool {
						const auto Range = Cells.GetRange(Use.ResourceIndex, CellIndex);
						return OnTransition(FRDGTransitionCapture{Use.ResourceIndex,
							PassIndex, Before, After, Range.TextureRange,
							Range.BufferOffset, Range.BufferSize, false, bDiscardBefore, Kind,
							Kind == ERDGTransitionKind::RHIBarrier ? Cell.Queue : Queue, Queue}, CellIndex);
					};
					if (Use.Kind != ERDGResourceKind::Token && (NeedsRangeBarrier(Cell, Access, bDiscard) || Cell.Queue != Queue))
						// A tracked import keeps its contents until the pass records its clear.
						if (!Emit(Cell.Access, Access, ERDGTransitionKind::RHIBarrier,
							bDiscard && Cell.Access != ERHIAccess::Tracked)) return false;
					if (Use.bPassManagedTransition && !Emit(Access, Use.ResultAccess, ERDGTransitionKind::PassManaged, false))
						return false;
					Cell.Access = Use.bPassManagedTransition ? Use.ResultAccess : Access;
					Cell.Queue = Queue;
					Cell.bUsed = true;
					OnUse(DeclarationIndex, Use, CellIndex, IsWriteUse(Use.Use));
					return true;
				})) return false;
		}
		for (uint32 Id = 0; Id < Resources.size(); ++Id)
		{
			const auto& Resource = Resources[Id];
			if (Resource.Kind == ERDGResourceKind::Token || Lifetimes[Id].bCulled) continue;
			const auto FinalAccess = Resource.GetFinalAccess();
			const auto EmitFinal = [&](size_t I) {
				const size_t CellIndex = Resource.FirstCell + I;
				const auto& Cell = States[CellIndex];
				if (!Cell.bUsed
					|| ((FinalAccess == ERHIAccess::None || FinalAccess == Cell.Access)
						&& Cell.Queue == ERDGQueueAssignment::Graphics)) return true;
				const auto Range = Cells.GetRange(Id, CellIndex);
				return OnTransition(FRDGTransitionCapture{Id, UINT32_MAX, Cell.Access,
					FinalAccess == ERHIAccess::None ? Cell.Access : FinalAccess,
					Range.TextureRange, Range.BufferOffset, Range.BufferSize, true, false,
					ERDGTransitionKind::RHIBarrier, Cell.Queue, ERDGQueueAssignment::Graphics}, CellIndex);
			};
			if (Resource.GraphTexture && Resource.CellCount > 1)
			{
				const auto& Texture = *Resource.GraphTexture;
				if (!Cells.EnumerateBarrierSubresources(Texture, Texture.GetSubresourceRange(),
					[&](uint32 Index, uint32) { return EmitFinal(Index); })) return false;
			}
			else if (!EmitFinal(0)) return false;
		}
		return true;
	}

	auto BuildTrackingLayout(std::span<FGraphResource> Resources, uint32 MaxSubresources)
		-> std::expected<FTrackingLayout, std::string>;

}
