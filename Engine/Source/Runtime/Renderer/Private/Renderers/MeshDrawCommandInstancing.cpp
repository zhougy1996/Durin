#include "RenderTracing.h"
#include "Renderers/MeshPassProcessor.h"
#include "Renderers/CachedMeshDrawCommands.h"
#include "Tasks/TaskScheduler.h"
#include "Renderers/MeshVertexFactory.h"
#include "RHICommandList.h"
#include "RDG/RDG.h"
#include "Renderers/InstanceCulling.h"
#include "InstanceUniformShaderParameters.h"
#include "SceneView.h"
#include "Profiling/Profiling.h"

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
			if (Recording.Completion.IsValid()) FRDGBuilder::WaitForParallelRecording(Recording.Completion);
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
			FRDGBuilder::WaitForParallelRecording(Recording.Completion);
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
		if (SetupTask.IsValid() && !SetupTask.IsCompleted()) Set.Prerequisites.push_back(SetupTask);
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
		// Setup may have finished since RDG chose manual recording. Re-evaluate before allocating children.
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

		auto CanMatch(const FMeshDrawCommand& Draw) -> bool
		{
			return Draw.bFinalized && !Draw.IndirectArgs && Draw.CachedPipelineId && Draw.CachedPipelineId->VertexDeclaration;
		}

		auto MatchesStreamsAndBindings(const FMeshDrawCommand& A, const FMeshDrawCommand& B) -> bool
		{
			return A.IndexBuffer == B.IndexBuffer && A.IndexBufferOffset == B.IndexBufferOffset
				&& A.DepthBias == B.DepthBias && A.VertexStreams == B.VertexStreams
				&& A.VertexBindings == B.VertexBindings && A.FragmentBindings == B.FragmentBindings;
		}
	}

	auto FCachedMeshDrawCommand::MatchesForCachedStorage(const FCachedMeshDrawCommand& Other) const -> bool
	{
		// Pipeline includes the persistent state identity and the source selection.
		// A shared command must also preserve the original FirstInstance.
		return Pipeline == Other.Pipeline && Command.DrawParameters == Other.Command.DrawParameters
			&& CanMatch(Command) && CanMatch(Other.Command) && MatchesStreamsAndBindings(Command, Other.Command);
	}

	auto FMeshDrawCommand::MatchesForDynamicInstancing(const FMeshDrawCommand& Other) const -> bool
	{
		if (!CanMatch(*this) || !CanMatch(Other) || !MatchesPipelineState(CachedPipelineId, Other.CachedPipelineId))
			return false;
		// A run supplies its own instance offset. Compare all remaining arguments.
		return std::visit([&](auto Args) {
			const auto* Rhs = std::get_if<decltype(Args)>(&Other.DrawParameters);
			if (!Rhs) return false;
			Args.FirstInstance = Rhs->FirstInstance;
			return Args == *Rhs;
		}, DrawParameters) && MatchesStreamsAndBindings(*this, Other);
	}

	auto FMeshDrawCommand::GetDynamicInstancingHash() const -> uint32
	{
		// Storage uses this same candidate hash, then checks selection and FirstInstance.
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
		if (!Command || !Other.Command || DepthBias != Other.DepthBias) return false;
		return Command == Other.Command ? CanMatch(*Command) : Command->MatchesForDynamicInstancing(*Other.Command);
	}

	auto GroupMeshDrawCommands(FMeshCommandOneFrameArray& Visible, std::span<const FMeshDrawInstance> Sources,
		bool bMerge, std::vector<FMeshDrawCommandRun>* DrawRuns, uint32 InstanceCount) -> void
	{
		const auto CanGroup = [&](const FVisibleMeshDrawCommand& Item) {
			if (!Item.Command || Item.FirstInstanceInput >= Sources.size()) return false;
			const auto& Source = Sources[Item.FirstInstanceInput];
			if (!Source.SceneData.FitsInstanceCount(InstanceCount)) return false;
			return Source.Metadata.bSupportsDynamicInstancing || (DrawRuns && Source.Metadata.SupportsInstanceCulling());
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
				if (A.BasePass != B.BasePass
					|| (DrawRuns && Sources[A.FirstInstanceInput].Metadata.SupportsInstanceCulling()
						!= Sources[B.FirstInstanceInput].Metadata.SupportsInstanceCulling())
					|| !A.MatchesForDynamicInstancing(B)) break;
			}

			const uint32 RunStart = Output;
			while (First < End)
			{
				auto Leader = Visible[First];
				uint32 Next = First + 1;
				if (bMerge && Sources[Leader.FirstInstanceInput].Metadata.bSupportsDynamicInstancing)
					while (Next < End && Sources[Visible[Next].FirstInstanceInput].Metadata.bSupportsDynamicInstancing)
						++Next;
				if (Next - First > 1) Leader.NumInstances = Leader.NumSourceDraws = Next - First;
				Visible[Output++] = Leader;
				First = Next;
			}
			if (DrawRuns && Sources[Visible[RunStart].FirstInstanceInput].Metadata.SupportsInstanceCulling())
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
			const bool Submitted = Visible.SubmitDraw(Commands, Cache,
				{.InstanceIdByteOffset = DirectIdByteOffset, .PassParameters = OverrideArgs.PassParameters});
			Result.Record(Visible.NumSourceDraws, Submitted, Cache->DrawCalls - Before, false);
			if (Statistics) Statistics->Record(Visible.bSpline, Visible.NumSourceDraws, Submitted, Cache->DrawCalls - Before, false);
		}
		return Result;
	}

	void FParallelMeshDrawCommandPass::DispatchPassSetup(uint32 NumDynamicElements, TMoveOnlyFunction<void()> Generate)
	{
		require(!SetupTask.IsValid() && !bFinalized);
		MaxNumDraws = static_cast<uint32>(VisibleMeshDrawCommands.size()) + NumDynamicElements;
		auto Setup = [this, Generate = std::move(Generate)]() mutable {
			DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.MeshPassSetup");
			if (Generate) Generate();
			auto& Visible = VisibleMeshDrawCommands;
			// Cached and successful dynamic elements append one source per visible command.
			require(Visible.size() == Instances.size());
			for (size_t Index = 0; Index < Visible.size(); ++Index)
			{
				auto& Item = Visible[Index];
				check(Item.FirstInstanceInput == Index);
				const auto& Source = Instances[Index];
				Item.BasePass = Source.Metadata.BasePass;
				Item.bSpline = Source.Metadata.bSpline;
				Item.NumInstances = Source.SceneData.GetInstanceCountOverride();
			}
			if (Pass != EMeshPipelinePass::ShadowDepth)
			{
				// Dynamic builds and cached commands share a single pass order.
				const auto Less = [&](const FVisibleMeshDrawCommand& A, const FVisibleMeshDrawCommand& B) {
					if (A.BasePass != B.BasePass) return A.BasePass < B.BasePass;
					const auto& X = Instances[A.FirstInstanceInput];
					const auto& Y = Instances[B.FirstInstanceInput];
					if (A.BasePass == EMeshBasePass::Translucent)
					{
						if (X.SortDepth != Y.SortDepth) return X.SortDepth > Y.SortDepth;
						if (X.PrimitiveId != Y.PrimitiveId) return X.PrimitiveId < Y.PrimitiveId;
						if (X.SectionId != Y.SectionId) return X.SectionId < Y.SectionId;
					}
					else if (X.StateBucket != Y.StateBucket) return X.StateBucket < Y.StateBucket;
					return A.FirstInstanceInput < B.FirstInstanceInput;
				};
				if (!std::ranges::is_sorted(Visible, Less))
				{
					std::ranges::sort(Visible, Less);
					std::vector<FMeshDrawInstance> Ordered;
					Ordered.reserve(Visible.size());
					for (auto& Item : Visible)
					{
						Ordered.push_back(std::move(Instances[Item.FirstInstanceInput]));
						Item.FirstInstanceInput = static_cast<uint32>(Ordered.size() - 1);
					}
					Instances = std::move(Ordered);
				}
			}
		};
		if ((!NumDynamicElements && MaxNumDraws < 2) || !IsTaskSchedulerRunning()) Setup();
		else SetupTask = Tasks::Launch("Renderer.MeshPassSetup", std::move(Setup));
	}

	static auto AppendDirectIds(FVisibleMeshDrawCommand& Item, std::span<const FMeshDrawInstance> Sources,
		std::vector<uint32>& Ids) -> bool
	{
		const auto Group = Sources.subspan(Item.FirstInstanceInput, Item.NumSourceDraws);
		const auto& Source = Group.front();
		const auto& Data = Source.SceneData;
		if (!Data.HasInstanceId()) return false;
		const uint32 Override = Data.GetInstanceCountOverride();
		const auto Count = Item.NumSourceDraws > 1 ? Item.NumSourceDraws
			: Override ? Override : std::max(1u, Source.Metadata.InstanceCount);
		if (Ids.size() + uint64(Count) > UINT32_MAX / sizeof(uint32)) return false;
		Item.PrimitiveIdBufferOffset = static_cast<uint32>(Ids.size());
		if (Item.NumSourceDraws > 1)
			for (const auto& Member : Group) Ids.push_back(Member.SceneData.InstanceId);
		else if (!Override) Ids.insert(Ids.end(), Count, Data.InstanceId);
		else
		{
			Ids.resize(Ids.size() + Count);
			auto Out = Ids.end() - Count;
			Data.ForEachInstanceRange([&](uint32 First, uint32 Length) {
				std::iota(Out, Out + Length, First);
				Out += Length;
			});
		}
		return true;
	}

	void FParallelMeshDrawCommandPass::DispatchInstanceSetup(FRDGBuilder& Graph, const FGPUSceneDynamicContext* Context,
		bool bMerge, uint32 InstanceCount, std::shared_ptr<FInstanceCullingContext> Culling)
	{
		require(!bFinalized);
		InstanceCullingContext = std::move(Culling);
		auto Setup = [this, Context, bMerge, InstanceCount] {
			DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.InstanceSetup");
			auto& Visible = VisibleMeshDrawCommands;
			if (InstanceCullingContext && !InstanceCullingContext->IsCullingEnabled())
				for (auto& Source : Instances)
					if (Source.Metadata.Culling == EMeshInstanceCulling::Optional)
						Source.Metadata.Culling = EMeshInstanceCulling::None;
			const auto& Sources = Instances;
			if (InstanceCullingContext)
				InstanceCullingContext->SetupDrawCommands(Visible, Sources, Context, nullptr, bMerge);
			else if (bMerge && Context)
				GroupMeshDrawCommands(Visible, Sources, true, nullptr, InstanceCount);
			// Shadow draws retain source order. ID generation must visit every command.
			for (auto& Item : Visible)
			{
				++BasePassRanges[static_cast<uint32>(Item.BasePass)].NumCommands;
				if (Item.InstanceIdStream == FInstanceCullingDrawParams::Direct && Context
					&& !AppendDirectIds(Item, Sources, DirectIds))
					bValidIds = false;
			}
			uint32 Cursor = 0;
			for (auto& Range : BasePassRanges)
			{
				Range.FirstCommand = Cursor;
				Cursor += Range.NumCommands;
			}
			bFinalized = true;
		};
		// Only this continuation borrows the uploaded scene. RDG drains it on abandonment.
		if ((!SetupTask.IsValid() && MaxNumDraws < 2) || !IsTaskSchedulerRunning())
		{
			WaitForSetupTask();
			Setup();
		}
		else
		{
			const auto Order = SetupTask;
			SetupTask = Graph.AddSetupTask(std::move(Setup), Order.IsValid() ? std::span(&Order, 1) : std::span<const Tasks::FTask>{},
				Tasks::ETaskPriority::Normal, true, ERDGSetupTaskWaitPoint::Execute);
		}
	}

	void DispatchPassSetup(FMeshDrawCommandPassSet& Passes)
	{
		for (const auto& Entry : Passes.Entries)
			if (Entry) Entry->DispatchPassSetup();
	}

	auto DispatchInstanceSetup(FRDGBuilder& Graph,
		FMeshDrawCommandPassSet& Resolved, const FGPUSceneDynamicContext& ExpectedContext,
		bool bAllowDynamicInstancing, uint32 InstanceCount, std::shared_ptr<FInstanceCullingContext> Culling) -> bool
	{
		if (!Resolved.GPUSceneView.MatchesSubmission(ExpectedContext)) return false;
		// An empty pass still owns its culling context until the batch is consumed.
		if (Culling) Resolved.Get(Culling->GetPass());
		for (const auto& Entry : Resolved.Entries)
			if (Entry) Entry->DispatchInstanceSetup(Graph, Resolved.GPUSceneView.Context,
				bAllowDynamicInstancing, InstanceCount, Culling && Entry->GetPass() == Culling->GetPass() ? Culling : nullptr);
		return true;
	}

	auto SetupMeshDrawCommands(FRDGBuilder& Graph,
		FMeshDrawCommandPassSet& Resolved, const FGPUSceneDynamicContext& ExpectedContext,
		bool bAllowDynamicInstancing, uint32 InstanceCount, std::shared_ptr<FInstanceCullingContext> Culling) -> bool
	{
		if (!Resolved.GPUSceneView.MatchesSubmission(ExpectedContext)) return false;
		DispatchPassSetup(Resolved);
		return DispatchInstanceSetup(Graph, Resolved, ExpectedContext, bAllowDynamicInstancing, InstanceCount, std::move(Culling));
	}
}
