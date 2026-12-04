#include "RDGBuilderInternal.h"
#include "Misc/Time.h"
#include "Profiling/Profiling.h"

namespace Durin::RDGPrivate
{
	namespace
	{
		// Per tracked subresource: the value producer plus the newest reader on each
		// logical queue. Only the newest reader is retained: passes are ordered, and
		// a write therefore needs a WAR edge only to the other queue.
		struct FDependencyCellState final
		{
			bool bProduced = false;
			uint32 Producer = std::numeric_limits<uint32>::max();
			std::array<uint32, 2> LastReaders{
				std::numeric_limits<uint32>::max(),
				std::numeric_limits<uint32>::max()};
		};
		// Owns canonical typed edges and endpoint deduplication during analysis.
		struct FDependencyGraph final
		{
			std::vector<FRDGDependency> Dependencies;
			std::unordered_map<uint64, size_t> EdgeIndices;
			uint32 MaxDependencies = 0;
		};
		// Initialization coverage is independent of whole-buffer synchronization.
		// Disjoint initialized intervals stay sorted and adjacent intervals coalesce.
		struct FBufferContentCoverage final
		{
			std::map<uint64, uint64> Intervals;

			auto Contains(uint64 Begin, uint64 End) const -> bool
			{
				auto It = Intervals.upper_bound(Begin);
				return It != Intervals.begin() && std::prev(It)->second >= End;
			}

			auto Include(uint64 Begin, uint64 End) -> void
			{
				if (Contains(Begin, End)) return;
				auto It = Intervals.lower_bound(Begin);
				if (It != Intervals.begin() && std::prev(It)->second >= Begin) --It;
				while (It != Intervals.end() && It->first <= End)
				{
					Begin = std::min(Begin, It->first);
					End = std::max(End, It->second);
					It = Intervals.erase(It);
				}
				Intervals.emplace_hint(It, Begin, End);
			}
		};
		// Keep subresource analysis exact; barriers are coalesced where they are
		// generated, so no compiled batch is rewritten after publication.
		auto AccessHasWrite(ERHIAccess Access) -> bool;
		auto IsAccessAllowed(ERDGPassType Type, ERHIAccess Access) -> bool;
		auto IsExportAccessAllowed(ERDGResourceKind Kind, ERHIAccess Access) -> bool;
		auto BufferRangesOverlap(const FGraphUse& A, const FGraphUse& B) -> bool;
		auto TextureRangesOverlap(const FGraphUse& A, const FGraphUse& B) -> bool;
		auto RangesOverlap(const FGraphUse& A, const FGraphUse& B) -> bool;
		auto RangesEqual(const FGraphUse& A, const FGraphUse& B) -> bool;
		auto MakeUseErrorContext(const FGraphPass& Pass, const FGraphUse& Use,
			const FGraphResource* Resource = nullptr, uint32 UseIndex = UINT32_MAX,
			uint32 OtherUseIndex = UINT32_MAX, std::string_view OtherPath = {}) -> FRDGUseErrorContext;
		auto AddDependencyEdge(FDependencyGraph& Graph, uint32 Before,
			uint32 After, const std::string& Cause, ERDGDependencyKind Kind, bool bRecordingPrerequisite = false)
			-> std::expected<void, std::variant<FRDGDependencyError, FRDGLimitError>>;
		auto ValidateGraphResources(std::span<const FGraphResource> Resources)
			-> std::expected<void, FRDGIdentityError>;
		auto ValidateGraphPasses(FGraphPassView Passes,
			std::span<const FGraphResource> Resources,
			FDependencyGraph& Graph) -> FRDGCompileResult;
		auto ValidateTypedValueWriters(
			std::span<const FGraphResource> Resources,
			const FResourceUseTable& ResourceUses) -> std::expected<void, FRDGIdentityError>;
		auto ValidateBufferContents(FGraphPassView Passes,
			std::span<const FGraphResource> Resources) -> FRDGCompileResult;
		auto BuildHazardDependencies(FGraphPassView Passes,
			std::span<const FPassTrackingUses> TrackingUses,
			std::span<const FGraphResource> Resources,
			const FTrackingLayout& TrackingLayout, FDependencyGraph& Graph, bool bAsyncEnabled)
			-> FRDGCompileResult;
		auto FindRetainedPasses(FGraphPassView Passes,
			std::span<const FRDGDependency> Dependencies, bool bEnableCulling)
			-> std::vector<bool>;

		auto AccessHasWrite(ERHIAccess Access) -> bool
		{
			constexpr ERHIAccess Writes = ERHIAccess::ColorAttachmentReadWrite
				| ERHIAccess::DepthStencilReadWrite
				| ERHIAccess::GraphicsShaderReadWrite
				| ERHIAccess::ComputeShaderReadWrite | ERHIAccess::TransferWrite
				| ERHIAccess::HostWrite;
			return EnumHasAnyFlags(Access, Writes);
		}

		auto IsAccessAllowed(ERDGPassType Type, ERHIAccess Access) -> bool
		{
			ERHIAccess Allowed = ERHIAccess::None;
			switch (Type)
			{
			case ERDGPassType::Graphics:
				Allowed = ERHIAccess::VertexBufferRead | ERHIAccess::IndexBufferRead
					| ERHIAccess::IndirectArgumentRead
					| ERHIAccess::GraphicsUniformRead | ERHIAccess::GraphicsShaderRead
					| ERHIAccess::ColorAttachmentReadWrite
					| ERHIAccess::DepthStencilReadWrite
					| ERHIAccess::GraphicsShaderReadWrite;
				break;
			case ERDGPassType::Compute:
				Allowed = ERHIAccess::ComputeUniformRead | ERHIAccess::ComputeShaderRead
					| ERHIAccess::ComputeShaderReadWrite
					| ERHIAccess::IndirectArgumentRead;
				break;
			case ERDGPassType::Copy:
				Allowed = ERHIAccess::TransferRead | ERHIAccess::TransferWrite;
				break;
			}
			return !EnumHasAnyFlags(Access, static_cast<ERHIAccess>(
				static_cast<uint32>(~static_cast<uint32>(Allowed))));
		}

		auto IsExportAccessAllowed(ERDGResourceKind Kind, ERHIAccess Access) -> bool
		{
			constexpr ERHIAccess Allowed = ERHIAccess::VertexBufferRead
				| ERHIAccess::IndexBufferRead | ERHIAccess::GraphicsUniformRead
				| ERHIAccess::ComputeUniformRead | ERHIAccess::GraphicsShaderRead
				| ERHIAccess::ComputeShaderRead | ERHIAccess::TransferRead
				| ERHIAccess::HostRead | ERHIAccess::ColorAttachmentReadWrite
				| ERHIAccess::DepthStencilReadWrite | ERHIAccess::GraphicsShaderReadWrite
				| ERHIAccess::ComputeShaderReadWrite | ERHIAccess::TransferWrite
				| ERHIAccess::HostWrite | ERHIAccess::Present
				| ERHIAccess::IndirectArgumentRead;
			const ERHIAccess TextureOnly = ERHIAccess::Present
				| ERHIAccess::ColorAttachmentReadWrite | ERHIAccess::DepthStencilReadWrite;
			const ERHIAccess BufferOnly = ERHIAccess::VertexBufferRead
				| ERHIAccess::IndexBufferRead | ERHIAccess::GraphicsUniformRead
				| ERHIAccess::ComputeUniformRead
				| ERHIAccess::IndirectArgumentRead;
			return Access != ERHIAccess::None && EnumHasAllFlags(Allowed, Access)
				&& !EnumHasAnyFlags(Access,
					Kind == ERDGResourceKind::Texture ? BufferOnly : TextureOnly);
		}

		auto BufferRangesOverlap(const FGraphUse& A, const FGraphUse& B) -> bool
		{
			return A.BufferOffset < B.BufferOffset + B.BufferSize
				&& B.BufferOffset < A.BufferOffset + A.BufferSize;
		}

		auto TextureRangesOverlap(const FGraphUse& A, const FGraphUse& B) -> bool
		{
			const auto& X = A.TextureRange;
			const auto& Y = B.TextureRange;
			return EnumHasAnyFlags(X.Aspects, Y.Aspects)
				&& X.FirstMip < Y.FirstMip + Y.NumMips
				&& Y.FirstMip < X.FirstMip + X.NumMips
				&& X.FirstArrayLayer < Y.FirstArrayLayer + Y.NumArrayLayers
				&& Y.FirstArrayLayer < X.FirstArrayLayer + X.NumArrayLayers;
		}

		auto RangesOverlap(const FGraphUse& A, const FGraphUse& B) -> bool
		{
			return A.ResourceIndex == B.ResourceIndex && A.Kind == B.Kind
				&& (A.Kind == ERDGResourceKind::Token
					|| (A.Kind == ERDGResourceKind::Texture
						? TextureRangesOverlap(A, B) : BufferRangesOverlap(A, B)));
		}

		auto RangesEqual(const FGraphUse& A, const FGraphUse& B) -> bool
		{
			if (A.ResourceIndex != B.ResourceIndex || A.Kind != B.Kind)
				return false;
			return A.Kind == ERDGResourceKind::Token
				? true : A.Kind == ERDGResourceKind::Texture
				? A.TextureRange == B.TextureRange
				: A.BufferOffset == B.BufferOffset && A.BufferSize == B.BufferSize;
		}

		auto MakeUseErrorContext(const FGraphPass& Pass, const FGraphUse& Use,
			const FGraphResource* Resource, uint32 UseIndex,
			uint32 OtherUseIndex, std::string_view OtherPath) -> FRDGUseErrorContext
		{
			return {.PassName = Pass.Name, .ResourceName = Resource ? Resource->Name : "",
				.ParameterPath = std::string(Use.ParameterPath), .OtherParameterPath = std::string(OtherPath),
				.Kind = Use.Kind, .PassType = Pass.Type, .Use = Use.Use,
				.ResourceIndex = Use.ResourceIndex, .UseIndex = UseIndex, .OtherUseIndex = OtherUseIndex,
				.Access = Use.Access, .ResultAccess = Use.ResultAccess,
				.BufferOffset = Use.BufferOffset, .BufferSize = Use.BufferSize,
				.BufferCapacity = Resource ? Resource->BufferDesc.Size : 0,
				.TextureRange = Use.TextureRange,
				.TextureMips = Resource ? Resource->TextureDesc.NumMips : 0u,
				.TextureLayers = Resource ? Resource->TextureDesc.ArraySize : 0u};
		}

