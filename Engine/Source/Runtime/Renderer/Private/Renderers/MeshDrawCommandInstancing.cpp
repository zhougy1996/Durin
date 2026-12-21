#include "RenderTracing.h"
#include "Renderers/MeshPassProcessor.h"
#include "Tasks/TaskScheduler.h"
#include "Renderers/MeshVertexFactory.h"
#include "RHICommandList.h"
#include "RDG/RDG.h"
#include "Renderers/InstanceCulling.h"
#include "InstanceUniformShaderParameters.h"
#include "SceneView.h"
#include "Profiling/Profiling.h"
#include "Threading/RunnableThread.h"

namespace Durin::RendererPrivate
{
	FMeshDrawRecordingPolicy::FMeshDrawRecordingPolicy()
	{
		const char* Setting = std::getenv("DURIN_MESH_DRAW_RECORDING");
		const std::string_view Policy = Setting ? Setting : "auto";
		if (Policy == "serial") Width = 1;
		else if (Policy == "parallel") MinDrawsPerCommandList = 1;
	}

	auto FMeshDrawRecordingPolicy::GetTaskCount(uint32 NumDraws) const -> uint32
	{
		if (!NumDraws) return 0;
		return std::min({GetTaskSchedulerWorkerCount(), Width, 1u + (NumDraws - 1) / std::max(1u, MinDrawsPerCommandList)});
	}

	FParallelCommandListSet::FParallelCommandListSet(const FSceneView& View, FRHICommandList& InParent, FRHIParallelRenderPassRef InPass)
		: Parent(InParent), CompletePass(std::move(InPass)), ViewRect{float(View.ViewRect.X), float(View.ViewRect.Y), float(View.ViewRect.Width), float(View.ViewRect.Height)}
	{
		require(Parent.IsInsideRenderPass() != bool(CompletePass));
	}

	FParallelCommandListSet::~FParallelCommandListSet()
	{
		// Dispatch clears joined handles. Drain outstanding recordings on early exit.
		for (auto& Recording : Recordings)
			if (Recording.Completion.IsValid()) require(Recording.Completion.Wait());
	}

	auto FParallelCommandListSet::SetViewportAndScissor(FRHICommandList& Commands) const -> void
	{
		Commands.SetViewport(ViewRect[0], ViewRect[1], MinDepth, ViewRect[0] + ViewRect[2], ViewRect[1] + ViewRect[3], MaxDepth);
		Commands.SetScissor(ViewRect[0], ViewRect[1], ViewRect[2], ViewRect[3]);
	}

	auto FParallelCommandListSet::NewParallelCommandList(const char* TaskName, TMoveOnlyFunction<void(FRHISubCommandList&)> Record,
		TMoveOnlyFunction<void(FRHISubCommandList&)> Prepare) -> Tasks::FTask
	{
		require(!bDispatched);
		auto Commands = std::make_unique<FRHISubCommandList>(CompletePass ? CompletePass : Parent.GetActiveRenderPass());
		DURIN_RENDER_TRACE(RDGPasses, RenderTracing::LinkChild(Parent, *Commands));
		SetViewportAndScissor(*Commands);
		if (Prepare) Prepare(*Commands);
		auto& Entry = Recordings.emplace_back(std::move(Commands), Tasks::FTask{});
		Entry.Completion = FRDGBuilder::LaunchParallelRecording(TaskName, Parent, *Entry.Commands, std::move(Record), Prerequisites);
		return Entry.Completion;
	}

	auto FParallelCommandListSet::InsertRecordingPass() -> void
	{
		require(CompletePass && !bDispatched);
		bDispatched = true;
		FRHICommandList::FChildren Children;
		Children.reserve(Recordings.size());
		for (auto& Recording : Recordings) Children.push_back(std::move(Recording.Commands));
		Parent.InsertParallelRenderPass(CompletePass, std::move(Children));
		// LaunchParallelRecording registered these same handles with the executing RDG pass.
		Recordings.clear();
	}

