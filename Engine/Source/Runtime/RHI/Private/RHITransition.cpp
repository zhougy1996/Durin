#include "Backend/RHIValidation.h"
#include "Backend/RHICompletionBackend.h"
#include "Backend/RHITransitionResolution.h"
#include "Experimental/RHITransition.h"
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
		if (SrcPipelines == DstPipelines)
			return IsSingleRHIPipeline(SrcPipelines)
				&& ResolveRHIPipelines(SrcPipelines, Queues.HasIndependentComputeQueue()) == SrcPipelines;
		if (!Queues.bResourceHandoffs || !Queues.HasIndependentComputeQueue()) return false;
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
		: Description{ResolveRHIPipelines(InDesc.SrcPipelines, Queues.HasIndependentComputeQueue()),
			ResolveRHIPipelines(InDesc.DstPipelines, Queues.HasIndependentComputeQueue()), std::move(InDesc.Infos)}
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

	auto FBufferState::Validate(ERHIAccess Expected, ERHIAccess& OutTracked,
		EAccessCheck Mode, ERHIPipeline Pipelines) const -> bool
	{
		OutTracked = State.Access;
		// Raster storage descriptors do not distinguish SRV and UAV usage.
		return MatchesPipelines(State.Pipelines, Pipelines, Mode)
			&& (Expected == ERHIAccess::Discard || MatchesAccess(State.Access, Expected, Mode, ReadMask));
	}

	FTextureState::FTextureState(uint32 NumMips, uint32 NumLayers)
		: MipCount(NumMips), LayerCount(NumLayers), States(static_cast<size_t>(NumMips) * NumLayers * 3)
	{
		check(NumMips > 0 && NumLayers > 0);
	}

	auto FTextureState::GetIndex(ERHITextureAspect Aspect, uint32 Mip, uint32 Layer) const -> size_t
	{
		uint32 Plane = Aspect == ERHITextureAspect::Color ? 0 : Aspect == ERHITextureAspect::Depth ? 1 : 2;
		return (static_cast<size_t>(Plane) * LayerCount + Layer) * MipCount + Mip;
	}

	auto FTextureState::Get(ERHITextureAspect Aspect, uint32 Mip, uint32 Layer) const -> ERHIAccess
	{
		return States[GetIndex(Aspect, Mip, Layer)].Access;
	}

	auto FTextureState::Validate(const FRHITextureSubresourceRange& Range,
		ERHIAccess Expected, ERHIAccess& OutTracked, EAccessCheck Mode, ERHIPipeline Pipelines) const -> bool
	{
		bool bFound = false;
		bool bValid = true;
		ForEachAspect(Range.Aspects, [&](ERHITextureAspect Aspect) {
			for (uint32 Layer = Range.FirstArrayLayer; Layer < Range.FirstArrayLayer + Range.NumArrayLayers; ++Layer)
				for (uint32 Mip = Range.FirstMip; Mip < Range.FirstMip + Range.NumMips; ++Mip)
				{
					const auto [Tracked, Mask] = States[GetIndex(Aspect, Mip, Layer)];
					if (!MatchesPipelines(Mask, Pipelines, Mode)) bValid = false;
					if (!bFound) { OutTracked = Tracked; bFound = true; }
					if (Expected != ERHIAccess::Discard
						&& !MatchesAccess(Tracked, Expected, Mode, SampledDepthRead | ERHIAccess::ComputeShaderRead))
						bValid = false;
				}
		});
		return bFound && bValid;
	}

	auto FTextureState::Apply(const FRHITextureSubresourceRange& Range, ERHIAccess Access, ERHIPipeline Pipelines) -> void
	{
		ForEachAspect(Range.Aspects, [&](ERHITextureAspect Aspect) {
			for (uint32 Layer = Range.FirstArrayLayer; Layer < Range.FirstArrayLayer + Range.NumArrayLayers; ++Layer)
				for (uint32 Mip = Range.FirstMip; Mip < Range.FirstMip + Range.NumMips; ++Mip)
				{
					States[GetIndex(Aspect, Mip, Layer)] = {Access, Pipelines};
				}
		});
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

	static auto ValidateUse(const FResourceIdentity& Identity, ERHIAccess Access, ERHIPipeline Pipeline,
		EAccessCheck Mode, bool bClosingSplit = false)
		-> std::expected<void, std::string>
	{
		const auto Blocks = [&](const FPendingSplit& Split) {
			// A discard write can detach a leased generation. Any write to the
			// same backing is still checked by the following access operation.
			if (Split.Sources != ERHIPipeline::None && Access == ERHIAccess::Discard && Pipeline == ERHIPipeline::None
				&& Mode == EAccessCheck::Rename) return false;
			return Pipeline == ERHIPipeline::None || EnumHasAnyFlags(Split.Blocked, Pipeline);
		};
		ERHIAccess Tracked{};
		if (const auto* Bytes = std::get_if<FResourceIdentity::FBuffer>(&Identity.Resource))
		{
			const auto& [Buffer, Offset, Size] = *Bytes;
			if (!Size || Offset > Buffer->GetSize() || Size > Buffer->GetSize() - Offset)
				return std::unexpected("Invalid buffer use range.");
			// A buffer that originally backed itself may now redirect to a new allocation.
			const auto& Tracker = Buffer->FRHIBuffer::GetValidationState();
			if (!bClosingSplit && std::ranges::any_of(Tracker.PendingSplits, Blocks))
				return std::unexpected("Buffer use overlaps an open split.");
			if (!Tracker.Validate(Access, Tracked, Mode, Pipeline))
				return std::unexpected(std::format("RHI buffer use mismatch: resource={}, offset={}, size={}, expected={}, tracked={}, pipeline={}.",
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
					"RHI texture use mismatch: resource={}, aspects={}, mip={}+{}, layer={}+{}, expected={}, tracked={}, pipeline={}.",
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

	void FResourceIdentity::Apply(ERHIAccess Access, ERHIPipeline Pipeline) const
	{
		if (const auto* Bytes = std::get_if<FBuffer>(&Resource))
			Bytes->Backing->FRHIBuffer::GetValidationState().Apply(Access, Pipeline);
		else
		{
			const auto& Texture = std::get<FTexture>(Resource);
			Texture.State->Apply(Texture.Range, Access, Pipeline);
		}
	}

	void FAssert::Replay() const
	{
		RHI_VALIDATION_CHECK(IsSingleRHIPipeline(Pipeline));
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
			return {Bytes->Backing->FRHIBuffer::GetValidationState().PendingSplits,
				FPendingSplit{Bytes->Offset, Bytes->Size, {}, Entry.Before, Entry.After, Entry.bDiscardContents}};
		const auto& Texture = std::get<FResourceIdentity::FTexture>(Entry.Identity.Resource);
		return {Texture.State->PendingSplits,
			FPendingSplit{0, 0, Texture.Range, Entry.Before, Entry.After, Entry.bDiscardContents}};
	}

	auto FTransition::TryReplay() const -> std::expected<void, std::string>
	{
		RHI_VALIDATION_CHECK(IsSingleRHIPipeline(Pipeline));
		const bool Fork = Destinations == ERHIPipeline::All;
		const bool Join = Sources == ERHIPipeline::All;
		// A fork opens one marker per reader. A join consumes both readers
		// together. Queue-local progress must not close the other stream.
		const bool Both = (Fork && Phase == ETransitionPhase::Begin) || (Join && Phase == ETransitionPhase::End);
		const std::array Roles{Both ? ERHIPipeline::Graphics : (Fork || Join ? Pipeline : ERHIPipeline::All),
			ERHIPipeline::AsyncCompute};
		const auto Participants = std::span(Roles).first(Both ? 2 : 1);
		bool Apply = Phase != ETransitionPhase::Begin;
		// Even an End must leave every marker intact if a later source fails.
		for (size_t Index = 0; Index < Entries.size(); ++Index)
		{
			const auto& Entry = Entries[Index];
			auto Expected = Entry.Before;
			if (Phase != ETransitionPhase::Full)
			{
				auto [Pending, Split] = SplitInfo(Entry);
				Split.Sources = Sources;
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
						// Only the first reader installs the shared state. The other
						// reader checks that state and removes its own marker.
						Split.Blocked = Pipeline == ERHIPipeline::Graphics ? ERHIPipeline::AsyncCompute : ERHIPipeline::Graphics;
						const bool First = std::ranges::contains(Pending, Split);
						if (Index && Apply != First) return std::unexpected("Inconsistent fork participants.");
						Apply = First;
						if (!First) Expected = Entry.After;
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
			const auto Source = Sources != ERHIPipeline::None && Phase == ETransitionPhase::Begin
				&& Expected != ERHIAccess::Discard && Expected != ERHIAccess::None ? Pipeline : ERHIPipeline::None;
			const auto Valid = ValidateUse(Entry.Identity, Expected, Source, EAccessCheck::Exact, Phase == ETransitionPhase::End);
			if (!Valid) return Valid;
		}
		for (const auto& Entry : Entries)
		{
			if (Phase != ETransitionPhase::Full)
			{
				auto [Pending, Split] = SplitInfo(Entry);
				Split.Sources = Sources;
				for (auto Role : Participants)
				{
					Split.Blocked = Role;
					if (Phase == ETransitionPhase::Begin) Pending.push_back(Split);
					else std::erase(Pending, Split);
				}
			}
			if (Apply) Entry.Identity.Apply(Entry.After, Fork ? Destinations : Pipeline);
		}
		return {};
	}

	uint64 FQueueReplay::MaxAwaited(FRHIQueueId Destination, FRHIQueueId Source) const
	{
		const auto It = std::ranges::find(Queues, Destination, &FOpQueueState::Queue);
		if (It == Queues.end()) return 0;
		const auto Value = It->Awaited.find(Source.Index);
		return Value == It->Awaited.end() ? 0 : Value->second;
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
			Fence.Value = ++Current.Sequence;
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
			auto& Maximum = Current.Awaited[Fence.Source.Index];
			Maximum = std::max(Maximum, Fence.Value);
			return true;
		}
		if (auto* Wait = std::get_if<FWait>(&Op))
		{
			const auto State = Wait->Point.GetState();
			if (State == ERHIGPUSubmissionState::Submitted || State == ERHIGPUSubmissionState::Complete)
				return true;
			return State == ERHIGPUSubmissionState::Pending && Observed.contains(Wait->Point.GetReference());
		}
		if (auto* Signal = std::get_if<FSignal>(&Op))
		{
			const auto& Point = Signal->Point;
			RHI_VALIDATION_CHECK(Point);
			const auto Producer = FRHIGPUSyncPointBackend::GetPoint(Point).Queue;
			RHI_VALIDATION_CHECKF(!FRHIGPUSyncPointBackend::IsRegistered(Point) || Producer == Queue,
				"Wrong producer queue={} expected={} signal={}", Queue.Index, Producer.Index,
				static_cast<const void*>(Point.GetReference()));
			const bool Inserted = Observed.emplace(Point.GetReference(), Point).second;
			RHI_VALIDATION_CHECKF(Inserted, "Repeated signal on queue={}", Queue.Index);
		}
		else if (auto* Publication = std::get_if<FSetTrackedAccess>(&Op))
		{
			const auto [Access, Pipelines] = Publication->Published;
			RHI_VALIDATION_CHECK(IsSingleRHIPipeline(Pipelines) || Pipelines == ERHIPipeline::All);
			const auto Valid = Publication->Identity.Validate(Access, Pipelines, EAccessCheck::Publication);
			RHI_VALIDATION_CHECKF(Valid, "Invalid access publication: {}", Valid.error());
		}
		else if (auto* Alias = std::get_if<FAliasingOverlap>(&Op))
		{
			if (Alias->Before)
				RHI_VALIDATION_CHECK(Alias->Before->Validate(ERHIAccess::Discard, ERHIPipeline::None));
			RHI_VALIDATION_CHECK(Alias->After.Validate(ERHIAccess::Discard, ERHIPipeline::None));
			if (Alias->Before) Alias->Before->Apply(ERHIAccess::None, ERHIPipeline::All);
			Alias->After.Apply(ERHIAccess::None, ERHIPipeline::All);
		}
		else if (auto* Transition = std::get_if<FTransition>(&Op))
		{
			const auto Result = Transition->TryReplay();
			RHI_VALIDATION_CHECKF(Result, "Invalid transition: {}", Result.error());
		}
		else
			std::get<FAssert>(Op).Replay();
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
		for (auto& Segment : List.Segments.View())
		{
			auto It = std::ranges::find(Queues, Segment.Queue, &FOpQueueState::Queue);
			if (It == Queues.end()) Queues.push_back({std::move(Segment)});
			else if (It->Pending().empty()) It->Operations = std::move(Segment.Operations);
			else It->Operations.append_range(Segment.Operations | std::views::as_rvalue);
			Advance();
		}
	}

	static auto NativePoint(const FOperation& Op) -> const FRHIGPUSyncPointRef*
	{
		if (const auto* Wait = std::get_if<FWait>(&Op)) return &Wait->Point;
		if (const auto* Signal = std::get_if<FSignal>(&Op)) return &Signal->Point;
		return nullptr;
	}

	static auto DescribeDependency(const FOperation& Op) -> std::string
	{
		if (const auto* Point = NativePoint(Op))
			return std::format("{} state={}", static_cast<const void*>(Point->GetReference()), uint32(Point->GetState()));
		const auto& Fence = *std::get<FFenceWait>(Op).Fence;
		return std::format("{} source={} destination={}", static_cast<const void*>(&Fence),
			Fence.Source.Index, Fence.Destination.Index);
	}

	static bool Produces(const FOperation& Candidate, const FOperation& Blocker)
	{
		if (const auto* Wait = std::get_if<FFenceWait>(&Blocker))
		{
			const auto* Signal = std::get_if<FFenceSignal>(&Candidate);
			return Signal && Signal->Fence == Wait->Fence;
		}
		if (const auto* Wait = std::get_if<FWait>(&Blocker))
		{
			const auto* Signal = std::get_if<FSignal>(&Candidate);
			return Signal && Signal->Point == Wait->Point;
		}
		return false;
	}

	void FQueueReplay::Drain(bool bIdle)
	{
		// A terminal native failure invalidates the device, including blocked
		// work. Never synthesize a signal to release a validation reference.
		const auto Failed = [](const FRHIGPUSyncPointRef& Point) {
			const auto State = Point.GetState();
			return State == ERHIGPUSubmissionState::Failed || State == ERHIGPUSubmissionState::DeviceLost;
		};
		// Native acceptance makes the one-shot signal independently observable.
		std::erase_if(Observed, [](const auto& Entry) {
			return Entry.second.GetState() != ERHIGPUSubmissionState::Pending || Entry.second->GetRefCount() == 1;
		});
		Advance();
		auto Blocked = Queues | std::views::filter([](auto& State) { return !State.Pending().empty(); });
		// A logical wait can hide the failed submission at the end of its segment.
		for (auto& State : Blocked)
			for (const auto& Op : State.Pending())
				if (const auto* Point = NativePoint(Op); Point && Failed(*Point)) return Abandon();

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
		if (bIdle && !Outstanding.empty())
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
		*this = {};
	}

	void FOperationList::Replay()
	{
		FQueueReplay Replay;
		Replay.Submit(std::move(*this));
		Replay.Drain(true);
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

	void RHIValidation::Commit(const FRHITransitionInfo& Info, ERHIPipeline Pipeline)
	{
		SetAccess(Info, Info.RequiredAfter, Pipeline);
	}
#endif

	void IRHIComputeContext::RHISetTrackedAccess(std::span<const FRHITrackedAccessInfo> Infos)
	{
		for (const auto& Info : Infos) PublishTrackedAccess(Info);
	}
}
