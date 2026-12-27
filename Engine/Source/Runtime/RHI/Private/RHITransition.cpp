#include "Backend/RHIValidation.h"
#include "Backend/RHITransitionResolution.h"
#include "RHITransition.h"
#include "RHIResources.h"
#include "RHIContext.h"

namespace Durin
{
#if ENABLE_RHI_VALIDATION
	struct RHIValidation::FTransitionFence
	{
		FRHIQueueId Source, Destination;
		uint64 Value = 0; // Assigned only by ordered validation replay.
		std::optional<FTransition> Resources; // Frozen at the first Begin, before a possible rename.
	};

	bool RHIValidation::IsEnabled()
	{
		static const bool Enabled = [] {
			const char* Setting = std::getenv("DURIN_RHI_VALIDATION");
			return !Setting || std::string_view(Setting) != "off";
		}();
		return Enabled;
	}
#endif

	bool FRHIQueueCapabilities::SupportsSharedResourceReads() const
	{
		if (!bResourceHandoffs || !HasIndependentComputeQueue()) return false;
		const auto Gfx = std::ranges::find(Queues, Graphics, &FRHIQueueInfo::Id);
		const auto Async = std::ranges::find(Queues, Compute, &FRHIQueueInfo::Id);
		return Gfx != Queues.end() && Async != Queues.end() && Gfx->OwnershipDomain == Async->OwnershipDomain;
	}

	bool FRHITransitionDesc::IsSupported(const FRHIQueueCapabilities& Queues) const
	{
		if (Infos.empty())
		{
			const auto Valid = [](ERHIPipeline Mask) { return IsSingleRHIPipeline(Mask) || Mask == ERHIPipeline::All; };
			return Queues.bExecutionTransitions && SrcPipelines != DstPipelines && Valid(SrcPipelines) && Valid(DstPipelines);
		}
		if (!ValidateTransitions(Infos)) return false;
		const bool Async = bAllowAsyncCompute && Queues.HasIndependentComputeQueue();
		if (SrcPipelines == DstPipelines)
			return IsSingleRHIPipeline(SrcPipelines) && ResolveRHIPipelines(SrcPipelines, Async) == SrcPipelines;
		for (const auto& Info : Infos)
			if (Info.Buffer && !Info.Buffer->SupportsQueueHandoffs()) return false;
		if (IsSingleRHIPipeline(SrcPipelines) && IsSingleRHIPipeline(DstPipelines))
			return Queues.bResourceHandoffs && Async;

		// Both roles can share reads only inside one ownership domain.
		const bool Fork = DstPipelines == ERHIPipeline::All && IsSingleRHIPipeline(SrcPipelines);
		const bool Join = SrcPipelines == ERHIPipeline::All && IsSingleRHIPipeline(DstPipelines);
		if ((!Fork && !Join) || !bAllowAsyncCompute || !Queues.SupportsSharedResourceReads()) return false;
		return std::ranges::all_of(Infos, [Fork](const auto& Info) {
			if (!Fork && Info.bDiscardTextureContents) return false;
			return IsRHISharedReadAccess(Fork ? Info.RequiredAfter : Info.ExpectedBefore);
		});
	}

	FRHITransition::FRHITransition(FRHITransitionDesc InDesc, const FRHIQueueCapabilities& Queues)
		: Description{ResolveRHIPipelines(InDesc.SrcPipelines, InDesc.bAllowAsyncCompute && Queues.HasIndependentComputeQueue()),
			ResolveRHIPipelines(InDesc.DstPipelines, InDesc.bAllowAsyncCompute && Queues.HasIndependentComputeQueue()),
			std::move(InDesc.Infos), InDesc.bAllowAsyncCompute}
		, Pending(FParticipants{Description.SrcPipelines, Description.DstPipelines})
	{
		Owners.reserve(Description.Infos.size());
		for (const auto& Info : Description.Infos) Owners.emplace_back(Info.GetResource());
#if ENABLE_RHI_VALIDATION
		if (RHIValidation::IsEnabled() && GetSignalPipeline() != ERHIPipeline::None)
		{
			const bool FromGraphics = GetSignalPipeline() == ERHIPipeline::Graphics;
			ValidationFence = std::make_shared<RHIValidation::FTransitionFence>(
				FromGraphics ? Queues.Graphics : Queues.Compute, FromGraphics ? Queues.Compute : Queues.Graphics);
		}
#endif
	}

	void FRHITransition::ExecuteParticipant(IRHIComputeContext& Context, size_t& Open,
		const std::shared_ptr<FRHITransition>& Self, bool bBegin)
	{
		// Claim exclusive replay until the backend returns. A racing executor
		// sees no eligible participants and cannot read the owner or backing.
		auto Remaining = Pending.exchange({});
		const auto Pipeline = Context.GetPipeline();
		auto& Side = bBegin ? Remaining.Sources : Remaining.Destinations;
		const bool Eligible = HasRHIPipeline(Side, Pipeline);
		if (bBegin)
		{
			requiref(Eligible, "Transition begin already executed or unavailable on this pipeline.");
			if (Remaining.Sources == Description.SrcPipelines)
			{
				ReplayOwner = &Open;
				++Open;
				Resolved = RHIPrivate::ResolveTransitions(Description.Infos);
			}
			else requiref(ReplayOwner == &Open, "All transition sources must begin on the same executor.");
			Context.RHIBeginTransition(Self);
		}
		else
		{
			requiref(Eligible && Remaining.Sources == ERHIPipeline::None && ReplayOwner == &Open,
				"Transition end requires a matching begin on this executor for every source and can execute only once per destination.");
			Context.RHIEndTransition(Self);
		}
		Side = ERHIPipeline(uint8(Side) & ~uint8(Pipeline));
		if (Remaining.Destinations == ERHIPipeline::None) --Open;
		else Pending.store(Remaining);
	}

