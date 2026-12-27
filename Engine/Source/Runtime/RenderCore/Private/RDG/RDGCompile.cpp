#include "RDGBuilderInternal.h"
#include "RDGTransitionSchedule.h"
#include "RHICompletion.h"
#include "Containers/InlineAllocator.h"
#include "Misc/Time.h"
#include "Profiling/Profiling.h"

namespace Durin::RDGPrivate
{
	namespace
	{
		struct FDependencyBudget
		{
			size_t Count;
			uint32 Limit;
		};
		// Keep subresource analysis exact; barriers are coalesced where they are
		// generated, so no compiled batch is rewritten after publication.
		auto AccessHasWrite(ERHIAccess Access) -> bool;
		auto IsAccessAllowed(ERDGPassType Type, ERHIAccess Access) -> bool;
		auto DescribeUseError(std::string_view Reason, const FRDGPass& Pass, const FLoweredParameter& Use,
			const FGraphResource* Resource = nullptr, uint32 UseIndex = UINT32_MAX,
			uint32 OtherUseIndex = UINT32_MAX, std::string_view OtherPath = {}) -> std::string;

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
					| ERHIAccess::DepthStencilReadWrite | ERHIAccess::DepthStencilRead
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

		// Earlier belongs to the same resource state, so both fields have the same kind.
		auto RangesOverlap(const FLoweredParameter& A, const FLoweredParameter& B) -> bool
		{
			if (A.Kind == ERDGResourceKind::Buffer)
			{
				const auto X = A.BufferBinding.GetRange();
				const auto Y = B.BufferBinding.GetRange();
				return X.Offset < Y.Offset + Y.Size && Y.Offset < X.Offset + X.Size;
			}
			const auto& X = A.TextureRange;
			const auto& Y = B.TextureRange;
			return EnumHasAnyFlags(X.Aspects, Y.Aspects)
				&& X.FirstMip < Y.FirstMip + Y.NumMips
				&& Y.FirstMip < X.FirstMip + X.NumMips
				&& X.FirstArrayLayer < Y.FirstArrayLayer + Y.NumArrayLayers
				&& Y.FirstArrayLayer < X.FirstArrayLayer + X.NumArrayLayers;
		}

		auto DescribeUseError(std::string_view Reason, const FRDGPass& Pass, const FLoweredParameter& Use,
			const FGraphResource* Resource, uint32 UseIndex,
			uint32 OtherUseIndex, std::string_view OtherPath) -> std::string
		{
			const auto Range = Use.BufferBinding.IsResolved() ? Use.BufferBinding.GetRange() : FRDGBufferInterval{};
			return std::format("{}: pass={} resource={} field={} use={} other-field={} other-use={} offset={} size={}",
				Reason, Pass.Name, Resource ? Resource->Name : "", GetFieldPath(Pass, Use.Address), UseIndex, OtherPath,
				OtherUseIndex, Range.Offset, Range.Size);
		}

		auto AddProducer(FRDGPass& Consumer, uint32 Before, uint32 ResourceIndex,
			FDependencyBudget& Budget) -> FRDGCompileResult
		{
			auto& Producers = Consumer.Producers;
			if (std::ranges::contains(Producers, Before, &FRDGPass::FProducer::PassIndex)) return {};
			if (Budget.Count >= Budget.Limit)
				return std::unexpected(SafetyLimit("dependencies", Budget.Count + 1, Budget.Limit));
			Producers.push_back({Before, ResourceIndex});
			++Budget.Count;
			return {};
		}

		auto AddAccessDependencies(FDependencyBudget& Budget, FGraphResource& Resource,
			size_t SubresourceIndex, const FSubresourceState& Use,
			FRDGPass& Pass, uint32 PassIndex, ERDGQueueAssignment Pipeline) -> FRDGCompileResult
		{
			auto& History = Resource.GetTrackingState(SubresourceIndex).Dependency;
			if (Use.Use != ERDGUse::Write && !Use.bDiscard && !History.bProduced)
				return std::unexpected(DescribeUseError("resource producer missing", Pass,
					FLoweredParameter{.Address = Use.Address}, &Resource));

			const bool bRead = Use.Use == ERDGUse::Read;
			const uint32 Producer = History.GetValueProducer();
			if (Producer != UINT32_MAX)
			{
				if (auto Result = AddProducer(Pass, Producer, Use.ResourceIndex, Budget); !Result)
					return Result;
			}

			const size_t PipelineIndex = static_cast<size_t>(Pipeline);
			auto& Current = History.LastProducers[PipelineIndex];
			if (bRead)
			{
				Current.PassIfReadAccess = PassIndex;
				return {};
			}

			// Same-pipeline readers precede this write in submission order.
			auto& Other = History.LastProducers[1 - PipelineIndex];
			if (Other.PassIfReadAccess != UINT32_MAX)
			{
				if (auto Result = AddProducer(Pass, Other.PassIfReadAccess, Use.ResourceIndex, Budget); !Result) return Result;
			}
			Current = FRDGProducerState{.Pass = PassIndex};
			Other.PassIfReadAccess = UINT32_MAX;
			History.LastWritePipeline = Pipeline;
			History.bProduced = Use.bStore;
			return {};
		}

		auto BuildHazardDependencies(FGraphPassView Passes,
			std::span<FGraphResource> Resources, FDependencyBudget& Budget, bool bAsyncEnabled)
			-> FRDGCompileResult
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("RDG.BuildHazardDependencies");
			for (uint32 PassIndex = 0; PassIndex < Passes.size(); ++PassIndex)
			{
				auto& Pass = Passes[PassIndex];
				const auto Pipeline = bAsyncEnabled && Pass.bAsyncComputeEligible
					? ERDGQueueAssignment::AsyncCompute : ERDGQueueAssignment::Graphics;
				FRDGCompileResult Result;
				VisitPass(Pass, [&](const FSubresourceState& Use, size_t SubresourceIndex,
					bool, const auto&) {
					Result = AddAccessDependencies(Budget, Resources[Use.ResourceIndex], SubresourceIndex,
						Use, Pass, PassIndex, Pipeline);
					return Result.has_value();
				});
				if (!Result) return Result;
			}
			return {};
		}

