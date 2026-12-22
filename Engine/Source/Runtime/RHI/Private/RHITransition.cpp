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

	FBufferState::FBufferState(uint64 Size)
		: Intervals{{0, Size, ERHIAccess::None}}
	{
		check(Size > 0);
	}

	auto FBufferState::Validate(uint64 Offset, uint64 Size,
		ERHIAccess Expected, ERHIAccess& OutTracked, EAccessCheck Mode, ERHIPipeline Pipelines) const -> bool
	{
		bool bFound = false;
		for (const FInterval& Interval : Intervals)
		{
			if (Interval.Offset >= Offset + Size || Offset >= Interval.Offset + Interval.Size) continue;
			if (!bFound) { OutTracked = Interval.Access; bFound = true; }
			if (!MatchesPipelines(Interval.Pipelines, Pipelines, Mode)) return false;
			if (Expected != ERHIAccess::Discard && !MatchesAccess(Interval.Access, Expected, Mode, ReadMask)) return false;
		}
		return bFound;
	}

	auto FBufferState::Apply(uint64 Offset, uint64 Size, ERHIAccess Access, ERHIPipeline Pipelines) -> void
	{
		Update(Intervals, Offset, Size, Access, Pipelines);
	}

	void FBufferState::Update(std::vector<FInterval>& Ranges, uint64 Offset, uint64 Size, ERHIAccess Access, ERHIPipeline Pipelines)
	{
		std::vector<FInterval> Result;
		for (const FInterval& Interval : Ranges)
		{
			const uint64 End = Interval.Offset + Interval.Size;
			const uint64 UpdateEnd = Offset + Size;
			if (End <= Offset || Interval.Offset >= UpdateEnd) { Result.push_back(Interval); continue; }
			if (Interval.Offset < Offset) Result.push_back({Interval.Offset, Offset - Interval.Offset, Interval.Access, Interval.Pipelines});
			Result.push_back({std::max(Interval.Offset, Offset), std::min(End, UpdateEnd) - std::max(Interval.Offset, Offset), Access, Pipelines});
			if (End > UpdateEnd) Result.push_back({UpdateEnd, End - UpdateEnd, Interval.Access, Interval.Pipelines});
		}
		Ranges.clear();
		for (const FInterval& Interval : Result)
		{
			if (!Ranges.empty() && Ranges.back().Access == Interval.Access && Ranges.back().Pipelines == Interval.Pipelines
				&& Ranges.back().Offset + Ranges.back().Size == Interval.Offset)
				Ranges.back().Size += Interval.Size;
			else Ranges.push_back(Interval);
		}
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
	static auto Pending(const FRHIResourceRange& Resource) -> std::vector<FRHIResourceRange>&
	{
		return Resource.Buffer ? Resource.Buffer->GetValidationState().PendingSplits
			: Resource.Texture->GetValidationState().PendingSplits;
	}

	static bool IsPending(const FRHIResourceRange& Resource)
	{
		return std::ranges::any_of(Pending(Resource), [&](const auto& Range) { return Resource.Overlaps(Range); });
	}

	void BeginSplit(std::span<const FRHITransitionInfo> Infos)
	{
		if (!IsEnabled()) return;
		for (const auto& Info : Infos) RHI_VALIDATION_CHECK(!IsPending(Info));
		for (const auto& Info : Infos) Pending(Info).push_back(Info);
	}

	void EndSplit(std::span<const FRHITransitionInfo> Infos)
	{
		if (!IsEnabled()) return;
		for (const auto& Info : Infos) RHI_VALIDATION_CHECK(std::ranges::contains(Pending(Info), static_cast<const FRHIResourceRange&>(Info)));
		for (const auto& Info : Infos) std::erase(Pending(Info), static_cast<const FRHIResourceRange&>(Info));
	}

	auto FOperation::Validate() const -> std::expected<void, std::string>
	{
		if (!IsSingleRHIPipeline(Pipeline)) return std::unexpected("Resource use requires a single executing pipeline.");
		ERHIAccess Tracked{};
		if (const auto* Bytes = std::get_if<FBufferUse>(&Use))
		{
			const auto& [Buffer, Offset, Size, Access, Mode] = *Bytes;
			if (!Buffer || !Size || Offset > Buffer->GetSize() || Size > Buffer->GetSize() - Offset)
				return std::unexpected("Invalid buffer use range.");
			const auto& Tracker = Buffer->GetValidationState();
			for (const auto& Range : Tracker.PendingSplits)
				if (Range.Overlaps({Range.Buffer, Offset, Size}))
					return std::unexpected("Buffer use overlaps an open split.");
			if (!Tracker.Validate(Offset, Size, Access, Tracked, Mode, Pipeline))
				return std::unexpected(std::format("RHI buffer use mismatch: resource={}, offset={}, size={}, expected={}, tracked={}, pipeline={}.",
					static_cast<const void*>(Buffer.GetReference()), Offset, Size, uint32(Access), uint32(Tracked), uint32(Pipeline)));
		}
		else
		{
			const auto& [Image, Range, Access, Mode] = std::get<FTextureUse>(Use);
			if (!Image || !Range.NumMips || !Range.NumArrayLayers || Range.FirstMip >= Image->GetNumMips()
				|| Range.NumMips > Image->GetNumMips() - Range.FirstMip || Range.FirstArrayLayer >= Image->GetArraySize()
				|| Range.NumArrayLayers > Image->GetArraySize() - Range.FirstArrayLayer)
				return std::unexpected("Invalid texture use range.");
			const auto& Tracker = Image->GetValidationState();
			for (const auto& Split : Tracker.PendingSplits)
				if (Split.Overlaps({Split.Texture, Range}))
					return std::unexpected("Texture use overlaps an open split.");
			if (!Tracker.Validate(Range, Access, Tracked, Mode, Pipeline))
				return std::unexpected(std::format(
					"RHI texture use mismatch: resource={}, aspects={}, mip={}+{}, layer={}+{}, expected={}, tracked={}, pipeline={}.",
					static_cast<const void*>(Image.GetReference()), uint32(Range.Aspects), Range.FirstMip,
					Range.NumMips, Range.FirstArrayLayer, Range.NumArrayLayers, uint32(Access), uint32(Tracked), uint32(Pipeline)));
		}
		return {};
	}

	void FOperation::Replay() const
	{
		const auto Result = Validate();
		if (!Result && CopyRegion != UINT32_MAX)
		{
			const auto Access = std::visit([](const auto& Entry) { return Entry.Access; }, Use);
			RHI_VALIDATION_CHECKF(false, "Copy {} region {}: {}", Access == ERHIAccess::TransferRead ? "source" : "destination",
				CopyRegion, Result.error());
		}
		if (!Result && Diagnostic.Operation)
			RHI_VALIDATION_CHECKF(false, "{} pass={}: {}", Diagnostic.Operation, Diagnostic.Pass.ToString(), Result.error());
		RHI_VALIDATION_CHECKF(Result, "{}", Result.error());
	}

	void Replay(std::vector<FOperation>& Ops)
	{
		for (const auto& Op : Ops) Op.Replay();
		Ops.clear();
	}
#endif
}