	FRHITransition::~FRHITransition() = default;
}

namespace Durin::RHIValidation
{
	namespace
	{
		constexpr ERHIAccess ReadMask = ERHIAccess::VertexBufferRead | ERHIAccess::IndexBufferRead
			| ERHIAccess::GraphicsUniformRead | ERHIAccess::ComputeUniformRead
			| ERHIAccess::GraphicsShaderRead | ERHIAccess::ComputeShaderRead
			| ERHIAccess::TransferRead | ERHIAccess::HostRead
			| ERHIAccess::IndirectArgumentRead;

		auto MatchesAccess(ERHIAccess Tracked, ERHIAccess Expected, EAccessCheck Mode, ERHIAccess AllowedReads) -> bool
		{
			if (Tracked == Expected) return true;
			return Mode == EAccessCheck::Binding && Expected != ERHIAccess::None
				&& EnumHasAllFlags(AllowedReads, Tracked) && EnumHasAllFlags(Tracked, Expected);
		}

		bool MatchesPipelines(ERHIPipeline Current, ERHIPipeline Required, EAccessCheck Mode)
		{
			return Mode == EAccessCheck::Publication ? Current == Required : EnumHasAllFlags(Current, Required);
		}

		auto ForEachAspect(ERHITextureAspect Aspects, const auto& Function) -> void
		{
			for (ERHITextureAspect Aspect : {ERHITextureAspect::Color, ERHITextureAspect::Depth, ERHITextureAspect::Stencil})
			{
				if (EnumHasAnyFlags(Aspects, Aspect)) Function(Aspect);
			}
		}
	}

	static size_t PipelineIndex(ERHIPipeline Pipeline)
	{
		check(IsSingleRHIPipeline(Pipeline));
		return Pipeline == ERHIPipeline::Graphics ? 0 : 1;
	}

	bool FSubresourceState::Validate(ERHIAccess Expected, ERHIAccess& Tracked, EAccessCheck Mode,
		ERHIPipeline RequiredPipelines, ERHIAccess AllowedReads) const
	{
		for (auto Pipeline : {ERHIPipeline::Graphics, ERHIPipeline::AsyncCompute})
		{
			if (IsSingleRHIPipeline(RequiredPipelines) && RequiredPipelines != Pipeline) continue;
			const auto& State = States[PipelineIndex(Pipeline)];
			Tracked = Mode == EAccessCheck::Binding ? State.Current.Access : State.Previous.Access;
#if ENABLE_RHI_VALIDATION
			if (State.bTransitioning && !(Mode == EAccessCheck::Rename && Expected == ERHIAccess::Discard
				&& RequiredPipelines == ERHIPipeline::None && State.Previous.Pipelines != State.Current.Pipelines))
				return false;
#endif
			if (!MatchesPipelines(State.Previous.Pipelines, RequiredPipelines, Mode)) return false;
			if (Expected != ERHIAccess::Discard && !MatchesAccess(Tracked, Expected, Mode, AllowedReads)) return false;
		}
		return true;
	}

	void FSubresourceState::Apply(ERHIAccess After, ERHIPipeline Target)
	{
		const FState State{After, Target};
		States.fill({State, State});
	}

#if ENABLE_RHI_VALIDATION
	bool FSubresourceState::IsTransitioning(ERHIPipeline Pipelines) const
	{
		for (auto Pipeline : {ERHIPipeline::Graphics, ERHIPipeline::AsyncCompute})
		{
			if (IsSingleRHIPipeline(Pipelines) && Pipelines != Pipeline) continue;
			const auto& State = States[PipelineIndex(Pipeline)];
			if (State.bTransitioning) return true;
		}
		return false;
	}

	bool FSubresourceState::MatchesEnd(ERHIPipeline Pipeline, const FPipelineState& Transition) const
	{
		if (Transition.Current.Pipelines == ERHIPipeline::All)
			return States[PipelineIndex(Pipeline)] == Transition;
		// Exclusive completion replaces both slots. A join needs both Begins.
		return std::ranges::all_of(States, [&](const auto& State) { return State == Transition; });
	}

	void FSubresourceState::BeginTransition(ERHIPipeline Pipeline, const FPipelineState& Transition)
	{
		if (Transition.Previous.Pipelines == ERHIPipeline::All) States[PipelineIndex(Pipeline)] = Transition;
		else States.fill(Transition);
	}

	void FSubresourceState::EndTransition(ERHIPipeline Pipeline)
	{
		auto& State = States[PipelineIndex(Pipeline)];
		const auto Target = State.Current;
		State = {Target, Target};
		if (Target.Pipelines != ERHIPipeline::All) States.fill(State);
	}
#endif

	bool FBufferState::Validate(ERHIAccess Expected, ERHIAccess& OutTracked,
		EAccessCheck Mode, ERHIPipeline Pipelines) const
	{
		return Whole.Validate(Expected, OutTracked, Mode, Pipelines, ReadMask);
	}

	void FBufferState::Apply(ERHIAccess Access, ERHIPipeline Pipelines)
	{
		Whole.Apply(Access, Pipelines);
	}

	FTextureState::FTextureState(uint32 NumMips, uint32 NumLayers, ERHITextureAspect Aspects)
		: FullRange{Aspects, 0, NumMips, 0, NumLayers}
	{
		check(NumMips && NumLayers && Aspects != ERHITextureAspect::None);
	}

