#include "MeshDrawCommandTestSupport.h"
#include "Tasks/Task.h"
#include <deque>
#include "RenderingTest.h"
#include "ComputeShaderUtils.h"
#include "DynamicRHI.h"
#include "GPUScene.h"
#include "RHICapabilities.h"
#include "RHICommandList.h"
#include "RHIGPUReadback.h"
#include "RHIGlobals.h"
#include "Renderers/InstanceCulling.h"
#include "Renderers/InstanceCullingContext.h"
#include "Renderers/InstanceCullingDrawParams.h"
#include "Renderers/MeshDrawCommandStats.h"
#include "Renderers/GPUSceneRendering.h"
#include "Renderers/ViewPreparationMath.h"
#include "RDG/RDG.h"
#include "Renderers/RendererRDGAllocator.h"
#include "Renderers/RendererProfilingSamples.h"
#include "Renderers/ViewRenderTelemetry.h"
#include "SceneInfo.h"
#include "SceneTestAccess.h"
#include "SceneView.h"
#include <fstream>

namespace Durin
{
	namespace
	{
		using namespace RendererPrivate;
		enum class EDispatch { Split, Small, Native };
		constexpr uint32 Rows = 65536;
		constexpr uint32 Views = 65;
		constexpr uint32 FullViewsPerSplit = 65535 / (Rows / FInstanceCullingLoadBalancer::ThreadGroupSize);
		static_assert(FullViewsPerSplit == 63);
		constexpr auto PassType = EMeshPipelinePass::GBuffer;
		static_assert(FComputeShaderUtils::WrappedGroupStride == 128 && FInstanceCullingLoadBalancer::ThreadGroupSize == 64);

		struct FOutput
		{
			FBufferRHIRef Visible;
			FBufferRHIRef Indirect;
			uint32 FirstView;
			uint32 Count;
		};

		// Move one group between views to cross 65,536 without changing the batch totals.
		// The last view creates a partial row. Each view has both bins.
		auto ViewSize(uint32 Index, bool Small) -> uint32
		{
			if (Small) return 131 + Index;
			if (Index == 0) return Rows + FInstanceCullingLoadBalancer::ThreadGroupSize;
			if (Index == 1) return Rows - FInstanceCullingLoadBalancer::ThreadGroupSize;
			return Index + 1 == Views ? 32771u : Rows;
		}

		void Verify(FRHICommandListImmediate& Commands, const FOutput& Output,
			std::span<const FInstanceCullingDrawParams* const> Draws, uint32 Base, bool Singles, bool Small)
		{
			ASSERT_TRUE(Output.Visible && Output.Indirect);
			uint32 ExpectedSize = 0;
			for (uint32 I = 0; I < Output.Count; ++I) ExpectedSize += ViewSize(Output.FirstView + I, Small) + 1;
			ASSERT_EQ(Output.Visible->GetSize(), ExpectedSize * sizeof(uint32));
			ASSERT_EQ(Output.Indirect->GetSize(), Output.Count * sizeof(FRHIDrawIndexedIndirectArguments));
			FRHIGPUBufferReadback Visible, Indirect;
			Visible.EnqueueCopy(Commands, Output.Visible);
			Indirect.EnqueueCopy(Commands, Output.Indirect);
			Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
			ASSERT_TRUE(Visible.Wait(Commands));
			ASSERT_TRUE(Indirect.Wait(Commands));
			const auto* Ids = static_cast<const uint32*>(Visible.Lock(Output.Visible->GetSize()));
			const auto* Args = static_cast<const FRHIDrawIndexedIndirectArguments*>(Indirect.Lock(Output.Indirect->GetSize()));
			ASSERT_TRUE(Ids && Args);
			std::vector<uint32> Sorted;
			uint32 Offset = 0;
			for (uint32 I = 0; I < Output.Count; ++I)
			{
				const uint32 Size = ViewSize(Output.FirstView + I, Small);
				const uint32 Generic = Singles ? 2 : Size - 1;
				const auto& Draw = *Draws[Output.FirstView + I];
				const auto Stream = Draw.Result.InstanceData;
				const auto Arguments = Draw.Result.IndirectArgs;
				EXPECT_EQ(Stream.Offset, Offset * sizeof(uint32));
				EXPECT_EQ(Stream.Size, (Size + 1) * sizeof(uint32));
				EXPECT_EQ(Arguments.Offset, I * sizeof(*Args));
				EXPECT_EQ(Arguments.Size, sizeof(*Args));
				EXPECT_EQ(Args[I].InstanceCount, Generic);
				EXPECT_EQ(Args[I].IndexCount, 3u);
				EXPECT_EQ(Args[I].FirstIndex, 7u);
				EXPECT_EQ(Args[I].VertexOffset, -2);
				EXPECT_EQ(Args[I].FirstInstance, 0u);
				Sorted.assign(Ids + Offset, Ids + Offset + Size);
				// Visibility compaction is atomic. Singletons retain source order.
				std::sort(Sorted.begin(), Sorted.begin() + Generic);
				for (uint32 J = 0; J < Size; ++J)
					if (Sorted[J] != Base + Output.FirstView + I + J)
					{
						ADD_FAILURE() << "view " << Output.FirstView + I << " slot " << J << " ID " << Sorted[J];
						break;
					}
				Offset += Size;
				EXPECT_EQ(Ids[Offset++], Base + Output.FirstView + I);
			}
			Visible.Unlock();
			Indirect.Unlock();
		}