namespace Durin
{
#if ENABLE_RHI_VALIDATION
	void IRHIComputeContext::ValidateAccess(RHIValidation::FUse Use, uint32 CopyRegion)
	{
		RHIValidation::FOperation Op{std::move(Use), GetPipeline(), CopyRegion};
		Op.Diagnostic = ValidationDiagnostic;
		if (ValidationTracker) ValidationTracker->AddOp(std::move(Op));
		else Op.Replay();
	}
#endif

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
	auto RHIValidation::CheckTransition(const FRHITransitionInfo& Info, ERHIPipeline Pipelines) -> std::expected<void, std::string>
	{
		if (!IsEnabled()) return {};
		if (IsPending(Info)) return std::unexpected("Transition overlaps an open split.");
		const auto Mode = Pipelines == ERHIPipeline::None ? EAccessCheck::Exact : EAccessCheck::Publication;
		ERHIAccess Tracked{};
		if (Info.Buffer)
		{
			if (!Info.Buffer->GetValidationState().Validate(Info.Offset, Info.Size, Info.ExpectedBefore, Tracked, Mode, Pipelines))
				return std::unexpected(std::format("RHI buffer transition state mismatch: resource={}, offset={}, size={}, expected={}, tracked={}.",
					static_cast<const void*>(Info.Buffer), Info.Offset, Info.Size, uint32(Info.ExpectedBefore), uint32(Tracked)));
		}
		else if (!Info.Texture->GetValidationState().Validate(Info.Range, Info.ExpectedBefore, Tracked, Mode, Pipelines))
			return std::unexpected(std::format("RHI texture transition state mismatch: resource={}, mip={}+{}, layer={}+{}, expected={}, tracked={}.",
				static_cast<const void*>(Info.Texture), Info.Range.FirstMip, Info.Range.NumMips, Info.Range.FirstArrayLayer,
				Info.Range.NumArrayLayers, uint32(Info.ExpectedBefore), uint32(Tracked)));
		return {};
	}

	void RHIValidation::SetAccess(const FRHIResourceRange& Resource, ERHIAccess Access, ERHIPipeline Pipeline)
	{
		if (!IsEnabled()) return;
		if (Resource.Buffer) Resource.Buffer->GetValidationState().Apply(Resource.Offset, Resource.Size, Access, Pipeline);
		else Resource.Texture->GetValidationState().Apply(Resource.Range, Access, Pipeline);
	}

	void RHIValidation::Commit(const FRHITransitionInfo& Info, ERHIPipeline Pipeline)
	{
		SetAccess(Info, Info.RequiredAfter, Pipeline);
	}
#endif

	void IRHIComputeContext::RHISetTrackedAccess(std::span<const FRHITrackedAccessInfo> Infos)
	{
#if ENABLE_RHI_VALIDATION
		if (RHIValidation::IsEnabled())
		{
			for (const auto& Info : Infos)
			{
				RHI_VALIDATION_CHECKF(IsSingleRHIPipeline(Info.Pipelines) || Info.Pipelines == ERHIPipeline::All,
					"Invalid access publication pipeline mask.");
				const auto Whole = Info.Resource->GetResourceType() == ERHIResourceType::Buffer
					? FRHITransitionInfo::Whole(static_cast<FRHIBuffer*>(Info.Resource), Info.Access, Info.Access)
					: FRHITransitionInfo::Whole(static_cast<FRHITexture*>(Info.Resource), Info.Access, Info.Access);
				const auto Result = RHIValidation::CheckTransition(Whole, Info.Pipelines);
				RHI_VALIDATION_CHECKF(Result, "Invalid access publication (access={}, pipelines={}): {}", uint32(Info.Access), uint32(Info.Pipelines), Result.error());
			}
		}
#endif
		for (const auto& Info : Infos) PublishTrackedAccess(Info);
	}
}