	bool FTextureState::Contains(const FRHITextureSubresourceRange& Range) const
	{
		return Range.Aspects != ERHITextureAspect::None && EnumHasAllFlags(FullRange.Aspects, Range.Aspects)
			&& Range.NumMips && Range.FirstMip < FullRange.NumMips && Range.NumMips <= FullRange.NumMips - Range.FirstMip
			&& Range.NumArrayLayers && Range.FirstArrayLayer < FullRange.NumArrayLayers
			&& Range.NumArrayLayers <= FullRange.NumArrayLayers - Range.FirstArrayLayer;
	}

	auto FTextureState::GetIndex(ERHITextureAspect Aspect, uint32 Mip, uint32 Layer) const -> size_t
	{
		const auto Plane = std::popcount(unsigned(FullRange.Aspects) & (unsigned(Aspect) - 1));
		return (size_t(Plane) * FullRange.NumArrayLayers + Layer) * FullRange.NumMips + Mip;
	}

	// Only called when the replacement determines both pipeline states.
	void FTextureState::Collapse()
	{
		if (States.empty()) return;
		Whole = States.front();
		for (const auto& State : States)
			for (size_t Slot = 0; Slot < Whole.LastTransitionFences.size(); ++Slot)
				Whole.LastTransitionFences[Slot] = std::max(Whole.LastTransitionFences[Slot], State.LastTransitionFences[Slot]);
		States.clear();
	}

	void FTextureState::ExpandForWrite(const FRHITextureSubresourceRange& Range)
	{
		if (States.empty() && Range != FullRange)
			States.assign(size_t(FullRange.NumMips) * FullRange.NumArrayLayers * std::popcount(unsigned(FullRange.Aspects)), Whole);
	}

	template<class T>
	void FTextureState::Visit(T& Self, const FRHITextureSubresourceRange& Range, const auto& Function)
	{
		if (Self.States.empty())
		{
			Function(Self.Whole, Range.Aspects, Range.FirstMip, Range.FirstArrayLayer);
			return;
		}
		ForEachAspect(Range.Aspects, [&](ERHITextureAspect Aspect) {
			for (uint32 Layer = Range.FirstArrayLayer; Layer < Range.FirstArrayLayer + Range.NumArrayLayers; ++Layer)
				for (uint32 Mip = Range.FirstMip; Mip < Range.FirstMip + Range.NumMips; ++Mip)
					Function(Self.States[Self.GetIndex(Aspect, Mip, Layer)], Aspect, Mip, Layer);
		});
	}

	auto FTextureState::Get(ERHITextureAspect Aspect, uint32 Mip, uint32 Layer) const -> ERHIAccess
	{
		check(Contains({Aspect, Mip, 1, Layer, 1}) && std::has_single_bit(unsigned(Aspect)));
		return (States.empty() ? Whole : States[GetIndex(Aspect, Mip, Layer)]).States[0].Previous.Access;
	}

	bool FTextureState::Validate(const FRHITextureSubresourceRange& Range,
		ERHIAccess Expected, ERHIAccess& OutTracked, EAccessCheck Mode, ERHIPipeline Pipelines) const
	{
		if (!Contains(Range)) return false;
		bool Valid = true;
		Visit(*this, Range, [&](const FSubresourceState& State, auto...) {
			if (Valid) Valid = State.Validate(Expected, OutTracked, Mode, Pipelines, SampledDepthRead | ERHIAccess::ComputeShaderRead);
		});
		return Valid;
	}

	void FTextureState::Apply(const FRHITextureSubresourceRange& Range, ERHIAccess Access,
		ERHIPipeline Pipelines)
	{
		check(Contains(Range));
		if (States.empty() && Range != FullRange)
		{
			auto Updated = Whole;
			Updated.Apply(Access, Pipelines);
			if (Updated == Whole) return;
		}
		if (Range == FullRange) Collapse();
		ExpandForWrite(Range);
		Visit(*this, Range, [&](FSubresourceState& State, auto...) { State.Apply(Access, Pipelines); });
	}

#if ENABLE_RHI_VALIDATION
	FResourceIdentity::FResourceIdentity(const FRHIBuffer* Buffer, uint64 Offset, uint64 Size)
		: Resource(FBuffer{TRefCountPtr<const FRHIBuffer>(Buffer->GetValidationBacking()), Offset, Size})
	{
	}

	FResourceIdentity::FResourceIdentity(const FRHITexture* Texture, FRHITextureSubresourceRange Range)
		: Resource(FTexture{TRefCountPtr<const FRHITexture>(Texture), Texture->GetValidationGeneration(), Range})
	{
	}

	FResourceIdentity::FResourceIdentity(const FRHIResourceRange& Range)
		: FResourceIdentity(Range.Buffer ? FResourceIdentity(Range.Buffer, 0, Range.Buffer->GetSize())
			: FResourceIdentity(Range.Texture, Range.Range))
	{
	}

	template<class F>
	void FResourceIdentity::VisitStates(F&& Function) const
	{
		if (const auto* Image = std::get_if<FTexture>(&Resource))
		{
			RHI_VALIDATION_CHECK(Image->State->Contains(Image->Range));
			FTextureState::Visit(std::as_const(*Image->State), Image->Range, Function);
		}
		else Function(std::as_const(GetState().Whole), ERHITextureAspect::None, 0u, 0u);
	}

	void FResourceState::InitTransient(const FResourceState* Source)
	{
		RHI_VALIDATION_CHECK(!Allocation && Lifetime == ELifetime::Persistent);
		RHI_VALIDATION_CHECKF(!Source || Source->Allocation, "Alias source is not transient.");
		Allocation = Source ? Source->Allocation : std::make_shared<FAliasAllocation>();
		bAliasRoot = !Source;
		Lifetime = ELifetime::Discarded;
	}