		void RunDispatch(FRHICommandListImmediate& Commands, FRendererRDGAllocator& Allocator,
			FInstanceCullingResources& Resources, FGPUScene& Scene, uint32 Base, bool Singles,
			EDispatch Mode, bool Profile, int Sample, std::ostream& CSV)
		{
			const bool Check = Sample == -1;
			const bool Small = Mode == EDispatch::Small;
			FGraphicsMinimalPipelineStateInitializer State;
			State.VertexDeclaration = new FTestMeshDeclaration;
			const auto Pipeline = AcquirePersistentPipelineState(State);
			const auto Indices = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("CullingIndices", 256, 4, EBufferUsageFlags::IndexBuffer));
			FMeshDrawCommand Command;
			Command.IndexBuffer = Indices;
			Command.DrawParameters = FRHIDrawIndexedArguments{3, 1, 7, -2, 0};
			Command.bCached = Command.bFinalized = true;
			Command.CachedPipelineId = Pipeline.GetId();
			Command.PrimitiveIdStreamIndex = 1;
			FGPUSceneDynamicContext Submission(Scene.shared_from_this());
			std::deque<FParallelMeshDrawCommandPass> Passes;
			FRDGBuilder Graph;
			if (Check) Graph.BeginCapture();
			FSceneUniformBuffer Uniforms;
			Uniforms.Set(Scene);
			FInstanceCullingManager Manager(Graph, Uniforms, Resources);
			const auto Limits = GDynamicRHI->RHIGetCapabilities()->MaxComputeWorkGroupCount;
			FSceneViewRenderOptions Options;
			Options.bEnableGPUCulling = true;
			FInstanceCullingTelemetry Stats;
			FViewFrustum Frustum{};
			for (uint32 Axis = 0; Axis < 3; ++Axis)
			{
				Frustum.Planes[Axis * 2][Axis] = 1;
				Frustum.Planes[Axis * 2 + 1][Axis] = -1;
			}
			for (auto& Plane : Frustum.Planes) Plane.w = 2;
			std::optional<Tasks::FTaskEvent> Gate;
			for (uint32 I = 0; I < Views; ++I)
			{
				auto& Pass = Passes.emplace_back(PassType);
				const uint32 Size = ViewSize(I, Small);
				const uint32 Generic = Singles ? 2 : Size - 1;
				const uint32 First = Base + I;
				Pass.ReservePassInputs(Size - Generic + 2);
				Pass.AddCachedMeshDrawCommand({.Command = &Command, .StateBucketId = 0, .SceneData = {First, Generic}});
				for (uint32 J = Generic; J < Size; ++J)
					Pass.AddCachedMeshDrawCommand({.Command = &Command, .StateBucketId = 0, .SceneData = {First + J}});
				if (Check) Pass.AddCachedMeshDrawCommand({.Command = &Command, .StateBucketId = 0, .SceneData = {First}, .bSpline = true});
				if (Small && I == 0)
				{
					Gate.emplace("Test.DeferredInstanceSetup");
					Pass.DispatchPassSetup(1, [Event = *Gate] { EXPECT_TRUE(Event.Wait(5.0)); });
				}
				else Pass.DispatchPassSetup();
				FInstanceCullingContext Context(PassType, Manager, FSceneView{}, Options, Stats, Check, &Frustum);
				ASSERT_TRUE(Context.UsesGeneratedIds());
				ASSERT_TRUE(Pass.DispatchInstanceSetup(Graph, Submission, true, First + Size, std::move(Context)));
			}
			// Keep source generation and command compaction outside the replay measurement.
			if (!Small) for (auto& Pass : Passes) Pass.WaitForSetupTask();