	auto FParallelCommandListSet::Dispatch() -> bool
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.ParallelDraw.Join");
		require(!bDispatched);
		bDispatched = true;
		FRHICommandList::FChildren Commands;
		Commands.reserve(Recordings.size());
		bool AllRecorded = true;
		for (auto& Recording : Recordings)
		{
			require(Recording.Completion.IsValid());
			if (IsInRenderingThread())
			{
				Private::FTaskRuntimeAccess::WaitWithNamedThreadSupport(
					Recording.Completion, std::numeric_limits<double>::infinity(), Tasks::ETaskThread::RenderThread_Local);
			}
			else Recording.Completion.Wait();
			Recording.Completion = {};
			AllRecorded &= Recording.Commands->IsFinished();
			Commands.push_back(std::move(Recording.Commands));
		}
		if (AllRecorded)
		{
			if (CompletePass) Parent.InsertParallelRenderPass(CompletePass, std::move(Commands));
			else Parent.ExecuteRenderPassChildren(std::move(Commands));
		}
		else if (CompletePass)
		{
			// Keep attachment load/store actions even when worker recording rejects the draw group.
			Parent.InsertParallelRenderPass(CompletePass, {});
		}
		return AllRecorded;
	}

	auto FParallelMeshDrawCommandPass::RecordRanges(FParallelCommandListSet& Set, uint32 StartIndex,
		uint32 NumMeshDrawCommands, uint32 NumTasks, const FMeshDrawCommandOverrideArgs& OverrideArgs,
		FMeshDrawCommandPassStats* Statistics) const
	{
		if (SetupTask.IsValid()) Set.Prerequisites.push_back(SetupTask);
		struct FTaskOutput
		{
			FMeshDrawCommandPassResult Result;
			FMeshDrawCommandPassStats Statistics;
		};
		auto Outputs = std::make_shared<std::vector<FTaskOutput>>(NumTasks);
		for (uint32 TaskIndex = 0; TaskIndex < NumTasks; ++TaskIndex)
		{
			Set.NewParallelCommandList("Renderer.DrawVisibleMeshCommands",
				[this, StartIndex, NumMeshDrawCommands, NumTasks, TaskIndex, OverrideArgs, Outputs,
					bStats = Statistics != nullptr](FRHISubCommandList& Child) {
					DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.ParallelDraw.Record");
					// Setup may have merged or rejected draws since the caller estimated the list count.
					const uint32 Total = std::min(NumMeshDrawCommands, static_cast<uint32>(VisibleMeshDrawCommands.size()) - StartIndex);
					const uint32 First = static_cast<uint32>(uint64(Total) * TaskIndex / NumTasks);
					const uint32 End = static_cast<uint32>(uint64(Total) * (TaskIndex + 1) / NumTasks);
					auto& Output = (*Outputs)[TaskIndex];
					if (First != End)
						Output.Result = Draw(Child, StartIndex + First, End - First, OverrideArgs, nullptr, bStats ? &Output.Statistics : nullptr);
					Child.FinishRecording();
				});
		}
		return [Outputs = std::move(Outputs), Statistics] {
			FMeshDrawCommandPassResult Result;
			for (auto& Output : *Outputs)
			{
				const auto& Part = Output.Result;
				Result.Attempted += Part.Attempted; Result.Successful += Part.Successful; Result.Rejected += Part.Rejected;
				Result.NativeSubmissions += Part.NativeSubmissions; Result.IndirectSubmissions += Part.IndirectSubmissions;
				Result.bComplete &= Part.bComplete; Result.bRenderedGeometry |= Part.bRenderedGeometry;
				if (Statistics) Statistics->DrawData.insert(Statistics->DrawData.end(), Output.Statistics.DrawData.begin(), Output.Statistics.DrawData.end());
			}
			return Result;
		};
	}

	auto FParallelMeshDrawCommandPass::Dispatch(FParallelCommandListSet& Set, FRHICommandListImmediate& Commands,
		const FMeshDrawCommandOverrideArgs& OverrideArgs, FMeshDrawCommandPassStats* Statistics,
		TMoveOnlyFunction<void(FMeshDrawCommandPassResult)> Publish) const -> void
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.ParallelDraw.Dispatch");
		require(Set.GetCompletePass() && &Set.GetParentCommandList() == &Commands && Publish);
		const auto Count = GetMaxNumDraws();
		const auto NumTasks = Set.GetTaskCount(Count);
		if (NumTasks < 2)
		{
			Publish(DispatchDraw(&Set, Commands, 0, static_cast<uint32>(GetMeshDrawCommands().size()), OverrideArgs, Statistics));
			return;
		}
		auto Reduce = RecordRanges(Set, 0, Count, NumTasks, OverrideArgs, Statistics);
		FRDGBuilder::AddDispatchCompletion(Commands, [Reduce = std::move(Reduce), Publish = std::move(Publish)]() mutable {
			Publish(Reduce());
		});
		Set.InsertRecordingPass();
	}

	auto FParallelMeshDrawCommandPass::DispatchDraw(FParallelCommandListSet* ParallelCommandListSet, FRHICommandList& Commands,
		uint32 StartIndex, uint32 NumMeshDrawCommands, const FMeshDrawCommandOverrideArgs& OverrideArgs,
		FMeshDrawCommandPassStats* Statistics) const -> FMeshDrawCommandPassResult
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.ParallelDraw.Dispatch");
		WaitForSetupTask();
		if (StartIndex > VisibleMeshDrawCommands.size()
			|| NumMeshDrawCommands > VisibleMeshDrawCommands.size() - StartIndex)
			return {.bComplete = false};
		const uint32 NumTasks = ParallelCommandListSet ? ParallelCommandListSet->GetTaskCount(NumMeshDrawCommands) : 0;
		if (NumTasks < 2)
		{
			if (ParallelCommandListSet && ParallelCommandListSet->GetCompletePass())
			{
				const auto& Pass = ParallelCommandListSet->GetCompletePass();
				Commands.BeginRenderPass(Pass->Info, Pass->Name);
				ParallelCommandListSet->SetViewportAndScissor(Commands);
				const auto Result = Draw(Commands, StartIndex, NumMeshDrawCommands, OverrideArgs, nullptr, Statistics);
				Commands.EndRenderPass();
				return Result;
			}
			return Draw(Commands, StartIndex, NumMeshDrawCommands, OverrideArgs, nullptr, Statistics);
		}
		require(&ParallelCommandListSet->GetParentCommandList() == &Commands);
		auto Reduce = RecordRanges(*ParallelCommandListSet, StartIndex, NumMeshDrawCommands, NumTasks, OverrideArgs, Statistics);
		if (ParallelCommandListSet->Dispatch()) return Reduce();
		FMeshDrawCommandPassResult Result;
		for (const auto& Visible : std::span(VisibleMeshDrawCommands).subspan(StartIndex, NumMeshDrawCommands))
			Result.Record(Visible.NumSourceDraws, false, 0, false);
		return Result;
	}

	namespace
	{
		auto Combine(size_t& Hash, uint64 Value) -> void
		{ Hash ^= std::hash<uint64>{}(Value) + 0x9e3779b97f4a7c15ull + (Hash << 6) + (Hash >> 2); }
		auto BindingHash(const FMeshDrawShaderBindings& Bindings) -> size_t
		{
			size_t Hash = reinterpret_cast<uintptr_t>(Bindings.Shader);
			for (const auto& Binding : Bindings.Parameters)
			{
				Combine(Hash, reinterpret_cast<uintptr_t>(Binding.Resource));
				for (uint64 Value : {uint64(Binding.SetIndex), uint64(Binding.BindingIndex), uint64(Binding.ArrayElement),
					uint64(Binding.Type), uint64(Binding.Offset), uint64(Binding.Size), uint64(Binding.ResourceIndex)}) Combine(Hash, Value);
			}
			return Hash;
		}
		auto GeometryWithoutInstanceOffset(const FMeshDrawCommand& Command)
		{
			auto Args = Command.DrawParameters;
			std::visit([](auto& Draw) { Draw.FirstInstance = 0; }, Args);
			return Args;
		}
	}

	auto FMeshDrawCommand::MatchesForDynamicInstancing(const FMeshDrawCommand& Other) const -> bool
	{
		if (!bFinalized || !Other.bFinalized || !CachedPipelineId || !Other.CachedPipelineId || IndirectArgs || Other.IndirectArgs
			|| !CachedPipelineId->VertexDeclaration || !Other.CachedPipelineId->VertexDeclaration) return false;
		return MatchesPipelineState(CachedPipelineId, Other.CachedPipelineId)
			&& VertexStreams == Other.VertexStreams && IndexBuffer == Other.IndexBuffer && IndexBufferOffset == Other.IndexBufferOffset
			&& GeometryWithoutInstanceOffset(*this) == GeometryWithoutInstanceOffset(Other)
			&& VertexBindings == Other.VertexBindings && FragmentBindings == Other.FragmentBindings && DepthBias == Other.DepthBias;
	}

	auto FMeshDrawCommand::GetDynamicInstancingHash() const -> uint32
	{
		// A hash only narrows candidates. Full effective state, including PSO values,
		// layout and bindings, is compared before a command enters the same bucket.
		size_t Hash = CachedPipelineId ? GetMinimalPipelineStateHash(*CachedPipelineId) : 0;
		Combine(Hash, BindingHash(VertexBindings)); Combine(Hash, BindingHash(FragmentBindings));
		Combine(Hash, reinterpret_cast<uintptr_t>(IndexBuffer)); Combine(Hash, IndexBufferOffset);
		for (const auto& Stream : VertexStreams)
		{
			Combine(Hash, Stream.StreamIndex); Combine(Hash, reinterpret_cast<uintptr_t>(Stream.VertexBuffer));
			Combine(Hash, Stream.Offset); Combine(Hash, Stream.Stride);
		}
		Combine(Hash, DrawParameters.index());
		std::visit([&](const auto& Draw) {
			Combine(Hash, Draw.InstanceCount);
			if constexpr (std::same_as<std::decay_t<decltype(Draw)>, FRHIDrawArguments>)
			{ Combine(Hash, Draw.VertexCount); Combine(Hash, Draw.FirstVertex); }
			else { Combine(Hash, Draw.IndexCount); Combine(Hash, Draw.FirstIndex); Combine(Hash, uint32(Draw.VertexOffset)); }
		}, DrawParameters);
		for (float Bias : DepthBias) Combine(Hash, std::hash<float>{}(Bias));
		return uint32(Hash) ^ uint32(Hash >> 32);
	}

	auto FVisibleMeshDrawCommand::MatchesForDynamicInstancing(const FVisibleMeshDrawCommand& Other) const -> bool
	{
		if (!Command || !Other.Command) return false;
		if (!Command->bFinalized || !Other.Command->bFinalized || !Command->CachedPipelineId || !Other.Command->CachedPipelineId
			|| !Command->CachedPipelineId->VertexDeclaration || !Other.Command->CachedPipelineId->VertexDeclaration
			|| Command->IndirectArgs || Other.Command->IndirectArgs) return false;
		const bool SameCommand = Command == Other.Command;
		return (SameCommand || Command->MatchesForDynamicInstancing(*Other.Command))
			&& DepthBias == Other.DepthBias;
	}

	auto BuildMeshDrawCommandCullingPayloads(const FPreparedStaticMeshView& Prepared,
		const FResolvedStaticMeshView& Resolved, bool bCullInstances) -> std::vector<FMeshDrawCommandCullingPayload>
	{
		std::vector<FMeshDrawCommandCullingPayload> Sources(Resolved.Draws.size());
		for (uint32 Index = 0; Index < Prepared.GetNumSections(); ++Index)
		{
			const auto& Draw = Prepared.GetDraw(Index);
			const auto* Primitive = Prepared.GetPrimitive(Draw);
			if (!Primitive || !Draw.Command || Draw.ResolvedIndex >= Sources.size()) continue;
			auto& Source = Sources[Draw.ResolvedIndex];
			Source.Draw = &Draw;
			Source.BasePass = Index < Prepared.Opaque.size() ? EMeshBasePass::Opaque
				: Index < Prepared.Opaque.size() + Prepared.Masked.size() ? EMeshBasePass::Masked : EMeshBasePass::Translucent;
			Source.bAdmitted = Resolved.IsReady(Draw);
			Source.bSourceReady = Primitive->PrimitiveId != InvalidPrimitiveComponentId && Primitive->CollectedBinding
				&& Primitive->CollectedBinding->Declaration && Draw.Command->Geometry.ElementCount != 0
				&& std::isfinite(Draw.TranslucentSortDepth)
				&& Draw.Command->SortKey.Pipeline[0] == static_cast<uint32>(Source.BasePass) && Draw.Command->Pass == Source.BasePass;
			if (Draw.PrimitiveIndex >= Resolved.GPUScenePrimitives.Records.size()) continue;
			const auto& Data = Resolved.GPUScenePrimitives.Records[Draw.PrimitiveIndex];
			if (!Data.HasInstanceId()) continue;
			Source.SceneData = &Data;
			const bool bCanUseInstanceIds = Index < Prepared.Opaque.size() + Prepared.Masked.size()
				&& Primitive->VertexDomain == EVertexDeformationDomain::Local && Draw.Command->Geometry.InstanceCount == 1
				&& Primitive->CollectedBinding && std::ranges::none_of(Primitive->CollectedBinding->DeclarationElements,
					[](const auto& Element) { return Element.InputRate == FRHIVertexElementIdentity::EInputRate::Instance; });
			Source.bSupportsDynamicInstancing = bCanUseInstanceIds && Source.SceneData->RangeInstanceCount == 0;
			Source.bSupportsInstanceCulling = (Primitive->InstanceRuns || (bCullInstances && Primitive->NeedsInstanceCulling()))
				&& bCanUseInstanceIds && Draw.Command->Geometry.bIndexed
				&& Primitive->WorldBounds.bIsValid
				&& Math::IsFinite(Primitive->WorldBounds.Min) && Math::IsFinite(Primitive->WorldBounds.Max);
		}
		return Sources;
	}
	auto GroupMeshDrawCommands(FMeshCommandOneFrameArray& Visible, std::span<const FMeshDrawCommandCullingPayload> Sources,
		EMeshPipelinePass Pass, bool bMerge, std::vector<FMeshDrawCommandRun>* DrawRuns, uint32 InstanceCount) -> void
	{
		const bool bWater = Pass == EMeshPipelinePass::SingleLayerWater || Pass == EMeshPipelinePass::SingleLayerWaterDepth;
		const auto CanGroup = [&](const FVisibleMeshDrawCommand& Item) {
			if (!Item.Command || Item.SourceDrawIndex >= Sources.size()) return false;
			const auto& Source = Sources[Item.SourceDrawIndex];
			if (!Source.SceneData || !Source.SceneData->FitsInstanceCount(InstanceCount)) return false;
			return Source.bSupportsDynamicInstancing || (DrawRuns && Source.bSupportsInstanceCulling);
		};
		uint32 Output = 0;
		for (uint32 First = 0; First < Visible.size();)
		{
			if (!CanGroup(Visible[First]))
			{
				Visible[Output++] = Visible[First++];
				continue;
			}
			uint32 End = First + 1;
			for (; End < Visible.size() && CanGroup(Visible[End]); ++End)
			{
				const auto& A = Visible[End - 1];
				const auto& B = Visible[End];
				if (uint64(A.SourceDrawIndex) + A.NumSourceDraws != B.SourceDrawIndex || A.BasePass != B.BasePass
					|| (bWater && A.bSourceReady != B.bSourceReady)
					|| (DrawRuns && Sources[A.SourceDrawIndex].bSupportsInstanceCulling != Sources[B.SourceDrawIndex].bSupportsInstanceCulling)
					|| !A.MatchesForDynamicInstancing(B)) break;
			}

			const uint32 RunStart = Output;
			while (First < End)
			{
				auto Leader = Visible[First];
				uint32 Next = First + 1;
				if (bMerge && Sources[Leader.SourceDrawIndex].bSupportsDynamicInstancing)
					while (Next < End && Sources[Visible[Next].SourceDrawIndex].bSupportsDynamicInstancing)
						Leader.bSourceReady &= Visible[Next++].bSourceReady;
				if (Next - First > 1) Leader.NumInstances = Leader.NumSourceDraws = Next - First;
				Visible[Output++] = Leader;
				First = Next;
			}
			if (DrawRuns && Sources[Visible[RunStart].SourceDrawIndex].bSupportsInstanceCulling)
				DrawRuns->push_back({RunStart, Output - RunStart});
		}
		Visible.resize(Output);
	}
	auto FMeshDrawCommandPassResult::Record(uint32 NumSourceDraws, bool bSuccess, uint32 NativeCalls, bool bIndirect) -> void
	{
		Attempted += NumSourceDraws;
		if (bSuccess) { Successful += NumSourceDraws; bRenderedGeometry = true; }
		else { Rejected += NumSourceDraws; bComplete = false; }
		NativeSubmissions += NativeCalls;
		if (bIndirect) IndirectSubmissions += NativeCalls;
	}
	auto FParallelMeshDrawCommandPass::Draw(FRHICommandList& Commands, const FMeshDrawCommandOverrideArgs& OverrideArgs,
		FMeshDrawCommandStateCache* Cache, FMeshDrawCommandPassStats* Statistics) const -> FMeshDrawCommandPassResult
	{ return Draw(Commands, 0, static_cast<uint32>(GetMeshDrawCommands().size()), OverrideArgs, Cache, Statistics); }
	auto FParallelMeshDrawCommandPass::Draw(FRHICommandList& Commands, uint32 StartIndex, uint32 NumMeshDrawCommands,
		const FMeshDrawCommandOverrideArgs& OverrideArgs, FMeshDrawCommandStateCache* StateCache, FMeshDrawCommandPassStats* Statistics) const -> FMeshDrawCommandPassResult
	{
		WaitForSetupTask();
		require(bFinalized || VisibleMeshDrawCommands.empty());
		FMeshDrawCommandPassResult Result;
		if (RenderFrame != GRenderFrameCounterRenderThread && !VisibleMeshDrawCommands.empty())
		{ Result.bComplete = false; return Result; }
		FMeshDrawCommandStateCache LocalCache; auto* Cache = StateCache ? StateCache : &LocalCache;
		if (StartIndex > VisibleMeshDrawCommands.size()
			|| NumMeshDrawCommands > VisibleMeshDrawCommands.size() - StartIndex)
		{ Result.bComplete = false; return Result; }
		if (InstanceCullingContext) return InstanceCullingContext->SubmitDrawCommands(VisibleMeshDrawCommands, OverrideArgs, StartIndex, NumMeshDrawCommands, Commands, Cache, Statistics);
		for (uint32 Index = StartIndex; Index < StartIndex + NumMeshDrawCommands; ++Index)
		{
			const uint32 Before = Cache->DrawCalls;
			const auto& Visible = VisibleMeshDrawCommands[Index];
			const bool Submitted = Visible.SubmitDraw(Commands, Cache, {.PassParameters = OverrideArgs.PassParameters});
			Result.Record(Visible.NumSourceDraws, Submitted, Cache->DrawCalls - Before, false);
			if (Statistics) Statistics->Record(Visible.SourceDrawIndex, Visible.NumSourceDraws, Submitted, Cache->DrawCalls - Before, false);
		}
		return Result;
	}

	void FParallelMeshDrawCommandPass::DispatchDynamicMeshDrawCommands(std::vector<FDynamicMeshCommandBuildRequest> Requests)
	{
		require(!SetupTask.IsValid() && !bFinalized);
		MaxNumDraws = static_cast<uint32>(VisibleMeshDrawCommands.size());
		for (const auto& Request : Requests) MaxNumDraws += static_cast<uint32>(Request.Elements.size());
		auto Build = [this, Requests = std::move(Requests)] {
			DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.GenerateDynamicMeshDrawCommands");
			FDynamicPassMeshDrawListContext Context(*this);
			auto Processor = FPassProcessorManager::CreateMeshPassProcessor(EShadingPath::Deferred, Pass, &Context);
			require(Processor);
			for (const auto& Request : Requests)
			{
				const auto First = VisibleMeshDrawCommands.size();
				const auto StorageStart = MeshDrawCommandStorage.size();
				const auto Pipeline = Processor->ResolvePipeline(Request.Batch, Request.ShaderMap,
					Request.Primitive.CollectedBinding->Declaration);
				if (Pipeline && Pipeline.GetState().IsBound())
				{
					const FMeshDrawCommandBuildInput Input{Request.Primitive, Request.Elements.front(), Pipeline, Request.Material};
					const auto Result = Processor->BuildMeshDrawCommands(Request.Batch, Input, Request.Elements, Request.BatchElementMask);
					if (Result) continue;
					VisibleMeshDrawCommands.resize(First);
					MeshDrawCommandStorage.resize(StorageStart);
					DURIN_ERROR("Mesh pass preparation failed: pass={}, error={}", static_cast<uint8>(Pass), Result.Error);
				}
				for (const auto& Draw : Request.Elements)
					if (Draw.GetBatchElementBit() & Request.BatchElementMask) FailedBuilds.push_back(Draw.ResolvedIndex);
			}
		};
		if (IsTaskSchedulerRunning()) SetupTask = Tasks::Launch("Renderer.GenerateDynamicMeshDrawCommands", std::move(Build));
		else Build();
	}

	void FParallelMeshDrawCommandPass::FinishDynamicMeshDrawCommands(FResolvedStaticMeshView& View)
	{
		WaitForSetupTask();
		SetupTask = {};
		for (const auto Index : FailedBuilds)
		{
			auto& Record = View.Draws[Index];
			Record.PassMask &= ~(1u << static_cast<uint32>(Pass));
			if (!Record.bReady || (Record.PassMask && (Pass == EMeshPipelinePass::SingleLayerWaterDepth
				|| Pass == EMeshPipelinePass::SingleLayerWater))) continue;
			Record.bReady = false;
			--View.Observations.ResourcePreparationSuccessfulDraws;
			++View.Observations.ResourcePreparationRejectedDraws;
		}
		FailedBuilds.clear();
	}

	void FParallelMeshDrawCommandPass::DispatchPassSetup(FRDGBuilder& Graph,
		const std::shared_ptr<const std::vector<FMeshDrawCommandCullingPayload>>& Inputs, const FGPUSceneDynamicContext* Context,
		bool bMerge, uint32 InstanceCount)
	{
		require(!SetupTask.IsValid() && !bFinalized);
		// Freeze admission before graph authoring asks whether this pass has geometry.
		std::erase_if(VisibleMeshDrawCommands, [&](const auto& Item) {
			return Item.SourceDrawIndex >= Inputs->size() || !(*Inputs)[Item.SourceDrawIndex].bAdmitted;
		});
		MaxNumDraws = static_cast<uint32>(VisibleMeshDrawCommands.size());
		auto Setup = [this, Inputs, Context, bMerge, InstanceCount] {
			DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.MeshPassSetup");
			const auto& Sources = *Inputs;
			auto& Visible = VisibleMeshDrawCommands;
			if (!std::ranges::is_sorted(Visible, {}, &FVisibleMeshDrawCommand::SourceDrawIndex))
				std::ranges::sort(Visible, {}, &FVisibleMeshDrawCommand::SourceDrawIndex);
			for (auto& Item : Visible)
			{
				const auto& Source = Sources[Item.SourceDrawIndex];
				Item.BasePass = Source.BasePass;
				Item.bSourceReady = Pass == EMeshPipelinePass::GBuffer || Pass == EMeshPipelinePass::ShadowDepth || Source.bSourceReady;
				if (Source.SceneData) Item.NumInstances = Source.SceneData->RangeInstanceCount;
			}
			if (InstanceCullingContext)
				InstanceCullingContext->SetupDrawCommands(Visible, Sources, Context, nullptr, bMerge);
			else if (bMerge && Context)
				GroupMeshDrawCommands(Visible, Sources, Pass, true, nullptr, InstanceCount);
			SourceCommandIndices.assign(Sources.size(), INDEX_NONE_U32);
			for (uint32 Index = 0; Index < Visible.size(); ++Index)
			{
				const auto& Item = Visible[Index];
				std::fill_n(SourceCommandIndices.begin() + Item.SourceDrawIndex, Item.NumSourceDraws, Index);
			}
			uint32 Cursor = 0;
			for (uint32 Bucket = 0; Bucket < BasePassRanges.size(); ++Bucket)
			{
				const uint32 First = Cursor;
				while (Cursor < Visible.size() && static_cast<uint32>(Visible[Cursor].BasePass) == Bucket) ++Cursor;
				BasePassRanges[Bucket] = {First, Cursor - First};
			}
			bFinalized = true;
		};
		if (MaxNumDraws < 2 || !IsTaskSchedulerRunning()) Setup();
		// RDG drains scene borrows on abandonment. Pure CPU passes only borrow their own task inputs.
		else if (Context || InstanceCullingContext)
			SetupTask = Graph.AddSetupTask(std::move(Setup), true, ERDGSetupTaskWaitPoint::Execute);
		else SetupTask = Tasks::Launch("Renderer.MeshPassSetup", std::move(Setup));
	}

	auto FParallelMeshDrawCommandPass::AppendInstanceIds(std::span<const FMeshDrawCommandCullingPayload> Sources,
		std::span<FGPUScenePrimitiveData> Primitives, std::vector<uint32>& DirectIds) -> bool
	{
		WaitForSetupTask();
		for (auto& Item : VisibleMeshDrawCommands)
		{
			if (Item.InstanceIdStream == FInstanceCullingDrawParams::Visible) continue;
			const auto Group = std::span(Sources).subspan(Item.SourceDrawIndex, Item.NumSourceDraws);
			const auto& Source = Group.front();
			if (!Source.SceneData) return false;
			auto& Data = Primitives[Source.Draw->PrimitiveIndex];
			const bool bSharedOffset = Item.NumSourceDraws == 1 && Source.Draw->Command->Geometry.InstanceCount <= 1;
			if (bSharedOffset && Data.InstanceIdOffset != INDEX_NONE_U32)
			{
				Item.PrimitiveIdBufferOffset = Data.InstanceIdOffset;
				continue;
			}
			const auto Count = Item.NumSourceDraws > 1 ? Item.NumSourceDraws
				: std::max({1u, Data.RangeInstanceCount, Source.Draw->Command->Geometry.InstanceCount});
			if (DirectIds.size() + uint64(Count) > UINT32_MAX / sizeof(uint32)) return false;
			Item.PrimitiveIdBufferOffset = static_cast<uint32>(DirectIds.size());
			if (Item.NumSourceDraws > 1)
				for (const auto& Member : Group) DirectIds.push_back(Member.SceneData->InstanceId);
			else
			{
				if (bSharedOffset) Data.InstanceIdOffset = Item.PrimitiveIdBufferOffset;
				if (Data.InstanceRanges.empty()) DirectIds.insert(DirectIds.end(), Count, Data.InstanceId);
				else for (const auto& Range : Data.InstanceRanges)
					for (uint32 Offset = 0; Offset < Range.NumInstances; ++Offset)
						DirectIds.push_back(Range.FirstInstance + Offset);
			}
		}
		return true;
	}

	auto DispatchMeshDrawCommands(FRDGBuilder& Graph, const FPreparedStaticMeshView& Prepared,
		FResolvedStaticMeshView& Resolved, const FGPUSceneDynamicContext& ExpectedContext,
		bool bAllowDynamicInstancing, uint32 InstanceCount, std::shared_ptr<FInstanceCullingContext> Culling) -> bool
	{
		if (!Resolved.GPUScenePrimitives.MatchesSubmission(ExpectedContext)) return false;
		auto Sources = std::make_shared<const std::vector<FMeshDrawCommandCullingPayload>>(
			BuildMeshDrawCommandCullingPayloads(Prepared, Resolved, Culling && Culling->IsCullingEnabled()));
		if (Resolved.GPUScenePrimitives.Context) Resolved.SetupSources = Sources;
		if (Culling) Resolved.GetMeshDrawCommandPass(Culling->GetPass()).SetInstanceCullingContext(std::move(Culling));
		for (const auto& Entry : Resolved.MeshDrawCommandPasses)
			if (Entry) Entry->DispatchPassSetup(Graph, Sources, Resolved.GPUScenePrimitives.Context,
				bAllowDynamicInstancing, InstanceCount);
		return true;
	}

	auto UploadMeshDrawInstanceIds(FRDGBuilder& Graph, FResolvedStaticMeshView& Resolved) -> bool
	{
		auto* Context = Resolved.GPUScenePrimitives.Context;
		auto Sources = std::move(Resolved.SetupSources);
		std::vector<uint32> DirectIds;
		for (const auto& Entry : Resolved.MeshDrawCommandPasses)
		{
			if (!Entry) continue;
			if (!Context)
			{
				if (Entry->GetInstanceCullingContext()) Entry->WaitForSetupTask();
				continue;
			}
			if (!Entry->AppendInstanceIds(*Sources, Resolved.GPUScenePrimitives.Records, DirectIds)) return false;
		}
		if (DirectIds.empty()) return true;
		Resolved.DirectInstanceIds = Context->UploadInstanceIds(Graph, DirectIds);
		return Resolved.DirectInstanceIds != nullptr;
	}

	auto SetupMeshDrawCommands(FRDGBuilder& Graph, const FPreparedStaticMeshView& Prepared,
		FResolvedStaticMeshView& Resolved, const FGPUSceneDynamicContext& ExpectedContext,
		bool bAllowDynamicInstancing, uint32 InstanceCount, std::shared_ptr<FInstanceCullingContext> Culling,
		FInstanceCullingAdmissionDiagnostics* Admission) -> bool
	{
		if (!DispatchMeshDrawCommands(Graph, Prepared, Resolved, ExpectedContext, bAllowDynamicInstancing, InstanceCount, Culling)
			|| !UploadMeshDrawInstanceIds(Graph, Resolved)) return false;
		if (Culling && Admission) *Admission = Culling->GetAdmission();
		return true;
	}
}
