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
		if (!Queues.bResourceHandoffs || !Async) return false;
		if (std::ranges::any_of(Infos, [](const auto& Info) { return Info.Buffer && !Info.IsWholeResource(); }))
			return false;
		if (IsSingleRHIPipeline(SrcPipelines) && IsSingleRHIPipeline(DstPipelines)) return true;

		// Both roles can share reads only inside one ownership domain.
		const bool Fork = DstPipelines == ERHIPipeline::All && IsSingleRHIPipeline(SrcPipelines);
		const bool Join = SrcPipelines == ERHIPipeline::All && IsSingleRHIPipeline(DstPipelines);
		if (!Fork && !Join) return false;
		const auto Graphics = std::ranges::find(Queues.Queues, Queues.Graphics, &FRHIQueueInfo::Id);
		const auto Compute = std::ranges::find(Queues.Queues, Queues.Compute, &FRHIQueueInfo::Id);
		return Graphics != Queues.Queues.end() && Compute != Queues.Queues.end()
			&& Graphics->OwnershipDomain == Compute->OwnershipDomain
			&& std::ranges::all_of(Infos, [Fork](const auto& Info) {
				if (!Fork && Info.bDiscardContents) return false;
				const auto Access = Fork ? Info.RequiredAfter : Info.ExpectedBefore;
				return Access == ERHIAccess::TransferRead
					|| Access == (ERHIAccess::GraphicsShaderRead | ERHIAccess::ComputeShaderRead)
					|| Access == (ERHIAccess::GraphicsUniformRead | ERHIAccess::ComputeUniformRead);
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

	bool FSubresourceState::Validate(ERHIAccess Expected, ERHIAccess& Tracked, EAccessCheck Mode,
		ERHIPipeline RequiredPipelines, ERHIAccess AllowedReads) const
	{
		Tracked = Access[RequiredPipelines == ERHIPipeline::AsyncCompute ? 1 : 0];
#if ENABLE_RHI_VALIDATION
		if (Mode == EAccessCheck::Binding && bUAVWritten) return false;
#endif
		if (!MatchesPipelines(Pipelines, RequiredPipelines, Mode)) return false;
		if (Expected == ERHIAccess::Discard) return true;
		if (!MatchesAccess(Tracked, Expected, Mode, AllowedReads)) return false;
		return IsSingleRHIPipeline(RequiredPipelines) || MatchesAccess(Access[1], Expected, Mode, AllowedReads);
	}

	void FSubresourceState::Apply(ERHIAccess After, ERHIPipeline Target, ERHIPipeline Participant)
	{
#if ENABLE_RHI_VALIDATION
		bUAVWritten = false;
#endif
		Pipelines = Target;
		if (Participant == ERHIPipeline::None) Access.fill(After);
		else
		{
			check(Target == ERHIPipeline::All && IsSingleRHIPipeline(Participant));
			Access[Participant == ERHIPipeline::Graphics ? 0 : 1] = After;
		}
	}

	bool FBufferState::Validate(ERHIAccess Expected, ERHIAccess& OutTracked,
		EAccessCheck Mode, ERHIPipeline Pipelines) const
	{
		return Whole.Validate(Expected, OutTracked, Mode, Pipelines, ReadMask);
	}

	void FBufferState::Apply(ERHIAccess Access, ERHIPipeline Pipelines, ERHIPipeline Participant)
	{
		Whole.Apply(Access, Pipelines, Participant);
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
		return (States.empty() ? Whole : States[GetIndex(Aspect, Mip, Layer)]).Access[0];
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
		ERHIPipeline Pipelines, ERHIPipeline Participant)
	{
		check(Contains(Range));
		if (States.empty() && Range != FullRange)
		{
			auto Updated = Whole;
			Updated.Apply(Access, Pipelines, Participant);
			if (Updated == Whole) return;
		}
		// An independent fork End cannot overwrite the other reader.
		if (Range == FullRange && Participant == ERHIPipeline::None && !States.empty())
		{
			Whole.LastTransitionFences = {};
			for (const auto& State : States)
				for (size_t Slot = 0; Slot < Whole.LastTransitionFences.size(); ++Slot)
					Whole.LastTransitionFences[Slot] = std::max(Whole.LastTransitionFences[Slot], State.LastTransitionFences[Slot]);
			States.clear();
		}
		ExpandForWrite(Range);
		Visit(*this, Range, [&](FSubresourceState& State, auto...) { State.Apply(Access, Pipelines, Participant); });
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
		: FResourceIdentity(Range.Buffer ? FResourceIdentity(Range.Buffer, Range.Offset, Range.Size)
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
		if ((Previous && !Previous->PendingSplits.empty()) || (Next && !Next->PendingSplits.empty()))
			return std::unexpected("Transient barrier overlaps an open split.");
		if (Previous)
		{
			if (Previous->Lifetime != ELifetime::Acquired)
				return std::unexpected("Transient discard without acquire or stale alias source.");
			bool Joined = true;
			Before->VisitStates([&](const FSubresourceState& State, auto...) {
				Joined &= State.Pipelines == ERHIPipeline::None || State.Pipelines == Pipeline;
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

	static auto ValidateUse(const FResourceIdentity& Identity, ERHIAccess Access, ERHIPipeline Pipeline,
		EAccessCheck Mode, bool bClosingSplit = false)
		-> std::expected<void, std::string>
	{
		const auto& Generation = Identity.GetState();
		if (Generation.Lifetime == FResourceState::ELifetime::Discarded)
		{
			const auto Range = std::visit([](const auto& Part) {
				if constexpr (requires { Part.Range; })
					return std::format("aspects={} mip={}+{} layer={}+{}", uint32(Part.Range.Aspects),
						Part.Range.FirstMip, Part.Range.NumMips, Part.Range.FirstArrayLayer, Part.Range.NumArrayLayers);
				else return std::format("offset={} size={}", Part.Offset, Part.Size);
			}, Identity.Resource);
			return std::unexpected(std::format("Transient use outside acquire/discard: generation={} {} pipeline={} access={}.",
				static_cast<const void*>(&Generation), Range, uint32(Pipeline), uint32(Access)));
		}
		const auto Blocks = [&](const FPendingSplit& Split) {
			// A discard write can detach a leased generation. Any write to the
			// same backing is still checked by the following access operation.
			if (Split.Sources != Split.Destinations && Access == ERHIAccess::Discard && Pipeline == ERHIPipeline::None
				&& Mode == EAccessCheck::Rename) return false;
			return Pipeline == ERHIPipeline::None || EnumHasAnyFlags(Split.Blocked, Pipeline);
		};
		const auto Failure = [&](const char* Mismatch) {
			if (Mode != EAccessCheck::Binding) return Mismatch;
			bool NeedsBarrier = false;
			Identity.VisitStates([&](const FSubresourceState& State, auto...) { NeedsBarrier |= State.bUAVWritten; });
			return NeedsBarrier ? "Missing UAV barrier" : Mismatch;
		};
		ERHIAccess Tracked{};
		if (const auto* Bytes = std::get_if<FResourceIdentity::FBuffer>(&Identity.Resource))
		{
			const auto& [Buffer, Offset, Size] = *Bytes;
			if (!Size || Offset > Buffer->GetSize() || Size > Buffer->GetSize() - Offset)
				return std::unexpected("Invalid buffer use range.");
			// A buffer that originally backed itself may now redirect to a new allocation.
			const auto& Tracker = Generation;
			if (!bClosingSplit && std::ranges::any_of(Tracker.PendingSplits, Blocks))
				return std::unexpected("Buffer use overlaps an open split.");
			if (!Tracker.Whole.Validate(Access, Tracked, Mode, Pipeline, ReadMask))
				return std::unexpected(std::format("{}: resource={}, offset={}, size={}, expected={}, tracked={}, pipeline={}.",
					Failure("RHI buffer use mismatch"),
					static_cast<const void*>(Buffer.GetReference()), Offset, Size, uint32(Access), uint32(Tracked), uint32(Pipeline)));
		}
		else
		{
			const auto& [Image, State, Range] = std::get<FResourceIdentity::FTexture>(Identity.Resource);
			if (!State->Contains(Range)) return std::unexpected("Invalid texture use range.");
			if (!bClosingSplit && std::ranges::any_of(State->PendingSplits, [&](const auto& Split) { return Blocks(Split) && Split.Overlaps(Range); }))
				return std::unexpected("Texture use overlaps an open split.");
			if (!State->Validate(Range, Access, Tracked, Mode, Pipeline))
				return std::unexpected(std::format(
					"{}: resource={}, aspects={}, mip={}+{}, layer={}+{}, expected={}, tracked={}, pipeline={}.",
					Failure("RHI texture use mismatch"),
					static_cast<const void*>(Image.GetReference()), uint32(Range.Aspects), Range.FirstMip,
					Range.NumMips, Range.FirstArrayLayer, Range.NumArrayLayers, uint32(Access), uint32(Tracked), uint32(Pipeline)));
		}
		return {};
	}

	auto FResourceIdentity::Validate(ERHIAccess Access, ERHIPipeline Pipeline, EAccessCheck Mode) const
		-> std::expected<void, std::string>
	{
		return ValidateUse(*this, Access, Pipeline, Mode);
	}

	auto FResourceIdentity::GetState() const -> FResourceState&
	{
		if (const auto* Bytes = std::get_if<FBuffer>(&Resource))
			return Bytes->Backing->GetBackingState();
		return *std::get<FTexture>(Resource).State;
	}

	void FResourceIdentity::Apply(ERHIAccess Access, ERHIPipeline Pipeline, ERHIPipeline Participant) const
	{
		if (const auto* Texture = std::get_if<FTexture>(&Resource))
			Texture->State->Apply(Texture->Range, Access, Pipeline, Participant);
		else
			GetState().Whole.Apply(Access, Pipeline, Participant);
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
						RHI_VALIDATION_CHECKF(Buffer->Backing != Other->Backing || Prior.After == Info.RequiredAfter,
							"Conflicting buffer access: resource={}, offset={}, size={}.",
							static_cast<const void*>(Buffer->Backing.GetReference()), Info.Offset, Info.Size);
			Batch.Entries.push_back({std::move(Identity), Info.ExpectedBefore, Info.RequiredAfter, Info.bDiscardContents});
		}
		return Batch;
	}

	static auto SplitInfo(const FTransition::FEntry& Entry)
		-> std::pair<std::vector<FPendingSplit>&, FPendingSplit>
	{
		if (const auto* Bytes = std::get_if<FResourceIdentity::FBuffer>(&Entry.Identity.Resource))
			return {Entry.Identity.GetState().PendingSplits,
				FPendingSplit{Bytes->Offset, Bytes->Size, {}, Entry.Before, Entry.After, Entry.bDiscardContents}};
		const auto& Texture = std::get<FResourceIdentity::FTexture>(Entry.Identity.Resource);
		return {Texture.State->PendingSplits,
			FPendingSplit{0, 0, Texture.Range, Entry.Before, Entry.After, Entry.bDiscardContents}};
	}

	auto FTransition::TryReplay() const -> std::expected<void, std::string>
	{
		RHI_VALIDATION_CHECK(IsSingleRHIPipeline(Pipeline));
		if (!HasRHIPipeline(Phase == ETransitionPhase::End ? Destinations : Sources, Pipeline)
			|| (Phase == ETransitionPhase::Full && (Sources != Pipeline || Destinations != Pipeline))
			|| (Sources == ERHIPipeline::All && Destinations == ERHIPipeline::All))
			return std::unexpected("Invalid transition pipeline participation.");
		const bool Fork = Destinations == ERHIPipeline::All;
		const bool Join = Sources == ERHIPipeline::All;
		// A fork opens one marker per reader. A join consumes both readers
		// together. Queue-local progress must not close the other stream.
		const bool Both = (Fork && Phase == ETransitionPhase::Begin) || (Join && Phase == ETransitionPhase::End);
		const std::array Roles{Both ? ERHIPipeline::Graphics : (Fork || Join ? Pipeline : ERHIPipeline::All),
			ERHIPipeline::AsyncCompute};
		const auto Participants = std::span(Roles).first(Both ? 2 : 1);
		// Even an End must leave every marker intact if a later source fails.
		for (size_t Index = 0; Index < Entries.size(); ++Index)
		{
			const auto& Entry = Entries[Index];
			auto Source = Phase == ETransitionPhase::Begin
				&& Entry.Before != ERHIAccess::Discard && Entry.Before != ERHIAccess::None ? Pipeline : ERHIPipeline::None;
			if (Phase != ETransitionPhase::Full)
			{
				auto [Pending, Split] = SplitInfo(Entry);
				Split.Sources = Sources;
				Split.Destinations = Destinations;
				if (Phase == ETransitionPhase::End)
				{
					for (auto Role : Participants)
					{
						Split.Blocked = Role;
						if (!std::ranges::contains(Pending, Split))
							return std::unexpected(std::format("Split end does not match an open transition at index {}.", Index));
					}
					if (Fork)
					{
						// The first End checks the replicated source. Once the other
						// reader has acquired, only this role still has the old access.
						Split.Blocked = Pipeline == ERHIPipeline::Graphics ? ERHIPipeline::AsyncCompute : ERHIPipeline::Graphics;
						if (!std::ranges::contains(Pending, Split)) Source = Pipeline;
					}
				}
				// Handles that were distinct at creation can name one generation at execution.
				for (const auto& Prior : std::span(Entries).first(Index))
				{
					const auto [Other, Token] = SplitInfo(Prior);
					if (&Other == &Pending && (Split.Size ? Token.Overlaps(Split.Offset, Split.Size) : Token.Overlaps(Split.Range)))
						return std::unexpected(std::format("Overlapping split ranges at index {}.", Index));
				}
			}
			const auto Valid = ValidateUse(Entry.Identity, Entry.Before, Source, EAccessCheck::Exact, Phase == ETransitionPhase::End);
			if (!Valid) return Valid;
			// Discard skips the content check, never an active participant.
			// The first use after creation or alias reset has no previous owner.
			if (Phase != ETransitionPhase::End)
			{
				std::expected<void, std::string> Result;
				Entry.Identity.VisitStates([&](const FSubresourceState& State, auto, uint32 Mip, uint32 Layer) {
					if (Result && State.Pipelines != Sources
						&& (Join || State.Access[0] != ERHIAccess::None || State.Access[1] != ERHIAccess::None))
						Result = std::unexpected(std::format(
							"Transition source pipelines mismatch: active={} declared={} mip={} layer={}.",
							uint32(State.Pipelines), uint32(Sources), Mip, Layer));
				});
				if (!Result) return Result;
			}
		}
		for (const auto& Entry : Entries)
		{
			if (Phase != ETransitionPhase::Full)
			{
				auto [Pending, Split] = SplitInfo(Entry);
				Split.Sources = Sources;
				Split.Destinations = Destinations;
				for (auto Role : Participants)
				{
					Split.Blocked = Role;
					if (Phase == ETransitionPhase::Begin) Pending.push_back(Split);
					else std::erase(Pending, Split);
				}
			}
			if (Phase != ETransitionPhase::Begin)
				Entry.Identity.Apply(Entry.After, Fork ? Destinations : Pipeline, Fork ? Pipeline : ERHIPipeline::None);
		}
		return {};
	}

	uint64 FQueueReplay::MaxAwaited(FRHIQueueId Destination, FRHIQueueId Source) const
	{
		const auto To = std::ranges::find(Queues, Destination, &FOpQueueState::Queue);
		const auto From = std::ranges::find(Queues, Source, &FOpQueueState::Queue);
		return To == Queues.end() || From == Queues.end() ? 0 : To->MaxAwaitedFenceValues[From - Queues.begin()];
	}

	static size_t PipelineIndex(ERHIPipeline Pipeline)
	{
		RHI_VALIDATION_CHECK(IsSingleRHIPipeline(Pipeline));
		return Pipeline == ERHIPipeline::Graphics ? 0 : 1;
	}

	void FResourceIdentity::MarkUAVWrite() const
	{
		if (const auto* Image = std::get_if<FTexture>(&Resource))
		{
			Image->State->ExpandForWrite(Image->Range);
			FTextureState::Visit(*Image->State, Image->Range, [](FSubresourceState& Part, auto...) { Part.bUAVWritten = true; });
		}
		else GetState().Whole.bUAVWritten = true;
	}

	void FResourceIdentity::RecordTransition(ERHIPipeline Pipeline, uint64 FenceValue) const
	{
		const auto Slot = PipelineIndex(Pipeline);
		if (const auto* Image = std::get_if<FTexture>(&Resource))
		{
			auto& Texture = *Image->State;
			if (Texture.States.empty() && Texture.Whole.LastTransitionFences[Slot] == FenceValue) return;
			Texture.ExpandForWrite(Image->Range);
			FTextureState::Visit(Texture, Image->Range, [&](FSubresourceState& Part, auto...) {
				Part.LastTransitionFences[Slot] = FenceValue;
			});
		}
		else GetState().Whole.LastTransitionFences[Slot] = FenceValue;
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
			for (const auto& Identity : Writes->Resources.View()) Identity.MarkUAVWrite();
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