			// On the graphics queue both kernels record on this render thread.
			// Keep their timestamp overhead out of the uninstrumented series.
			static thread_local std::vector<FGPUTimingQueryRHIRef> Queries;
			Queries.clear();
			auto Subscription = RendererSamples::GPUCulling.Observe(Profile ?
				+[](const FGPUTimingQueryRHIRef& Q) { Queries.push_back(Q); } : nullptr);
			using Clock = std::chrono::steady_clock;
			auto Query = Small ? FGPUTimingQueryRHIRef{} : GDynamicRHI->RHICreateGPUTimingQuery();
			// The graphics timeline advances per submit info, including batched queue calls.
			// Only inline replay owns the backend here. Zero marks unavailable threaded data.
			const auto Submitted = [&]() -> uint64 {
				return Commands.IsRHIThreadEnabled() ? 0 : GDynamicRHI->RHIGetDiagnosticSnapshot().Completion.LastSubmittedToken;
			};
			const auto FirstToken = Submitted();
			const auto Before = GDynamicRHI->RHIGetMemoryStatistics();
			const auto Start = Clock::now();
			EXPECT_EQ(Stats.GPUCullingRequestedViews, Views);
			EXPECT_EQ(Stats.GPUCullingPolicyDisabledViews, 0u);
			Manager.BeginDeferredCulling(false);
			std::array<FInstanceCullingDrawParams*, Views> Draws{};
			for (auto& Draw : Draws) Draw = Graph.AllocParameters<FInstanceCullingDrawParams>();
		for (uint32 I = 0; I < Views; ++I)
		{
			if (I == FullViewsPerSplit && Mode == EDispatch::Split) Manager.BeginDeferredCulling(false);
			ASSERT_TRUE(Passes[I].BuildRenderingCommands(Graph, *Draws[I]));
		}
			if (Gate)
			{
				EXPECT_TRUE(Passes.front().HasPendingSetup());
				Gate->Trigger();
			}
			// The last view has a nonzero argument offset and a distinct candidate count.
			std::shared_ptr<const FGPUCullingVisibilityQuery> LastView;
			if (Small && !Singles)
			{
				auto& Consumer = Draws.back();
				const auto Pass = Graph.AddPass("Test.LastView", ERDGPassType::Graphics, Consumer,
					[](FRHICommandListImmediate&, const FInstanceCullingDrawParams& Params) {
						const auto Args = GetMeshDrawCommandOverrideArgs(Params);
						EXPECT_EQ(Args.IndirectArgs.Offset, (Views - 1) * sizeof(FRHIDrawIndexedIndirectArguments));
					});
				FMeshDrawCommandStatsManager Observation({.bGPUVisibility = true});
				LastView = Observation.QueueDrawRDGIndirectArgsReadback(Graph, PassType, *Consumer, Pass,
					[&Passes] {
						const auto& Context = Passes.back().GetInstanceCullingContext();
						return FGPUCullingVisibilityQuery::FInput{Context.GetCandidateCount(), Context.GetIndirectArgs()};
					});
				ASSERT_TRUE(LastView);
			}
			std::array<FOutput, 2> Outputs{};
			const uint32 Batches = Mode == EDispatch::Split ? 2 : 1;
			if (Check)
			{
				for (uint32 I = 0; I < Batches; ++I)
				{
					auto& Out = Outputs[I];
					Out.FirstView = I * FullViewsPerSplit;
					Out.Count = I + 1 == Batches ? Views - Out.FirstView : FullViewsPerSplit;
					const auto& DrawParams = *Draws[Out.FirstView];
					Graph.QueueBufferExtraction(DrawParams.InstanceIds,
						&Out.Visible, ERHIAccess::TransferRead);
					Graph.QueueBufferExtraction(DrawParams.DrawIndirectArgsBuffer, &Out.Indirect, ERHIAccess::TransferRead);
				}
			}
			if (Query) Commands.BeginGPUTimingQuery(Query);
			Graph.Execute(Commands, &Allocator);
			if (Query) Commands.EndGPUTimingQuery(Query);
			const auto Stop = Clock::now();
			Commands.BlockUntilGPUIdle();
			Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
			const auto Completed = Clock::now();
			const auto After = GDynamicRHI->RHIGetMemoryStatistics();
			const auto SubmitInfos = Submitted() - FirstToken;
			constexpr auto Upload = static_cast<uint32>(ERHIMemoryAllocationClass::TransferUpload);
			const auto& Initial = Before.Classes[Upload];
			const auto& Final = After.Classes[Upload];
			GDynamicRHI->RHICollectCompletedResources();
			if (LastView)
			{
				Commands.PollReadbacks();
				Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
				ASSERT_EQ(LastView->GetState(), ERHIGPUReadbackState::Ready);
				const auto Counts = LastView->GetCounts();
				ASSERT_TRUE(Counts);
				EXPECT_EQ(Counts->Visible, ViewSize(Views - 1, true) - 1);
			}
			if (Check)
			{
				const auto Capture = Graph.Capture();
				EXPECT_EQ(std::ranges::count_if(Capture.Passes, [](const auto& P) {
					return P.Name.find("GPUCulling") != std::string::npos;
				}), Batches * 2);
				for (uint32 I = 0; I < Batches; ++I) Verify(Commands, Outputs[I], Draws, Base, Singles, Small);
			}
			if (Small) return;
			const auto Time = GDynamicRHI->RHIGetGPUTimingResult(Query);
			ASSERT_EQ(Time.State, ERHIGPUTimingResultState::Ready);
			ASSERT_EQ(Queries.size(), Profile ? Batches * 2 : 0u);
			uint64 KernelNs = 0;
			for (const auto& Q : Queries)
			{
				const auto Result = Q->GetResult();
				ASSERT_EQ(Result.State, ERHIGPUTimingResultState::Ready);
				KernelNs += Result.DurationNanoseconds;
			}
			Queries.clear();
			if (Sample >= 0)
				CSV << Sample << ',' << Singles << ',' << static_cast<int>(Mode) << ',' << Stats.GPUCullingBufferBytes << ','
					<< std::chrono::duration_cast<std::chrono::nanoseconds>(Stop - Start).count() << ','
					<< Time.DurationNanoseconds << ',' << Batches * 2 << ',' << KernelNs << ',' << Limits[0] << ',' << Profile << ','
					<< std::chrono::duration_cast<std::chrono::nanoseconds>(Completed - Start).count() << ','
					<< After.UploadOperationCount - Before.UploadOperationCount << ',' << After.UploadBytes - Before.UploadBytes << ','
					<< Final.AllocationCount - Initial.AllocationCount << ',' << Final.AllocationBytes - Initial.AllocationBytes << ','
					<< Final.ArenaCapacityBytes << ',' << Final.ArenaReuseCount - Initial.ArenaReuseCount << ','
					<< Final.ArenaOversizeCount - Initial.ArenaOversizeCount << ',' << Final.ArenaWaitCount - Initial.ArenaWaitCount
					<< ',' << SubmitInfos << '\n';
		}
	}
}