		auto FindRetainedPasses(FGraphPassView Passes, bool bEnableCulling)
			-> std::vector<bool>
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("RDG.FindRetainedPasses");
			std::vector<bool> Retained(Passes.size(), !bEnableCulling);
			if (!bEnableCulling) return Retained;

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
				for (const auto& Producer : Passes[After].Producers)
					if (!Retained[Producer.PassIndex])
					{
						Retained[Producer.PassIndex] = true;
						Pending.push_back(Producer.PassIndex);
					}
			}
			return Retained;
		}

		}

	auto IsWriteUse(ERDGUse Use) -> bool
	{
		return Use != ERDGUse::Read;
	}

	auto NeedsRangeBarrier(const FBarrierState& History, ERHIAccess Access, bool bDiscard) -> bool
	{
		// Equal writable access still requires a memory dependency.
		return History.Access != Access || AccessHasWrite(History.Access) || bDiscard;
	}

	auto IsExportAccessAllowed(ERDGResourceKind Kind, ERHIAccess Access) -> bool
	{
		constexpr ERHIAccess Allowed = ERHIAccess::VertexBufferRead
			| ERHIAccess::IndexBufferRead | ERHIAccess::GraphicsUniformRead
			| ERHIAccess::ComputeUniformRead | ERHIAccess::GraphicsShaderRead
			| ERHIAccess::ComputeShaderRead | ERHIAccess::TransferRead
			| ERHIAccess::HostRead | ERHIAccess::ColorAttachmentReadWrite
			| ERHIAccess::DepthStencilReadWrite | ERHIAccess::DepthStencilRead | ERHIAccess::GraphicsShaderReadWrite
			| ERHIAccess::ComputeShaderReadWrite | ERHIAccess::TransferWrite
			| ERHIAccess::HostWrite | ERHIAccess::Present
			| ERHIAccess::IndirectArgumentRead;
		const ERHIAccess TextureOnly = ERHIAccess::Present
			| ERHIAccess::ColorAttachmentReadWrite | ERHIAccess::DepthStencilReadWrite | ERHIAccess::DepthStencilRead;
		const ERHIAccess BufferOnly = ERHIAccess::VertexBufferRead
			| ERHIAccess::IndexBufferRead | ERHIAccess::GraphicsUniformRead
			| ERHIAccess::ComputeUniformRead
			| ERHIAccess::IndirectArgumentRead;
		return Access != ERHIAccess::None && EnumHasAllFlags(Allowed, Access)
			&& !EnumHasAnyFlags(Access,
				Kind == ERDGResourceKind::Texture ? BufferOnly : TextureOnly);
	}

	auto CanMergeAttachmentsBefore(const FRDGPass& Before, const FRDGPass& Next) -> bool
	{
		const auto Continues = [](const FLoweredParameter& Prior, const FLoweredParameter& Later) {
			return Prior.ColorSlot == Later.ColorSlot && Prior.ResourceIndex == Later.ResourceIndex
				&& Prior.TextureRange == Later.TextureRange && Prior.Access == Later.Access
				&& Prior.bStore && Later.bStore && Later.LoadAction == ERHIRenderTargetLoadAction::Load;
		};
		return std::ranges::equal(GetRasterAttachments(Before), GetRasterAttachments(Next),
			[&](const FAttachmentAccess& Prior, const FAttachmentAccess& Later) {
				if (!Continues(Prior.Primary, Later.Primary)) return false;
				if (!Prior.Secondary.Member && !Later.Secondary.Member) return true;
				// Resolve materializes at encoder end. Never move it past the pass that declares it.
				return Prior.Secondary.Member && Later.Secondary.Member
					&& Prior.Secondary.TextureRange.Aspects == ERHITextureAspect::Stencil
					&& Continues(Prior.Secondary, Later.Secondary);
			});
	}

	auto SafetyLimit(std::string_view Dimension, size_t Actual, size_t Limit)
		-> std::string
	{
		return std::format("structural limit: {} actual={} limit={}", Dimension, Actual, Limit);
	}

	namespace
	{
		void MergeAccess(FMergeState*& Active, FMergeState& State, const FSubresourceState& Use,
			bool bAsync, bool bBoundary, uint32 Pass, bool bAllowSharing, FRDGAllocator& Arena)
		{
			constexpr auto ShaderReads = ERHIAccess::GraphicsShaderRead | ERHIAccess::ComputeShaderRead;
			constexpr auto BufferReads = ShaderReads | ERHIAccess::GraphicsUniformRead | ERHIAccess::ComputeUniformRead
				| ERHIAccess::VertexBufferRead | ERHIAccess::IndexBufferRead | ERHIAccess::IndirectArgumentRead;
			const auto Mask = Use.Kind == ERDGResourceKind::Texture ? ShaderReads : BufferReads;
			auto* Interval = Active ? Active->Interval : nullptr;
			if (bBoundary || Use.Use != ERDGUse::Read || Use.bDiscard
				|| Use.bPassManagedTransition || !EnumHasAllFlags(Mask, Use.Access))
			{
				// An All-to-single transition must preserve texture contents.
				if (Interval && Use.bDiscard) Interval->bRejected = true;
				State.Local = nullptr;
				Active = nullptr;
				return;
			}

			const auto Union = (Interval ? Interval->Access : Active ? Active->Access : ERHIAccess::None) | Use.Access;
			const bool bCross = Active && Active->bAsync != bAsync;
			const bool bShare = bAllowSharing && Active && !Active->bFollowsShared && (Interval || bCross)
				&& IsRHISharedReadAccess(Union);
			if (bShare)
			{
				if (!Interval)
				{
					Interval = Active->Interval = Arena.AllocArray<FSharedReadInterval>(1);
					Interval->First[!bAsync] = Active->First;
					Interval->Last[!bAsync] = Active->Last;
					Interval->First[bAsync] = Pass;
				}
				Interval->Last[bAsync] = Pass;
				Interval->Access = Union;
			}
			if (!Active || bCross || (Interval && !bShare))
			{
				// Keep a single-owner run between incompatible shared states.
				State.bFollowsShared = Interval && !bShare;
				State.Interval = bShare ? Interval : nullptr;
				State.bAsync = bAsync;
				State.First = Pass;
				State.Access = ERHIAccess::None;
				Active = &State;
			}
			Active->Last = Pass;
			Active->Access |= Use.Access;
			State.Local = Active;
		}
	}

	void FGraphResource::InitTrackingStates(FRDGAllocator& Arena, uint32 Count)
	{
		if (GraphTexture && Count > 1)
		{
			auto& Storage = GraphTexture->TrackingStates;
			if (Storage.Count == 1)
			{
				Storage.Multiple = Arena.AllocArray<FSubresourceTrackingState>(Count);
				Storage.Count = Count;
			}
		}
		const auto States = GetTrackingStates();
		check(States.size() == Count);
		const bool bProduced = HasInitialContents();
		for (auto& State : States)
		{
			std::construct_at(&State.Dependency, FDependencyState{.bProduced = bProduced});
			State.ActiveMerge = nullptr;
		}
	}

	auto InitResourceStates(std::span<FGraphResource> Resources, FRDGAllocator& Arena, uint32 MaxSubresources)
		-> FRDGCompileResult
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("RDG.InitResourceStates");
		size_t Total = 0;
		for (const auto& Resource : Resources)
		{
			Total += Resource.GetDeclaredSubresourceCount();
			if (Total > MaxSubresources)
				return std::unexpected(SafetyLimit("subresources", size_t(MaxSubresources) + 1, MaxSubresources));
		}
		for (auto& Resource : Resources)
		{
			const uint32 Count = Resource.GetDeclaredSubresourceCount();
			if (Count) Resource.InitTrackingStates(Arena, Count);
		}
		return {};
	}

}

namespace Durin
{
	using namespace RDGPrivate;

	void FRDGPass::FSubresourceState::Merge(const FLoweredParameter& Declaration)
	{
		// A discard UAV writes without consuming the previous value of its binding.
		Merge(FSubresourceState{Declaration.Address, Declaration.ResourceIndex, Declaration.Access,
			Declaration.ResultAccess, Declaration.Kind,
			Declaration.Kind == ERDGResourceKind::Buffer && Declaration.bDiscard ? ERDGUse::Write : Declaration.Use,
			Declaration.Kind == ERDGResourceKind::Texture && Declaration.bDiscard,
			Declaration.bStore, Declaration.bPassManagedTransition});
	}

	void FRDGPass::FSubresourceState::Merge(const FSubresourceState& Other)
	{
		if (Access == ERHIAccess::None)
		{
			*this = Other;
			return;
		}
		if (Use != Other.Use) Use = ERDGUse::ReadWrite;
		bDiscard = false;
		Access |= Other.Access;
	}

	void FRDGPass::FTextureState::AddAccess(const FLoweredParameter& Use)
	{
		if (ReferenceCount == 1) Range = Use.TextureRange;
		if (!PassSlotBySubresource && Range == Use.TextureRange)
			return State.Merge(Use);

		// Keep first-use order for barrier compaction while indexing by physical subresource.
		auto MergeRange = [&](const FRHITextureSubresourceRange& Selection, const FSubresourceState& Access) {
			bool bFirstInRange = true;
			EnumerateBarrierSubresources(*Texture, Selection, [&](uint32 SubresourceIndex, uint32) {
				check(SubresourceIndex < Texture->GetSubresourceCount());
				auto& PassSlot = PassSlotBySubresource[SubresourceIndex];
				if (PassSlot == UINT32_MAX)
				{
					PassSlot = static_cast<uint32>(PassSubresources.size());
					PassSubresources.push_back({Access, SubresourceIndex, bFirstInRange});
					bFirstInRange = false;
				}
				else
				{
					check(PassSlot < PassSubresources.size() && PassSubresources[PassSlot].SubresourceIndex == SubresourceIndex);
					PassSubresources[PassSlot].State.Merge(Access);
				}
				return true;
			});
		};
		if (!PassSlotBySubresource)
		{
			const auto Count = Texture->GetSubresourceCount();
			PassSlotBySubresource = PassSubresources.get_allocator().allocate_object<uint32>(Count);
			std::uninitialized_fill_n(PassSlotBySubresource, Count, UINT32_MAX);
			const auto RangeSize = [](const FRHITextureSubresourceRange& R) {
				return uint32(R.NumMips) * R.NumArrayLayers * std::popcount(static_cast<uint32>(R.Aspects));
			};
			PassSubresources.reserve(std::min(Count, RangeSize(Range) + RangeSize(Use.TextureRange)));
			MergeRange(Range, State);
		}
		FSubresourceState Access;
		Access.Merge(Use);
		MergeRange(Use.TextureRange, Access);
	}

	auto FRDGPass::AddAccess(uint32 PassIndex, const FLoweredParameter& Use,
		FGraphResource& Resource) -> uint32
	{
		++AccessCount;
		const auto AddState = [&](auto& States, auto* Handle, auto& Views, const auto* View, auto... Args) {
			if (Handle->LastDeclaredPass != PassIndex)
			{
				Handle->LastDeclaredPass = PassIndex;
				Handle->PassStateIndex = static_cast<uint32>(States.size());
				States.emplace_back(Handle, Args...);
			}
			const uint32 Index = Handle->PassStateIndex;
			check(Index < States.size());
			auto& State = States[Index];
			++State.ReferenceCount;
			if (!View) State.bDirectAccess = true;
			else if (View->LastPass != PassIndex)
			{
				View->LastPass = PassIndex;
				Views.push_back(View);
			}
			return Index;
		};
		if (Use.Kind == ERDGResourceKind::Texture)
		{
			const uint32 Index = AddState(TextureStates, Resource.GraphTexture.get(), TextureViews, Use.TextureView, TextureStates.get_allocator());
			TextureStates[Index].AddAccess(Use);
			return Index;
		}
		check(Use.Kind == ERDGResourceKind::Buffer);
		const uint32 Index = AddState(BufferStates, Resource.GraphBuffer.get(), BufferViews, Use.BufferView);
		BufferStates[Index].State.Merge(Use);
		return Index;
	}

