#include "VulkanRenderingTest.h"
#include "ComputeShaderUtils.h"
#include "DynamicRHI.h"
#include "GPUScene.h"
#include "RHICapabilities.h"
#include "RHICommandList.h"
#include "RHIGPUReadback.h"
#include "RHIGlobals.h"
#include "Renderers/InstanceCulling.h"
#include "Renderers/RendererRDGAllocator.h"
#include "Renderers/RendererProfilingSamples.h"
#include "Renderers/ViewRenderTelemetry.h"
#include "SceneInfo.h"
#include "SceneTestAccess.h"
#include "SceneView.h"
#include <fstream>

namespace Durin
{
	namespace RendererPrivate
	{
		struct FMeshDrawCommandPassTestAccess
		{
			static void Attach(FParallelMeshDrawCommandPass& Pass, std::unique_ptr<FInstanceCullingContext> Context)
			{
				Pass.InstanceCullingContext = std::move(Context);
			}
		};
	}

	// Reuse the production phase, packing, graph and kernels. Only the admission
	// ceiling differs between the linear baseline and the wrapped path.
	struct FInstanceCullingContextTestAccess
	{
		static void SetPortableLimit(FInstanceCullingManager& Manager, bool Wrapped)
		{
			Manager.DispatchLimits[0] = 65535;
			Manager.MaxGroups = Wrapped ? FComputeShaderUtils::GetMaxGroupCountWrapped(Manager.DispatchLimits) : 65535;
		}

		static auto& Work(FInstanceCullingContext& Context) { return Context.GPU->Work; }
	};

	namespace
	{
		using namespace RendererPrivate;
		enum class EDispatch { Split, Wrapped, Native };
		using FAccess = FInstanceCullingContextTestAccess;
		constexpr uint32 Rows = 65536;
		constexpr uint32 Views = 65;
		constexpr uint32 FullViewsPerSplit = 65535 / (Rows / FInstanceCullingLoadBalancer::ThreadGroupSize);
		constexpr uint32 LargeGroups = 66049;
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

		// The last view creates a partial row. Each view has both bins.
		auto ViewSize(uint32 Index) -> uint32 { return Index + 1 == Views ? 32771u : Rows; }

		void Verify(FRHICommandListImmediate& Commands, const FOutput& Output, uint32 Base, bool Singles)
		{
			ASSERT_TRUE(Output.Visible && Output.Indirect);
			uint32 ExpectedSize = 0;
			for (uint32 I = 0; I < Output.Count; ++I) ExpectedSize += ViewSize(Output.FirstView + I);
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
				const uint32 Size = ViewSize(Output.FirstView + I);
				const uint32 Generic = Singles ? 2 : Size - 1;
				EXPECT_EQ(Args[I].InstanceCount, Generic);
				EXPECT_EQ(Args[I].IndexCount, 3u);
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
			}
			Visible.Unlock();
			Indirect.Unlock();
		}