	static auto CaptureWhole(FRHIResource* Resource) -> std::optional<FResourceIdentity>
	{
		if (!Resource) return {};
		RHI_VALIDATION_CHECK(Resource->GetResourceType() == ERHIResourceType::Buffer
			|| Resource->GetResourceType() == ERHIResourceType::Texture);
		constexpr auto None = ERHIAccess::None;
		return FResourceIdentity(Resource->GetResourceType() == ERHIResourceType::Buffer
			? FRHITransitionInfo::Whole(static_cast<FRHIBuffer*>(Resource), None, None)
			: FRHITransitionInfo::Whole(static_cast<FRHITexture*>(Resource), None, None));
	}

	FTransientLifetime::FTransientLifetime(const FRHITransientAliasingBarrier& Barrier)
		: Before(CaptureWhole(Barrier.Before)), After(CaptureWhole(Barrier.After)) {}

	FTransientLifetime::FTransientLifetime(FRHIResource* Resource, EPoolEvent Event) : Pool(Event)
	{
		(Event == EPoolEvent::Return ? Before : After) = CaptureWhole(Resource);
	}

	auto FTransientLifetime::TryReplay(ERHIPipeline Pipeline) const -> std::expected<void, std::string>
	{
		using ELifetime = FResourceState::ELifetime;
		auto* Previous = Before ? &Before->GetState() : nullptr;
		auto* Next = After ? &After->GetState() : nullptr;
		if (Previous == Next) return std::unexpected("Transient handoff requires distinct generations.");
		const auto ValidKind = [&](const FResourceState* State) {
			return !State || (Pool ? !State->Allocation : State->Allocation != nullptr);
		};
		if (!ValidKind(Previous) || !ValidKind(Next))
			return std::unexpected("Transient allocation does not match the pool or alias operation.");
		for (const auto* Endpoint : {&Before, &After})
		{
			if (!*Endpoint) continue;
			bool Open = false;
			(*Endpoint)->VisitStates([&](const FSubresourceState& State, auto...) { Open |= State.IsTransitioning(); });
			if (Open) return std::unexpected("Transient barrier overlaps an open split.");
		}
		if (Previous)
		{
			if (Previous->Lifetime != ELifetime::Acquired)
				return std::unexpected("Transient discard without acquire or stale alias source.");
			bool Joined = true;
			Before->VisitStates([&](const FSubresourceState& State, auto...) {
				const auto Active = State.States[PipelineIndex(Pipeline)].Current.Pipelines;
				Joined &= Active == ERHIPipeline::None || Active == Pipeline;
			});
			if (!Joined) return std::unexpected("Transient discard requires all users to join the releasing pipeline.");
		}
		if (Next)
		{
			if (Previous && Previous->Allocation != Next->Allocation)
				return std::unexpected("Transient handoff between unrelated allocations.");
			if (!Pool && !Previous && !Next->bAliasRoot)
				return std::unexpected("Transient alias requires its predecessor.");
			if (Next->Lifetime == ELifetime::Acquired || (!Previous && Next->Allocation && Next->Allocation->bOccupied))
				return std::unexpected("Transient allocation already acquired.");
		}

		// Commit only after both endpoints pass. A new occupancy inherits
		// neither access nor fence values from an earlier use of this handle.
		if (Previous)
		{
			Previous->Lifetime = ELifetime::Discarded;
			if (Previous->Allocation) Previous->Allocation->bOccupied = false;
		}
		if (Next)
		{
			Next->Whole = {};
			if (const auto* Image = std::get_if<FResourceIdentity::FTexture>(&After->Resource))
				Image->State->States.clear();
			Next->Lifetime = Pool == EPoolEvent::Export ? ELifetime::Persistent : ELifetime::Acquired;
			if (Next->Allocation) Next->Allocation->bOccupied = true;
		}
		return {};
	}

	auto FResourceIdentity::Validate(ERHIAccess Access, ERHIPipeline Pipeline, EAccessCheck Mode) const
		-> std::expected<void, std::string>
	{
		const auto& Generation = GetState();
		if (Generation.Lifetime == FResourceState::ELifetime::Discarded)
		{
			const auto Range = std::visit([](const auto& Part) {
				if constexpr (requires { Part.Range; })
					return std::format("aspects={} mip={}+{} layer={}+{}", uint32(Part.Range.Aspects),
						Part.Range.FirstMip, Part.Range.NumMips, Part.Range.FirstArrayLayer, Part.Range.NumArrayLayers);
				else return std::format("offset={} size={}", Part.Offset, Part.Size);
			}, Resource);
			return std::unexpected(std::format("Transient use outside acquire/discard: generation={} {} pipeline={} access={}.",
				static_cast<const void*>(&Generation), Range, uint32(Pipeline), uint32(Access)));
		}
		const auto Failure = [&](const char* Mismatch, const char* Busy) {
			bool Open = false, NeedsBarrier = false;
			VisitStates([&](const FSubresourceState& State, auto...) {
				Open |= State.IsTransitioning(Pipeline);
				if (Mode == EAccessCheck::Binding && IsSingleRHIPipeline(Pipeline))
				{
					const auto& Slot = State.States[PipelineIndex(Pipeline)];
					NeedsBarrier |= Slot.Current.Access != Slot.Previous.Access;
				}
			});
			return Open ? Busy : NeedsBarrier ? "Missing UAV barrier" : Mismatch;
		};
		ERHIAccess Tracked{};
		if (const auto* Bytes = std::get_if<FResourceIdentity::FBuffer>(&Resource))
		{
			const auto& [Buffer, Offset, Size] = *Bytes;
			if (!Size || Offset > Buffer->GetSize() || Size > Buffer->GetSize() - Offset)
				return std::unexpected("Invalid buffer use range.");
			// A buffer that originally backed itself may now redirect to a new allocation.
			if (!Generation.Whole.Validate(Access, Tracked, Mode, Pipeline, ReadMask))
				return std::unexpected(std::format("{}: resource={}, offset={}, size={}, expected={}, tracked={}, pipeline={}.",
					Failure("RHI buffer use mismatch", "Buffer use overlaps an open split"),
					static_cast<const void*>(Buffer.GetReference()), Offset, Size, uint32(Access), uint32(Tracked), uint32(Pipeline)));
		}
		else
		{
			const auto& [Image, State, Range] = std::get<FResourceIdentity::FTexture>(Resource);
			if (!State->Contains(Range)) return std::unexpected("Invalid texture use range.");
			if (!State->Validate(Range, Access, Tracked, Mode, Pipeline))
				return std::unexpected(std::format(
					"{}: resource={}, aspects={}, mip={}+{}, layer={}+{}, expected={}, tracked={}, pipeline={}.",
					Failure("RHI texture use mismatch", "Texture use overlaps an open split"),
					static_cast<const void*>(Image.GetReference()), uint32(Range.Aspects), Range.FirstMip,
					Range.NumMips, Range.FirstArrayLayer, Range.NumArrayLayers, uint32(Access), uint32(Tracked), uint32(Pipeline)));
		}
		return {};
	}