	auto FRDGBuilder::FState::SetupPassResources(uint32 PassIndex, FRDGPass& Pass) -> void
	{
#if DO_CHECK
		const auto CheckPair = [&Pass](const FLoweredParameter& Use, const FLoweredParameter& Earlier,
			const FGraphResource& Resource, uint32 UseIndex, uint32 Order) {
			if (RangesOverlap(Use, Earlier))
			{
				// Parameter fields retain their exact capabilities. Tracking combines
				// compatible reads by resource, as UE does when collecting pass access.
				if (Use.Use == ERDGUse::Read && Earlier.Use == ERDGUse::Read
					&& !Use.bPassManagedTransition && !Earlier.bPassManagedTransition)
				{
					ERHITextureLayout Layout;
					if (Use.Kind == ERDGResourceKind::Buffer
						|| (Use.Kind == ERDGResourceKind::Texture
							&& GetTextureLayoutForAccess(Use.Access | Earlier.Access, Layout))) return;
				}
				checkf(false, "{}", DescribeUseError("uses overlap", Pass, Use, &Resource, UseIndex, Order, GetFieldPath(Pass, Earlier.Address)));
			}
		};
		struct FValidationState
		{
			struct FDeclaration { FLoweredParameter Use; uint32 Order; };
			TInlineArray<FDeclaration, 2> Declarations;
			ERHIAccess ReadAccess = ERHIAccess::None;
			bool bCompatibleReads = true;
		};
		// PassStateIndex is local to the resource category.
		TInlineArray<FValidationState, 8> TextureChecks, BufferChecks;
#endif
		const auto& Parameters = Pass.GetParameters();
		const auto& Layout = Parameters.GetLayout();
		Pass.TextureStates.reserve(Layout.Textures.size() + (Parameters.GetRenderTargets() ? MaxSimultaneousRenderTargets + 1 : 0));
		Pass.BufferStates.reserve(Layout.Buffers.size());
		Pass.UniformBuffers.reserve(Layout.UniformBuffers.size());
		std::array<uint32, static_cast<size_t>(ERHIUniformBufferStaticSlot::Count)> CandidateCounts{};
		const auto CollectUniforms = [&](auto&& Self, const FRDGParameterStruct& Block) -> void {
			Block.Enumerate(Block.GetLayout().UniformBuffers, [&](const auto& Member, const void* Address) {
				const auto* Data = Member.ReadUniform(Address);
				if (!Data) return;
				const auto It = UniformBuffers.find(Data);
				requiref(It != UniformBuffers.end() && It->second.Parameters.GetMetadata() == Member.NestedParameters,
					"Foreign RDG uniform buffer");
				auto* Uniform = &It->second;
				if (std::ranges::contains(Pass.UniformBuffers, Uniform)) return;
				Pass.UniformBuffers.push_back(Uniform);
				const auto Slot = Member.NestedParameters->StaticSlot;
				if (Slot != ERHIUniformBufferStaticSlot::Count)
				{
					const auto Index = static_cast<size_t>(Slot);
					Pass.StaticUniformBuffers[Index] = ++CandidateCounts[Index] == 1 ? Uniform : nullptr;
				}
				Self(Self, Uniform->Parameters);
			});
		};
		CollectUniforms(CollectUniforms, Parameters);
		if (Pass.Raster && Pass.Raster->bManualRenderPass)
		{
			require(Pass.Mode == FRDGPass::EMode::Immediate);
			Pass.Raster->bAllowMerge = false;
		}

		bool bPendingRanges = false;
		const auto ValidateRange = [&Pass](const FLoweredParameter& Use, const FGraphResource& Resource, uint32 Index) {
			requiref(Use.BufferBinding.GetRange().Fits(Resource.GraphBuffer->GetDesc().Size),
				"{}", DescribeUseError("buffer range invalid", Pass, Use, &Resource, Index));
		};

		const auto Register = [&](const FLoweredParameter& Use, bool bSecondary = false) {
			requiref(!Pass.Raster || !Use.bPassManagedTransition, "raster binding unsupported: {}", Pass.Name);
			const uint32 UseIndex = Pass.AccessCount;
			requiref(Use.ResourceOwner == Owner && Use.ResourceIndex < Resources.size() && Resources[Use.ResourceIndex].Kind == Use.Kind,
				"{}", DescribeUseError("resource handle invalid", Pass, Use, nullptr, UseIndex));
			auto& Resource = Resources[Use.ResourceIndex];
			if (!Use.bGraphAttachment && IsWriteUse(Use.Use))
				Pass.bRenderPassOnlyWrites = false;
			if (Resource.bExternal && IsWriteUse(Use.Use)) Pass.bRoot = true;
			const auto Require = [&](bool bValid, const char* Reason) {
				requiref(bValid, "{}", DescribeUseError(Reason, Pass, Use, &Resource, UseIndex));
			};
			if (Use.bGraphAttachment)
			{
				const auto Aspects = Use.TextureRange.Aspects;
				Require(Use.TextureRange.NumMips == 1 && Use.TextureRange.NumArrayLayers == 1
					&& (Use.Access != ERHIAccess::ColorAttachmentReadWrite || Aspects == ERHITextureAspect::Color)
					&& (!EnumHasAnyFlags(Use.Access, ERHIAccess::DepthStencilReadWrite | ERHIAccess::DepthStencilRead)
							|| Aspects == (bSecondary ? ERHITextureAspect::Stencil : ERHITextureAspect::Depth)),
					"texture range invalid");
			}
			Require(Use.Access != ERHIAccess::None
					&& !EnumHasAnyFlags(Use.Access, ERHIAccess::Discard | ERHIAccess::Tracked), "required access invalid");
#if DO_CHECK
			const auto Check = [&](bool bValid, const char* Reason) {
				checkf(bValid, "{}", DescribeUseError(Reason, Pass, Use, &Resource, UseIndex));
			};
			const bool bInstanceAccess = Use.Member->Kind == ERDGParameterMemberKind::TextureAccess
				|| Use.Member->Kind == ERDGParameterMemberKind::BufferAccess;
			if (bInstanceAccess)
			{
				Check(IsExportAccessAllowed(Use.Kind, Use.Access), "required access invalid");
				Check(!AccessHasWrite(Use.Access) || std::has_single_bit(static_cast<uint32>(Use.Access)),
					"required access invalid");
				if (Use.Kind == ERDGResourceKind::Texture)
				{
					ERHITextureLayout Layout;
					Check(GetTextureLayoutForAccess(Use.Access, Layout)
						&& (!EnumHasAnyFlags(Use.Access, ERHIAccess::DepthStencilReadWrite | ERHIAccess::DepthStencilRead)
							|| !EnumHasAnyFlags(Use.TextureRange.Aspects, ERHITextureAspect::Color))
						&& (Use.Access != ERHIAccess::ColorAttachmentReadWrite
							|| Use.TextureRange.Aspects == ERHITextureAspect::Color), "required access invalid");
				}
			}
			Check(IsAccessAllowed(Pass.Type, Use.Access), "pass access incompatible");
			Check((Use.Use != ERDGUse::Read || !AccessHasWrite(Use.Access))
				&& (Use.Use != ERDGUse::Write || AccessHasWrite(Use.Access)), "use access mismatch");
			Check(!Use.bDiscard || Use.Use != ERDGUse::Read, "read discard invalid");
			if (bInstanceAccess)
				Check(Use.Use == ERDGUse::Read || Use.Use == ERDGUse::Write
					|| (Use.Use == ERDGUse::ReadWrite && AccessHasWrite(Use.Access)), "use access mismatch");
			if (Use.Member->bShaderBinding)
			{
				const bool bUav = Use.Member->ShaderBindingType == ERHIBindingType::StorageImage
					|| IsBufferUAVBinding(Use.Member->ShaderBindingType);
				const ERHIAccess ShaderRead = ERHIAccess::GraphicsShaderRead | ERHIAccess::ComputeShaderRead;
				const ERHIAccess ShaderWrite = ERHIAccess::GraphicsShaderReadWrite | ERHIAccess::ComputeShaderReadWrite;
				Check(bUav ? Use.Use != ERDGUse::Read && EnumHasAnyFlags(Use.Access, ShaderWrite)
					: Use.Use != ERDGUse::Write && EnumHasAnyFlags(Use.Access, ShaderRead | ShaderWrite), "use access mismatch");
			}
#endif
			if (Use.bPassManagedTransition)
				Require(Use.ResultAccess != ERHIAccess::None
					&& !EnumHasAnyFlags(Use.ResultAccess, ERHIAccess::Discard | ERHIAccess::Tracked), "managed result access invalid");
			if (Use.Kind == ERDGResourceKind::Buffer)
			{
				if (Use.BufferView) Require(IsTexelBufferBinding(Use.Member->ShaderBindingType)
					== (Use.BufferView->Format != EPixelFormat::Unknown), "buffer view format does not match shader binding");
				if (Use.BufferBinding.IsResolved()) ValidateRange(Use, Resource, UseIndex);
				else bPendingRanges = true;
			}
			if (Use.Kind == ERDGResourceKind::Texture)
			{
				const auto& Range = Use.TextureRange;
				const auto& Desc = Resource.GraphTexture->Desc;
				Require(Range.Aspects != ERHITextureAspect::None && EnumHasAllFlags(GetTextureAspects(Desc.Format), Range.Aspects)
					&& Range.NumMips > 0 && Range.FirstMip < Desc.NumMips && Range.NumMips <= Desc.NumMips - Range.FirstMip
					&& Range.NumArrayLayers > 0 && Range.FirstArrayLayer < Desc.ArraySize
					&& Range.NumArrayLayers <= Desc.ArraySize - Range.FirstArrayLayer, "texture range invalid");
			}
			if (bSecondary && Use.Access == ERHIAccess::ColorAttachmentReadWrite)
			{
				const auto& Source = Parameters.GetRenderTargets()->Output[Use.ColorSlot];
				const auto& From = Source.Texture->Desc;
				const auto& To = Resource.GraphTexture->Desc;
				const auto Extent = [](const FRHITextureDesc& Desc, uint32 Mip) {
					const auto Shift = std::min(Mip, 31u);
					return FIntPoint(std::max(1, Desc.Extent.x >> Shift), std::max(1, Desc.Extent.y >> Shift));
				};
				FRHIRenderTargetLayout Layout;
				Layout.NumColorRenderTargets = 1;
				auto& Slot = Layout.ColorAttachments[0];
				Slot.RenderTarget.Format = From.Format;
				Slot.RenderTarget.NumSamples = From.NumSamples;
				Slot.bHasResolveTarget = true;
				Slot.ResolveTarget.Format = To.Format;
				Slot.ResolveTarget.NumSamples = To.NumSamples;
				Require(Layout.IsValid()
					&& EnumHasAnyFlags(From.Flags, ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ResolveTargetable)
					&& EnumHasAnyFlags(To.Flags, ETextureCreateFlags::ResolveTargetable | ETextureCreateFlags::RenderTargetable)
					&& Extent(From, Source.Range.FirstMip) == Extent(To, Use.TextureRange.FirstMip),
					"invalid color resolve target");
			}
			[[maybe_unused]] const uint32 StateIndex = Pass.AddAccess(PassIndex, Use, Resource);
#if DO_CHECK
			auto& ValidationStates = Use.Kind == ERDGResourceKind::Texture ? TextureChecks
				: BufferChecks;
			if (StateIndex == ValidationStates.View().size()) ValidationStates.Push({});
			auto& State = ValidationStates.View()[StateIndex];
			const bool bRead = Use.Use == ERDGUse::Read && !Use.bPassManagedTransition;
			ERHITextureLayout ReadLayout;
			const bool bCompatibleReads = State.bCompatibleReads && bRead
				&& (Use.Kind == ERDGResourceKind::Buffer || (Use.Kind == ERDGResourceKind::Texture
					&& GetTextureLayoutForAccess(State.ReadAccess | Use.Access, ReadLayout)));
			// Compatible alias reads require no pairwise range comparisons. Writes,
			// managed transitions and disjoint incompatible texture layouts retain exact checks.
			if (!bCompatibleReads)
			{
				for (const auto& Other : State.Declarations.View())
				{
					const auto& Earlier = Other.Use;
					if (Use.Kind == ERDGResourceKind::Buffer
						&& (!Use.BufferBinding.IsResolved() || !Earlier.BufferBinding.IsResolved())) continue;
					CheckPair(Use, Earlier, Resource, UseIndex, Other.Order);
				}
			}
			State.Declarations.Push({Use, UseIndex});
			State.bCompatibleReads = bCompatibleReads;
			State.ReadAccess |= Use.Access;
#endif
		};
		EnumerateResources(Pass, ERDGResourceKind::Texture, Register);
		uint32 AttachmentCount = 0;
		for (const auto& [Primary, Secondary] : GetRasterAttachments(Pass))
		{
			requiref(!Pass.Raster || Primary.ColorSlot == UINT32_MAX || Primary.ColorSlot == AttachmentCount,
				"Raster pass '{}' requires contiguous color slots starting at zero.", Pass.Name);
			++AttachmentCount;
			Register(Primary);
			if (Secondary.Member) Register(Secondary, true);
		}
		requiref(!Pass.Raster || AttachmentCount, "raster binding unsupported: {}", Pass.Name);
		EnumerateResources(Pass, ERDGResourceKind::Buffer, Register);

		if (bPendingRanges)
			BufferFinalizers.emplace_back([=, this, &Pass] {
#if DO_CHECK
				TInlineArray<FLoweredParameter, 8> Earlier;
#endif
				uint32 Index = 0;
				EnumerateResources(Pass, ERDGResourceKind::Buffer, [&](const FLoweredParameter& Use) {
					const auto& Resource = Resources[Use.ResourceIndex];
					ValidateRange(Use, Resource, Index);
#if DO_CHECK
					uint32 Order = 0;
					for (const auto& Other : Earlier.View())
					{
						if (Other.ResourceIndex == Use.ResourceIndex)
							CheckPair(Use, Other, Resource, Index, Order);
						++Order;
					}
					Earlier.Push(Use);
#endif
					++Index;
				});
			});
	}