		auto AddDependencyEdge(FDependencyGraph& Graph, uint32 Before,
			uint32 After, const std::string& Cause, ERDGDependencyKind Kind, bool bRecordingPrerequisite)
			-> std::expected<void, std::variant<FRDGDependencyError, FRDGLimitError>>
		{
			if (Before >= After)
			{
				return std::unexpected(FRDGDependencyError{ERDGDependencyError::DependencyNotForward, Before, After});
			}
			const uint64 Key = (static_cast<uint64>(Before) << 32) | After;
			const auto Found = Graph.EdgeIndices.find(Key);
			if (Found != Graph.EdgeIndices.end())
			{
				auto& Existing = Graph.Dependencies[Found->second];
				Existing.bRecordingPrerequisite |= bRecordingPrerequisite;
				if (Existing.Kind == ERDGDependencyKind::Execution
					&& Kind != ERDGDependencyKind::Execution)
				{
					Existing.Kind = Kind;
					Existing.Cause = Cause;
				}
				return {};
			}
			if (Graph.Dependencies.size() >= Graph.MaxDependencies)
			{
				return std::unexpected(FRDGLimitError{ERDGLimit::Dependencies, Graph.Dependencies.size() + 1,
					Graph.MaxDependencies});
			}
			Graph.EdgeIndices.emplace(Key, Graph.Dependencies.size());
			Graph.Dependencies.push_back({Before, After, Cause, Kind, bRecordingPrerequisite});
			return {};
		}

		auto ValidateGraphResources(std::span<const FGraphResource> Resources)
			-> std::expected<void, FRDGIdentityError>
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("RDG.ValidateGraphResources");
			std::unordered_set<std::string_view> Names;
			Names.reserve(Resources.size());
			for (uint32 ResourceIndex = 0; ResourceIndex < Resources.size();
				++ResourceIndex)
			{
				const auto& Resource = Resources[ResourceIndex];
				if (Resource.Name.empty())
					return std::unexpected(FRDGIdentityError{ERDGIdentityError::ResourceNameEmpty,
						FRDGIdentityErrorContext{.Name = Resource.Name,
							.Index = ResourceIndex,
							.Actual = static_cast<uint64>(Resource.FinalAccess)}});
				if (Resource.bExternal && !Resource.Texture && !Resource.Buffer)
					return std::unexpected(FRDGIdentityError{ERDGIdentityError::PhysicalResourceMissing,
						FRDGIdentityErrorContext{.Name = Resource.Name,
							.Index = ResourceIndex,
							.Actual = static_cast<uint64>(Resource.FinalAccess)}});
				if (Resource.bExternal && Resource.FinalAccess == ERHIAccess::None)
					return std::unexpected(FRDGIdentityError{ERDGIdentityError::ExternalFinalAccessMissing,
						FRDGIdentityErrorContext{.Name = Resource.Name,
							.Index = ResourceIndex,
							.Actual = static_cast<uint64>(Resource.FinalAccess)}});
				if (EnumHasAnyFlags(Resource.FinalAccess, ERHIAccess::Discard | ERHIAccess::Tracked))
					return std::unexpected(FRDGIdentityError{ERDGIdentityError::FinalAccessInvalid,
						FRDGIdentityErrorContext{.Name = Resource.Name,
							.Index = ResourceIndex,
							.Actual = static_cast<uint64>(Resource.FinalAccess)}});
				if (!Names.insert(Resource.Name).second)
					return std::unexpected(FRDGIdentityError{ERDGIdentityError::ResourceNameDuplicate,
						FRDGIdentityErrorContext{.Name = Resource.Name,
							.Index = ResourceIndex,
							.Actual = static_cast<uint64>(Resource.FinalAccess)}});
			}
			return {};
		}

