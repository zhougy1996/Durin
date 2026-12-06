#include "RDGBuilderInternal.h"

namespace Durin::RDGPrivate
{
	auto ParameterMemberKindName(ERDGParameterMemberKind Kind)
		-> const char*
	{
		switch (Kind)
		{
		case ERDGParameterMemberKind::Texture: return "texture";
		case ERDGParameterMemberKind::Buffer: return "buffer";
		case ERDGParameterMemberKind::BufferSRV: return "buffer-srv";
		case ERDGParameterMemberKind::BufferUAV: return "buffer-uav";
		case ERDGParameterMemberKind::TextureAccess: return "texture-access";
		case ERDGParameterMemberKind::TextureSRV: return "texture-srv";
		case ERDGParameterMemberKind::TextureUAV: return "texture-uav";
		case ERDGParameterMemberKind::BufferAccess: return "buffer-access";
		case ERDGParameterMemberKind::ColorAttachmentBinding: return "color-attachment-binding";
		case ERDGParameterMemberKind::DepthStencilAttachmentBinding: return "depth-stencil-attachment-binding";
		case ERDGParameterMemberKind::Token: return "token";
		case ERDGParameterMemberKind::ColorAttachment:
			return "color-attachment";
		case ERDGParameterMemberKind::DepthStencilAttachment:
			return "depth-stencil-attachment";
		case ERDGParameterMemberKind::ManagedColorAttachment:
			return "managed-color-attachment";
		case ERDGParameterMemberKind::ManagedDepthStencilAttachment:
			return "managed-depth-stencil-attachment";
		case ERDGParameterMemberKind::ManagedTexture:
			return "managed-texture";
		case ERDGParameterMemberKind::ValueRead: return "value-read";
		case ERDGParameterMemberKind::ValueWrite: return "value-write";
		case ERDGParameterMemberKind::Nested: return "nested";
		case ERDGParameterMemberKind::Opaque: return "opaque";
		}
		return "unknown";
	}
}

namespace Durin
{
	using namespace RDGPrivate;

	auto FRDGBuilder::EnsureDiagnostics() const -> void
	{
		if (Diagnostics) return;
		auto Result = std::make_unique<FDiagnostics>();
		if (!State->bCompiled)
		{
			Diagnostics = std::move(Result);
			return;
		}
		const FGraphPassView Passes{State->Passes,
			Compiled->ScheduledQueues.size() > State->Passes.size() ? &Compiled->ExportPass : nullptr};
		const auto ResourceUses = BuildResourceUseTable(Passes,
			static_cast<uint32>(Compiled->Resources.size()));
		for (uint32 Index = 0; Index < Compiled->ScheduledQueues.size(); ++Index)
		{
			const auto& Pass = Passes[Index];
			Result->CullingDecisions.push_back({Pass.Name, !Compiled->ScheduledQueues[Index].has_value(),
				Compiled->ScheduledQueues[Index].has_value() ? (Pass.bRoot ? Pass.RootReason : "value dependency")
					: "unreachable from a root"});
			if (Pass.ParameterLayout == nullptr) continue;
			size_t UseIndex = 0;
			for (const auto& Element : Pass.ParameterLayout->Elements)
			{
				const auto& Member = *Pass.ParameterLayout->Leaves[Element.LeafIndex].Metadata;
				// Uses are frozen in layout order. Never reread mutable parameter payloads.
				const bool bPresent = UseIndex < Pass.Uses.size()
					&& Pass.Uses[UseIndex].ParameterPath == Element.FieldPath;
				const FGraphUse Use = bPresent ? Pass.Uses[UseIndex++]
					: MakeParameterUse(Member, Element.FieldPath);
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
					.ShaderBindingName = std::string(Use.ShaderBindingName),
					.ShaderBindingType = Use.ShaderBindingType,
					.LoadAction = Use.LoadAction,
					.StoreAction = Use.bStore ? ERHIRenderTargetStoreAction::Store : ERHIRenderTargetStoreAction::DontCare});
			}
		}
		for (uint32 Index = 0; Index < Compiled->Resources.size(); ++Index)
		{
			const auto& Resource = Compiled->Resources[Index];
			const auto& Lifetime = Compiled->ResourceLifetimes[Index];
			Result->Resources.push_back({Index, Resource.Name, Resource.Kind, Resource.bExternal, "unused"});
			auto& Capture = Result->Resources.back();
			Capture.ValueType = Resource.ValueTypeName;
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
			if (!State->Execution.Backings.empty())
			{
				const auto& Backing = State->Execution.Backings[Index];
				if (!Backing.AllocationDisposition.empty())
					Capture.AllocationDisposition = Backing.AllocationDisposition;
				Capture.PhysicalAllocationId = Backing.PhysicalAllocationId;
				Capture.AliasSourceId = Backing.AliasSourceId;
			}
		}

		// Reconstruct the same deterministic layout only on explicit inspection.
		// This does not schedule, allocate, execute, or alter the compiled plan.
		auto Layout = BuildTrackingLayout(Compiled->Resources, ResourceUses,
			State->Options.Budget.MaxSubresources);
		requiref(Layout.has_value(), "compiled RDG diagnostic layout failed: {}", Layout.error());
		auto Cells = std::move(*Layout);
		std::vector<uint32> Versions(Cells.Ranges.size(), 0);
		std::vector<uint32> VersionPasses(Cells.Ranges.size(), std::numeric_limits<uint32>::max());
		std::vector<FPassTrackingUses> TrackingUses(Passes.size());
		{
			for (const auto& Pass : Compiled->Passes)
				TrackingUses[Pass.DeclarationIndex] = BuildTrackingUses(
					Passes[Pass.DeclarationIndex]);
		}
		const bool bTraversed = TraverseExecutionStates(Cells, Compiled->Resources,
			Passes, TrackingUses, Compiled->Passes, Compiled->ResourceLifetimes, State->Options.bEnableAsyncCompute,
			[&](const FRDGTransitionCapture& Event, size_t) -> bool
			{
				auto Transition = Event;
				if (!Event.bFinal && Event.Kind == ERDGTransitionKind::RHIBarrier
					&& Compiled->Passes[Event.PassIndex].bRaster && !Compiled->Passes[Event.PassIndex].bRasterBegin)
					Transition.Kind = ERDGTransitionKind::RasterOrdered;
				Result->Transitions.push_back(Transition);
				return true;
			}, [&](uint32 DeclarationIndex, const FGraphUse& Use, size_t CellIndex, const FRangeCell& Cell, bool bWrites)
			{
				if (bWrites && VersionPasses[CellIndex] != DeclarationIndex)
				{
					++Versions[CellIndex];
					VersionPasses[CellIndex] = DeclarationIndex;
				}
				Result->Uses.push_back({DeclarationIndex, Use.ResourceIndex,
					Use.Use, Use.Access, Cell.TextureRange, Use.BufferOffset,
					Use.BufferSize, Versions[CellIndex], Use.bDiscard, Use.bStore,
					std::string(Use.ParameterPath), std::string(Use.ShaderBindingName),
					Use.ShaderBindingType});
			}, [](uint32) { return true; });
		requiref(bTraversed, "compiled RDG diagnostic traversal failed");
		Diagnostics = std::move(Result);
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
		EnsureDiagnostics();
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
		EnsureDiagnostics();
		FRDGCapture Result;
		Result.bCompiled = State->bCompiled;
		Result.Budget = State->Options.Budget;
		Result.Statistics = GetStatistics();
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
