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

	void FRDGBuilder::CollectDiagnostics(const FTrackingLayout& Cells)
	{
		auto* Result = Diagnostics.get();
		std::vector<size_t> ParameterOffsets;
		const FGraphPassView Passes{State->Passes,
			Compiled->ScheduledQueues.size() > State->Passes.size() ? &Compiled->ExportPass : nullptr};
		for (uint32 Index = 0; Index < Compiled->ScheduledQueues.size(); ++Index)
		{
			const auto& Pass = Passes[Index];
			Result->CullingDecisions.push_back({std::string(Pass.Name), !Compiled->ScheduledQueues[Index].has_value(),
				Compiled->ScheduledQueues[Index].has_value() ? (Pass.bRoot ? Pass.RootReason : "value dependency")
					: "unreachable from a root"});
			ParameterOffsets.push_back(Result->Parameters.size());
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
				: Resource.Kind == ERDGResourceKind::Token ? "logical" : "requested";
			Capture.AllocationDisposition = Lifetime.bCulled ? "culled"
				: Resource.bExternal ? "external"
				: Resource.Kind == ERDGResourceKind::Token ? "none" : "pending";
		}

		// Record per-cell versions before compile releases the tracking layout.
		std::vector<uint32> Versions(Cells.CellCount, 0);
		// Project merged cell versions back onto the original parameter records.
		// Only explicit capture needs field order or overlapping aliases.
		uint32 ActivePass = UINT32_MAX;
		const auto FlushUses = [&] {
			if (ActivePass == UINT32_MAX) return;
			const auto& Pass = Passes[ActivePass];
			if (Pass.IsSentinel()) return;
			const auto Parameters = std::span(Result->Parameters).subspan(ParameterOffsets[ActivePass],
				Pass.GetParameters().GetLayout().Elements.size());
			const auto Emit = [&](const FRDGParameterCapture& Parameter, size_t Index) {
				Result->Uses.push_back({ActivePass, Parameter.ResourceId, Parameter.Use, Parameter.Access,
					Cells.GetRange(Parameter.ResourceId, Index).TextureRange, Parameter.BufferOffset, Parameter.BufferSize, Versions[Index],
					Parameter.bDiscard, Parameter.bStore, Parameter.FieldPath,
					Parameter.ShaderBindingName, Parameter.ShaderBindingType});
			};
			for (const auto& Parameter : Parameters)
			{
				if (!Parameter.bPresent) continue;
				const auto Id = Parameter.ResourceId;
				const auto Begin = Compiled->Resources[Id].FirstCell;
				if (Parameter.ResourceKind == ERDGResourceKind::Texture)
					Cells.EnumerateBarrierSubresources(*Compiled->Resources[Id].GraphTexture, Parameter.TextureRange, [&](uint32 Relative, uint32) {
						Emit(Parameter, Begin + Relative);
						return true;
					});
				else Emit(Parameter, Begin);
			}
		};
		bool bMovedBarriers = false;
		const bool bTraversed = TraverseExecutionStates(Cells, Compiled->Resources,
			Passes, Compiled->Passes, Compiled->ResourceLifetimes, State->Options.bEnableAsyncCompute,
			[&](const FRDGTransitionCapture& Event, size_t) -> bool
			{
				auto Transition = Event;
				if (!Event.bFinal)
				{
					Compiled->RasterIntervals[Event.PassIndex].PlaceBarrier(Transition,
						Compiled->Resources[Event.ResourceId].Kind == ERDGResourceKind::Texture);
					bMovedBarriers |= Transition.PassIndex != Event.PassIndex;
				}
				Result->Transitions.push_back(Transition);
				return true;
			}, [&](uint32 DeclarationIndex, const FSubresourceState& Use, size_t CellIndex, bool bWrites)
			{
				if (ActivePass != DeclarationIndex)
				{
					FlushUses();
					ActivePass = DeclarationIndex;
				}
				if (bWrites) ++Versions[CellIndex];
				if (Passes[DeclarationIndex].IsSentinel())
				{
					const auto& Resource = Compiled->Resources[Use.ResourceIndex];
					Result->Uses.push_back({DeclarationIndex, Use.ResourceIndex, Use.Use, Use.Access, Cells.GetRange(Use.ResourceIndex, CellIndex).TextureRange,
						0, Resource.GraphBuffer ? Resource.GraphBuffer->Desc.Size : 0, Versions[CellIndex],
						Use.bDiscard, Use.bStore, Use.Element->FieldPath, {}, std::nullopt});
				}
			}, [](uint32) { return true; });
		FlushUses();
		requiref(bTraversed, "compiled RDG diagnostic traversal failed");
		if (bMovedBarriers)
			std::ranges::stable_sort(Result->Transitions, {}, &FRDGTransitionCapture::PassIndex);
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
		Result.BeforeAccessMerge = Diagnostics->BeforeAccessMerge;
		Result.AfterAccessMerge = Diagnostics->AfterAccessMerge;
		Result.AllocationStatistics = State->Execution.AllocationStatistics;
		Result.Resources = Diagnostics->Resources;
		Result.Parameters = Diagnostics->Parameters;
		Result.Uses = Diagnostics->Uses;
		Result.Transitions = Diagnostics->Transitions;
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