		auto ValidateGraphPasses(FGraphPassView Passes,
			std::span<const FGraphResource> Resources,
			FDependencyGraph& Graph) -> FRDGCompileResult
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("RDG.ValidateGraphPasses");
			std::unordered_set<std::string_view> Names;
			Names.reserve(Passes.size());
			for (uint32 PassIndex = 0; PassIndex < Passes.size(); ++PassIndex)
			{
				const auto& Pass = Passes[PassIndex];
				if (Pass.Name.empty())
					return std::unexpected(FRDGIdentityError{ERDGIdentityError::PassNameEmpty,
						FRDGIdentityErrorContext{.Name = Pass.Name, .Index = PassIndex}});
				if (!Names.insert(Pass.Name).second)
					return std::unexpected(FRDGIdentityError{ERDGIdentityError::PassNameDuplicate,
						FRDGIdentityErrorContext{.Name = Pass.Name, .Index = PassIndex}});
				for (uint32 Prerequisite : Pass.Prerequisites)
				{
					if (Prerequisite >= Passes.size())
						return std::unexpected(FRDGDependencyError{ERDGDependencyError::ProducerHandleInvalid, Prerequisite, PassIndex});
					if (auto Error = AddDependencyEdge(Graph, Prerequisite, PassIndex, "explicit",
						ERDGDependencyKind::Explicit, true); !Error.has_value()) return Error;
				}
				if (!Pass.TrackingUseIndices)
					if (auto Error = ValidatePassDeclarations(Pass, Resources); !Error.has_value())
					{
						if (auto* Context = &Error.error().Context) Context->PassIndex = PassIndex;
						return Error;
					}
			}
			return {};
		}

		auto ValidateTypedValueWriters(
			std::span<const FGraphResource> Resources,
			const FResourceUseTable& ResourceUses) -> std::expected<void, FRDGIdentityError>
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("RDG.ValidateTypedValueWriters");
			for (uint32 ResourceIndex = 0; ResourceIndex < Resources.size();
				++ResourceIndex)
			{
				const auto& Resource = Resources[ResourceIndex];
				if (Resource.ValueTypeIdentity == nullptr) continue;
				const size_t Writers = std::ranges::count_if(
					ResourceUses[ResourceIndex], [](const FGraphUse* Use) {
						return Use->Use == ERDGUse::Write;
					});
				if (Writers != 1)
					return std::unexpected(FRDGIdentityError{ERDGIdentityError::ValueWriterCount,
						FRDGIdentityErrorContext{.Name = Resource.Name,
							.TypeName = Resource.ValueTypeName,
							.Expected = 1,
							.Actual = Writers}});
			}
			return {};
		}

		auto ValidateBufferContents(FGraphPassView Passes,
			std::span<const FGraphResource> Resources) -> FRDGCompileResult
		{
			std::unordered_map<uint32, FBufferContentCoverage> Coverage;
			for (uint32 PassIndex = 0; PassIndex < Passes.size(); ++PassIndex)
			{
				const auto& Pass = Passes[PassIndex];
				// Every input must exist before this pass; sibling output declarations
				// cannot initialize an input merely by appearing earlier in metadata.
				for (const auto& Use : Pass.Uses)
				{
					if (Use.Kind != ERDGResourceKind::Buffer) continue;
					const auto& Resource = Resources[Use.ResourceIndex];
					auto [It, bInserted] = Coverage.try_emplace(Use.ResourceIndex);
					if (bInserted && Resource.HasInitialContents())
						It->second.Intervals.emplace(0, Resource.BufferDesc.Size);
					if (Use.Use != ERDGUse::Write && !Use.bDiscard
						&& !It->second.Contains(Use.BufferOffset, Use.BufferOffset + Use.BufferSize))
						{
							auto Context = MakeUseErrorContext(Pass, Use, &Resource);
							Context.PassIndex = PassIndex;
							return std::unexpected(FRDGUseError{ERDGUseError::BufferProducerMissing, std::move(Context)});
						}
				}
				for (const auto& Use : Pass.Uses)
					if (Use.Kind == ERDGResourceKind::Buffer && IsWriteUse(Use.Use))
						Coverage.at(Use.ResourceIndex).Include(
							Use.BufferOffset, Use.BufferOffset + Use.BufferSize);
			}
			return {};
		}

		auto BuildHazardDependencies(FGraphPassView Passes,
			std::span<const FPassTrackingUses> TrackingUses,
			std::span<const FGraphResource> Resources,
			const FTrackingLayout& TrackingLayout, FDependencyGraph& Graph, bool bAsyncEnabled)
			-> FRDGCompileResult
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("RDG.BuildHazardDependencies");
			if (auto Error = ValidateBufferContents(Passes, Resources); !Error.has_value()) return Error;
			std::vector<FDependencyCellState> CellStates(TrackingLayout.Ranges.size());
			for (size_t CellIndex = 0; CellIndex < TrackingLayout.Ranges.size(); ++CellIndex)
				CellStates[CellIndex].bProduced = Resources[TrackingLayout.Ranges[CellIndex].ResourceIndex].HasInitialContents();
			for (uint32 PassIndex = 0; PassIndex < Passes.size(); ++PassIndex)
			{
				// Logical queue role of this pass; a queue change emits handoffs, so the
				// dependency side only needs it to distinguish same-queue ordering.
				const size_t QueueIndex = bAsyncEnabled && Passes[PassIndex].bAsyncComputeEligible
					? 1 : 0;
				for (const auto& Use : TrackingUses[PassIndex].Uses)
					if (auto Error = TrackingLayout.VisitUse(Use, [&](size_t CellIndex, const FRangeCell&) -> FRDGCompileResult
					{
						auto& Cell = CellStates[CellIndex];
						const auto& Resource = Resources[Use.ResourceIndex];
						const uint32 NoPass = std::numeric_limits<uint32>::max();
						if (Use.Kind != ERDGResourceKind::Buffer && Use.Use != ERDGUse::Write && !Use.bDiscard
							&& !Cell.bProduced)
							{
								auto Context = MakeUseErrorContext(Passes[PassIndex], Use, &Resource);
								Context.PassIndex = PassIndex;
								return std::unexpected(FRDGUseError{ERDGUseError::ResourceProducerMissing, std::move(Context)});
							}
						if (Use.Use == ERDGUse::Read)
						{
							if (Cell.Producer != NoPass)
								if (auto Error = AddDependencyEdge(Graph, Cell.Producer, PassIndex,
										Resource.Name, ERDGDependencyKind::Value, Use.Kind == ERDGResourceKind::Token); !Error.has_value()) return Error;
							Cell.LastReaders[QueueIndex] = PassIndex;
							return {};
						}
						// Resource-level buffer writes preserve earlier producers: a
						// partial write cannot prove that their contents are dead. An
						// explicit full discard can, without dropping WAW ordering.
						const bool bFullBufferDiscard = Use.Kind == ERDGResourceKind::Buffer
							&& Use.bDiscard && Use.BufferOffset == 0 && Use.BufferSize == Resource.BufferDesc.Size;
						const bool bPreservesContents =
							(Use.Use == ERDGUse::ReadWrite && !Use.bDiscard)
							|| (Use.Kind == ERDGResourceKind::Buffer && !bFullBufferDiscard);
						if (Cell.Producer != NoPass)
							if (auto Error = AddDependencyEdge(Graph, Cell.Producer, PassIndex,
								Resource.Name,
								bPreservesContents ? ERDGDependencyKind::Value : ERDGDependencyKind::Execution,
								Use.Kind == ERDGResourceKind::Token); !Error.has_value()) return Error;
						// Only the other queue can require an explicit WAR edge; the same
						// queue is already ordered by its submission sequence.
						const uint32 OtherQueueReader = Cell.LastReaders[1 - QueueIndex];
						if (OtherQueueReader != NoPass)
							if (auto Error = AddDependencyEdge(Graph, OtherQueueReader, PassIndex,
								Resource.Name, ERDGDependencyKind::Execution, Use.Kind == ERDGResourceKind::Token); !Error.has_value()) return Error;
						Cell.Producer = Use.bStore ? PassIndex : NoPass;
						Cell.bProduced = Use.bStore;
						Cell.LastReaders[0] = NoPass;
						Cell.LastReaders[1] = NoPass;
						return {};
					}); !Error.has_value()) return Error;
			}
			return {};
		}

		auto FindRetainedPasses(FGraphPassView Passes,
			std::span<const FRDGDependency> Dependencies, bool bEnableCulling)
			-> std::vector<bool>
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("RDG.FindRetainedPasses");
			std::vector<bool> Retained(Passes.size(), !bEnableCulling);
			if (!bEnableCulling) return Retained;

			// Index finalized kinds so Execution-to-Value upgrades propagate retention.
			std::vector<size_t> Offsets(Passes.size() + 1, 0);
			for (const auto& Edge : Dependencies)
				if (Edge.Kind != ERDGDependencyKind::Execution)
					++Offsets[Edge.AfterPass + 1];
			std::partial_sum(Offsets.begin(), Offsets.end(), Offsets.begin());
			std::vector<uint32> Predecessors(Offsets.back());
			{
				auto WriteOffsets = Offsets;
				for (const auto& Edge : Dependencies)
					if (Edge.Kind != ERDGDependencyKind::Execution)
						Predecessors[WriteOffsets[Edge.AfterPass]++] = Edge.BeforePass;
			}

			std::vector<uint32> Pending;
			Pending.reserve(Passes.size());
			for (uint32 Index = 0; Index < Passes.size(); ++Index)
				if (Passes[Index].bRoot)
				{
					Retained[Index] = true;
					Pending.push_back(Index);
				}
			while (!Pending.empty())
			{
				const uint32 After = Pending.back();
				Pending.pop_back();
				for (uint32 Before : std::span(Predecessors).subspan(
					Offsets[After], Offsets[After + 1] - Offsets[After]))
					if (!Retained[Before])
					{
						Retained[Before] = true;
						Pending.push_back(Before);
					}
			}
			return Retained;
		}

		}

	auto IsWriteUse(ERDGUse Use) -> bool
	{
		return Use != ERDGUse::Read;
	}

	auto NeedsRangeBarrier(const FBarrierCellState& Cell, const FGraphUse& Use) -> bool
	{
		// Equal writable access still requires a memory dependency.
		return Cell.Access != Use.Access || AccessHasWrite(Cell.Access) || Use.bDiscard;
	}

	auto AdvanceBarrierState(FBarrierCellState& Cell, const FGraphUse& Use) -> void
	{
		Cell.Access = Use.Kind == ERDGResourceKind::Token ? ERHIAccess::None
			: (Use.bPassManagedTransition ? Use.ResultAccess : Use.Access);
	}

	auto ValidatePassDeclarations(const FGraphPass& Pass,
		std::span<const FGraphResource> Resources)
		-> std::expected<void, FRDGUseError>
	{
		Pass.TrackingUseIndices.reset();
		struct FResourceState
		{
			std::vector<uint32> Declarations;
			uint32 TrackingIndex = UINT32_MAX;
			ERHIAccess ReadAccess = ERHIAccess::None;
			bool bCompatibleReads = true;
		};
		std::unordered_map<uint32, FResourceState> ResourceUses;
		std::vector<uint32> TrackingUseIndices;
		TrackingUseIndices.reserve(Pass.Uses.size());
		uint32 TrackingCount = 0;
		for (uint32 UseIndex = 0; UseIndex < Pass.Uses.size(); ++UseIndex)
		{
			const auto& Use = Pass.Uses[UseIndex];
			if (Use.ResourceIndex >= Resources.size()
				|| Resources[Use.ResourceIndex].Kind != Use.Kind)
			{
				return std::unexpected(FRDGUseError{ERDGUseError::ResourceHandleInvalid, MakeUseErrorContext(Pass, Use, nullptr, UseIndex)});
			}
			const auto& Resource = Resources[Use.ResourceIndex];
			if (Use.bGraphAttachment && (Use.TextureRange.NumMips != 1 || Use.TextureRange.NumArrayLayers != 1
				|| (Use.Access == ERHIAccess::ColorAttachmentReadWrite
					&& Use.TextureRange.Aspects != ERHITextureAspect::Color)
				|| (Use.Access == ERHIAccess::DepthStencilReadWrite
					&& Use.TextureRange.Aspects != ERHITextureAspect::Depth)))
				return std::unexpected(FRDGUseError{ERDGUseError::TextureRangeInvalid, MakeUseErrorContext(Pass, Use, &Resource, UseIndex)});
			if (Use.bInstanceAccess && !IsExportAccessAllowed(Use.Kind, Use.Access))
			{
				return std::unexpected(FRDGUseError{ERDGUseError::RequiredAccessInvalid, MakeUseErrorContext(Pass, Use, &Resource, UseIndex)});
			}
			if (Use.bInstanceAccess)
			{
				ERHITextureLayout Layout;
				// RHI write states are exclusive; texture reads must also select
				// one representable native layout for the declared aspects.
				if ((AccessHasWrite(Use.Access) && !std::has_single_bit(static_cast<uint32>(Use.Access)))
					|| (Use.Kind == ERDGResourceKind::Texture
						&& (!GetTextureLayoutForAccess(Use.Access, Layout)
							|| (Use.Access == ERHIAccess::DepthStencilReadWrite
								&& EnumHasAnyFlags(Use.TextureRange.Aspects, ERHITextureAspect::Color))
							|| (Use.Access == ERHIAccess::ColorAttachmentReadWrite
								&& Use.TextureRange.Aspects != ERHITextureAspect::Color))))
					return std::unexpected(FRDGUseError{ERDGUseError::RequiredAccessInvalid, MakeUseErrorContext(Pass, Use, &Resource, UseIndex)});
			}
			if (Pass.bExport && !IsExportAccessAllowed(Use.Kind, Use.Access))
			{
				return std::unexpected(FRDGUseError{ERDGUseError::FinalAccessInvalid, MakeUseErrorContext(Pass, Use, &Resource, UseIndex)});
			}
			if (Use.Kind != ERDGResourceKind::Token
				&& (Use.Access == ERHIAccess::None
					|| EnumHasAnyFlags(Use.Access, ERHIAccess::Discard | ERHIAccess::Tracked)))
			{
				return std::unexpected(FRDGUseError{ERDGUseError::RequiredAccessInvalid, MakeUseErrorContext(Pass, Use, &Resource, UseIndex)});
			}
			if (Use.Kind != ERDGResourceKind::Token
				&& !Pass.bExport && !IsAccessAllowed(Pass.Type, Use.Access))
			{
				return std::unexpected(FRDGUseError{ERDGUseError::PassAccessIncompatible, MakeUseErrorContext(Pass, Use, &Resource, UseIndex)});
			}
			if (Use.Kind != ERDGResourceKind::Token
				&& !Pass.bExport && ((Use.Use == ERDGUse::Read
						&& AccessHasWrite(Use.Access))
					|| (Use.Use == ERDGUse::Write
						&& !AccessHasWrite(Use.Access))))
			{
				return std::unexpected(FRDGUseError{ERDGUseError::UseAccessMismatch, MakeUseErrorContext(Pass, Use, &Resource, UseIndex)});
			}
			if (Use.bDiscard && Use.Use == ERDGUse::Read)
			{
				return std::unexpected(FRDGUseError{ERDGUseError::ReadDiscardInvalid, MakeUseErrorContext(Pass, Use, nullptr, UseIndex)});
			}
			if (Use.bInstanceAccess
				&& ((Use.Use != ERDGUse::Read && Use.Use != ERDGUse::Write && Use.Use != ERDGUse::ReadWrite)
					|| (Use.Use == ERDGUse::ReadWrite && !AccessHasWrite(Use.Access))))
			{
				return std::unexpected(FRDGUseError{ERDGUseError::UseAccessMismatch, MakeUseErrorContext(Pass, Use, &Resource, UseIndex)});
			}
			if (!Use.ShaderBindingName.empty())
			{
				const bool bUav = Use.ShaderBindingType == ERHIBindingType::StorageImage
					|| (Use.ShaderBindingType == ERHIBindingType::StorageBuffer && Use.Use != ERDGUse::Read);
				const ERHIAccess ShaderRead = ERHIAccess::GraphicsShaderRead | ERHIAccess::ComputeShaderRead;
				const ERHIAccess ShaderWrite = ERHIAccess::GraphicsShaderReadWrite | ERHIAccess::ComputeShaderReadWrite;
				if (bUav ? Use.Use == ERDGUse::Read || !EnumHasAnyFlags(Use.Access, ShaderWrite)
					: Use.Use == ERDGUse::Write || !EnumHasAnyFlags(Use.Access, ShaderRead | ShaderWrite))
					return std::unexpected(FRDGUseError{ERDGUseError::UseAccessMismatch, MakeUseErrorContext(Pass, Use, &Resource, UseIndex)});
			}
			if (Use.bPassManagedTransition
				&& (Use.ResultAccess == ERHIAccess::None
					|| EnumHasAnyFlags(Use.ResultAccess, ERHIAccess::Discard | ERHIAccess::Tracked)))
			{
				return std::unexpected(FRDGUseError{ERDGUseError::ManagedResultAccessInvalid, MakeUseErrorContext(Pass, Use, &Resource, UseIndex)});
			}
			if (Use.Kind == ERDGResourceKind::Buffer
				&& (Use.BufferSize == 0
					|| Use.BufferOffset > Resource.BufferDesc.Size
					|| Use.BufferSize > Resource.BufferDesc.Size
						- Use.BufferOffset))
			{
				return std::unexpected(FRDGUseError{ERDGUseError::BufferRangeInvalid, MakeUseErrorContext(Pass, Use, &Resource, UseIndex)});
			}
			if (Use.Kind == ERDGResourceKind::Texture
				&& (Use.TextureRange.Aspects == ERHITextureAspect::None
					|| Use.TextureRange.NumMips == 0
					|| Use.TextureRange.NumArrayLayers == 0
					|| Use.TextureRange.FirstMip + Use.TextureRange.NumMips
						> Resource.TextureDesc.NumMips
					|| Use.TextureRange.FirstArrayLayer
						+ Use.TextureRange.NumArrayLayers
						> Resource.TextureDesc.ArraySize
					|| !EnumHasAllFlags(
						GetTextureAspects(Resource.TextureDesc.Format),
						Use.TextureRange.Aspects)))
			{
				return std::unexpected(FRDGUseError{ERDGUseError::TextureRangeInvalid, MakeUseErrorContext(Pass, Use, &Resource, UseIndex)});
			}
			auto& State = ResourceUses[Use.ResourceIndex];
			const bool bRead = Use.Use == ERDGUse::Read && !Use.bPassManagedTransition;
			ERHITextureLayout ReadLayout;
			const bool bCompatibleReads = State.bCompatibleReads && bRead
				&& (Use.Kind == ERDGResourceKind::Buffer || (Use.Kind == ERDGResourceKind::Texture
					&& GetTextureLayoutForAccess(State.ReadAccess | Use.Access, ReadLayout)));
			// Compatible alias reads require no pairwise range comparisons. Writes,
			// managed transitions and disjoint incompatible texture layouts retain exact checks.
			if (!bCompatibleReads)
			{
				for (uint32 OtherUse : State.Declarations)
					if (RangesOverlap(Use, Pass.Uses[OtherUse]))
					{
						const auto& Earlier = Pass.Uses[OtherUse];
						// Parameter fields retain their exact capabilities. Tracking combines
						// compatible reads by resource, as UE does when collecting pass access.
						if (Use.Use == ERDGUse::Read && Earlier.Use == ERDGUse::Read
							&& !Use.bPassManagedTransition && !Earlier.bPassManagedTransition)
						{
							ERHITextureLayout Layout;
							if (Use.Kind == ERDGResourceKind::Buffer
								|| (Use.Kind == ERDGResourceKind::Texture
									&& GetTextureLayoutForAccess(Use.Access | Earlier.Access, Layout))) continue;
						}
						return std::unexpected(FRDGUseError{ERDGUseError::UsesOverlap,
							MakeUseErrorContext(Pass, Use, &Resource, UseIndex, OtherUse, Earlier.ParameterPath)});
					}
			}
			State.Declarations.push_back(UseIndex);
			State.bCompatibleReads = bCompatibleReads;
			State.ReadAccess |= Use.Access;
			if (Use.Kind != ERDGResourceKind::Buffer || State.TrackingIndex == UINT32_MAX)
				State.TrackingIndex = TrackingCount++;
			TrackingUseIndices.push_back(State.TrackingIndex);
		}
		Pass.TrackingUseIndices = std::move(TrackingUseIndices);
		return {};
	}

	auto SafetyLimit(ERDGLimit Dimension, size_t Actual, size_t Limit)
		-> FRDGLimitError
	{
		return {Dimension, Actual, Limit};
	}

	auto BuildTrackingUses(const FGraphPass& Pass) -> FPassTrackingUses
	{
		const auto& Uses = Pass.Uses;
		require(Pass.TrackingUseIndices && Pass.TrackingUseIndices->size() == Uses.size());
		FPassTrackingUses Result;
		Result.Uses.reserve(Uses.size());
		Result.DeclarationOffsets.reserve(Uses.size() + 1);
		Result.DeclarationOffsets.push_back(0);
		for (size_t UseIndex = 0; UseIndex < Uses.size(); ++UseIndex)
		{
			const auto& Use = Uses[UseIndex];
			if (Use.Kind == ERDGResourceKind::Buffer)
			{
				const auto TrackingUseIndex = (*Pass.TrackingUseIndices)[UseIndex];
				if (TrackingUseIndex < Result.Uses.size())
				{
					++Result.DeclarationOffsets[TrackingUseIndex + 1];
					auto& CombinedUse = Result.Uses[TrackingUseIndex];
					CombinedUse.Access |= Use.Access;
					if (CombinedUse.Use != Use.Use) CombinedUse.Use = ERDGUse::ReadWrite;
					CombinedUse.bDiscard = false;
					continue;
				}
			}
			Result.Uses.push_back(Use);
			Result.DeclarationOffsets.push_back(
				Use.Kind == ERDGResourceKind::Buffer ? 1 : 0);
		}
		std::partial_sum(Result.DeclarationOffsets.begin(),
			Result.DeclarationOffsets.end(), Result.DeclarationOffsets.begin());
		Result.BufferDeclarations.resize(Result.DeclarationOffsets.back());
		auto WriteOffsets = Result.DeclarationOffsets;
		for (size_t UseIndex = 0; UseIndex < Uses.size(); ++UseIndex)
			if (Uses[UseIndex].Kind == ERDGResourceKind::Buffer)
				Result.BufferDeclarations[WriteOffsets[(*Pass.TrackingUseIndices)[UseIndex]]++] = &Uses[UseIndex];
		return Result;
	}

	auto BuildResourceUseTable(FGraphPassView Passes,
		uint32 ResourceCount) -> FResourceUseTable
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("RDG.BuildResourceUseTable");
		FResourceUseTable ResourceUses;
		ResourceUses.Offsets.resize(static_cast<size_t>(ResourceCount) + 1, 0);
		for (size_t Index = 0; Index < Passes.size(); ++Index)
			for (const auto& Use : Passes[Index].Uses)
				++ResourceUses.Offsets[Use.ResourceIndex + 1];
		std::partial_sum(ResourceUses.Offsets.begin(), ResourceUses.Offsets.end(),
			ResourceUses.Offsets.begin());
		ResourceUses.Uses.resize(ResourceUses.Offsets.back());
		auto WriteOffsets = ResourceUses.Offsets;
		for (size_t Index = 0; Index < Passes.size(); ++Index)
			for (const auto& Use : Passes[Index].Uses)
				ResourceUses.Uses[WriteOffsets[Use.ResourceIndex]++] = &Use;
		return ResourceUses;
	}

	auto BuildTrackingLayout(std::span<const FGraphResource> Resources,
		const FResourceUseTable& ResourceUses, uint32 MaxSubresources)
		-> std::expected<FTrackingLayout, FRDGLimitError>
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("RDG.BuildTrackingLayout");
		FTrackingLayout Result;
		Result.Resources.resize(Resources.size());
		for (uint32 ResourceIndex = 0; ResourceIndex < Resources.size(); ++ResourceIndex)
		{
			const auto& Resource = Resources[ResourceIndex];
			if (ResourceUses[ResourceIndex].empty()) continue;
			auto& Layout = Result.Resources[ResourceIndex];
			Layout.Begin = Result.Ranges.size();
			auto Add = [&](FRHITextureSubresourceRange Range,
				uint64 BufferOffset = 0, uint64 BufferSize = 0) -> FRDGLimitResult {
				if (Result.Ranges.size() >= MaxSubresources)
					return std::unexpected(SafetyLimit(ERDGLimit::Subresources,
						Result.Ranges.size() + 1, MaxSubresources));
				Result.Ranges.push_back({Resource.Kind, ResourceIndex, Range,
					BufferOffset, BufferSize});
				++Layout.Count;
				return {};
			};
			if (Resource.Kind == ERDGResourceKind::Buffer)
			{
				const bool bNeedsExactIndirectRanges = std::ranges::any_of(
					ResourceUses[ResourceIndex], [](const FGraphUse* Use) {
						return EnumHasAnyFlags(Use->Access,
							ERHIAccess::IndirectArgumentRead);
					});
				if (!bNeedsExactIndirectRanges)
				{
					if (auto Error = Add({}, 0, Resource.BufferDesc.Size); !Error)
						return std::unexpected(Error.error());
					continue;
				}
				std::vector<uint64> Boundaries{0, Resource.BufferDesc.Size};
				Boundaries.reserve(ResourceUses[ResourceIndex].size() * 2 + 2);
				for (const FGraphUse* Use : ResourceUses[ResourceIndex])
				{
					Boundaries.push_back(Use->BufferOffset);
					Boundaries.push_back(Use->BufferOffset + Use->BufferSize);
				}
				std::ranges::sort(Boundaries);
				auto UniqueEnd = std::ranges::unique(Boundaries).begin();
				Boundaries.erase(UniqueEnd, Boundaries.end());
				for (size_t Index = 1; Index < Boundaries.size(); ++Index)
					if (auto Error = Add({}, Boundaries[Index - 1],
						Boundaries[Index] - Boundaries[Index - 1]); !Error)
						return std::unexpected(Error.error());
				continue;
			}
			if (Resource.Kind == ERDGResourceKind::Token)
			{
				if (auto Error = Add({}); !Error) return std::unexpected(Error.error());
				continue;
			}
			Layout.Mips = Resource.TextureDesc.NumMips;
			Layout.Layers = Resource.TextureDesc.ArraySize;
			Layout.Aspects = GetTextureAspects(Resource.TextureDesc.Format);
			for (ERHITextureAspect Aspect : {ERHITextureAspect::Color,
				ERHITextureAspect::Depth, ERHITextureAspect::Stencil})
				if (EnumHasAnyFlags(Layout.Aspects, Aspect))
					for (uint32 Mip = 0; Mip < Layout.Mips; ++Mip)
						for (uint32 Layer = 0; Layer < Layout.Layers; ++Layer)
							if (auto Error = Add({Aspect, Mip, 1, Layer, 1}); !Error) return std::unexpected(Error.error());
		}
		return Result;
	}

}

