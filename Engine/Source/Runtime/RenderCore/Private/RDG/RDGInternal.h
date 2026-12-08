#pragma once

#include "CoreMinimal.h"

#include "RDG/RDG.h"
#include "RHICommandList.h"
#include "RHIQueueTransfer.h"
#include "RHIResources.h"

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

	struct FGraphUse
	{
		uint32 ResourceIndex = 0;
		ERDGResourceKind Kind = ERDGResourceKind::Texture;
		ERDGUse Use = ERDGUse::Read;
		ERHIAccess Access = ERHIAccess::None;
		bool bDiscard = false;
		FRHITextureSubresourceRange TextureRange{};
		uint64 BufferOffset = 0;
		uint64 BufferSize = 0;
		bool bStore = true;
		bool bPassManagedTransition = false;
		ERHIAccess ResultAccess = ERHIAccess::None;
		const FRDGBufferView* BufferView = nullptr;
		const FRDGTextureView* TextureView = nullptr;
		std::string_view ParameterPath;
		std::string_view ShaderBindingName;
		std::optional<ERHIBindingType> ShaderBindingType;
		bool bInstanceAccess = false;
		bool bGraphAttachment = false;
		uint32 ColorSlot = UINT32_MAX;
		ERHIRenderTargetLoadAction LoadAction = ERHIRenderTargetLoadAction::Load;
	};

	struct FGraphExtraction
	{
		FGraphUse Use;
		FTextureRHIRef* TextureDestination = nullptr;
		FBufferRHIRef* BufferDestination = nullptr;
	};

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
		ERHIAccess InitialAccess = ERHIAccess::Discard;
		ERHIAccess DeclaredFinalAccess = ERHIAccess::None;
		bool bExternal = false;
		// Caller-owned publication slots are written only after successful execution.
		std::unique_ptr<FGraphExtraction> Extraction;


		auto IsExported() const -> bool
		{
			return Extraction != nullptr;
		}

		auto GetFinalAccess() const -> ERHIAccess
		{
			return Extraction ? Extraction->Use.Access : DeclaredFinalAccess;
		}

		auto HasInitialContents() const -> bool
		{
			return bExternal && InitialAccess != ERHIAccess::None
				&& !EnumHasAnyFlags(InitialAccess, ERHIAccess::Discard);
		}
	};

	struct FPassDeclaredResources
	{
		std::vector<uint32> ResourceIndices;
		std::vector<uint32> DirectResourceIndices;
		std::vector<const FRDGTextureView*> TextureViews;
		std::vector<const FRDGBufferView*> BufferViews;
		std::vector<FGraphUniformBuffer*> UniformBuffers;
		std::array<FGraphUniformBuffer*, static_cast<size_t>(ERHIUniformBufferStaticSlot::Count)> StaticUniformBuffers{};
		uint32 BufferUseCount = 0;
		uint32 TextureUseCount = 0;

		auto AddUse(const FGraphUse& Use, bool bFirstResourceUse) -> void;
	};

	struct FGraphPass
	{
		std::string Name;
		ERDGPassType Type = ERDGPassType::Graphics;
		bool bAsyncComputeEligible = false;
		std::optional<FRDGRasterPassOptions> Raster;
		bool bRenderPassOnlyWrites = true;
		// Indices into Uses, in native color-slot order followed by the optional depth slot.
		std::vector<uint32> RasterAttachmentIndices;
		std::vector<FGraphUse> Uses;
		FPassDeclaredResources DeclaredResources;
		std::vector<uint32> Prerequisites;
		FRDGPassExecute ParameterizedExecute;
		FRDGParallelRasterExecute ParallelExecute;
		FRDGRecordingPassExecute RecordingExecute;
		// Nonzero only for owned upload helpers; declarations stay independently addressable.
		uint64 BufferUploadBytes = 0;
		bool bRoot = false;
		bool bDispatchAfter = false;
		// Terminal exports consume contents but may hand off a writable access state.
		bool bExport = false;
		std::string RootReason;
		const FRDGParameterLayout* ParameterLayout = nullptr;
		const void* Parameters = nullptr;

		auto GetRasterAttachments() const
		{
			return RasterAttachmentIndices | std::views::transform(
				[this](uint32 Index) -> const FGraphUse& { return Uses[Index]; });
		}

		auto CanMergeAttachmentsBefore(const FGraphPass& Next) const -> bool;
	};

	// Borrows frozen builder declarations and a separately owned terminal export.
	// Neither owner may mutate its passes while compiler views are in use.
	struct FGraphPassView final
	{
		std::span<const FGraphPass> Declarations;
		const FGraphPass* Export = nullptr;

		auto size() const -> size_t
		{ return Declarations.size() + (Export != nullptr ? 1 : 0); }

		auto operator[](size_t Index) const -> const FGraphPass&
		{ return Index < Declarations.size() ? Declarations[Index] : *Export; }
	};

	struct FGraphParameterAllocation final
	{
		FGraphParameterAllocation(size_t Size, size_t Alignment,
			void (*InDestroy)(void*))
			: Data(::operator new(Size, std::align_val_t(Alignment))),
			  Alignment(Alignment), Destroy(InDestroy)
		{
		}

		~FGraphParameterAllocation()
		{
			if (bConstructed) Destroy(Data);
			::operator delete(Data, std::align_val_t(Alignment));
		}

		FGraphParameterAllocation(const FGraphParameterAllocation&) = delete;
		auto operator=(const FGraphParameterAllocation&)
			-> FGraphParameterAllocation& = delete;

		void* Data = nullptr;
		size_t Alignment = 0;
		void (*Destroy)(void*) = nullptr;
		const FRDGParameterLayout* Layout = nullptr;
		bool bConstructed = false;
	};

	struct FGraphParameterStorage final
	{
		FGraphParameterStorage() = default;
		~FGraphParameterStorage() { Reset(); }

		FGraphParameterStorage(const FGraphParameterStorage&) = delete;
		auto operator=(const FGraphParameterStorage&)
			-> FGraphParameterStorage& = delete;

		auto Reset() -> void
		{
			for (auto It = Allocations.rbegin(); It != Allocations.rend(); ++It)
				It->reset();
			Allocations.clear();
		}

		std::vector<std::shared_ptr<FGraphParameterAllocation>> Allocations;
	};

	// Immutable geometry shared by analysis and execution-plan traversal.
	struct FRangeCell final
	{
		ERDGResourceKind Kind;
		uint32 ResourceIndex;
		FRHITextureSubresourceRange TextureRange;
		uint64 BufferOffset;
		uint64 BufferSize;
	};

	// Fresh access history for each traversal of retained passes.
	struct FBarrierCellState final
	{
		ERHIAccess Access = ERHIAccess::Discard;
		ERDGQueueAssignment Queue = ERDGQueueAssignment::Graphics;
		bool bUsed = false;
	};

	auto MakeParameterUse(const FRDGParameterMemberMetadata& Member,
		std::string_view FieldPath) -> FGraphUse;

	auto IsWriteUse(ERDGUse Use) -> bool;

	auto NeedsRangeBarrier(const FBarrierCellState& Cell, const FGraphUse& Use) -> bool;

	auto AdvanceBarrierState(FBarrierCellState& Cell, const FGraphUse& Use) -> void;

	auto DescribeTexture(const FRHITexture& Texture) -> FRHITextureDesc;

	auto TextureDescriptionsEqual(const FRHITextureDesc& Left,
		const FRHITextureDesc& Right) -> bool;

	auto BufferDescriptionsEqual(const FRHIBufferDesc& Left,
		const FRHIBufferDesc& Right) -> bool;


	// Resource indices, kinds and shapes remain stable after declaration.
	// Resource final states and graph topology are validated separately.
	auto IsExportAccessAllowed(ERDGResourceKind Kind, ERHIAccess Access) -> bool;
	auto ValidatePassDeclarations(FGraphPass& Pass,
		std::span<const FGraphResource> Resources) -> void;

	// Borrows frozen uses in declaration order within each resource's contiguous slice.
	struct FResourceUseTable final
	{
		std::vector<size_t> Offsets;
		std::vector<const FGraphUse*> Uses;

		auto operator[](uint32 ResourceIndex) const -> std::span<const FGraphUse* const>
		{
			return std::span(Uses).subspan(Offsets[ResourceIndex],
				Offsets[ResourceIndex + 1] - Offsets[ResourceIndex]);
		}
	};

	auto SafetyLimit(std::string_view Dimension, size_t Actual, size_t Limit)
		-> std::string;

	// Fixed texture subresource indices, exact buffer intervals when required, and one cell per token.
	// All phase consumers borrow this layout as const data.
	struct FTrackingLayout final
	{
		struct FResourceLayout final
		{
			size_t Begin = 0;
			size_t Count = 0;
			uint32 Mips = 0;
			uint32 Layers = 0;
			ERHITextureAspect Aspects = ERHITextureAspect::None;
		};
		std::vector<FRangeCell> Ranges;
		std::vector<FResourceLayout> Resources;

		template <typename FVisitor>
		auto VisitUse(const FGraphUse& Use, FVisitor&& Visitor) const
			-> std::invoke_result_t<FVisitor&, size_t, const FRangeCell&>
		{
			const auto& Layout = Resources[Use.ResourceIndex];
			if (Use.Kind == ERDGResourceKind::Token)
				return Visitor(Layout.Begin, Ranges[Layout.Begin]);
			if (Use.Kind == ERDGResourceKind::Buffer)
			{
				const auto End = Ranges.begin() + Layout.Begin + Layout.Count;
				const auto First = std::partition_point(Ranges.begin() + Layout.Begin, End, [&](const FRangeCell& Range) {
					return Range.BufferOffset + Range.BufferSize <= Use.BufferOffset;
				});
				for (auto It = First; It != End && It->BufferOffset < Use.BufferOffset + Use.BufferSize; ++It)
				{
					if (auto Error = Visitor(static_cast<size_t>(It - Ranges.begin()), *It); !Error) return Error;
				}
				if constexpr (std::same_as<std::invoke_result_t<FVisitor&, size_t,
					const FRangeCell&>, bool>) return true;
				else return {};
			}
			size_t AspectBegin = Layout.Begin;
			for (ERHITextureAspect Aspect : {ERHITextureAspect::Color,
				ERHITextureAspect::Depth, ERHITextureAspect::Stencil})
			{
				if (!EnumHasAnyFlags(Layout.Aspects, Aspect)) continue;
				if (EnumHasAnyFlags(Use.TextureRange.Aspects, Aspect))
					for (uint32 Mip = Use.TextureRange.FirstMip;
						Mip < Use.TextureRange.FirstMip + Use.TextureRange.NumMips; ++Mip)
						for (uint32 Layer = Use.TextureRange.FirstArrayLayer;
							Layer < Use.TextureRange.FirstArrayLayer + Use.TextureRange.NumArrayLayers; ++Layer)
						{
							const size_t Index = AspectBegin + static_cast<size_t>(Mip) * Layout.Layers + Layer;
							if (auto Error = Visitor(Index, Ranges[Index]); !Error) return Error;
						}
				AspectBegin += static_cast<size_t>(Layout.Mips) * Layout.Layers;
			}
			if constexpr (std::same_as<std::invoke_result_t<FVisitor&, size_t, const FRangeCell&>, bool>)
				return true;
			else return {};
		}
	};

	// Buffer declarations retain their binding ranges, but dependency and barrier
	// analysis combine access per tracked interval and pass.
	struct FPassTrackingUses final
	{
		std::vector<FGraphUse> Uses;
		// CSR ranges indexed by combined use, preserving declaration order.
		std::vector<size_t> DeclarationOffsets;
		std::vector<const FGraphUse*> BufferDeclarations;
	};

	// Group compatible declarations only within the same tracking cell.
	auto BuildTrackingUses(const FGraphPass& Pass, const FTrackingLayout& Cells) -> FPassTrackingUses;

	// Both compilation and lazy diagnostics consume this event stream. The caller
	// owns the layout; no diagnostic records are retained by normal compilation.
	// OnUseBegin marks one submitted use so a caller can coalesce the transitions
	// that use produces without inspecting pass boundaries.
	template <typename FTransitionVisitor, typename FUseVisitor, typename FUseBeginVisitor>
	auto TraverseExecutionStates(const FTrackingLayout& Cells,
		std::span<const FGraphResource> Resources, const FGraphPassView& Passes,
		std::span<const FPassTrackingUses> TrackingUses,
		std::span<const FRDGCompiledPass> ScheduledPasses,
		std::span<const FRDGResourceLifetime> Lifetimes, bool bAsyncEnabled,
		FTransitionVisitor&& OnTransition, FUseVisitor&& OnUse,
		FUseBeginVisitor&& OnUseBegin) -> bool
	{
		std::vector<FBarrierCellState> States(Cells.Ranges.size());
		for (size_t Index = 0; Index < Cells.Ranges.size(); ++Index)
			States[Index].Access = Resources[Cells.Ranges[Index].ResourceIndex].InitialAccess;

		for (uint32 PassIndex = 0; PassIndex < ScheduledPasses.size(); ++PassIndex)
		{
			const uint32 DeclarationIndex = ScheduledPasses[PassIndex].DeclarationIndex;
			const auto Queue = bAsyncEnabled && Passes[DeclarationIndex].bAsyncComputeEligible
				? ERDGQueueAssignment::AsyncCompute : ERDGQueueAssignment::Graphics;
			const auto& Tracking = TrackingUses[DeclarationIndex];
			size_t UseIndex = 0;
			for (const auto& Use : Tracking.Uses)
			{
				if (auto Error = OnUseBegin(DeclarationIndex); !Error) return Error;
				if (auto Error = Cells.VisitUse(Use, [&](size_t CellIndex, const FRangeCell& Range) -> bool
				{
					auto& Cell = States[CellIndex];
					auto Emit = [&](ERHIAccess Before, ERHIAccess After,
						ERDGTransitionKind Kind, bool bDiscard) -> bool {
						return OnTransition(FRDGTransitionCapture{Use.ResourceIndex,
							PassIndex, Before, After, Range.TextureRange,
							Range.BufferOffset, Range.BufferSize, false, bDiscard, Kind,
							Kind == ERDGTransitionKind::RHIBarrier ? Cell.Queue : Queue, Queue}, CellIndex);
					};
					if (Use.Kind != ERDGResourceKind::Token && (NeedsRangeBarrier(Cell, Use) || Cell.Queue != Queue))
						if (auto Error = Emit(Cell.Access, Use.Access,
							// Preserve tracked imports until the pass actually records its clear.
							ERDGTransitionKind::RHIBarrier, Use.bDiscard && Cell.Access != ERHIAccess::Tracked
								&& (Use.Kind != ERDGResourceKind::Buffer
									|| (Use.BufferOffset == Range.BufferOffset && Use.BufferSize == Range.BufferSize))); !Error)
							return Error;
					if (Use.bPassManagedTransition)
						if (auto Error = Emit(Use.Access, Use.ResultAccess,
							ERDGTransitionKind::PassManaged, false); !Error)
							return Error;
					AdvanceBarrierState(Cell, Use);
					Cell.Queue = Queue;
					Cell.bUsed = true;
					if (Use.Kind == ERDGResourceKind::Buffer)
					{
						for (size_t Index = Tracking.DeclarationOffsets[UseIndex];
							Index < Tracking.DeclarationOffsets[UseIndex + 1]; ++Index)
							OnUse(DeclarationIndex, *Tracking.BufferDeclarations[Index], CellIndex, Range, IsWriteUse(Use.Use));
					}
					else OnUse(DeclarationIndex, Use, CellIndex, Range, IsWriteUse(Use.Use));
					return true;
				}); !Error) return Error;
				++UseIndex;
			}
		}
		for (size_t CellIndex = 0; CellIndex < Cells.Ranges.size(); ++CellIndex)
		{
			const auto& Range = Cells.Ranges[CellIndex];
			const auto& Cell = States[CellIndex];
			const auto& Resource = Resources[Range.ResourceIndex];
			const auto FinalAccess = Resource.GetFinalAccess();
			if ((!Cell.bUsed && !(Range.Kind == ERDGResourceKind::Buffer && Resource.bExternal)) || Range.Kind == ERDGResourceKind::Token
				|| Lifetimes[Range.ResourceIndex].bCulled
				|| ((FinalAccess == ERHIAccess::None || FinalAccess == Cell.Access)
					&& Cell.Queue == ERDGQueueAssignment::Graphics)) continue;
			if (auto Error = OnTransition(FRDGTransitionCapture{Range.ResourceIndex,
				std::numeric_limits<uint32>::max(), Cell.Access,
				FinalAccess == ERHIAccess::None ? Cell.Access : FinalAccess,
				Range.TextureRange, Range.BufferOffset, Range.BufferSize, true, false,
				ERDGTransitionKind::RHIBarrier, Cell.Queue, ERDGQueueAssignment::Graphics}, CellIndex);
				!Error) return Error;
		}
		return true;
	}

	auto BuildResourceUseTable(FGraphPassView Passes,
		uint32 ResourceCount) -> FResourceUseTable;

	// Buffer layout boundaries are derived from frozen exact use endpoints.
	auto BuildTrackingLayout(std::span<const FGraphResource> Resources,
		const FResourceUseTable& ResourceUses, uint32 MaxSubresources)
		-> std::expected<FTrackingLayout, std::string>;

}