	namespace
	{
		struct FPassTransition
		{
			FRDGTransition Event;
			std::array<uint32, 2> Producers;
			// Only forks have two first readers. The local End moves to the source tail.
			uint32 RemoteReader;
			bool bTexture;

			auto SourceIndex() const -> size_t
			{
				check(IsSingleRHIPipeline(Event.SrcPipelines));
				return Event.SrcPipelines == ERHIPipeline::AsyncCompute ? 1 : 0;
			}
		};

		auto CollectPassTransitions(FGraphPassView Passes,
			std::span<FGraphResource> Resources,
			bool bAsyncEnabled, const FRDGBudget& Budget,
			std::span<const FRDGCompiledPass> ScheduledPasses, std::span<const FRDGResourceLifetime> Lifetimes)
			-> std::expected<std::vector<FPassTransition>, std::string>
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("RDG.CollectPassTransitions");
			std::vector<FPassTransition> Transitions;
			size_t BufferTransitionCount = 0;
			size_t TextureTransitionCount = 0;
			std::optional<std::string> TransitionError;
			// Transitions are coalesced per submitted use before publication: one use
			// of a mip/layer range must not create one barrier per subresource, and its
			// handoff retains the last users of that exact range for raster merging.
			std::vector<FPassTransition> Pending;

