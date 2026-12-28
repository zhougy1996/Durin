#include "RDGBuilderInternal.h"

namespace Durin
{
	using namespace RDGPrivate;

	void FRDGBuilder::BeginCapture()
	{
		RequireBuilding();
		requiref(State->Passes.empty() && !Diagnostics, "BeginCapture must be called once before the first RDG pass.");
		Diagnostics = std::make_unique<FDiagnostics>();
	}

	// Capture and validation errors need declaration order and paths, including absent array slots.
	template<typename F>
	static void EnumerateDiagnosticFields(const FRDGParameterStruct& Parameters, F&& Visit)
	{
		const auto Traverse = [&](auto&& Self, const FRDGParametersMetadata& Type, const std::byte* Base,
			const std::string& Prefix) -> void {
			for (const auto& Member : Type.Members)
			{
				using enum ERDGParameterMemberKind;
				if (IsRDGNonResource(Member.Kind)) continue;
				for (uint32 Slot = 0; Slot < Member.ArraySize; ++Slot)
				{
					auto Path = Prefix + "." + Member.Name;
					if (Member.ArraySize > 1) Path += std::format("[{}]", Slot);
					const auto* Data = Base ? Base + Member.Offset + Slot * Member.ElementSize : nullptr;
					if (Member.Kind == Nested || Member.Kind == UniformBuffer)
					{
						if (Data && Member.Kind == UniformBuffer) Data = static_cast<const std::byte*>(reinterpret_cast<const FRDGUniformBufferRef*>(Data)->GetContents());
						Self(Self, *Member.NestedParameters, Data, Path);
						continue;
					}
					Visit(Member, Slot, Data, Path);
				}
			}
		};
		Traverse(Traverse, *Parameters.GetMetadata(), static_cast<const std::byte*>(Parameters.GetContents()),
			Parameters.GetMetadata()->StructName);
	}

	auto RDGPrivate::GetFieldPath(const FRDGPass& Pass, const void* Address) -> std::string
	{
		if (Pass.IsSentinel()) return "Export";
		std::string Result;
		EnumerateDiagnosticFields(Pass.GetParameters(), [&](const auto&, uint32, const void* Data, const std::string& Path) {
			if (Data == Address && Result.empty()) Result = Path;
		});
		return Result;
	}

	void FRDGBuilder::CollectDiagnostics()
	{
		auto* Result = Diagnostics.get();
		for (uint32 Index = 0; Index < State->Passes.size(); ++Index)
		{
			const auto& Pass = *State->Passes[Index];
			EnumerateDiagnosticFields(Pass.GetParameters(),
				[&](const auto& Member, uint32 Slot, const void* Data, const std::string& Path) {
					FAttachmentAccess Uses;
					if (Data)
					{
						if (Member.Kind == ERDGParameterMemberKind::ColorAttachmentBinding
							|| Member.Kind == ERDGParameterMemberKind::DepthStencilAttachmentBinding)
							Uses = ResolveAttachment(Member, Data, Slot);
						else Uses.Primary = ResolveResource(Member, Pass.Type, Data);
					}
					const bool bPresent = Uses.Primary.Member != nullptr;
					if (!bPresent) Uses.Primary = MakeParameterUse(Member, Pass.Type);
					const auto Capture = [&](const FLoweredParameter& Use, std::string FieldPath) {
						FRDGBufferInterval Range;
						if (bPresent && Use.Kind == ERDGResourceKind::Buffer)
						{
							if (const auto* Transfer = State->Passes[Index]->BufferTransfer)
								Range = {Use.Use == ERDGUse::Read ? Transfer->SourceOffset : Transfer->DestinationOffset, Transfer->NumBytes};
							else if (Use.BufferView) Range = Use.BufferView->GetRange();
							else Range.Size = State->Resources[Use.ResourceIndex].GraphBuffer->GetDesc().Size;
						}
						std::optional<ERHIBindingType> BindingType;
						if (Use.BufferView) BindingType = Use.BufferView->GetBindingType();
						else if (Member.Kind == ERDGParameterMemberKind::TextureSRV) BindingType = ERHIBindingType::Texture;
						else if (Member.Kind == ERDGParameterMemberKind::TextureUAV) BindingType = ERHIBindingType::StorageImage;
						Result->Parameters.push_back({
							.PassDeclarationIndex = Index,
							.FieldPath = std::move(FieldPath),
							.Kind = Member.Kind,
							.ResourceKind = Use.Kind,
							.bPresent = bPresent,
							.ResourceId = bPresent ? Use.ResourceIndex : std::numeric_limits<uint32>::max(),
							.Use = Use.Use,
							.Access = Use.Access,
							.TextureRange = Use.TextureRange,
							.BufferOffset = Range.Offset,
							.BufferSize = Range.Size,
							.bDiscard = Use.bDiscard,
							.bStore = Use.bStore,
							.bPassManagedTransition = Use.bPassManagedTransition,
							.ResultAccess = Use.ResultAccess,
							.ShaderBindingName = IsRDGShaderView(Member.Kind) ? Member.Name : "",
							.ShaderBindingType = BindingType,
							.LoadAction = Use.LoadAction,
							.StoreAction = Use.bStore ? ERHIRenderTargetStoreAction::Store : ERHIRenderTargetStoreAction::DontCare});
					};
					Capture(Uses.Primary, Path);
					if (Uses.Secondary.Member)
						Capture(Uses.Secondary, Path + (Uses.Secondary.ColorSlot == UINT32_MAX ? ".Stencil" : ".Resolve"));
				});
		}
		for (uint32 Index = 0; Index < State->Compiled->Resources.size(); ++Index)
		{
			const auto& Resource = State->Compiled->Resources[Index];
			const auto& Lifetime = State->Compiled->ResourceLifetimes[Index];
			Result->Resources.push_back({Index, Resource.Name, Resource.Kind, Resource.bExternal, "unused"});
			auto& Capture = Result->Resources.back();
			if (Resource.GraphTexture)
			{
				Capture.TextureFormat = Resource.GraphTexture->Desc.Format;
				Capture.TextureExtent = Resource.GraphTexture->Desc.Extent;
				Capture.TextureArraySize = Resource.GraphTexture->Desc.ArraySize;
				Capture.TextureMips = Resource.GraphTexture->Desc.NumMips;
			}
			if (Resource.GraphBuffer)
			{
				Capture.BufferSize = Resource.GraphBuffer->GetDesc().Size;
				Capture.BufferStride = Resource.GraphBuffer->GetDesc().Stride;
			}
			Capture.Preparation = Lifetime.IsCulled() ? "culled"
				: Resource.bExternal ? "external"
				: "requested";
			Capture.AllocationDisposition = Lifetime.IsCulled() ? "culled"
				: Resource.bExternal ? "external"
				: "pending";
		}

	}