	auto FResourceIdentity::GetState() const -> FResourceState&
	{
		if (const auto* Bytes = std::get_if<FBuffer>(&Resource))
			return Bytes->Backing->GetBackingState();
		return *std::get<FTexture>(Resource).State;
	}

	template<class F>
	void FResourceIdentity::UpdateStates(bool bReplaceWhole, F&& Function) const
	{
		if (const auto* Image = std::get_if<FTexture>(&Resource))
		{
			auto& Texture = *Image->State;
			if (bReplaceWhole && Image->Range == Texture.FullRange) Texture.Collapse();
			Texture.ExpandForWrite(Image->Range);
			FTextureState::Visit(Texture, Image->Range, [&](FSubresourceState& State, auto...) { Function(State); });
		}
		else Function(GetState().Whole);
	}

	void FAssert::Replay() const
	{
		// Discard replaces the allocation without requiring its prior access or pipeline.
		const auto Result = Identity.Validate(Access, Access == ERHIAccess::Discard ? ERHIPipeline::None : Pipeline, Mode);
		if (!Result && CopyRegion != UINT32_MAX)
			RHI_VALIDATION_CHECKF(false, "Copy {} region {}: {}", Access == ERHIAccess::TransferRead ? "source" : "destination",
				CopyRegion, Result.error());
		if (!Result && Diagnostic.Operation)
			RHI_VALIDATION_CHECKF(false, "{} pass={}: {}", Diagnostic.Operation, Diagnostic.Pass.ToString(), Result.error());
		RHI_VALIDATION_CHECKF(Result, "{}", Result.error());
	}

	void FTracker::Transition(std::span<const FRHITransitionInfo> Infos, ERHIPipeline Pipeline, ETransitionPhase Phase)
	{
		if (!Infos.empty()) AddOp(FTransition::Capture(Infos, Pipeline, Phase));
	}

	void FTracker::SplitTransition(const FRHITransition& Split, ERHIPipeline Pipeline, ETransitionPhase Phase)
	{
		const auto& Fence = Split.ValidationFence;
		if (Phase == ETransitionPhase::End && Fence && Pipeline == Split.GetWaitPipeline())
			AddOp(FFenceWait{Fence});
		if (!Fence) Transition(Split.GetResolvedInfos(), Pipeline, Phase);
		else if (!Split.GetInfos().empty())
		{
			if (!Fence->Resources)
			{
				RHI_VALIDATION_CHECK(Phase == ETransitionPhase::Begin);
				Fence->Resources = FTransition::Capture(Split.GetResolvedInfos(), Pipeline, Phase);
				Fence->Resources->Sources = Split.GetSrcPipelines();
				Fence->Resources->Destinations = Split.GetDstPipelines();
			}
			auto Batch = *Fence->Resources;
			Batch.Phase = Phase;
			Batch.Pipeline = Pipeline;
			AddOp(std::move(Batch));
		}
		if (Phase == ETransitionPhase::Begin && Fence && Pipeline == Split.GetSignalPipeline())
			AddOp(FFenceSignal{Fence});
	}

	auto FTransition::Capture(std::span<const FRHITransitionInfo> Infos, ERHIPipeline Pipeline, ETransitionPhase Phase)
		-> FTransition
	{
		FTransition Batch{{}, Pipeline, Phase};
		Batch.Entries.reserve(Infos.size());
		for (const auto& Info : Infos)
		{
			FResourceIdentity Identity(Info);
			// Different handles can resolve to the same backing after recording.
			if (const auto* Buffer = std::get_if<FResourceIdentity::FBuffer>(&Identity.Resource))
				for (const auto& Prior : Batch.Entries)
					if (const auto* Other = std::get_if<FResourceIdentity::FBuffer>(&Prior.Identity.Resource))
						RHI_VALIDATION_CHECKF(Buffer->Backing != Other->Backing,
							"Duplicate buffer backing: resource={}.",
							static_cast<const void*>(Buffer->Backing.GetReference()));
			Batch.Entries.push_back({std::move(Identity), Info.ExpectedBefore, Info.RequiredAfter, Info.bDiscardTextureContents});
		}
		return Batch;
	}