			// Two ordered runs describe one use: identical consecutive layers, then
			// identical whole-mip ranges. Tracked imports share one published access.
			const auto Coalesce = [&](bool bLayers) {
				const auto Mergeable = [bLayers](const FRDGTransition& A,
					const FRDGTransition& B) {
					if (A.ResourceId != B.ResourceId
						|| A.Before != B.Before
						|| A.After != B.After
						|| A.bDiscardTextureContents != B.bDiscardTextureContents
						// Different origin or destination queues need distinct ownership
						// transfers even when the access pair matches.
						|| A.SrcPipelines != B.SrcPipelines
						|| A.DstPipelines != B.DstPipelines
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
							&& Previous.RemoteReader == Entry.RemoteReader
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
				{
					auto& Count = Entry.bTexture ? TextureTransitionCount : BufferTransitionCount;
					++Count;
					const auto Limit = Entry.bTexture ? Budget.MaxTextureTransitions : Budget.MaxBufferTransitions;
					if (Count > Limit)
					{
						TransitionError = SafetyLimit(Entry.bTexture ? "texture-transitions" : "buffer-transitions", Count, Limit);
						return false;
					}
					Transitions.push_back(Entry);
				}
				Pending.clear();
				return true;
			};

			const bool bTraversed = TraverseExecutionStates(Resources,
				Passes, ScheduledPasses, Lifetimes, bAsyncEnabled,
				[&](const FRDGTransition& Event, const std::array<uint32, 2>& LastUsers, const FSharedReadInterval* Interval) -> bool
				{
					auto& Entry = Pending.emplace_back(Event, LastUsers, UINT32_MAX,
						Resources[Event.ResourceId].Kind == ERDGResourceKind::Texture);
					if (Interval) Entry.RemoteReader = Interval->First[1 - Entry.SourceIndex()];
					return true;
				}, [&](uint32) { return FlushPending(); });
			if (!bTraversed || !FlushPending())
				return std::unexpected(TransitionError.value_or(
					SafetyLimit("texture-transitions", TextureTransitionCount,
						Budget.MaxTextureTransitions)));
			return Transitions;
		}

		auto BuildSubmissionBatches(FGraphPassView Passes, std::span<const FRDGCompiledPass> ScheduledPasses,
			std::span<const uint32> DeclarationToPass,
			std::span<const FPassTransition> Transitions,
			bool bAsyncEnabled, std::span<std::optional<ERDGQueueAssignment>> ScheduledQueues,
			FRDGExecutionPlan& Execution) -> std::vector<FRDGSubmissionId>
		{
			auto& Batches = Execution.Batches;
			const auto ScheduledCount = static_cast<uint32>(ScheduledPasses.size());
			const auto QueueForPass = [&](uint32 Index) {
				if (Index == ScheduledCount) return ERDGQueueAssignment::Graphics;
				const auto Declaration = ScheduledPasses[Index].DeclarationIndex;
				return bAsyncEnabled && Passes[Declaration].bAsyncComputeEligible
					? ERDGQueueAssignment::AsyncCompute : ERDGQueueAssignment::Graphics;
			};
			// Keep cross-queue fork/join points at submission boundaries: moving a
			// wait earlier or a signal later would serialize independent work.
			struct FBoundary
			{
				bool bAcquire = false;
				bool bRelease = false;
				uint32 RequiredPrefix = 0; // One past the last required pass on the other queue.
			};
			std::vector<FBoundary> Boundaries(ScheduledCount + 1);
			const auto PreserveQueueBoundary = [&](uint32 Before, uint32 After) {
				if (QueueForPass(Before) == QueueForPass(After)) return;
				Boundaries[Before].bRelease = true;
				auto& Incoming = Boundaries[After];
				Incoming.bAcquire = true;
				Incoming.RequiredPrefix = std::max(Incoming.RequiredPrefix, Before + 1);
			};
			for (const auto& Transition : Transitions)
			{
				const auto& Event = Transition.Event;
				const uint32 Consumer = Event.bFinal ? ScheduledCount : Event.PassIndex;
				if (Event.DstPipelines == ERHIPipeline::All)
				{
					const auto Source = Transition.SourceIndex();
					const auto Remote = Transition.RemoteReader;
					require(Remote < ScheduledCount);
					Boundaries[Remote].bAcquire = true;
					if (Transition.Producers[Source] != UINT32_MAX)
						PreserveQueueBoundary(Transition.Producers[Source], Remote);
					continue;
				}
				if (Event.SrcPipelines == ERHIPipeline::All)
				{
					// The local release also needs its own tail before the joining use.
					for (uint32 Producer : Transition.Producers)
					{
						require(Producer < Consumer);
						Boundaries[Producer].bRelease = true;
					}
				}
				if (!Event.bFinal && Event.SrcPipelines != RDGLogicalPipeline(QueueForPass(Consumer)))
					Boundaries[Consumer].bAcquire = true;
				for (const uint32 Producer : Transition.Producers)
					if (Producer != UINT32_MAX) PreserveQueueBoundary(Producer, Consumer);
			}

			Batches.reserve(ScheduledCount + (ScheduledCount != 0));
			std::vector<FRDGSubmissionId> PassToSubmission(ScheduledCount + 1, FRDGSubmissionId{UINT32_MAX});
			uint64 UploadBatchBytes = 0;
			for (uint32 Index = 0; Index < ScheduledCount; ++Index)
			{
				const uint32 Declaration = ScheduledPasses[Index].DeclarationIndex;
				const auto& Pass = Passes[Declaration];
				// Queue FIFO carries the latest producer's signal to every subsequent consumer.
				const uint32 Producer = Pass.CrossPipelineProducer;
				const bool bWait = Producer != UINT32_MAX && Passes[Producer].CrossPipelineConsumers.front() == Declaration;
				if (!Pass.CrossPipelineConsumers.empty()
					&& Passes[Pass.CrossPipelineConsumers.front()].CrossPipelineProducer == Declaration)
					Boundaries[Index].bRelease = true;
				const auto Queue = QueueForPass(Index);
				ScheduledQueues[Declaration] = Queue;
				const uint64 UploadBytes = Pass.BufferUpload ? Pass.BufferUpload->GetRange().Size : 0;
				const bool bCanJoin = Index != 0 && !Batches.back().bDispatchAfter && !Boundaries[Index - 1].bRelease && !bWait;
				// Consecutive uploads can share an acquire already required at the
				// first upload. Never pull a later wait in front of unrelated copies.
				const bool bJoinUploads = bCanJoin && UploadBytes != 0 && UploadBatchBytes != 0
					&& Batches.back().Queue == Queue
					&& Boundaries[Index].RequiredPrefix <= Boundaries[Batches.back().FirstPass].RequiredPrefix
					&& Batches.back().NumPasses < MaxUploadBatchCount
					&& UploadBatchBytes <= MaxUploadBatchBytes
					&& UploadBytes <= MaxUploadBatchBytes - UploadBatchBytes;
				const bool bJoinPasses = bCanJoin && !Boundaries[Index].bAcquire && UploadBytes == 0 && UploadBatchBytes == 0
					// Preserve prompt dispatch of the first ordinary pass to the RHI thread.
					&& (Batches.size() > 1
						|| (ScheduledPasses[Index - 1].bRaster && ScheduledPasses[Index].bRaster))
					&& Batches.back().Queue == Queue
					&& Batches.back().NumPasses < MaxPassesPerSubmission;
				if (bJoinUploads || bJoinPasses)
				{
					++Batches.back().NumPasses;
					UploadBatchBytes += UploadBytes;
				}
				else
				{
					Batches.push_back({.Id = {static_cast<uint32>(Batches.size())},
						.Queue = Queue, .FirstPass = Index, .NumPasses = 1,
						.Type = UploadBytes ? ERDGSubmissionBatchType::Upload : ERDGSubmissionBatchType::Ordinary});
					UploadBatchBytes = UploadBytes;
				}
				Batches.back().bDispatchAfter = Pass.bDispatchAfter;
				PassToSubmission[Index] = Batches.back().Id;
				if (bWait)
				{
					const uint32 Before = DeclarationToPass[Producer];
					check(Before < Index && QueueForPass(Before) != Queue);
					Execution.Dependencies.push_back({PassToSubmission[Before], Batches.back().Id,
						ERDGSubmissionDependencyCause::CrossPipeline});
				}
			}
			if (ScheduledCount != 0 || !Transitions.empty())
			{
				PassToSubmission[ScheduledCount] = {static_cast<uint32>(Batches.size())};
				Batches.push_back({.Id = PassToSubmission[ScheduledCount],
					.FirstPass = ScheduledCount, .Type = ERDGSubmissionBatchType::Epilogue});
			}
			return PassToSubmission;
		}

		auto BuildRasterIntervals(FGraphPassView Passes, std::span<FRDGCompiledPass> ScheduledPasses,
			std::span<const FRDGSubmissionId> PassToSubmission, std::span<const FPassTransition> Transitions)
			-> std::vector<FRasterPassInterval>
		{
			std::vector<FRasterPassInterval> Intervals(ScheduledPasses.size());
			uint32 GroupBegin = 0;
			const auto FinishGroup = [&](uint32 End) {
				for (uint32 Member = GroupBegin; Member < End; ++Member)
				{
					Intervals[Member] = {GroupBegin, End - 1};
					auto& Pass = ScheduledPasses[Member];
					Pass.bRasterBegin = Pass.bRaster && Member == GroupBegin;
					Pass.bRasterEnd = Pass.bRaster && Member + 1 == End;
				}
				GroupBegin = End;
			};
			const auto CanMerge = [&](uint32 Index, std::span<const FPassTransition> Incoming) {
				const auto& Current = ScheduledPasses[Index];
				const auto& Previous = ScheduledPasses[Index - 1];
				if (!Previous.bRaster || !Current.bRaster || PassToSubmission[Index - 1] != PassToSubmission[Index]) return false;
				const auto& Before = Passes[Previous.DeclarationIndex];
				const auto& After = Passes[Current.DeclarationIndex];
				// An owned recording must contain both native raster boundaries.
				if (Before.RecordsOwnedList() || After.RecordsOwnedList()) return false;
				if (!Before.Raster->bAllowMerge || !After.Raster->bAllowMerge) return false;
				if (!Before.bRenderPassOnlyWrites || !After.bRenderPassOnlyWrites) return false;
				if (!CanMergeAttachmentsBefore(Before, After)) return false;
				for (const auto& Transition : Incoming)
				{
					const auto& Barrier = Transition.Event;
					if (Barrier.SrcPipelines == ERHIPipeline::All || Barrier.DstPipelines == ERHIPipeline::All) return false;
					const bool bUsedInGroup = std::ranges::any_of(Transition.Producers,
						[&](uint32 Producer) { return Producer != UINT32_MAX && Producer >= GroupBegin; });
					if (!Transition.bTexture)
					{
						if (AccessHasWrite(Barrier.After) || bUsedInGroup) return false;
						continue;
					}
					if (Barrier.After == ERHIAccess::GraphicsShaderRead && !Barrier.bDiscardTextureContents)
					{
						// Moving this transition ahead of any earlier user of the same subresources
						// would change the layout observed by that user.
						if (bUsedInGroup)
							return false;
					}
					else if (!std::ranges::any_of(GetRasterAttachments(Before), [&](const FAttachmentAccess& Slot) {
						const auto Matches = [&](const FLoweredParameter& Use) {
							return Use.Member && Use.ResourceIndex == Barrier.ResourceId && Use.TextureRange == Barrier.TextureRange
								&& Barrier.Before == Use.Access && Barrier.After == Use.Access
								&& !Barrier.bDiscardTextureContents;
						};
						return Matches(Slot.Primary) || Matches(Slot.Secondary);
					})) return false;
				}
				return true;
			};
			for (uint32 Index = 0; Index < ScheduledPasses.size(); ++Index)
			{
				size_t Count = 0;
				while (Count < Transitions.size() && Transitions[Count].Event.PassIndex == Index) ++Count;
				if (Index && !CanMerge(Index, Transitions.first(Count))) FinishGroup(Index);
				Transitions = Transitions.subspan(Count);
			}
			FinishGroup(static_cast<uint32>(ScheduledPasses.size()));
			return Intervals;
		}

		struct FResourceBatchKey
		{
			FRDGTransitionEndpoints Begins;
			FRDGTransitionEndpoints Ends;
			bool bAllowLocalSplit = false;
			auto operator<=>(const FResourceBatchKey&) const = default;
		};

		auto GetResourceBatchKey(const FPassTransition& Transition, const FRDGResourceHandoff& Range,
			std::span<const FRDGSubmissionId> PassToSubmission, const FRDGExecutionPlan& Plan)
			-> std::optional<FResourceBatchKey>
		{
			const auto& Event = Transition.Event;
			const auto Destination = size_t(Plan.Batches[Range.Consumer.Index].Queue);
			FResourceBatchKey Key;
			if (Event.SrcPipelines == ERHIPipeline::All)
			{
				for (size_t Queue = 0; Queue < 2; ++Queue)
					Key.Begins.Locations[Queue] = PassToSubmission[Transition.Producers[Queue]];
				Key.Ends.Locations[Destination] = Range.Consumer;
				return Key;
			}

			const auto Source = Transition.SourceIndex();
			const auto Last = Transition.Producers[Source];
			const auto Owner = Last == UINT32_MAX ? FRDGSubmissionId{UINT32_MAX} : PassToSubmission[Last];
			Key.Begins.Locations[Source] = Owner;
			if (Event.DstPipelines == ERHIPipeline::All)
			{
				Key.Ends.Locations[Source] = Owner;
				Key.Ends.Locations[1 - Source] = PassToSubmission[Transition.RemoteReader];
			}
			else
			{
				Key.bAllowLocalSplit = Last != UINT32_MAX && Owner != Range.Consumer && Range.ProducerCount == 1;
				if (Source == Destination && !Key.bAllowLocalSplit) return std::nullopt;
				Key.Ends.Locations[Destination] = Range.Consumer;
			}
			require(Last != UINT32_MAX || Source == 0);
			return Key;
		}

		auto EmitBarriersAndHandoffs(std::span<const FPassTransition> Transitions,
			std::span<const FRasterPassInterval> Intervals, std::span<FRDGCompiledPass> Passes,
			std::span<const FRDGSubmissionId> PassToSubmission, FRDGBarrierBatch& FinalBarriers,
			FRDGExecutionPlan& Execution) -> void
		{
			Execution.Handoffs.reserve(Transitions.size());
			std::map<FResourceBatchKey, uint32> Indices;
			for (const auto& Transition : Transitions)
			{
				auto Event = Transition.Event;
				if (!Event.bFinal && !Intervals[Event.PassIndex].PlaceBarrier(Event, Transition.bTexture)) continue;
				const auto ConsumerPass = Event.bFinal ? static_cast<uint32>(Passes.size()) : Event.PassIndex;
				auto& Batch = Event.bFinal ? FinalBarriers : Passes[ConsumerPass].Barriers;
				const auto Index = Transition.bTexture ? Batch.GetTextureTransitions().size() : Batch.GetBufferTransitions().size();
				if (Transition.bTexture)
					Batch.AddTransition(FRDGTextureTransition{Event.ResourceId, Event.TextureRange, Event.Before, Event.After, Event.bDiscardTextureContents});
				else
					Batch.AddTransition(FRDGBufferTransition{Event.ResourceId, Event.Before, Event.After});
				FRDGResourceHandoff Handoff{Event.ResourceId, PassToSubmission[ConsumerPass], static_cast<uint32>(Index), Transition.bTexture};
				Handoff.ConsumerPass = ConsumerPass;
				for (const uint32 ProducerPass : Transition.Producers)
				{
					if (ProducerPass == UINT32_MAX) continue;
					const auto Producer = PassToSubmission[ProducerPass];
					if (Producer != Handoff.Consumer
						&& (Handoff.ProducerCount == 0 || Handoff.ProducerStorage[Handoff.ProducerCount - 1] != Producer))
					{
						require(Handoff.ProducerCount < Handoff.ProducerStorage.size());
						Handoff.ProducerStorage[Handoff.ProducerCount++] = Producer;
					}
				}
				const auto RangeIndex = static_cast<uint32>(Execution.Handoffs.size());
				Execution.Handoffs.push_back(Handoff);
				const auto Key = GetResourceBatchKey(Transition, Handoff, PassToSubmission, Execution);
				if (!Key) continue;
				const auto [It, Added] = Indices.try_emplace(*Key);
				if (Added)
				{
					It->second = AddResourceBatch(Execution, Key->Begins, Key->Ends);
					Execution.ResourceTransitions[It->second].bAllowLocalSplit = Key->bAllowLocalSplit;
				}
				Execution.ResourceTransitions[It->second].HandoffIndices.push_back(RangeIndex);
				Execution.Handoffs.back().BatchIndex = It->second;
			}
		}

		// With two FIFO queues, each direction has one earliest wait covering
		// this producer or a later one. Never move a wait or omit a release.
		void ProveFenceCoverage(FRDGExecutionPlan& Plan)
		{
			std::array<std::optional<FRDGExecutionEdge::FFenceCoverage>, 2> Earliest;
			for (auto& Producer : Plan.Batches | std::views::reverse)
			{
				auto& Cover = Earliest[static_cast<size_t>(Producer.Queue)];
				for (const auto& Edge : Producer.Transitions)
				{
					if (!Cover || Edge.Consumer.Index < Cover->Consumer.Index)
						Cover.emplace(Producer.Id, Edge.Consumer);
				}
				if (!Cover) continue;
				for (auto& Edge : Producer.Transitions)
				{
					if (Edge.bResourceSignal) continue;
					if (Producer.Id != Cover->Producer || Edge.Consumer != Cover->Consumer)
						Edge.CoveredBy = Cover;
				}
			}
		}

		auto BuildSubmissionDependencies(FRDGExecutionPlan& Execution) -> void
		{
			Execution.Dependencies.reserve(Execution.Dependencies.size() + Execution.Batches.size());
			// Preserve FIFO within each logical queue without serializing independent
			// branches. Publication joins both terminal queue prefixes.
			std::array<uint32, 2> QueueTails{UINT32_MAX, UINT32_MAX};
			for (const auto& Batch : Execution.Batches)
			{
				auto& Tail = QueueTails[static_cast<size_t>(Batch.Queue)];
				if (Tail != UINT32_MAX)
					Execution.Dependencies.push_back({{Tail}, Batch.Id, ERDGSubmissionDependencyCause::QueueOrder});
				if (Batch.Type == ERDGSubmissionBatchType::Epilogue && QueueTails[1] != UINT32_MAX)
					Execution.Dependencies.push_back({{QueueTails[1]}, Batch.Id, ERDGSubmissionDependencyCause::QueueJoin});
				Tail = Batch.Id.Index;
			}
			for (const auto& Range : Execution.Handoffs)
			{
				// A fork's logical barrier can belong to either reader. Only the remote
				// End waits on the producer. Project it from the actual batch below.
				if (Range.BatchIndex && Execution.ResourceTransitions[*Range.BatchIndex].Ends.Pipelines() == ERHIPipeline::All)
					continue;
				for (const auto Producer : Range.GetProducers())
					if (Execution.Batches[Producer.Index].Queue != Execution.Batches[Range.Consumer.Index].Queue)
						Execution.Dependencies.push_back({Producer, Range.Consumer,
							ERDGSubmissionDependencyCause::ResourceHandoff});
			}

			std::unordered_map<uint64, size_t> EdgeIndices;
			const auto EdgeFor = [&](FRDGSubmissionBatch& Producer, FRDGSubmissionId Consumer) -> FRDGExecutionEdge& {
				auto& Edges = Producer.Transitions;
				const uint64 Key = (uint64(Producer.Id.Index) << 32) | Consumer.Index;
				const auto [It, Added] = EdgeIndices.try_emplace(Key, Edges.size());
				if (Added) Edges.emplace_back(Consumer);
				return Edges[It->second];
			};
			for (const auto& Batch : Execution.ResourceTransitions)
			{
				for (const auto Source : Batch.Begins.Locations)
				{
					if (!Source || Source->Index == UINT32_MAX) continue;
					auto& Producer = Execution.Batches[Source->Index];
					for (const auto End : Batch.Ends.Locations)
					{
						if (!End || Producer.Queue == Execution.Batches[End->Index].Queue) continue;
						EdgeFor(Producer, *End).bResourceSignal = true;
						if (Batch.Ends.Pipelines() == ERHIPipeline::All)
							Execution.Dependencies.push_back({*Source, *End, ERDGSubmissionDependencyCause::ResourceHandoff});
					}
				}
			}

			for (const auto& Edge : Execution.Dependencies)
			{
				auto& Producer = Execution.Batches[Edge.Before.Index];
				auto& Consumer = Execution.Batches[Edge.After.Index];
				Consumer.Predecessors.push_back(Edge.Before);
				if (Producer.Queue != Consumer.Queue) EdgeFor(Producer, Consumer.Id);
			}
			for (auto& Batch : Execution.Batches)
			{
				auto& Inputs = Batch.Predecessors;
				std::ranges::sort(Inputs, {}, &FRDGSubmissionId::Index);
				Inputs.erase(std::unique(Inputs.begin(), Inputs.end()), Inputs.end());
			}
			ProveFenceCoverage(Execution);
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
				if (Lifetime.IsCulled() || Resource.bExternal) continue;

				Requests.push_back({
					.ResourceId = Index,
					.Kind = Resource.Kind,
					.TextureDesc = Resource.GraphTexture ? Resource.GraphTexture->Desc : FRHITextureDesc{},
					.BufferDesc = Resource.GraphBuffer ? Resource.GraphBuffer->GetDesc() : FRHIBufferDesc{},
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
			std::vector<FQueueFrontier> Reachable(Plan.Batches.size(), {0, 0});
			for (const auto& Batch : Plan.Batches)
			{
				auto& Frontier = Reachable[Batch.Id.Index];
				for (const auto Before : Batch.Predecessors)
					for (size_t Queue = 0; Queue < Frontier.size(); ++Queue)
						Frontier[Queue] = std::max(Frontier[Queue], Reachable[Before.Index][Queue]);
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
			std::span<FRDGAllocationRequest> Requests, uint32 MinAliasBufferBytes,
			const FRDGResourceAllocator* OrderedPool, auto& RuntimePasses) -> std::vector<FRDGAliasingHandoff>
		{
			const auto Reachable = BuildSubmissionReachability(Plan);
			// A graphics preamble release touches the allocation before any pass.
			// Such a resource can head a chain, but cannot follow another occupant.
			std::vector<bool> StartsInPreamble(Resources.size());
			for (uint32 Batch : Plan.Preamble.EpilogueBegins)
				for (uint32 Index : Plan.ResourceTransitions[Batch].HandoffIndices)
					StartsInPreamble[Plan.Handoffs[Index].ResourceId] = true;
			std::vector<FQueueFrontier> LastUsers(Resources.size(), {0, 0});
			for (uint32 Index = 0; Index < ScheduledPasses.size(); ++Index)
			{
				const auto Submission = PassToSubmission[Index].Index;
				const auto Queue = static_cast<size_t>(Plan.Batches[Submission].Queue);
				RuntimePasses[Index].Declaration.EnumerateResources([&](uint32 ResourceIndex, ERDGResourceKind, uint32) {
					LastUsers[ResourceIndex][Queue] = Submission + 1;
				});
			}
			if (!Plan.Batches.empty() && Plan.Batches.back().Type == ERDGSubmissionBatchType::Epilogue)
			{
				const auto Epilogue = Plan.Batches.back().Id.Index + 1;
				const auto Graphics = static_cast<size_t>(ERDGQueueAssignment::Graphics);
				for (const auto& Transition : FinalBarriers.GetTextureTransitions())
					LastUsers[Transition.ResourceId][Graphics] = Epilogue;
				for (const auto& Transition : FinalBarriers.GetBufferTransitions())
					LastUsers[Transition.ResourceId][Graphics] = Epilogue;
			}

			const auto NoLink = Requests.size();
			std::vector<size_t> Next(Requests.size(), NoLink);
			std::vector<bool> IsSuccessor(Requests.size());
			std::map<std::array<uint64, 10>, std::vector<size_t>> BucketTails;
			for (size_t Index = 0; Index < Requests.size(); ++Index)
			{
				auto& Request = Requests[Index];
				const auto& Resource = Resources[Request.ResourceId];
				if (Request.bExtracted || Resource.DeclaredFinalAccess != ERHIAccess::None
					|| (Resource.Kind == ERDGResourceKind::Buffer && EnumHasAnyFlags(Resource.GraphBuffer->GetDesc().Usage,
						EBufferUsageFlags::Dynamic | EBufferUsageFlags::KeepCPUAccessible))) continue;
				// Reject uneconomic chains before they extend release passes and
				// split recording batches. Ordinary pooling keeps the exact last use.
				if (Request.Kind == ERDGResourceKind::Buffer && Request.BufferDesc.Size < MinAliasBufferBytes) continue;
				const auto& FirstPass = ScheduledPasses[Request.FirstPass];
				if (FirstPass.bRaster && !FirstPass.bRasterBegin) continue;

				const auto& Frontier = Reachable[PassToSubmission[Request.FirstPass].Index];
				auto& Tails = BucketTails[GetAliasingBucket(Request)];
				const auto Tail = StartsInPreamble[Request.ResourceId] ? Tails.end() : std::ranges::find_if(Tails, [&](size_t PriorIndex) {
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

				Next[*Tail] = Index;
				IsSuccessor[Index] = true;
				*Tail = Index;
			}

			// Decide once per chain. Splitting an equal-key prefix off a mixed
			// chain would require both an ordinary object and a placement root.
			std::vector<const FRDGAllocationRequest*> Chain;
			std::vector<FRDGAliasingHandoff> Handoffs;
			for (size_t Index = 0; Index < Requests.size(); ++Index)
			{
				auto& Request = Requests[Index];
				if (!IsSuccessor[Index] && Next[Index] != NoLink && OrderedPool)
				{
					Chain.clear();
					for (auto I = Index; I != NoLink; I = Next[I]) Chain.push_back(&Requests[I]);
					Request.bPooledChainRoot = OrderedPool->PrefersOrderedPoolReuse(Chain);
					if (Request.bPooledChainRoot) continue;
				}
				if (IsSuccessor[Index] && Request.AliasSourceId == UINT32_MAX)
				{
					RuntimePasses[Request.FirstPass].bBeginsOrderedReuse = true;
					continue;
				}
				if (Request.AliasSourceId != UINT32_MAX)
					Handoffs.push_back({Request.AliasSourceId, Request.ResourceId, Request.FirstPass});
				if (Next[Index] == NoLink) continue;
				Request.bHasAliasSuccessor = true;
				Requests[Next[Index]].AliasSourceId = Request.ResourceId;
			}
			return Handoffs;
		}

	}

	auto FRDGBuilder::FCompiledState::PrepareRecording(std::span<const FRDGSubmissionId> PassToSubmission) -> void
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("RDG.PrepareRecording");
		// Each set records one list. Unknown workloads and non-raster callbacks stay independent.
		constexpr uint32 MaxWorkload = 4;
		uint32 First = 0, Workload = 0;
		for (uint32 Index = 0; Index < RuntimePasses.size(); ++Index)
		{
			auto& Runtime = RuntimePasses[Index];
			const auto& Pass = Runtime.Declaration;
			if (!Pass.RecordsOwnedList() || Pass.BufferUpload || (Pass.Raster && !Pass.Raster->bAllowParallelRecording))
			{
				Workload = 0;
				continue;
			}
			// Asynchronous callbacks have distinct observation and lifetime boundaries.
			const uint32 Cost = Pass.Raster && !Pass.Raster->bAsyncRecording ? Pass.Raster->Workload : 0;
			if (!Cost || !Workload || Workload + Cost > MaxWorkload || PassToSubmission[First] != PassToSubmission[Index]
				|| Runtime.bBeginsAliasLifetime || Runtime.bBeginsOrderedReuse)
			{
				First = Index;
				Workload = 0;
			}
			Workload += Cost;
			RuntimePasses[First].ParallelPassSetEnd = Index + 1;
		}
	}

	auto FRDGBuilder::FCompiledState::PrepareBarriers(FGraphPassView Declarations,
		std::span<const uint32> DeclarationToPass, const FRDGBuilderOptions& Options)
		-> std::expected<std::vector<FRDGSubmissionId>, std::string>
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("RDG.PrepareBarriers");
		auto Transitions = CollectPassTransitions(Declarations, Resources, Options.bEnableAsyncCompute, Options.Budget,
			Passes, ResourceLifetimes);
		if (!Transitions) return std::unexpected(Transitions.error());
		std::vector<FRDGSubmissionId> PassToSubmission;
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("RDG.BuildBatchAndRasterIntervals");
			ScheduledQueues.resize(Declarations.size());
			PassToSubmission = BuildSubmissionBatches(Declarations, Passes,
				DeclarationToPass, *Transitions,
				Options.bEnableAsyncCompute, ScheduledQueues, ExecutionPlan);
			RasterIntervals = BuildRasterIntervals(Declarations, Passes, PassToSubmission, *Transitions);
		}
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("RDG.EmitBarriersAndHandoffs");
			EmitBarriersAndHandoffs(*Transitions, RasterIntervals, Passes,
				PassToSubmission, FinalBarriers, ExecutionPlan);
			BuildSubmissionDependencies(ExecutionPlan);
		}
		return PassToSubmission;
	}

	auto FRDGBuilder::FCompiledState::PrepareResourceSchedule(std::span<const FRDGSubmissionId> PassToSubmission,
		bool bEnableTransientAliasing, uint32 MinAliasBufferBytes, const FRDGResourceAllocator* Allocator) -> void
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("RDG.PrepareResourceSchedule");
		auto& Plan = ExecutionPlan;
		if (bEnableTransientAliasing)
			Plan.AliasingHandoffs = PlanTransientAliasing(Resources, Passes,
				PassToSubmission, FinalBarriers, Plan, AllocationRequests, MinAliasBufferBytes,
				Queues.Graphics && !Queues.IsAsync() ? Allocator : nullptr, RuntimePasses);

		Plan.PassResourceEvents.resize(Passes.size());
		AllocationRequestIndices.resize(Resources.size(), UINT32_MAX);
		const auto Epilogue = static_cast<uint32>(Passes.size());
		std::vector<uint32> ReleasePass(Resources.size());
		for (uint32 Index = 0; Index < AllocationRequests.size(); ++Index)
		{
			const auto& Request = AllocationRequests[Index];
			AllocationRequestIndices[Request.ResourceId] = Index;
			Plan.PassResourceEvents[Request.FirstPass].Acquire.push_back(Request.ResourceId);
			if (Request.bHasAliasSuccessor || Request.AliasSourceId != UINT32_MAX)
				RuntimePasses[Request.FirstPass].bBeginsAliasLifetime = true;
			ReleasePass[Request.ResourceId] = Request.LastPass;
		}

		for (const auto& Alias : Plan.AliasingHandoffs) ReleasePass[Alias.BeforeResource] = Alias.ConsumerPass;
		for (const auto& Barrier : FinalBarriers.GetBufferTransitions()) ReleasePass[Barrier.ResourceId] = Epilogue;
		for (const auto& Barrier : FinalBarriers.GetTextureTransitions()) ReleasePass[Barrier.ResourceId] = Epilogue;
		for (const auto& Request : AllocationRequests)
		{
			if (Request.bExtracted) continue;
			const uint32 End = Resources[Request.ResourceId].EpilogueAccess != ERHIAccess::None
				? Epilogue : ReleasePass[Request.ResourceId];
			auto& Releases = End == Epilogue ? Plan.EpilogueReleases : Plan.PassResourceEvents[End].Release;
			Releases.push_back(Request.ResourceId);
		}

		// Append in logical pass order to preserve alias predecessor ordering.
		for (uint32 First = 0; First < Passes.size(); ++First)
		{
			const auto Last = RasterIntervals[First].Last;
			if (First == Last) continue;
			auto& Events = Plan.PassResourceEvents;
			auto Releases = std::move(Events[First].Release);
			for (uint32 Index = First + 1; Index <= Last; ++Index)
			{
				Events[First].Acquire.append_range(Events[Index].Acquire);
				Events[Index].Acquire.clear();
				Releases.append_range(Events[Index].Release);
				Events[Index].Release.clear();
			}
			Events[Last].Release = std::move(Releases);
			First = Last;
		}
	}