using FInstanceDispatchVulkanTests = Durin::Testing::FRenderingTest;

TEST_F(FInstanceDispatchVulkanTests, WrappedDispatchAcrossViews)
{
	using namespace Durin;
	const auto* File = std::getenv("DURIN_WRAPPED_DISPATCH_CSV");
	const bool Large = File != nullptr;
	std::ofstream CSV;
	if (Large)
	{
		CSV.open(File);
		ASSERT_TRUE(CSV);
	}
	if (Large) CSV << "sample,single_dominant,mode,generated_bytes,cpu_ns,gpu_ns,dispatches,kernels_ns,native_max_x,profile,completion_ns,"
		"uploads,upload_bytes,allocations,allocation_bytes,capacity,reuses,oversize,waits,inline_graphics_submit_infos\n";
	(void)Rendering->GetRenderer();
	FSceneTestOwner Owner;
	EnqueueRenderCommand("WrappedDispatch", [&](FRHICommandListImmediate& Commands) {
		const auto* Caps = GDynamicRHI->RHIGetCapabilities();
		if (Large)
		{
			ASSERT_GE(Caps->MaxComputeWorkGroupCount[0], 65535u);
			ASSERT_GE(Caps->MaxStorageBufferRange, Rows * Views * 8u);
			ASSERT_TRUE(ShouldSampleRHIGPUTiming());
		}
		FRendererRDGAllocator Allocator;
		FInstanceCullingResources Resources;
		auto& Scene = *Owner->GPUScene;
		const auto Range = Scene.AllocateDynamicPrimitiveRange(ViewSize(0, !Large) + 2 * Views);
		for (uint32 I = 0; I < Range.Count; ++I)
			ASSERT_TRUE(Scene.WriteDynamicPrimitive(Range, I, FMatrix(1.0), FBox(FVector3(-1.0), FVector3(1.0)), {}, {}));
		{
			FRDGBuilder Graph;
			auto Update = Scene.Update(Graph);
			Graph.Execute(Commands, &Allocator);
			ASSERT_TRUE(Scene.CompleteUpdate(Graph, Update));
		}
		for (bool Singles : {false, true})
		{
			if (!Large)
			{
				RunDispatch(Commands, Allocator, Resources, Scene, Range.InstanceOffset, Singles, EDispatch::Small, false, -1, CSV);
				continue;
			}
			for (bool Profile : {false, true})
				for (int Sample = -1; Sample < 2 && !HasFailure(); ++Sample)
					for (int Step = 0; Step < 2 && !HasFailure(); ++Step)
						RunDispatch(Commands, Allocator, Resources, Scene, Range.InstanceOffset, Singles,
							(Sample + Step) % 2 ? EDispatch::Split : EDispatch::Native, Profile, Sample, CSV);
		}
		Scene.ReleaseDynamicPrimitiveRange(Range);
		Allocator.Release_RenderThread();
	});
	FlushRenderingCommands();
	if (Large) EXPECT_TRUE(CSV.flush());
}
