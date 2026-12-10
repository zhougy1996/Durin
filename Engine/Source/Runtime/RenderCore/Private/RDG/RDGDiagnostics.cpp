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

	void FRDGBuilder::CollectDiagnostics()
	{
		auto* Result = Diagnostics.get();
		const FGraphPassView Passes{State->Passes,
			Compiled->ScheduledQueues.size() > State->Passes.size() ? &Compiled->ExportPass : nullptr};
		for (uint32 Index = 0; Index < Compiled->ScheduledQueues.size(); ++Index)
		{
			const auto& Pass = Passes[Index];
			Result->CullingDecisions.push_back({std::string(Pass.Name), !Compiled->ScheduledQueues[Index].has_value(),
				Compiled->ScheduledQueues[Index].has_value() ? (Pass.bRoot ? Pass.RootReason : "value dependency")
					: "unreachable from a root"});
			if (Pass.IsSentinel()) continue;
			const auto& Parameters = Pass.GetParameters();
			Parameters.EnumerateLayout([&](const auto& Element, const auto& Leaf) {
				const auto& Member = *Leaf.Metadata;
				FLoweredParameter Use;
				const bool bPresent = Parameters.GetAccess(Element, Use);
				if (!bPresent) Use = MakeParameterUse(Member, Element);
				Result->Parameters.push_back({
					.PassDeclarationIndex = Index,
					.FieldPath = Element.FieldPath,
					.Kind = Member.Kind,
					.ResourceKind = Member.ResourceKind,
					.bPresent = bPresent,
					.ResourceId = bPresent ? Use.ResourceIndex : std::numeric_limits<uint32>::max(),
					.Use = Use.Use,
					.Access = Use.Access,
					.TextureRange = Use.TextureRange,
					.BufferOffset = Use.BufferOffset,
					.BufferSize = Use.BufferSize,
					.bDiscard = Use.bDiscard,
					.bStore = Use.bStore,
					.bPassManagedTransition = Use.bPassManagedTransition,
					.ResultAccess = Use.ResultAccess,
					.ShaderBindingName = Member.bShaderBinding ? Member.ShaderBindingName : "",
					.ShaderBindingType = Member.bShaderBinding ? std::optional(Member.ShaderBindingType) : std::nullopt,
					.LoadAction = Use.LoadAction,
					.StoreAction = Use.bStore ? ERHIRenderTargetStoreAction::Store : ERHIRenderTargetStoreAction::DontCare});
			});
		}
		for (uint32 Index = 0; Index < Compiled->Resources.size(); ++Index)
		{
			const auto& Resource = Compiled->Resources[Index];
			const auto& Lifetime = Compiled->ResourceLifetimes[Index];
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
				Capture.BufferSize = Resource.GraphBuffer->Desc.Size;
				Capture.BufferStride = Resource.GraphBuffer->Desc.Stride;
			}
			Capture.Preparation = Lifetime.bCulled ? "culled"
				: Resource.bExternal ? "external"
				: "requested";
			Capture.AllocationDisposition = Lifetime.bCulled ? "culled"
				: Resource.bExternal ? "external"
				: "pending";
		}

	}

	auto FRDGBuilder::GetPasses() const
		-> std::span<const FRDGCompiledPass> { return Compiled->Passes; }

	auto FRDGBuilder::GetPassQueueInfo(FRDGPassHandle Pass) const -> std::optional<FRDGPassQueueInfo>
	{
		if (State->Lifecycle != ERDGBuilderState::Recorded || Pass.Owner != State->Owner
			|| Pass.Index >= State->Passes.size()) return std::nullopt;
		const auto Scheduled = Compiled->ScheduledQueues[Pass.Index];
		if (!Scheduled) return std::nullopt;
		const auto& Execution = State->Execution;
		const bool bIndependent = *Scheduled == ERDGQueueAssignment::AsyncCompute && Execution.IndependentComputeQueue.has_value();
		return FRDGPassQueueInfo{*Scheduled, bIndependent, bIndependent ? Execution.IndependentComputeQueue : Execution.GraphicsQueue};
	}

	auto FRDGBuilder::GetRecordedDrawCount(uint32 PassIndex) const -> uint64
	{
		const auto& Counts = State->Execution.PassDrawCounts;
		return PassIndex < Counts.size() ? Counts[PassIndex] : 0;
	}

	auto FRDGBuilder::GetDependencies() const
		-> std::span<const FRDGDependency> { return Compiled->Dependencies; }
	auto FRDGBuilder::GetResourceLifetimes() const
		-> std::span<const FRDGResourceLifetime>
	{
		return Compiled->ResourceLifetimes;
	}
	auto FRDGBuilder::GetCullingDecisions() const
		-> std::span<const FRDGCullingDecision>
	{
		requiref(Diagnostics, "RDG capture was not enabled. Call BeginCapture before declaring passes.");
		return Diagnostics->CullingDecisions;
	}
	auto FRDGBuilder::GetFinalBarriers() const -> const FRDGBarrierBatch&
	{ return Compiled->FinalBarriers; }
	auto FRDGBuilder::GetExecutionPlan() const -> const FRDGExecutionPlan&
	{ return Compiled->ExecutionPlan; }

	auto FRDGBuilder::GetSubmissionSyncPoints() const -> std::span<const FRHIGPUSyncPointRef>
	{ return State->Execution.SubmissionSyncPoints; }

	auto FRDGBuilder::GetBudget() const -> const FRDGBudget&
	{
		return State->Options.Budget;
	}

	auto FRDGBuilder::GetStatistics() const -> FRDGStatistics
	{
		FRDGStatistics Result;
		Result.DeclaredPasses = static_cast<uint32>(Compiled->ScheduledQueues.size());
		Result.PassStorageAllocations = State->PassStorageAllocations;
		Result.CreatedViews = State->CreatedViews;
		Result.ScheduledPasses = static_cast<uint32>(Compiled->Passes.size());
		Result.CulledPasses = Result.DeclaredPasses - Result.ScheduledPasses;
		Result.Dependencies = static_cast<uint32>(Compiled->Dependencies.size());
		Result.BufferTransitions = static_cast<uint32>(
			Compiled->FinalBarriers.GetBufferTransitions().size());
		Result.TextureTransitions = static_cast<uint32>(
			Compiled->FinalBarriers.GetTextureTransitions().size());
		auto CountSubresources = [&](const FRDGBarrierBatch& Batch) {
			for (const auto& Transition : Batch.GetTextureTransitions())
				Result.TextureTransitionSubresources += Transition.Range.NumMips * Transition.Range.NumArrayLayers;
		};
		CountSubresources(Compiled->FinalBarriers);
		for (const auto& Pass : Compiled->Passes)
		{
			CountSubresources(Pass.Barriers);
			Result.BufferTransitions += static_cast<uint32>(Pass.Barriers.GetBufferTransitions().size());
			Result.TextureTransitions += static_cast<uint32>(Pass.Barriers.GetTextureTransitions().size());
		}
		Result.Phases = State->Phases;
		Result.CompileMicroseconds = State->CompileMicroseconds;
		Result.ExecuteMicroseconds =
			State->Execution.Microseconds;
		Result.bPassRegressionBudgetExceeded = Result.DeclaredPasses
			> State->Options.Budget.RegressionMaxPasses;
		Result.bDependencyRegressionBudgetExceeded = Result.Dependencies
			> State->Options.Budget.RegressionMaxDependencies;
		Result.bBufferTransitionRegressionBudgetExceeded = Result.BufferTransitions
			> State->Options.Budget.RegressionMaxBufferTransitions;
		Result.bTextureTransitionRegressionBudgetExceeded = Result.TextureTransitions
			> State->Options.Budget.RegressionMaxTextureTransitions;
		Result.bCompileBudgetExceeded = Result.CompileMicroseconds
			> GetBudget().MaxCompileMicroseconds;
		Result.bExecuteBudgetExceeded = Result.ExecuteMicroseconds
			> GetBudget().MaxExecuteMicroseconds;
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
		for (const auto& Handoff : Compiled->ExecutionPlan.Handoffs)
		{
			const bool bFinal = Handoff.ConsumerPass == Compiled->Passes.size();
			const auto& Batch = bFinal ? Compiled->FinalBarriers : Compiled->Passes[Handoff.ConsumerPass].Barriers;
			FRDGTransition Event{.ResourceId = Handoff.ResourceId,
				.PassIndex = bFinal ? UINT32_MAX : Handoff.ConsumerPass, .bFinal = bFinal,
				.SourceQueue = Handoff.SourceQueue,
				.DestinationQueue = Compiled->ExecutionPlan.Batches[Handoff.Consumer.Index].Queue};
			if (Handoff.bTexture)
			{
				const auto& Barrier = Batch.GetTextureTransitions()[Handoff.TransitionIndex];
				Event.TextureRange = Barrier.Range;
				Event.Before = Barrier.ExpectedBefore;
				Event.After = Barrier.RequiredAfter;
				Event.bDiscardContents = Barrier.bDiscardContents;
			}
			else
			{
				const auto& Barrier = Batch.GetBufferTransitions()[Handoff.TransitionIndex];
				Event.BufferOffset = Barrier.Offset;
				Event.BufferSize = Barrier.Size;
				Event.Before = Barrier.ExpectedBefore;
				Event.After = Barrier.RequiredAfter;
				Event.bDiscardContents = Barrier.bDiscardContents;
			}
			Result.Transitions.push_back(Event);
		}
		std::ranges::stable_sort(Result.Transitions, {}, &FRDGTransition::PassIndex);
		Result.Dependencies = Compiled->Dependencies;
		Result.ResourceLifetimes = Compiled->ResourceLifetimes;
		Result.CullingDecisions = Diagnostics->CullingDecisions;
		Result.ExecutionPlan = Compiled->ExecutionPlan;
		Result.Passes.reserve(Compiled->Passes.size());
		for (const auto& Pass : Compiled->Passes)
			Result.Passes.push_back({Pass.Name, Pass.Type, Pass.DeclarationIndex,
				Pass.ParameterStructName,
				static_cast<uint32>(Pass.Barriers.GetBufferTransitions().size()),
				static_cast<uint32>(Pass.Barriers.GetTextureTransitions().size()),
				Pass.bRaster, Pass.bRasterBegin, Pass.bRasterEnd});
		return Result;
	}
}