namespace Durin
{
	using namespace RDGPrivate;

	namespace
	{
		struct FPassHandoff final
		{
			uint32 ResourceId;
			uint32 ConsumerPass;
			uint32 TransitionIndex;
			bool bTexture;
			ERDGQueueAssignment SourceQueue = ERDGQueueAssignment::Graphics;
			std::array<uint32, 2> ProducerPasses{};
			uint32 ProducerCount = 0;

			auto GetProducerPasses() const -> std::span<const uint32>
			{
				return std::span(ProducerPasses).first(ProducerCount);
			}
		};

		auto BuildPassBarriers(const FTrackingLayout& Cells, FGraphPassView Passes,
			std::span<const FGraphResource> Resources, std::span<const FPassTrackingUses> TrackingUses,
			std::span<const uint32> DeclarationToPass, bool bAsyncEnabled, const FRDGBudget& Budget,
			std::span<FRDGCompiledPass> ScheduledPasses, std::span<const FRDGResourceLifetime> Lifetimes,
			FRDGBarrierBatch& FinalBarriers) -> std::expected<std::vector<FPassHandoff>, FRDGLimitError>
		{
			std::vector<FPassHandoff> Handoffs;
			size_t BufferTransitionCount = 0;
			size_t TextureTransitionCount = 0;
			std::vector<std::array<uint32, 2>> RangeUsers(Cells.Ranges.size(), {UINT32_MAX, UINT32_MAX});
			std::optional<FRDGLimitError> TransitionError;
			// Transitions are coalesced per submitted use before publication: one use
			// of a mip/layer range must not create one barrier per subresource, and a
			// published handoff index must never move afterwards.
			struct FPendingTransition final
			{
				FRDGTransitionCapture Event;
				std::array<uint32, 2> Producers{UINT32_MAX, UINT32_MAX};
				bool bTexture = false;
			};
			std::vector<FPendingTransition> Pending;

			const auto AppendBarrier = [&](const FPendingTransition& Entry) -> bool {
				const auto& Event = Entry.Event;
				auto& Barriers = Event.bFinal ? FinalBarriers
					: ScheduledPasses[Event.PassIndex].Barriers;
				FPassHandoff Handoff{Event.ResourceId,
					Event.bFinal ? static_cast<uint32>(ScheduledPasses.size()) : Event.PassIndex,
					static_cast<uint32>(Entry.bTexture
						? Barriers.GetTextureTransitions().size() : Barriers.GetBufferTransitions().size()),
					Entry.bTexture};
				Handoff.SourceQueue = Event.SourceQueue;
				for (uint32 Producer : Entry.Producers)
					if (Producer != UINT32_MAX && Producer != Handoff.ConsumerPass)
						Handoff.ProducerPasses[Handoff.ProducerCount++] = Producer;
				Handoffs.push_back(Handoff);
				if (Entry.bTexture)
				{
					if (++TextureTransitionCount > Budget.MaxTextureTransitions)
					{
						TransitionError = SafetyLimit(ERDGLimit::TextureTransitions, TextureTransitionCount, Budget.MaxTextureTransitions);
						return false;
					}
					Barriers.AddTransition(FRDGTextureTransition{Event.ResourceId, Event.TextureRange,
						Event.Before, Event.After, Event.bDiscardContents});
				}
				else
				{
					if (++BufferTransitionCount > Budget.MaxBufferTransitions)
					{
						TransitionError = SafetyLimit(ERDGLimit::BufferTransitions, BufferTransitionCount, Budget.MaxBufferTransitions);
						return false;
					}
					Barriers.AddTransition(FRDGBufferTransition{Event.ResourceId, Event.BufferOffset,
						Event.BufferSize, Event.Before, Event.After, Event.bDiscardContents});
				}
				return true;
			};

			// Two ordered runs describe one use: identical consecutive layers, then
			// identical whole-mip ranges. Each tracked subresource may have a
			// different native source layout, so equal access alone is not enough.
			const auto Coalesce = [&](bool bLayers) {
				const auto Mergeable = [bLayers](const FRDGTransitionCapture& A,
					const FRDGTransitionCapture& B) {
					if (A.Before == ERHIAccess::Tracked
						|| A.ResourceId != B.ResourceId
						|| A.Before != B.Before
						|| A.After != B.After
						|| A.bDiscardContents != B.bDiscardContents
						// Different origin or destination queues need distinct ownership
						// transfers even when the access pair matches.
						|| A.SourceQueue != B.SourceQueue
						|| A.DestinationQueue != B.DestinationQueue
						|| A.TextureRange.Aspects != B.TextureRange.Aspects) return false;
					return bLayers
						? A.TextureRange.FirstMip == B.TextureRange.FirstMip
							&& A.TextureRange.NumMips == B.TextureRange.NumMips
							&& A.TextureRange.FirstArrayLayer + A.TextureRange.NumArrayLayers
								== B.TextureRange.FirstArrayLayer
						: A.TextureRange.FirstArrayLayer == B.TextureRange.FirstArrayLayer
							&& A.TextureRange.NumArrayLayers == B.TextureRange.NumArrayLayers
							&& A.TextureRange.FirstMip + A.TextureRange.NumMips
								== B.TextureRange.FirstMip;
				};
				size_t Count = 0;
				for (size_t Index = 0; Index < Pending.size(); ++Index)
				{
					auto& Entry = Pending[Index];
					if (Count != 0 && Entry.bTexture)
					{
						auto& Previous = Pending[Count - 1];
						if (Previous.bTexture
							&& Previous.Producers == Entry.Producers
							&& Mergeable(Previous.Event, Entry.Event))
						{
							if (bLayers)
								Previous.Event.TextureRange.NumArrayLayers
									+= Entry.Event.TextureRange.NumArrayLayers;
							else Previous.Event.TextureRange.NumMips
								+= Entry.Event.TextureRange.NumMips;
							continue;
						}
					}
					if (Count != Index) Pending[Count] = Entry;
					++Count;
				}
				Pending.resize(Count);
			};

			const auto FlushPending = [&]() -> bool {
				if (Pending.empty()) return true;
				Coalesce(true);
				Coalesce(false);
				for (const auto& Entry : Pending)
					if (!AppendBarrier(Entry)) return false;
				Pending.clear();
				return true;
			};

			const bool bTraversed = TraverseExecutionStates(Cells, Resources,
				Passes, TrackingUses, ScheduledPasses, Lifetimes, bAsyncEnabled,
				[&](const FRDGTransitionCapture& Event, size_t CellIndex) -> bool
				{
					if (Event.Kind != ERDGTransitionKind::RHIBarrier) return true;
					Pending.push_back({Event, RangeUsers[CellIndex],
						Resources[Event.ResourceId].Kind == ERDGResourceKind::Texture});
					return true;
				}, [&](uint32 Declaration, const FGraphUse&, size_t CellIndex, const FRangeCell&, bool) {
					const bool bAsync = bAsyncEnabled && Passes[Declaration].bAsyncComputeEligible;
					RangeUsers[CellIndex][bAsync ? 1 : 0] = DeclarationToPass[Declaration];
				}, [&](uint32) { return FlushPending(); });
			if (!bTraversed || !FlushPending())
				return std::unexpected(TransitionError.value_or(
					SafetyLimit(ERDGLimit::TextureTransitions, TextureTransitionCount,
						Budget.MaxTextureTransitions)));
			return Handoffs;
		}

