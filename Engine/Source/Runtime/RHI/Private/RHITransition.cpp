#include "Backend/RHIValidation.h"
#include "Backend/RHITransitionResolution.h"
#include "Experimental/RHITransition.h"
#include "RHIResources.h"
#include "RHIContext.h"

namespace Durin
{
#if ENABLE_RHI_VALIDATION
	bool RHIValidation::IsEnabled()
	{
		static const bool Enabled = [] {
			const char* Setting = std::getenv("DURIN_RHI_VALIDATION");
			return !Setting || std::string_view(Setting) != "off";
		}();
		return Enabled;
	}
#endif

	FRHITransition::FRHITransition(FRHITransitionDesc Desc)
		: Infos(std::move(Desc.Infos))
	{
		Owners.reserve(Infos.size());
		for (const auto& Info : Infos) Owners.emplace_back(Info.GetResource());
	}

	void FRHITransition::Resolve()
	{
		Resolved = RHIPrivate::ResolveTransitions(Infos);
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
		if (Mode == EAccessCheck::GraphicsStorage && Expected == ERHIAccess::GraphicsShaderRead)
		{
			if (State.Access == ERHIAccess::GraphicsShaderReadWrite)
				return MatchesPipelines(State.Pipelines, Pipelines, Mode);
			Mode = EAccessCheck::Binding;
		}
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
		ERHIAccess Tracked{};
		if (const auto* Bytes = std::get_if<FResourceIdentity::FBuffer>(&Identity.Resource))
		{
			const auto& [Buffer, Offset, Size] = *Bytes;
			if (!Size || Offset > Buffer->GetSize() || Size > Buffer->GetSize() - Offset)
				return std::unexpected("Invalid buffer use range.");
			// A buffer that originally backed itself may now redirect to a new allocation.
			const auto& Tracker = Buffer->FRHIBuffer::GetValidationState();
			if (!bClosingSplit && !Tracker.PendingSplits.empty())
				return std::unexpected("Buffer use overlaps an open split.");
			if (!Tracker.Validate(Access, Tracked, Mode, Pipeline))
				return std::unexpected(std::format("RHI buffer use mismatch: resource={}, offset={}, size={}, expected={}, tracked={}, pipeline={}.",
					static_cast<const void*>(Buffer.GetReference()), Offset, Size, uint32(Access), uint32(Tracked), uint32(Pipeline)));
		}
		else
		{
			const auto& [Image, State, Range] = std::get<FResourceIdentity::FTexture>(Identity.Resource);
			if (!State->Contains(Range)) return std::unexpected("Invalid texture use range.");
			if (!bClosingSplit && std::ranges::any_of(State->PendingSplits, [&](const auto& Split) { return Split.Overlaps(Range); }))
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
		const auto Result = Identity.Validate(Access, Pipeline, Mode);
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
		// Even an End must leave every marker intact if a later source fails.
		for (size_t Index = 0; Index < Entries.size(); ++Index)
		{
			const auto& Entry = Entries[Index];
			if (Phase != ETransitionPhase::Full)
			{
				const auto [Pending, Split] = SplitInfo(Entry);
				if (Phase == ETransitionPhase::End && !std::ranges::contains(Pending, Split))
					return std::unexpected(std::format("Split end does not match an open transition at index {}.", Index));
				// Handles that were distinct at creation can name one generation at execution.
				for (const auto& Prior : std::span(Entries).first(Index))
				{
					const auto [Other, Token] = SplitInfo(Prior);
					if (&Other == &Pending && (Split.Size ? Token.Overlaps(Split.Offset, Split.Size) : Token.Overlaps(Split.Range)))
						return std::unexpected(std::format("Overlapping split ranges at index {}.", Index));
				}
			}
			const auto Valid = ValidateUse(Entry.Identity, Entry.Before, ERHIPipeline::None, EAccessCheck::Exact,
				Phase == ETransitionPhase::End);
			if (!Valid) return Valid;
		}
		for (const auto& Entry : Entries)
		{
			if (Phase != ETransitionPhase::Full)
			{
				auto [Pending, Split] = SplitInfo(Entry);
				if (Phase == ETransitionPhase::Begin) Pending.push_back(Split);
				else std::erase(Pending, Split);
			}
			if (Phase != ETransitionPhase::Begin) Entry.Identity.Apply(Entry.After, Pipeline);
		}
		return {};
	}

	bool FOperationList::TryReplay()
	{
		for (auto It = Operations.begin(); It != Operations.end(); ++It)
		{
			if (auto* Wait = std::get_if<FWait>(&*It))
			{
				RHI_VALIDATION_CHECK(Wait->Fence);
				if (!Wait->Fence->bSignaled)
				{
					Operations.erase(Operations.begin(), It);
					return false;
				}
			}
			else if (auto* Signal = std::get_if<FSignal>(&*It))
			{
				RHI_VALIDATION_CHECK(Signal->Fence && !Signal->Fence->bSignaled);
				Signal->Fence->bSignaled = true;
			}
			else if (auto* Publication = std::get_if<FSetTrackedAccess>(&*It))
			{
				const auto [Access, Pipelines] = Publication->Published;
				RHI_VALIDATION_CHECK(IsSingleRHIPipeline(Pipelines) || Pipelines == ERHIPipeline::All);
				const auto Valid = Publication->Identity.Validate(Access, Pipelines, EAccessCheck::Publication);
				RHI_VALIDATION_CHECKF(Valid, "Invalid access publication: {}", Valid.error());
			}
			else if (auto* Alias = std::get_if<FAliasingOverlap>(&*It))
			{
				if (Alias->Before)
					RHI_VALIDATION_CHECK(Alias->Before->Validate(ERHIAccess::Discard, ERHIPipeline::None));
				RHI_VALIDATION_CHECK(Alias->After.Validate(ERHIAccess::Discard, ERHIPipeline::None));
				if (Alias->Before) Alias->Before->Apply(ERHIAccess::None, ERHIPipeline::All);
				Alias->After.Apply(ERHIAccess::None, ERHIPipeline::All);
			}
			else if (auto* Transition = std::get_if<FTransition>(&*It))
			{
				const auto Result = Transition->TryReplay();
				RHI_VALIDATION_CHECKF(Result, "Invalid transition: {}", Result.error());
			}
			else
				std::get<FAssert>(*It).Replay();
		}
		Operations.clear();
		return true;
	}

	void FOperationList::Replay()
	{
		const bool Complete = TryReplay();
		RHI_VALIDATION_CHECKF(Complete, "Unresolved validation wait at ordered replay.");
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