	static auto ResolveQueuePolicy(const FRHIQueueCapabilities* Queues, bool bEnableAsync,
		bool bNeedsAllocator, const FRDGResourceAllocator* Allocator) -> FQueuePolicy
	{
		FQueuePolicy Policy;
		if (!Queues) return Policy;
		Policy.bSplitBarriers = Queues->bSplitBarriers;
		Policy.bExecutionTransitions = Queues->bExecutionTransitions;
		if (Queues->Queues.empty()) return Policy;
		Policy.Graphics = Queues->Graphics;
		if (!bEnableAsync || !Queues->HasIndependentComputeQueue() || !Queues->bExecutionTransitions
			|| !Queues->bResourceHandoffs || (bNeedsAllocator && (!Allocator || !Allocator->SupportsAsyncCompute())))
			return Policy;
		Policy.Compute = Queues->Compute;
		Policy.Mode = Queues->SupportsSharedResourceReads() ? EQueueMode::IndependentSharedReads : EQueueMode::Independent;
		return Policy;
	}

	auto FRDGBuilder::Compile(const FRHIQueueCapabilities* Queues, const FRDGResourceAllocator* Allocator,
		uint32 MinAliasBufferBytes) -> FRDGCompileResult
	{
		WaitForParallelSetupTasks(ERDGSetupTaskWaitPoint::Compile);
		DURIN_PROFILE_CPU_ZONE_NAMED("RDG.Compile");
		DURIN_PROFILE_CPU_ZONE_TEXT(std::format("passes={} resources={}", State->Passes.size(), State->Resources.size()));
		std::optional<FScopedMicrosecondTimer> CompileTimer;
		if (Diagnostics || State->Options.bMeasureTime) CompileTimer.emplace(State->CompileMicroseconds);
		if (State->PendingConstructions != 0)
			return std::unexpected("storage incomplete");
		if (State->Resources.size() > State->Options.Budget.MaxResources)
			return std::unexpected(SafetyLimit("resources", State->Resources.size(), State->Options.Budget.MaxResources));
		size_t TotalUses = 0;
		size_t ExplicitDependencyCount = 0;
		for (const auto& Pass : State->Passes)
		{
			TotalUses += Pass->AccessCount;
			ExplicitDependencyCount += Pass->Producers.size();
			if (TotalUses > State->Options.Budget.MaxUses)
				return std::unexpected(SafetyLimit("uses", TotalUses, State->Options.Budget.MaxUses));
		}
		size_t ExportTextures = 0, ExportBuffers = 0;
		for (const auto& Resource : State->Resources)
			if (Resource.IsExported())
			{
				if (Resource.Kind == ERDGResourceKind::Texture) ++ExportTextures;
				else ++ExportBuffers;
				if (++TotalUses > State->Options.Budget.MaxUses)
					return std::unexpected(SafetyLimit("uses", TotalUses, State->Options.Budget.MaxUses));
			}
		const bool bHasExport = ExportTextures || ExportBuffers;
		const size_t TotalPasses = State->Passes.size() + (bHasExport ? 1 : 0);
		if (TotalPasses > State->Options.Budget.MaxPasses)
			return std::unexpected(SafetyLimit("passes", TotalPasses, State->Options.Budget.MaxPasses));
		auto CompiledState = std::make_unique<FRDGBuilder::FCompiledState>();
		auto& Export = CompiledState->ExportPass;
		Export.TextureStates.reserve(ExportTextures);
		Export.BufferStates.reserve(ExportBuffers);
		for (uint32 Index = 0; Index < State->Resources.size(); ++Index)
		{
			auto& Resource = State->Resources[Index];
			if (!Resource.IsExported()) continue;
			const auto Use = Resource.GetExtractionUse(Index);
			Export.AddAccess(static_cast<uint32>(State->Passes.size()), Use, Resource);
		}

		const FGraphPassView Passes{State->Passes, bHasExport ? &Export : nullptr};
		const uint32 PassCount = static_cast<uint32>(Passes.size());
		const uint32 ResourceCount = static_cast<uint32>(State->Resources.size());
		FDependencyBudget Budget{ExplicitDependencyCount, State->Options.Budget.MaxDependencies};
		if (Budget.Count > Budget.Limit)
			return std::unexpected(SafetyLimit("dependencies", size_t(Budget.Limit) + 1, Budget.Limit));

		if (auto Result = InitResourceStates(State->Resources, State->Root, State->Options.Budget.MaxSubresources); !Result)
			return Result;

		if (auto Error = BuildHazardDependencies(Passes,
			State->Resources, Budget,
			State->Options.bEnableAsyncCompute); !Error.has_value())
			return Error;

		const std::vector<bool> Retained = FindRetainedPasses(Passes,
			State->Options.bEnablePassCulling);

		{
			DURIN_PROFILE_CPU_ZONE_NAMED("RDG.BuildExecutionPlan");
			CompiledState->Owner = State->Owner;
			CompiledState->Resources = State->Resources;
			CompiledState->Passes.reserve(PassCount);
			CompiledState->RuntimePasses.reserve(PassCount);
			CompiledState->ResourceLifetimes.resize(ResourceCount);
			bool bAllowAsync = State->Options.bEnableAsyncCompute;

			for (uint32 ScheduledIndex = 0; ScheduledIndex < PassCount; ++ScheduledIndex)
			{
				if (!Retained[ScheduledIndex]) continue;
				auto& Pass = Passes[ScheduledIndex];
				for (const auto& Producer : Pass.Producers)
				{
					check(Retained[Producer.PassIndex]);
					auto& Before = Passes[Producer.PassIndex];
					if (State->Options.bEnableAsyncCompute && Before.bAsyncComputeEligible != Pass.bAsyncComputeEligible)
					{
						check(Producer.PassIndex < ScheduledIndex);
						check(Before.CrossPipelineConsumers.empty() || Before.CrossPipelineConsumers.back() < ScheduledIndex);
						Before.CrossPipelineConsumers.push_back(ScheduledIndex);
						if (Pass.CrossPipelineProducer == UINT32_MAX || Producer.PassIndex > Pass.CrossPipelineProducer)
							Pass.CrossPipelineProducer = Producer.PassIndex;
					}
					++CompiledState->DependencyCount;
				}
				const uint32 CompiledPassIndex = static_cast<uint32>(CompiledState->Passes.size());
				FRDGCompiledPass CompiledPass{.Name = Pass.Name, .Type = Pass.Type,
					.DeclarationIndex = ScheduledIndex};
				CompiledPass.bRaster = Pass.Raster.has_value();
				uint32 BufferUses = 0, TextureUses = 0;
				Pass.EnumerateResources([&](uint32 ResourceIndex, ERDGResourceKind Kind, uint32 ReferenceCount) {
					if (Kind == ERDGResourceKind::Buffer)
					{
						BufferUses += ReferenceCount;
						// A restricted import cannot take even an exclusive handoff.
						const auto& Buffer = State->Resources[ResourceIndex].Buffer;
						if (bAllowAsync && Pass.bAsyncComputeEligible && Buffer && !Buffer->SupportsQueueHandoffs())
							bAllowAsync = false;
					}
					else TextureUses += ReferenceCount;
					auto& Lifetime = CompiledState->ResourceLifetimes[ResourceIndex];
					if (Lifetime.IsCulled()) Lifetime.FirstPass = CompiledPassIndex;
					Lifetime.LastPass = CompiledPassIndex;
				});
				CompiledPass.Barriers.Reserve(BufferUses, TextureUses);
				CompiledState->Passes.push_back(std::move(CompiledPass));
				CompiledState->RuntimePasses.emplace_back(Pass);
			}

		// Resource declarations are frozen. Finalizers can also publish unbound CPU-only
		// fields in graph-owned pass parameters before recording can observe them.
			if (!State->ResourceSetupTasks.empty()) WaitForParallelSetupTasks(ERDGSetupTaskWaitPoint::Resources);
			for (auto& Finalize : State->BufferFinalizers) Finalize();
			State->BufferFinalizers.clear();

			CompiledState->AllocationRequests = BuildAllocationRequests(CompiledState->Resources, CompiledState->ResourceLifetimes);
			CompiledState->Queues = ResolveQueuePolicy(Queues, bAllowAsync,
				!CompiledState->AllocationRequests.empty(), Allocator);

			const uint32 ScheduledCount = static_cast<uint32>(CompiledState->Passes.size());
			std::vector<uint32> DeclarationToPass(PassCount, UINT32_MAX);
			for (uint32 Index = 0; Index < ScheduledCount; ++Index)
			{
				const auto Declaration = CompiledState->Passes[Index].DeclarationIndex;
				DeclarationToPass[Declaration] = Index;
				const auto& Pass = Passes[Declaration];
				const bool bAsync = State->Options.bEnableAsyncCompute && Pass.bAsyncComputeEligible;
				VisitPass(Pass, [&](const FSubresourceState& Use, size_t SubresourceIndex, bool, FMergeState* MergeState) {
					auto& Resource = State->Resources[Use.ResourceIndex];
					check(MergeState);
					auto& Active = Resource.GetTrackingState(SubresourceIndex).ActiveMerge;
					MergeAccess(Active, *MergeState, Use, bAsync, Pass.IsSentinel(), Index,
						CompiledState->Queues.Mode == EQueueMode::IndependentSharedReads, State->Root);
					return true;
				}, [&](const FSubresourceState&, uint32, size_t SelectionCount) -> FMergeState* {
					return SelectionCount > 1 ? State->Root.AllocArray<FMergeState>(SelectionCount) : nullptr;
				});
			}
			auto PassToSubmission = CompiledState->PrepareBarriers(Passes, DeclarationToPass, State->Options);
			if (!PassToSubmission) return std::unexpected(PassToSubmission.error());
			CompiledState->PrepareResourceSchedule(*PassToSubmission, State->Options.bEnableTransientAliasing, MinAliasBufferBytes, Allocator);
			CompiledState->PrepareRecording(*PassToSubmission);

			State->Compiled = std::move(CompiledState);
			State->bCompiled = true;
			if (Diagnostics) CollectDiagnostics();
		}
		return {};
	}

}