	auto FTransition::TryReplay() const -> std::expected<void, std::string>
	{
		RHI_VALIDATION_CHECK(IsSingleRHIPipeline(Pipeline));
		if (!HasRHIPipeline(Phase == ETransitionPhase::End ? Destinations : Sources, Pipeline)
			|| (Phase == ETransitionPhase::Full && (Sources != Pipeline || Destinations != Pipeline))
			|| (Sources == ERHIPipeline::All && Destinations == ERHIPipeline::All))
			return std::unexpected("Invalid transition pipeline participation.");

		const auto Describe = [&](const FEntry& Entry) {
			const auto* Image = std::get_if<FResourceIdentity::FTexture>(&Entry.Identity.Resource);
			return FPipelineState{{Entry.Before, Sources}, {Entry.After, Destinations},
				Image ? Image->Range : FRHITextureSubresourceRange{}, true, Entry.bDiscardTextureContents};
		};

		// Preflight every range before expanding storage or changing either reader.
		for (size_t Index = 0; Index < Entries.size(); ++Index)
		{
			const auto& Entry = Entries[Index];
			const auto Transition = Describe(Entry);
			if (Phase == ETransitionPhase::End)
			{
				if (const auto* Image = std::get_if<FResourceIdentity::FTexture>(&Entry.Identity.Resource);
					Image && !Image->State->Contains(Image->Range))
					return std::unexpected("Invalid texture use range.");
			}
			if (Phase != ETransitionPhase::Full)
			{
				const auto& Generation = Entry.Identity.GetState();
				for (const auto& Prior : std::span(Entries).first(Index))
				{
					if (&Prior.Identity.GetState() != &Generation) continue;
					const auto* Other = std::get_if<FResourceIdentity::FTexture>(&Prior.Identity.Resource);
					if (!Other || TextureRangesOverlap(Other->Range, Transition.Range))
						return std::unexpected(std::format("Overlapping split ranges at index {}.", Index));
				}
			}
			if (Phase != ETransitionPhase::End)
			{
				const auto Source = Entry.Before == ERHIAccess::Discard || Entry.Before == ERHIAccess::None
					? ERHIPipeline::None : Pipeline;
				if (auto Valid = Entry.Identity.Validate(Entry.Before, Source); !Valid) return Valid;
			}
			std::expected<void, std::string> Result;
			Entry.Identity.VisitStates([&](const FSubresourceState& State, auto, uint32 Mip, uint32 Layer) {
				if (!Result) return;
				if (Phase == ETransitionPhase::End)
				{
					if (!State.MatchesEnd(Pipeline, Transition))
						Result = std::unexpected(std::format("Split end does not match an open transition at index {}.", Index));
					return;
				}
				const auto Active = State.States[PipelineIndex(Pipeline)].Previous;
				if (Active.Pipelines != Sources && (Sources == ERHIPipeline::All || Active.Access != ERHIAccess::None))
					Result = std::unexpected(std::format(
						"Transition source pipelines mismatch: active={} declared={} mip={} layer={}.",
						uint32(Active.Pipelines), uint32(Sources), Mip, Layer));
			});
			if (!Result) return Result;
		}

		const bool bReplaceWhole = IsSingleRHIPipeline(Phase == ETransitionPhase::Begin ? Sources : Destinations);
		for (const auto& Entry : Entries)
		{
			const auto Transition = Describe(Entry);
			Entry.Identity.UpdateStates(bReplaceWhole, [&](FSubresourceState& State) {
				switch (Phase)
				{
				case ETransitionPhase::Full: State.Apply(Entry.After, Pipeline); break;
				case ETransitionPhase::Begin: State.BeginTransition(Pipeline, Transition); break;
				case ETransitionPhase::End: State.EndTransition(Pipeline); break;
				}
			});
		}
		return {};
	}

	uint64 FQueueReplay::MaxAwaited(FRHIQueueId Destination, FRHIQueueId Source) const
	{
		const auto To = std::ranges::find(Queues, Destination, &FOpQueueState::Queue);
		const auto From = std::ranges::find(Queues, Source, &FOpQueueState::Queue);
		return To == Queues.end() || From == Queues.end() ? 0 : To->MaxAwaitedFenceValues[From - Queues.begin()];
	}

	void FResourceIdentity::MarkUAVWrite(ERHIPipeline Pipeline) const
	{
		UpdateStates(false, [&](FSubresourceState& State) {
			State.States[PipelineIndex(Pipeline)].Current.Access = ERHIAccess::None;
		});
	}

	void FResourceIdentity::RecordTransition(ERHIPipeline Pipeline, uint64 FenceValue) const
	{
		UpdateStates(false, [&](FSubresourceState& State) {
			State.LastTransitionFences[PipelineIndex(Pipeline)] = FenceValue;
		});
	}