		auto BuildSubmissionBatches(FGraphPassView Passes, std::span<const FRDGCompiledPass> ScheduledPasses,
			std::span<const FRDGDependency> Dependencies, std::span<const uint32> DeclarationToPass,
			std::span<const FPassHandoff> PassHandoffs, const FRDGBarrierBatch& FinalBarriers,
			bool bAsyncEnabled, const auto& UploadBytesForPass,
			std::vector<FRDGSubmissionBatch>& Batches) -> std::vector<FRDGSubmissionId>
		{
			const auto ScheduledCount = static_cast<uint32>(ScheduledPasses.size());
			const auto QueueForPass = [&](uint32 Index) {
				if (Index == ScheduledCount) return ERDGQueueAssignment::Graphics;
				const auto Declaration = ScheduledPasses[Index].DeclarationIndex;
				return bAsyncEnabled && Passes[Declaration].bAsyncComputeEligible
					? ERDGQueueAssignment::AsyncCompute : ERDGQueueAssignment::Graphics;
			};
			// Keep cross-queue fork/join points at submission boundaries: moving a
			// wait earlier or a signal later would serialize independent work.
			std::vector<bool> CrossQueueIncoming(ScheduledCount, false);
			std::vector<bool> CrossQueueOutgoing(ScheduledCount, false);
			const auto PreserveQueueBoundary = [&](uint32 Before, uint32 After) {
				if (QueueForPass(Before) == QueueForPass(After)) return;
				CrossQueueOutgoing[Before] = true;
				if (After < ScheduledCount) CrossQueueIncoming[After] = true;
			};
			for (const auto& Edge : Dependencies)
				PreserveQueueBoundary(DeclarationToPass[Edge.BeforePass], DeclarationToPass[Edge.AfterPass]);
			for (const auto& Handoff : PassHandoffs)
			{
				if (Handoff.ConsumerPass < ScheduledCount && Handoff.SourceQueue != QueueForPass(Handoff.ConsumerPass))
					CrossQueueIncoming[Handoff.ConsumerPass] = true;
				for (const uint32 ProducerPass : Handoff.GetProducerPasses())
					PreserveQueueBoundary(ProducerPass, Handoff.ConsumerPass);
			}

			Batches.reserve(ScheduledCount + (ScheduledCount != 0));
			std::vector<FRDGSubmissionId> PassToSubmission(ScheduledCount + 1, FRDGSubmissionId{UINT32_MAX});
			uint64 UploadBatchBytes = 0;
			for (uint32 Index = 0; Index < ScheduledCount; ++Index)
			{
				const auto Queue = QueueForPass(Index);
				const uint64 UploadBytes = UploadBytesForPass(Index);
				const bool bPreviousDispatch = Index != 0 && Batches.back().bDispatchAfter;
				const bool bJoinUploads = !bPreviousDispatch && UploadBytes != 0 && UploadBatchBytes != 0
					&& Batches.back().Queue == Queue
					&& Batches.back().NumPasses < MaxUploadBatchCount
					&& UploadBatchBytes <= MaxUploadBatchBytes
					&& UploadBytes <= MaxUploadBatchBytes - UploadBatchBytes;
				const bool bJoinPasses = Index != 0 && !bPreviousDispatch && UploadBytes == 0 && UploadBatchBytes == 0
					// Preserve prompt dispatch of the first ordinary pass to the RHI thread.
					&& (Batches.size() > 1
						|| (ScheduledPasses[Index - 1].bRaster && ScheduledPasses[Index].bRaster))
					&& Batches.back().Queue == Queue
					&& Batches.back().NumPasses < MaxPassesPerSubmission
					&& !CrossQueueIncoming[Index] && !CrossQueueOutgoing[Index - 1];
				if (bJoinUploads || bJoinPasses)
				{
					++Batches.back().NumPasses;
					UploadBatchBytes += UploadBytes;
				}
				else
				{
					Batches.push_back({.Id = {static_cast<uint32>(Batches.size())},
						.Queue = Queue, .FirstPass = Index, .NumPasses = 1});
					UploadBatchBytes = UploadBytes;
				}
				Batches.back().bDispatchAfter =
					Passes[ScheduledPasses[Index].DeclarationIndex].bDispatchAfter;
				PassToSubmission[Index] = Batches.back().Id;
			}
			if (ScheduledCount != 0 || !FinalBarriers.GetBufferTransitions().empty()
				|| !FinalBarriers.GetTextureTransitions().empty())
			{
				PassToSubmission[ScheduledCount] = {static_cast<uint32>(Batches.size())};
				Batches.push_back({.Id = PassToSubmission[ScheduledCount],
					.FirstPass = ScheduledCount, .bEpilogue = true});
			}
			return PassToSubmission;
		}