		void RunDispatch(FRHICommandListImmediate& Commands, FRendererRDGAllocator& Allocator,
			FInstanceCullingResources& Resources, FGPUScene& Scene, uint32 Base, bool Singles,
			EDispatch Mode, bool Profile, int Sample, std::ostream& CSV)
		{
			const bool Check = Sample == -1;
			FRDGBuilder Graph;
			if (Check) Graph.BeginCapture();
			FSceneUniformBuffer Uniforms;
			Uniforms.Set(Scene);
			FInstanceCullingManager Manager(Graph, Uniforms, Resources);
			if (Mode != EDispatch::Native) FAccess::SetPortableLimit(Manager, Mode == EDispatch::Wrapped);
			const auto Limits = GDynamicRHI->RHIGetCapabilities()->MaxComputeWorkGroupCount;
			FSceneViewRenderOptions Options;
			Options.bEnableGPUCulling = true;
			FInstanceCullingSetup Setup{Manager, Options, Check};
			FInstanceCullingTelemetry Stats;
			FViewFrustum Frustum{};
			for (uint32 Axis = 0; Axis < 3; ++Axis)
			{
				Frustum.Planes[Axis * 2][Axis] = 1;
				Frustum.Planes[Axis * 2 + 1][Axis] = -1;
			}
			for (auto& Plane : Frustum.Planes) Plane.w = 2;
			uint32 GenericGroups = 0, SingleGroups = 0;
			std::array<std::unique_ptr<FParallelMeshDrawCommandPass>, Views> Passes;
			for (uint32 I = 0; I < Views; ++I)
			{
				Passes[I] = std::make_unique<FParallelMeshDrawCommandPass>(PassType);
				auto& Pass = *Passes[I];
				auto Context = Setup.AdmitPass(Pass, Manager.RegisterView(FSceneView{}, Frustum), Stats);
				ASSERT_TRUE(Context && Context->UsesGeneratedIds()) << "Unavailable kernels: " << Stats.GPUCullingResourcesUnavailableViews;
				auto& Work = FAccess::Work(*Context);
				const uint32 Size = ViewSize(I);
				const uint32 Generic = Singles ? 2 : Size - 1;
				Work.Generic.Add(Base + I, Generic, 0);
				Work.Result.CandidateCount = Generic;
				Work.Result.Arguments.push_back({.IndexCount = 3});
				Work.UnCulled.ReserveStorage(Size - Generic);
				for (uint32 J = Generic; J < Size; ++J) Work.UnCulled.AddSingle(Base + I + J);
				GenericGroups += static_cast<uint32>(Work.Generic.GetBatches().size());
				SingleGroups += Work.UnCulled.GetNumBatches();
				ASSERT_LE(Context->GetCullingBufferBytes(), FInstanceCullingContext::MaximumGeneratedBytes);
				FMeshDrawCommandPassTestAccess::Attach(Pass, std::move(Context));
				ASSERT_TRUE(Manager.RegisterPass(Pass, Stats, false));
			}

			ASSERT_EQ(GenericGroups, Singles ? Views : LargeGroups);
			ASSERT_EQ(SingleGroups, Singles ? LargeGroups : Views);

			// On the graphics queue both kernels record on this render thread.
			// Keep their timestamp overhead out of the uninstrumented series.
			static thread_local std::vector<FGPUTimingQueryRHIRef> Queries;
			Queries.clear();
			auto Subscription = RendererSamples::GPUCulling.Observe(Profile ?
				+[](const FGPUTimingQueryRHIRef& Q) { Queries.push_back(Q); } : nullptr);
			using Clock = std::chrono::steady_clock;
			auto Query = GDynamicRHI->RHICreateGPUTimingQuery();
			// The graphics timeline advances per submit info, including batched queue calls.
			// Only inline replay owns the backend here. Zero marks unavailable threaded data.
			const auto Submitted = [&]() -> uint64 {
				return Commands.IsRHIThreadEnabled() ? 0 : GDynamicRHI->RHIGetDiagnosticSnapshot().Completion.LastSubmittedToken;
			};
			const auto FirstToken = Submitted();
			const auto Before = GDynamicRHI->RHIGetMemoryStatistics();
			const auto Start = Clock::now();
			ASSERT_TRUE(Manager.SealPhase(PassType));
			std::array<FOutput, 2> Outputs{};
			const uint32 Batches = Mode == EDispatch::Split ? 2 : 1;
			if (Check)
			{
				for (uint32 I = 0; I < Batches; ++I)
				{
					auto& Out = Outputs[I];
					Out.FirstView = I * FullViewsPerSplit;
					Out.Count = I + 1 == Batches ? Views - Out.FirstView : FullViewsPerSplit;
					auto& Work = FAccess::Work(Passes[Out.FirstView]->GetInstanceCullingContext());
					Graph.QueueBufferExtraction(Work.VisibleRange.GetBuffer(), &Out.Visible, ERHIAccess::TransferRead);
					Graph.QueueBufferExtraction(Work.ArgumentRange.GetBuffer(), &Out.Indirect, ERHIAccess::TransferRead);
				}
			}
			Commands.BeginGPUTimingQuery(Query);
			Graph.Execute(Commands, &Allocator);
			Commands.EndGPUTimingQuery(Query);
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
			const auto Time = GDynamicRHI->RHIGetGPUTimingResult(Query);
			ASSERT_EQ(Time.State, ERHIGPUTimingResultState::Ready);
			ASSERT_EQ(Stats.GPUCullingDispatchedViews, Views);
			ASSERT_EQ(Stats.GPUCullingDispatchFailureViews, 0u);
			if (Check)
			{
				const auto Capture = Graph.Capture();
				EXPECT_EQ(std::ranges::count_if(Capture.Passes, [](const auto& P) {
					return P.Name.find("GPUCulling") != std::string::npos;
				}), Batches * 2);
				uint32 Buffers = 0;
				uint64 GeneratedBytes = 0;
				for (const auto& Resource : Capture.Resources)
				{
					if (Resource.Name.find("Scene.InstanceCulling.") == std::string::npos) continue;
					++Buffers;
					if (!Resource.Name.ends_with(".Views")) GeneratedBytes += Resource.BufferSize;
				}
				EXPECT_EQ(Buffers, Batches * 7);
				EXPECT_EQ(GeneratedBytes, Stats.GPUCullingBufferBytes);
				for (uint32 I = 0; I < Batches; ++I) Verify(Commands, Outputs[I], Base, Singles);
			}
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

using FInstanceDispatchVulkanTests = Durin::Testing::FVulkanRenderingTest;

TEST_F(FInstanceDispatchVulkanTests, WrappedDispatchAcrossViews)
{
	using namespace Durin;
	const auto* File = std::getenv("DURIN_WRAPPED_DISPATCH_CSV");
	if (!File) GTEST_SKIP() << "Set DURIN_WRAPPED_DISPATCH_CSV for the large Vulkan replay";
	std::ofstream CSV(File);
	ASSERT_TRUE(CSV);
	CSV << "sample,single_dominant,mode,generated_bytes,cpu_ns,gpu_ns,dispatches,kernels_ns,native_max_x,profile,completion_ns,"
		"uploads,upload_bytes,allocations,allocation_bytes,capacity,reuses,oversize,waits,inline_graphics_submit_infos\n";
	(void)Rendering->GetRenderer();
	FSceneTestOwner Owner;
	EnqueueRenderCommand("WrappedDispatch", [&](FRHICommandListImmediate& Commands) {
		const auto* Caps = GDynamicRHI->RHIGetCapabilities();
		ASSERT_GE(Caps->MaxComputeWorkGroupCount[0], 65535u);
		ASSERT_GE(Caps->MaxStorageBufferRange, Rows * Views * 8u);
		ASSERT_TRUE(ShouldSampleRHIGPUTiming());
		FRendererRDGAllocator Allocator;
		FInstanceCullingResources Resources;
		auto& Scene = *Owner->GPUScene;
		const auto Range = Scene.AllocateDynamicPrimitiveRange(Rows + Views - 1);
		for (uint32 I = 0; I < Range.Count; ++I)
			ASSERT_TRUE(Scene.WriteDynamicPrimitive(Range, I, FMatrix(1.0), FBox(FVector3(-1.0), FVector3(1.0)), {}, {}));
		{
			FRDGBuilder Graph;
			auto Update = Scene.Update(Graph);
			Graph.Execute(Commands, &Allocator);
			ASSERT_TRUE(Scene.CompleteUpdate(Graph, Update));
		}
		// Each three-sample cycle rotates the first mode. Warm up three
		// times and verify once before collecting each series.
		for (bool Singles : {false, true})
			for (bool Profile : {false, true})
				for (int Sample = -4; Sample < 36 && !HasFailure(); ++Sample)
					for (int Step = 0; Step < 3 && !HasFailure(); ++Step)
						RunDispatch(Commands, Allocator, Resources, Scene, Range.InstanceOffset, Singles,
							static_cast<EDispatch>((Sample + 6 + Step) % 3), Profile, Sample, CSV);
		Scene.ReleaseDynamicPrimitiveRange(Range);
		Allocator.Release_RenderThread();
	});
	FlushRenderingCommands();
	CSV.flush();
	EXPECT_TRUE(CSV);
}