	bool FQueueReplay::Replay(FReplayQueue& Current, const FOperation& Op)
	{
		const auto Queue = Current.Queue;
		if (auto* Signal = std::get_if<FFenceSignal>(&Op))
		{
			auto& Fence = *Signal->Fence;
			RHI_VALIDATION_CHECKF(Queue == Fence.Source, "Wrong transition producer queue={} expected={}",
				Queue.Index, Fence.Source.Index);
			RHI_VALIDATION_CHECKF(!Fence.Value, "Repeated transition signal on queue={}", Queue.Index);
			Outstanding.insert(Signal->Fence);
			Fence.Value = ++Current.FenceValue;
			return true;
		}
		if (auto* Wait = std::get_if<FFenceWait>(&Op))
		{
			const auto& Fence = *Wait->Fence;
			RHI_VALIDATION_CHECKF(Queue == Fence.Destination, "Wrong transition consumer queue={} expected={}",
				Queue.Index, Fence.Destination.Index);
			if (!Fence.Value) return false;
			const auto Consumed = Outstanding.erase(Wait->Fence);
			RHI_VALIDATION_CHECKF(Consumed, "Repeated or foreign transition wait on queue={}", Queue.Index);
			const auto From = std::ranges::find(Queues, Fence.Source, &FOpQueueState::Queue);
			RHI_VALIDATION_CHECK(From != Queues.end());
			auto& Maximum = Current.MaxAwaitedFenceValues[From - Queues.begin()];
			Maximum = std::max(Maximum, Fence.Value);
			return true;
		}
		if (std::holds_alternative<FSubmissionStatus>(Op)) return true;
		if (auto* Publication = std::get_if<FSetTrackedAccess>(&Op))
		{
			const auto [Access, Pipelines] = Publication->Published;
			RHI_VALIDATION_CHECK(IsSingleRHIPipeline(Pipelines) || Pipelines == ERHIPipeline::All);
			const auto Valid = Publication->Identity.Validate(Access, Pipelines, EAccessCheck::Publication);
			RHI_VALIDATION_CHECKF(Valid, "Invalid access publication: {}", Valid.error());
		}
		else if (auto* Writes = std::get_if<FUAVWrites>(&Op))
		{
			RHI_VALIDATION_CHECK(Queues[PipelineIndex(Writes->Pipeline)].Queue == Queue);
			for (const auto& Identity : Writes->Resources.View())
			{
				const auto Valid = Identity.Validate(Writes->Access, Writes->Pipeline, EAccessCheck::Binding);
				RHI_VALIDATION_CHECKF(Valid, "{} pass={}: {}", Writes->Diagnostic.Operation, Writes->Diagnostic.Pass.ToString(), Valid.error());
			}
			for (const auto& Identity : Writes->Resources.View()) Identity.MarkUAVWrite(Writes->Pipeline);
		}
		else if (auto* Lifetime = std::get_if<FTransientLifetime>(&Op))
		{
			const auto Result = Lifetime->TryReplay(Queue == Queues[0].Queue ? ERHIPipeline::Graphics : ERHIPipeline::AsyncCompute);
			RHI_VALIDATION_CHECKF(Result, "Invalid transient lifetime queue={} before={} after={}: {}",
				Queue.Index, Lifetime->Before ? static_cast<const void*>(&Lifetime->Before->GetState()) : nullptr,
				Lifetime->After ? static_cast<const void*>(&Lifetime->After->GetState()) : nullptr, Result.error());
		}
		else if (auto* Transition = std::get_if<FTransition>(&Op))
		{
			const auto Pipeline = Transition->Pipeline;
			RHI_VALIDATION_CHECK(Queues[PipelineIndex(Pipeline)].Queue == Queue);
			// Only an explicit acquire can drop a remote participant. Preflight
			// the entire batch before consuming tokens or publishing any state.
			const auto Remote = Pipeline == ERHIPipeline::Graphics ? ERHIPipeline::AsyncCompute : ERHIPipeline::Graphics;
			if (Transition->Phase == ETransitionPhase::End && HasRHIPipeline(Transition->Sources, Remote)
				&& !HasRHIPipeline(Transition->Destinations, Remote))
			{
				const auto Slot = PipelineIndex(Remote);
				const auto Awaited = Current.MaxAwaitedFenceValues[Slot];
				for (const auto& Entry : Transition->Entries)
					Entry.Identity.VisitStates([&](const FSubresourceState& State, auto, uint32 Mip, uint32 Layer) {
						RHI_VALIDATION_CHECKF(State.LastTransitionFences[Slot] < Awaited,
							"Missing transition fence source={} destination={} last={} awaited={} mip={} layer={}",
							Queues[Slot].Queue.Index, Queue.Index, State.LastTransitionFences[Slot], Awaited, Mip, Layer);
					});
			}
			const auto Result = Transition->TryReplay();
			RHI_VALIDATION_CHECKF(Result, "Invalid transition: {} queue={} executing pipeline={}", Result.error(), Queue.Index, uint32(Pipeline));
			if (Transition->Phase != ETransitionPhase::Begin)
				for (const auto& Entry : Transition->Entries)
					Entry.Identity.RecordTransition(Pipeline, Current.FenceValue);
		}
		else
		{
			const auto& Use = std::get<FAssert>(Op);
			RHI_VALIDATION_CHECK(Queues[PipelineIndex(Use.Pipeline)].Queue == Queue);
			Use.Replay();
		}
		return true;
	}

	void FQueueReplay::Advance()
	{
		bool Progress;
		do
		{
			Progress = false;
			for (auto& State : Queues)
			{
				if (State.Pending().empty()) continue;
				for (auto& Op : State.Pending())
				{
					if (!Replay(State, Op)) break;
					Op.emplace<std::monostate>(); // Release owners even if the next wait stalls.
					++State.Cursor;
					Progress = true;
				}
				if (State.Pending().empty())
				{
					State.Operations.clear();
					State.Cursor = 0;
				}
			}
		} while (Progress);
	}

	void FQueueReplay::Submit(FOperationList List)
	{
		RHI_VALIDATION_CHECKF(!bAbandoned, "Cannot submit to an abandoned validation queue.");
		for (auto& Segment : List.Segments.View())
		{
			auto It = std::ranges::find(Queues, Segment.Queue, &FOpQueueState::Queue);
			RHI_VALIDATION_CHECKF(It != Queues.end(), "Unknown validation queue={}", Segment.Queue.Index);
			if (It->Pending().empty()) It->Operations = std::move(Segment.Operations);
			else It->Operations.append_range(Segment.Operations | std::views::as_rvalue);
			Advance();
		}
	}

	static auto DescribeDependency(const FOperation& Op) -> std::string
	{
		const auto& Fence = *std::get<FFenceWait>(Op).Fence;
		return std::format("{} source={} destination={}", static_cast<const void*>(&Fence),
			Fence.Source.Index, Fence.Destination.Index);
	}

	static bool Produces(const FOperation& Candidate, const FOperation& Blocker)
	{
		const auto* Signal = std::get_if<FFenceSignal>(&Candidate);
		return Signal && Signal->Fence == std::get<FFenceWait>(Blocker).Fence;
	}