		auto MergeRasterPasses(FGraphPassView Passes, std::span<FRDGCompiledPass> ScheduledPasses,
			std::span<const FRDGSubmissionId> PassToSubmission) -> void
		{
			// Merge only inside an existing submission: never move a queue wait,
			// signal or native boundary across a fork/join frontier.
			for (uint32 Index = 1; Index < ScheduledPasses.size(); ++Index)
			{
				auto& Previous = ScheduledPasses[Index - 1];
				auto& Current = ScheduledPasses[Index];
				if (!Previous.bRaster || !Current.bRaster || PassToSubmission[Index - 1] != PassToSubmission[Index]) continue;
				const auto& Before = Passes[Previous.DeclarationIndex];
				const auto& After = Passes[Current.DeclarationIndex];
				if (!Before.Raster->bAllowMerge || !After.Raster->bAllowMerge
					|| !Current.Barriers.GetBufferTransitions().empty()) continue;
				std::vector<const FGraphUse*> Attachments;
				for (const auto& Use : Before.Uses) if (Use.bGraphAttachment) Attachments.push_back(&Use);
				size_t Slot = 0;
				bool bCompatible = true;
				for (const auto& Use : After.Uses)
				{
					if (!Use.bGraphAttachment)
					{
						if (Use.Kind != ERDGResourceKind::Token && IsWriteUse(Use.Use)) bCompatible = false;
						continue;
					}
					if (Slot >= Attachments.size()) { bCompatible = false; break; }
					const auto& Prior = *Attachments[Slot++];
					if (Use.ResourceIndex != Prior.ResourceIndex || !RangesEqual(Use, Prior)
						|| Use.Access != Prior.Access || !Prior.bStore || !Use.bStore
						|| Use.LoadAction != ERHIRenderTargetLoadAction::Load) bCompatible = false;
				}
				for (const auto& Use : Before.Uses)
					if (!Use.bGraphAttachment && Use.Kind != ERDGResourceKind::Token && IsWriteUse(Use.Use)) bCompatible = false;
				for (const auto& Barrier : Current.Barriers.GetTextureTransitions())
					if (!std::ranges::any_of(Attachments, [&](const FGraphUse* Use) {
						return Use->ResourceIndex == Barrier.ResourceId && Use->TextureRange == Barrier.Range
							&& Barrier.ExpectedBefore == Use->Access && Barrier.RequiredAfter == Use->Access
							&& !Barrier.bDiscardContents;
					})) bCompatible = false;
				if (bCompatible && Slot == Attachments.size())
				{
					Previous.bRasterEnd = false;
					Current.bRasterBegin = false;
					FBarrierBatchAccess::Textures(Current.Barriers).clear();
				}
			}
		}

		auto LowerSubmissionHandoffs(std::span<const FPassHandoff> PassHandoffs,
			std::span<const FRDGCompiledPass> ScheduledPasses,
			std::span<const FRDGSubmissionId> PassToSubmission, FRDGExecutionPlan& Execution) -> void
		{
			Execution.Handoffs.reserve(PassHandoffs.size());
			for (const auto& PassHandoff : PassHandoffs)
			{
				const uint32 ConsumerPass = PassHandoff.ConsumerPass;
				if (ConsumerPass < ScheduledPasses.size())
				{
					const auto& Pass = ScheduledPasses[ConsumerPass];
					if (Pass.bRaster && !Pass.bRasterBegin) continue;
				}
				FRDGResourceHandoff Handoff{PassHandoff.ResourceId, PassToSubmission[ConsumerPass],
					PassHandoff.TransitionIndex, PassHandoff.bTexture};
				Handoff.ConsumerPass = ConsumerPass;
				Handoff.SourceQueue = PassHandoff.SourceQueue;
				for (const uint32 ProducerPass : PassHandoff.GetProducerPasses())
				{
					const auto Producer = PassToSubmission[ProducerPass];
					if (Producer != Handoff.Consumer
						&& (Handoff.ProducerCount == 0 || Handoff.ProducerStorage[Handoff.ProducerCount - 1] != Producer))
						Handoff.ProducerStorage[Handoff.ProducerCount++] = Producer;
				}
				Execution.Handoffs.push_back(Handoff);
			}
		}

		auto BuildSubmissionDependencies(std::span<const FRDGDependency> Dependencies,
			std::span<const uint32> DeclarationToPass, std::span<const FRDGSubmissionId> PassToSubmission,
			FRDGExecutionPlan& Execution) -> void
		{
			for (uint32 HandoffIndex = 0; HandoffIndex < Execution.Handoffs.size(); ++HandoffIndex)
			{
				const auto& Handoff = Execution.Handoffs[HandoffIndex];
				if (Handoff.ProducerCount != 1) continue;
				const auto Producer = Handoff.ProducerStorage[0];
				auto Existing = std::ranges::find_if(Execution.SplitBarriers, [&](const auto& Batch) {
					return Batch.Producer == Producer && Batch.Consumer == Handoff.Consumer;
				});
				if (Existing == Execution.SplitBarriers.end())
				{
					Execution.SplitBarriers.push_back({Producer, Handoff.Consumer, {HandoffIndex}});
				}
				else Existing->HandoffIndices.push_back(HandoffIndex);
			}
			Execution.Dependencies.reserve(Dependencies.size() + PassToSubmission.size() - 1);
			for (const auto& Edge : Dependencies)
			{
				const auto Before = PassToSubmission[DeclarationToPass[Edge.BeforePass]];
				const auto After = PassToSubmission[DeclarationToPass[Edge.AfterPass]];
				require(Before.Index != UINT32_MAX && After.Index != UINT32_MAX && Before.Index <= After.Index);
				if (Before != After)
					Execution.Dependencies.push_back({Before, After, Edge.Kind, Edge.Cause});
			}
			// Preserve FIFO within each logical queue without serializing independent
			// branches. Publication joins both terminal queue prefixes.
			std::array<uint32, 2> QueueTails{UINT32_MAX, UINT32_MAX};
			for (const auto& Batch : Execution.Batches)
			{
				auto& Tail = QueueTails[static_cast<size_t>(Batch.Queue)];
				if (Tail != UINT32_MAX)
					Execution.Dependencies.push_back({{Tail}, Batch.Id, ERDGDependencyKind::Execution, "queue-order"});
				if (Batch.bEpilogue && QueueTails[1] != UINT32_MAX)
					Execution.Dependencies.push_back({{QueueTails[1]}, Batch.Id, ERDGDependencyKind::Execution, "queue-join"});
				Tail = Batch.Id.Index;
			}
			for (const auto& Handoff : Execution.Handoffs)
				for (const auto Producer : Handoff.GetProducers())
					if (Execution.Batches[Producer.Index].Queue != Execution.Batches[Handoff.Consumer.Index].Queue)
						Execution.Dependencies.push_back({Producer, Handoff.Consumer,
							ERDGDependencyKind::Execution, "resource-handoff"});
		}