	auto FRDGBuilder::GetPasses() const
		-> const std::vector<FRDGCompiledPass>& { return State->Compiled->Passes; }

	auto FRDGBuilder::GetPassQueueInfo(FRDGPassHandle Pass) const -> std::optional<FRDGPassQueueInfo>
	{
		if (State->Lifecycle != ERDGBuilderState::Recorded || Pass.Owner != State->Owner
			|| Pass.Index >= State->Passes.size()) return std::nullopt;
		const auto Scheduled = State->Compiled->ScheduledQueues[Pass.Index];
		if (!Scheduled) return std::nullopt;
		return State->Compiled->Queues.QueueInfo(*Scheduled);
	}

	auto FRDGBuilder::GetFinalBarriers() const -> const FRDGBarrierBatch&
	{ return State->Compiled->FinalBarriers; }
	auto FRDGBuilder::GetExecutionPlan() const -> const FRDGExecutionPlan&
	{ return State->Compiled->ExecutionPlan; }

	auto FRDGBuilder::GetSubmissionSyncPoints() const -> const std::vector<FRHIGPUSyncPointRef>&
	{ return State->Execution.SubmissionSyncPoints; }

	auto FRDGBuilder::GetStatistics() const -> FRDGStatistics
	{
		FRDGStatistics Result;
		Result.DeclaredPasses = static_cast<uint32>(State->Compiled->ScheduledQueues.size());
		Result.CreatedViews = State->CreatedViews;
		Result.ScheduledPasses = static_cast<uint32>(State->Compiled->Passes.size());
		Result.CulledPasses = Result.DeclaredPasses - Result.ScheduledPasses;
		Result.Dependencies = State->Compiled->DependencyCount;
		Result.BufferTransitions = static_cast<uint32>(
			State->Compiled->FinalBarriers.GetBufferTransitions().size());
		Result.TextureTransitions = static_cast<uint32>(
			State->Compiled->FinalBarriers.GetTextureTransitions().size());
		auto CountSubresources = [&](const FRDGBarrierBatch& Batch) {
			for (const auto& Transition : Batch.GetTextureTransitions())
				Result.TextureTransitionSubresources += Transition.Range.NumMips * Transition.Range.NumArrayLayers;
		};
		CountSubresources(State->Compiled->FinalBarriers);
		for (const auto& Pass : State->Compiled->Passes)
		{
			CountSubresources(Pass.Barriers);
			Result.BufferTransitions += static_cast<uint32>(Pass.Barriers.GetBufferTransitions().size());
			Result.TextureTransitions += static_cast<uint32>(Pass.Barriers.GetTextureTransitions().size());
		}
		Result.CompileMicroseconds = State->CompileMicroseconds;
		Result.ExecuteMicroseconds =
			State->Execution.Microseconds;
		return Result;
	}