	void FQueueReplay::CheckSubmission()
	{
		// A terminal native failure invalidates the device, including blocked
		// work. Never synthesize a signal to release a validation reference.
		const auto Failed = [](const FRHIGPUSyncPointRef& Point) {
			const auto State = Point.GetState();
			return State == ERHIGPUSubmissionState::Failed || State == ERHIGPUSubmissionState::DeviceLost;
		};
		Advance();
		auto Blocked = Queues | std::views::filter([](auto& State) { return !State.Pending().empty(); });
		// A logical wait can hide the failed submission at the end of its segment.
		for (auto& State : Blocked)
			for (const auto& Op : State.Pending())
				if (const auto* Status = std::get_if<FSubmissionStatus>(&Op); Status && Failed(Status->Point)) return Abandon();

		// If every stalled queue depends on another stalled queue, the
		// remaining finite set necessarily contains a cycle.
		for (auto& State : Blocked)
		{
			const auto& Head = State.Pending().front();
			const bool Found = std::ranges::any_of(Blocked, [&](auto& Other) {
				return std::ranges::any_of(Other.Pending(), [&](const auto& Op) { return Produces(Op, Head); });
			});
			RHI_VALIDATION_CHECKF(Found, "Missing producer queue={} dependency={}", State.Queue.Index, DescribeDependency(Head));
		}
		if (!Blocked.empty())
			RHI_VALIDATION_CHECKF(false, "Dependency cycle queue={} dependency={}", Blocked.front().Queue.Index,
				DescribeDependency(Blocked.front().Pending().front()));
	}

	void FQueueReplay::Drain()
	{
		CheckSubmission();
		if (!Outstanding.empty())
		{
			const auto& Fence = **Outstanding.begin();
			if (Fence.Resources)
			{
				const auto& Identity = Fence.Resources->Entries.front().Identity;
				if (const auto* Bytes = std::get_if<FResourceIdentity::FBuffer>(&Identity.Resource))
					RHI_VALIDATION_CHECKF(false, "Missing acquire source={} destination={} buffer={} offset={} size={}",
						Fence.Source.Index, Fence.Destination.Index, static_cast<const void*>(Bytes->Backing.GetReference()),
						Bytes->Offset, Bytes->Size);
				const auto& [Image, State, Range] = std::get<FResourceIdentity::FTexture>(Identity.Resource);
				RHI_VALIDATION_CHECKF(false, "Missing acquire source={} destination={} texture={} aspects={} mip={}+{} layer={}+{}",
					Fence.Source.Index, Fence.Destination.Index, static_cast<const void*>(Image.GetReference()),
					uint32(Range.Aspects), Range.FirstMip, Range.NumMips, Range.FirstArrayLayer, Range.NumArrayLayers);
			}
			RHI_VALIDATION_CHECKF(false, "Missing transition wait source={} destination={} value={}",
				Fence.Source.Index, Fence.Destination.Index, Fence.Value);
		}
	}

	void FQueueReplay::Abandon()
	{
		bAbandoned = true;
		Outstanding.clear();
		for (auto& State : Queues)
		{
			State.Operations.clear();
			State.Cursor = 0;
		}
	}
#endif
}

namespace Durin
{
	auto RHIPrivate::ResolveTransition(FRHITransitionInfo Info) -> FRHITransitionInfo
	{
		if (Info.ExpectedBefore != ERHIAccess::Tracked && Info.RequiredAfter != ERHIAccess::Tracked) return Info;
		const auto Published = Info.GetResource()->GetTrackedAccess();
		if (Info.ExpectedBefore == ERHIAccess::Tracked)
		{
			Info.ExpectedBefore = Published.Access;
			require(Published.Access != ERHIAccess::Discard && (Published.Access == ERHIAccess::None || Published.Pipelines != ERHIPipeline::None));
		}
		if (Info.RequiredAfter == ERHIAccess::Tracked) Info.RequiredAfter = Published.Access;
		require(Info.ExpectedBefore != ERHIAccess::Tracked && Info.RequiredAfter != ERHIAccess::Tracked
			&& Info.RequiredAfter != ERHIAccess::None && Info.RequiredAfter != ERHIAccess::Discard);
		// Recording checked the ranges. Only tracked access can change at replay.
		if (Info.Buffer) require(ValidateBufferTransition(Info));
		else require(ValidateTextureTransition(Info));
		return Info;
	}

	auto RHIPrivate::ResolveTransitions(std::span<const FRHITransitionInfo> Infos) -> std::vector<FRHITransitionInfo>
	{
		std::vector<FRHITransitionInfo> Resolved;
		if (std::ranges::any_of(Infos, [](const auto& Info) {
			return Info.ExpectedBefore == ERHIAccess::Tracked || Info.RequiredAfter == ERHIAccess::Tracked;
		}))
		{
			Resolved.reserve(Infos.size());
			for (const auto& Info : Infos) Resolved.push_back(ResolveTransition(Info));
		}
		return Resolved;
	}

#if ENABLE_RHI_VALIDATION
	void RHIValidation::SetAccess(const FRHIResourceRange& Resource, ERHIAccess Access, ERHIPipeline Pipeline)
	{
		if (!IsEnabled()) return;
		if (Resource.Buffer) Resource.Buffer->GetValidationState().Apply(Access, Pipeline);
		else Resource.Texture->GetValidationState().Apply(Resource.Range, Access, Pipeline);
	}
#endif

	void IRHIComputeContext::RHISetTrackedAccess(std::span<const FRHITrackedAccessInfo> Infos)
	{
		for (const auto& Info : Infos) PublishTrackedAccess(Info);
	}
}