		auto BuildAllocationRequests(std::span<const FGraphResource> Resources,
			std::span<const FRDGResourceLifetime> Lifetimes) -> std::vector<FRDGAllocationRequest>
		{
			std::vector<FRDGAllocationRequest> Requests;
			Requests.reserve(Resources.size());
			for (uint32 Index = 0; Index < Resources.size(); ++Index)
			{
				const auto& Resource = Resources[Index];
				const auto& Lifetime = Lifetimes[Index];
				if (Lifetime.bCulled || Resource.bExternal || Resource.Kind == ERDGResourceKind::Token) continue;

				Requests.push_back({
					.ResourceId = Index,
					.Kind = Resource.Kind,
					.TextureDesc = Resource.TextureDesc,
					.BufferDesc = Resource.BufferDesc,
					.FirstPass = Lifetime.FirstPass,
					.LastPass = Lifetime.LastPass,
					.ObservationTag = Resource.ObservationTag,
					.bExtracted = Resource.IsExported()});
			}
			return Requests;
		}

		// Each entry stores a submission index plus one. Zero means no submission on that queue.
		using FQueueFrontier = std::array<uint32, 2>;

		auto BuildSubmissionReachability(const FRDGExecutionPlan& Plan) -> std::vector<FQueueFrontier>
		{
			std::vector<std::vector<uint32>> Predecessors(Plan.Batches.size());
			for (const auto& Edge : Plan.Dependencies)
				Predecessors[Edge.After.Index].push_back(Edge.Before.Index);

			std::vector<FQueueFrontier> Reachable(Plan.Batches.size(), {0, 0});
			for (const auto& Batch : Plan.Batches)
			{
				auto& Frontier = Reachable[Batch.Id.Index];
				for (uint32 Before : Predecessors[Batch.Id.Index])
					for (size_t Queue = 0; Queue < Frontier.size(); ++Queue)
						Frontier[Queue] = std::max(Frontier[Queue], Reachable[Before][Queue]);
				Frontier[static_cast<size_t>(Batch.Queue)] = Batch.Id.Index + 1;
			}
			return Reachable;
		}

		auto GetAliasingBucket(const FRDGAllocationRequest& Request) -> std::array<uint64, 10>
		{
			const auto Kind = static_cast<uint64>(Request.Kind);
			if (Request.Kind == ERDGResourceKind::Texture)
			{
				const auto& Desc = Request.TextureDesc;
				return {Kind, uint64(Desc.Dimension), uint64(Desc.Flags), uint64(Desc.Format),
					uint64(Desc.Extent.x), uint64(Desc.Extent.y), Desc.Depth, Desc.ArraySize, Desc.NumMips, Desc.NumSamples};
			}
			return {Kind, Request.BufferDesc.Size, Request.BufferDesc.Stride, uint64(Request.BufferDesc.Usage)};
		}

		auto PlanTransientAliasing(std::span<const FGraphResource> Resources,
			std::span<const FRDGCompiledPass> ScheduledPasses, std::span<const FRDGSubmissionId> PassToSubmission,
			const FRDGBarrierBatch& FinalBarriers, const FRDGExecutionPlan& Plan,
			std::span<FRDGAllocationRequest> Requests, const auto& GetPassResources) -> std::vector<FRDGAliasingHandoff>
		{
			const auto Reachable = BuildSubmissionReachability(Plan);
			std::vector<FQueueFrontier> LastUsers(Resources.size(), {0, 0});
			for (uint32 Index = 0; Index < ScheduledPasses.size(); ++Index)
			{
				const auto Submission = PassToSubmission[Index].Index;
				const auto Queue = static_cast<size_t>(Plan.Batches[Submission].Queue);
				for (uint32 ResourceId : GetPassResources(Index))
					LastUsers[ResourceId][Queue] = Submission + 1;
			}
			if (!Plan.Batches.empty() && Plan.Batches.back().bEpilogue)
			{
				const auto Epilogue = Plan.Batches.back().Id.Index + 1;
				const auto Graphics = static_cast<size_t>(ERDGQueueAssignment::Graphics);
				for (const auto& Transition : FinalBarriers.GetTextureTransitions())
					LastUsers[Transition.ResourceId][Graphics] = Epilogue;
				for (const auto& Transition : FinalBarriers.GetBufferTransitions())
					LastUsers[Transition.ResourceId][Graphics] = Epilogue;
			}

			std::vector<FRDGAliasingHandoff> Handoffs;
			std::map<std::array<uint64, 10>, std::vector<size_t>> BucketTails;
			for (size_t Index = 0; Index < Requests.size(); ++Index)
			{
				auto& Request = Requests[Index];
				const auto& Resource = Resources[Request.ResourceId];
				if (Request.bExtracted || Resource.FinalAccess != ERHIAccess::None
					|| (Resource.Kind == ERDGResourceKind::Buffer && EnumHasAnyFlags(Resource.BufferDesc.Usage,
						EBufferUsageFlags::Dynamic | EBufferUsageFlags::KeepCPUAccessible))) continue;
				const auto& FirstPass = ScheduledPasses[Request.FirstPass];
				if (FirstPass.bRaster && !FirstPass.bRasterBegin) continue;

				const auto& Frontier = Reachable[PassToSubmission[Request.FirstPass].Index];
				auto& Tails = BucketTails[GetAliasingBucket(Request)];
				const auto Tail = std::ranges::find_if(Tails, [&](size_t PriorIndex) {
					const auto& Prior = Requests[PriorIndex];
					if (Prior.Kind != Request.Kind || Prior.LastPass >= Request.FirstPass) return false;
					const bool bDescriptorsMatch = Request.Kind == ERDGResourceKind::Texture
						? TextureDescriptionsEqual(Prior.TextureDesc, Request.TextureDesc)
						: BufferDescriptionsEqual(Prior.BufferDesc, Request.BufferDesc);
					// Pass order permits reuse inside a batch. Queue reachability also has
					// to cover the old resource's last user on each queue.
					const auto& Last = LastUsers[Prior.ResourceId];
					return bDescriptorsMatch && Frontier[0] >= Last[0] && Frontier[1] >= Last[1];
				});
				if (Tail == Tails.end())
				{
					Tails.push_back(Index);
					continue;
				}

				Request.AliasSourceId = Requests[*Tail].ResourceId;
				Handoffs.push_back({Request.AliasSourceId, Request.ResourceId, Request.FirstPass});
				*Tail = Index;
			}
			return Handoffs;
		}

	}

	auto FRDGBuilder::Compile() -> FRDGCompileResult
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("RDG.Compile");
		DURIN_PROFILE_CPU_ZONE_TEXT(std::format("passes={} resources={}", State->Passes.size(), State->Resources.size()));
		FScopedMicrosecondTimer CompileTimer(State->CompileMicroseconds);
		FScopedMicrosecondTimer ValidationTimer(State->Phases.ValidationMicroseconds);
		if (State->PendingConstructions != 0)
			return std::unexpected(ERDGStateError::StorageIncomplete);
		if (State->FirstDeclarationError)
			return std::unexpected(*State->FirstDeclarationError);
		if (State->Resources.size() > State->Budget.MaxResources)
			return std::unexpected(SafetyLimit(ERDGLimit::Resources, State->Resources.size(), State->Budget.MaxResources));
		size_t TotalUses = 0;
		size_t ExplicitDependencyCount = 0;
		for (const auto& Pass : State->Passes)
		{
			TotalUses += Pass.Uses.size();
			ExplicitDependencyCount += Pass.Prerequisites.size();
			if (TotalUses > State->Budget.MaxUses)
				return std::unexpected(SafetyLimit(ERDGLimit::Uses, TotalUses, State->Budget.MaxUses));
		}
		bool bHasExport = false;
		for (const auto& Resource : State->Resources)
			if (Resource.IsExported())
			{
				bHasExport = true;
				if (++TotalUses > State->Budget.MaxUses)
					return std::unexpected(SafetyLimit(ERDGLimit::Uses, TotalUses, State->Budget.MaxUses));
			}
		const size_t TotalPasses = State->Passes.size() + (bHasExport ? 1 : 0);
		if (TotalPasses > State->Budget.MaxPasses)
			return std::unexpected(SafetyLimit(ERDGLimit::Passes, TotalPasses, State->Budget.MaxPasses));
		if (auto Error = ValidateGraphResources(State->Resources);
			!Error.has_value())
			return Error;

		FGraphPass Export;
		Export.Name = "RDG.Export";
		Export.bRoot = true;
		Export.bExport = true;
		Export.RootReason = "graph output";
		for (uint32 Index = 0; Index < State->Resources.size(); ++Index)
		{
			const auto& Resource = State->Resources[Index];
			if (!Resource.IsExported()) continue;
			FGraphUse Use;
			Use.ResourceIndex = Index;
			Use.Kind = Resource.Kind;
			Use.Access = Resource.FinalAccess;
			if (Resource.Kind == ERDGResourceKind::Texture)
				Use.TextureRange = {GetTextureAspects(Resource.TextureDesc.Format),
					0, Resource.TextureDesc.NumMips, 0, Resource.TextureDesc.ArraySize};
			else
				Use.BufferSize = Resource.BufferDesc.Size;
			Export.Uses.push_back(Use);
		}
		if (!Export.Uses.empty())
		{
			while (std::ranges::any_of(State->Passes, [&](const FGraphPass& Pass) {
				return Pass.Name == Export.Name;
			}))
				Export.Name += ".Output";
		}