	auto FRDGBuilder::Capture() const -> FRDGCapture
	{
		requiref(Diagnostics, "RDG capture was not enabled. Call BeginCapture before declaring passes.");
		FRDGCapture Result;
		Result.bCompiled = State->bCompiled;
		Result.Budget = State->Options.Budget;
		Result.Statistics = GetStatistics();
		Result.AllocationStatistics = State->Execution.AllocationStatistics;
		Result.Resources = Diagnostics->Resources;
		Result.Parameters = Diagnostics->Parameters;
		// Each handoff indexes the final executable batch after raster placement.
		const auto& Plan = State->Compiled->ExecutionPlan;
		for (const auto& Handoff : Plan.Handoffs)
		{
			const bool bFinal = Handoff.ConsumerPass == State->Compiled->Passes.size();
			const auto& Batch = bFinal ? State->Compiled->FinalBarriers : State->Compiled->Passes[Handoff.ConsumerPass].Barriers;
			FRDGTransition Event{.ResourceId = Handoff.ResourceId,
				.PassIndex = bFinal ? UINT32_MAX : Handoff.ConsumerPass, .bFinal = bFinal,
				.SrcPipelines = Plan.SourcePipelines(Handoff),
				.DstPipelines = Handoff.BatchIndex ? Plan.ResourceTransitions[*Handoff.BatchIndex].Ends.Pipelines()
					: RDGLogicalPipeline(Plan.Batches[Handoff.Consumer.Index].Queue),
				.BatchIndex = Handoff.BatchIndex};
			if (Handoff.bTexture)
			{
				const auto& Barrier = Batch.GetTextureTransitions()[Handoff.TransitionIndex];
				Event.TextureRange = Barrier.Range;
				Event.Before = Barrier.ExpectedBefore;
				Event.After = Barrier.RequiredAfter;
				Event.bDiscardTextureContents = Barrier.bDiscardContents;
			}
			else
			{
				const auto& Barrier = Batch.GetBufferTransitions()[Handoff.TransitionIndex];
				Event.Before = Barrier.ExpectedBefore;
				Event.After = Barrier.RequiredAfter;
			}
			Result.Transitions.push_back(Event);
		}
		std::ranges::stable_sort(Result.Transitions, {}, &FRDGTransition::PassIndex);
		Result.Dependencies.reserve(State->Compiled->DependencyCount);
		Result.Passes.reserve(State->Compiled->Passes.size());
		for (size_t Index = 0; Index < State->Compiled->Passes.size(); ++Index)
		{
			const auto& Pass = State->Compiled->Passes[Index];
			const auto& Declaration = State->Compiled->RuntimePasses[Index].Declaration;
			for (const auto& Producer : Declaration.Producers)
				Result.Dependencies.push_back({Producer.PassIndex, Pass.DeclarationIndex,
					Producer.IsExplicit() ? std::nullopt : std::optional{State->Resources[Producer.ResourceIndex].Name}});
			Result.Passes.push_back({std::string(Pass.Name), Pass.Type, Pass.DeclarationIndex,
				Declaration.IsSentinel() ? "" : Declaration.GetParameters().GetMetadata()->StructName,
				static_cast<uint32>(Pass.Barriers.GetBufferTransitions().size()),
				static_cast<uint32>(Pass.Barriers.GetTextureTransitions().size()),
				Pass.bRaster, Pass.bRasterBegin, Pass.bRasterEnd});
		}
		std::ranges::sort(Result.Dependencies, [](const auto& A, const auto& B) {
			return std::tie(A.BeforePass, A.AfterPass) < std::tie(B.BeforePass, B.AfterPass);
		});
		Result.ResourceLifetimes = State->Compiled->ResourceLifetimes;
		Result.CullingDecisions.reserve(State->Compiled->ScheduledQueues.size());
		for (uint32 Index = 0; Index < State->Compiled->ScheduledQueues.size(); ++Index)
		{
			const FRDGPass& Pass = *(Index < State->Passes.size() ? State->Passes[Index].get() : &State->Compiled->ExportPass);
			const bool bCulled = !State->Compiled->ScheduledQueues[Index].has_value();
			auto& Decision = Result.CullingDecisions.emplace_back(std::string(Pass.Name), bCulled);
			if (bCulled) Decision.Reason = "unreachable from a root";
			else if (!Pass.bRoot) Decision.Reason = "producer dependency";
			else if (Pass.IsSentinel()) Decision.Reason = "graph output";
			else if (const auto It = Diagnostics->RootReasons.find(Index); It != Diagnostics->RootReasons.end())
				Decision.Reason = It->second;
			else Decision.Reason = "external write";
		}
		Result.ExecutionPlan = State->Compiled->ExecutionPlan;
		return Result;
	}
}