		const FGraphPassView Passes{State->Passes, bHasExport ? &Export : nullptr};
		const uint32 PassCount = static_cast<uint32>(Passes.size());
		const uint32 ResourceCount = static_cast<uint32>(State->Resources.size());
		FDependencyGraph DependencyGraph{
			.MaxDependencies = State->Budget.MaxDependencies,
		};
		DependencyGraph.Dependencies.reserve(
			std::min<size_t>(ExplicitDependencyCount + TotalUses,
				State->Budget.MaxDependencies));
		if (auto Error = ValidateGraphPasses(Passes,
			State->Resources, DependencyGraph); !Error.has_value())
			return Error;

		const FResourceUseTable ResourceUses = BuildResourceUseTable(
			Passes, ResourceCount);
		if (auto Error = ValidateTypedValueWriters(State->Resources,
			ResourceUses); !Error.has_value())
			return Error;

		ValidationTimer.Stop();
		FScopedMicrosecondTimer RangeTimer(State->Phases.RangeMicroseconds);
		auto Layout = BuildTrackingLayout(State->Resources, ResourceUses,
			State->Budget.MaxSubresources);
		if (!Layout) return std::unexpected(Layout.error());
		auto Cells = std::move(*Layout);

		RangeTimer.Stop();
		FScopedMicrosecondTimer DependencyTimer(State->Phases.DependencyMicroseconds);
		// Compile-local storage is shared by dependency and execution-state analysis.
		std::vector<FPassTrackingUses> TrackingUses;
		TrackingUses.reserve(PassCount);
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("RDG.BuildTrackingUses");
			for (uint32 Index = 0; Index < PassCount; ++Index)
				TrackingUses.push_back(BuildTrackingUses(Passes[Index]));
		}
		if (auto Error = BuildHazardDependencies(Passes,
			TrackingUses, State->Resources, Cells, DependencyGraph,
			State->bAsyncComputeEnabled); !Error.has_value())
			return Error;

		DependencyTimer.Stop();
		FScopedMicrosecondTimer CullingTimer(State->Phases.CullingMicroseconds);
		const std::vector<bool> Retained = FindRetainedPasses(Passes,
			DependencyGraph.Dependencies,
			State->bEnableCulling);

		CullingTimer.Stop();
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("RDG.BuildExecutionPlan");
			FScopedMicrosecondTimer PlanTimer(State->Phases.PlanMicroseconds);
			auto CompiledState = std::make_unique<FRDGBuilder::FCompiledState>();
			CompiledState->Owner = State->Owner;
			CompiledState->Resources = State->Resources;
			CompiledState->Budget = State->Budget;
			CompiledState->Passes.reserve(PassCount);
			CompiledState->RuntimePasses.reserve(PassCount);
			CompiledState->Dependencies.reserve(
				DependencyGraph.Dependencies.size());
			CompiledState->ResourceLifetimes.reserve(ResourceCount);
			for (const auto& Edge : DependencyGraph.Dependencies)
				if (Retained[Edge.BeforePass] && Retained[Edge.AfterPass])
					CompiledState->Dependencies.push_back(Edge);
			for (uint32 ResourceIndex = 0; ResourceIndex < State->Resources.size(); ++ResourceIndex)
			{
				const auto& Resource = State->Resources[ResourceIndex];
				CompiledState->ResourceLifetimes.push_back({Resource.Name, std::numeric_limits<uint32>::max(), 0, Resource.bExternal, true});
			}

			std::vector<uint32> LastResourcePass(ResourceCount, std::numeric_limits<uint32>::max());
			for (uint32 ScheduledIndex = 0; ScheduledIndex < PassCount; ++ScheduledIndex)
			{
				if (!Retained[ScheduledIndex]) continue;
				const auto& Pass = Passes[ScheduledIndex];
				const uint32 CompiledPassIndex = static_cast<uint32>(CompiledState->Passes.size());
				FRDGCompiledPass CompiledPass{.Name = Pass.Name, .Type = Pass.Type,
					.DeclarationIndex = ScheduledIndex,
					.ParameterStructName = Pass.ParameterLayout != nullptr
						&& Pass.ParameterLayout->Metadata->StructName != nullptr
						? Pass.ParameterLayout->Metadata->StructName : ""};
				FRDGBuilder::FCompiledState::FCompiledPassRuntime Runtime{
					.ParameterizedExecute = ScheduledIndex < State->Passes.size()
						? &State->Passes[ScheduledIndex].ParameterizedExecute : nullptr,
					.RecordingExecute = ScheduledIndex < State->Passes.size()
						? &State->Passes[ScheduledIndex].RecordingExecute : nullptr,
					.RecordingPolicy = Pass.RecordingPolicy,
					.BufferUploadBytes = Pass.BufferUploadBytes,
					.ParameterLayout = Pass.ParameterLayout,
					.Parameters = Pass.Parameters,
					.OptionalAliases = Pass.OptionalAliases.View()};
				CompiledPass.bRaster = Pass.Raster.has_value();
				CompiledPass.bRasterBegin = CompiledPass.bRaster;
				CompiledPass.bRasterEnd = CompiledPass.bRaster;
				Runtime.ResourceIndices.reserve(Pass.Uses.size());
				size_t ValueUseCount = 0;
				size_t BufferUseCount = 0;
				size_t TextureUseCount = 0;
				for (const auto& Use : Pass.Uses)
				{
					if (State->Resources[Use.ResourceIndex].ValueTypeIdentity != nullptr)
						++ValueUseCount;
					if (Use.Kind == ERDGResourceKind::Buffer) ++BufferUseCount;
					else if (Use.Kind == ERDGResourceKind::Texture) ++TextureUseCount;
				}
				Runtime.ValueUses.reserve(ValueUseCount);
				CompiledPass.Barriers.Reserve(BufferUseCount, TextureUseCount);
				for (const auto& Use : Pass.Uses)
				{
					if (LastResourcePass[Use.ResourceIndex] != CompiledPassIndex)
					{
						LastResourcePass[Use.ResourceIndex] = CompiledPassIndex;
						Runtime.ResourceIndices.push_back(Use.ResourceIndex);
					}
					if (State->Resources[Use.ResourceIndex].ValueTypeIdentity != nullptr)
						Runtime.ValueUses.emplace_back(Use.ResourceIndex, Use.Use);
					auto& Lifetime = CompiledState->ResourceLifetimes[Use.ResourceIndex];
					Lifetime.FirstPass = std::min(Lifetime.FirstPass, CompiledPassIndex);
					Lifetime.LastPass = CompiledPassIndex;
					Lifetime.bCulled = false;
				}
				CompiledState->Passes.push_back(std::move(CompiledPass));
				CompiledState->RuntimePasses.push_back(std::move(Runtime));
			}

			auto& Execution = CompiledState->ExecutionPlan;
			const uint32 ScheduledCount = static_cast<uint32>(CompiledState->Passes.size());
			std::vector<uint32> DeclarationToPass(PassCount, UINT32_MAX);
			for (uint32 Index = 0; Index < ScheduledCount; ++Index)
				DeclarationToPass[CompiledState->Passes[Index].DeclarationIndex] = Index;
			for (const auto& Edge : CompiledState->Dependencies)
			{
				const uint32 Before = DeclarationToPass[Edge.BeforePass];
				const uint32 After = DeclarationToPass[Edge.AfterPass];
				require(Before != UINT32_MAX && After != UINT32_MAX && Before < After);
				if (!Edge.bRecordingPrerequisite) continue;
				auto& Boundary = CompiledState->RuntimePasses[After].PrerequisiteEnd;
				Boundary = std::max(Boundary, Before + 1);
			}
			const auto PassHandoffs = BuildPassBarriers(Cells, Passes, State->Resources, TrackingUses,
				DeclarationToPass, State->bAsyncComputeEnabled, State->Budget,
				CompiledState->Passes, CompiledState->ResourceLifetimes, CompiledState->FinalBarriers);
			if (!PassHandoffs) return std::unexpected(PassHandoffs.error());

			const auto PassToSubmission = BuildSubmissionBatches(Passes, CompiledState->Passes,
				CompiledState->Dependencies, DeclarationToPass, *PassHandoffs, CompiledState->FinalBarriers,
				State->bAsyncComputeEnabled,
				[&](uint32 Index) { return CompiledState->RuntimePasses[Index].BufferUploadBytes; },
				Execution.Batches);
			MergeRasterPasses(Passes, CompiledState->Passes, PassToSubmission);
			LowerSubmissionHandoffs(*PassHandoffs, CompiledState->Passes, PassToSubmission, Execution);
			BuildSubmissionDependencies(CompiledState->Dependencies, DeclarationToPass, PassToSubmission, Execution);

			CompiledState->AllocationRequests = BuildAllocationRequests(
				State->Resources, CompiledState->ResourceLifetimes);
			if (State->bTransientAliasingEnabled)
				Execution.AliasingHandoffs = PlanTransientAliasing(State->Resources, CompiledState->Passes,
					PassToSubmission, CompiledState->FinalBarriers, Execution, CompiledState->AllocationRequests,
					[&](uint32 Index) -> std::span<const uint32> { return CompiledState->RuntimePasses[Index].ResourceIndices; });

			std::ranges::sort(CompiledState->Dependencies,
				[](const auto& A, const auto& B) {
					return std::tie(A.BeforePass, A.AfterPass, A.Cause)
						< std::tie(B.BeforePass, B.AfterPass, B.Cause);
				});
			CompiledState->Retained = Retained;
			if (bHasExport)
				CompiledState->ExportPass = std::move(Export);
			Diagnostics.reset();
			Compiled = std::move(CompiledState);
			State->bCompiled = true;
		}
		return {};
	}

}
