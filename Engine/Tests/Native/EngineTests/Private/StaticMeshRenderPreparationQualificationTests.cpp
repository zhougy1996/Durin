#include "NativeTaskScheduler.h"
#include "NativeAssetRuntimeTestSupport.h"
#include "Tasks/TaskScheduler.h"
#include "StaticMeshRenderPreparationTestSupport.h"
#include "NativeDObjectTestSupport.h"
#include "NativeTestSupport.h"
#include "VulkanEngineTestSupport.h"
#include "QualificationViewPreparation.h"
#include "CoreGlobals.h"
#include "HAL/PlatformLTS.h"
#include "Misc/FileHelper.h"
#include "Modules/ModuleManager.h"
#include "Modules/ModuleTestSupport.h"
#include "DynamicRHI.h"
#include "RenderingThread.h"
#include "RHICommandList.h"
#include "Rendering/StaticMeshSceneProxy.h"
#include "Rendering/SplineMeshSceneProxy.h"
#include "RendererModule.h"
#include "Renderers/StaticMeshRenderPreparation.h"
#include "Renderers/ViewRenderTelemetry.h"
#include "SceneTestAccess.h"
#include "SceneInfo.h"
#include "SceneView.h"

using namespace Durin::Tests::Preparation;

TEST(FStaticMeshRenderPreparationQualificationTests,
	RecordsMixedGeometryPreparationBaseline)
{
	if (!Durin::GIsGameThreadIdInitialized)
	{
		Durin::GGameThreadId = Durin::FPlatformLTS::GetCurrentThreadId();
		Durin::GIsGameThreadIdInitialized = true;
	}
	Durin::Testing::FScopedTestTaskScheduler Scheduler;
	Durin::Testing::InitializeAssetSystemForTests();
	ASSERT_EQ(Durin::GDynamicRHI, nullptr);
	Durin::FModuleManager::Get().LoadModule("RenderCore");
	Durin::RHIInit(Durin::Tests::GetVulkanEngineTestInitializationContext());
	ASSERT_NE(Durin::GDynamicRHI, nullptr);
	Durin::InitRenderingThread();

	auto RenderData = MakeRenderData();
	const std::vector<Durin::FMaterialRenderProxyRef> Materials{
		MakeMaterial(Durin::EMaterialBlendMode::Opaque),
		MakeMaterial(Durin::EMaterialBlendMode::Masked),
		MakeMaterial(Durin::EMaterialBlendMode::Translucent),
		MakeMaterial(Durin::EMaterialBlendMode::Opaque, true)};
	Durin::FSceneTestOwner SceneOwner;
	auto& Scene = *SceneOwner;
	Durin::EnqueueRenderCommand("InitializePreparedStaticMeshResources",
		[&](Durin::FRHICommandListImmediate& CommandList) {
			ASSERT_TRUE(RenderData->InitResources(CommandList));
		});
	Durin::FlushRenderingCommands();

	constexpr size_t PrimitiveCount = 64;
	for (size_t Index = 0; Index < PrimitiveCount; ++Index)
	{
		std::unique_ptr<Durin::FPrimitiveSceneProxy> Proxy;
		if (Index % 2 == 0)
		{
			Proxy = std::make_unique<Durin::FStaticMeshSceneProxy>(
				RenderData.get(), Materials);
		}
		else
		{
			Durin::FSplineMeshRenderDynamicData Dynamic{
				.Params = {},
				.LocalBounds = Durin::FBox({-2.0, -2.0, -1.0}, {120.0, 40.0, 20.0})};
			Dynamic.Params.EndPosition = {100.0, 30.0, 10.0};
			Dynamic.Params.EndTangent = {80.0, 0.0, 10.0};
			Dynamic.Params.SourceForwardMin = -1.0;
			Dynamic.Params.SourceForwardMax = 1.0;
			Proxy = std::make_unique<Durin::FSplineMeshSceneProxy>(
				RenderData.get(), Materials, Dynamic);
		}
		Durin::FSceneInterfaceTestAccess::AddPrimitiveProxy(
			Scene, Durin::FPrimitiveComponentId(1000 + Index), std::move(Proxy),
			Durin::FMatrix(1.0));
	}
	Durin::FlushRenderingCommands();

	constexpr size_t WarmupFrames = 30;
	constexpr size_t MeasuredFrames = 120;
	constexpr size_t Runs = 3;
	struct FPreparationSample
	{
		double Nanoseconds = 0;
		size_t ContainerBytes = 0;
	};
	std::array<std::array<FPreparationSample, MeasuredFrames>, Runs> Samples{};
	Durin::EnqueueRenderCommand("CapturePreparedStaticMeshView",
		[&](Durin::FRHICommandListImmediate& CommandList) {
			// This is owned top-level container capacity, not allocator or
			// transitive material/RHI memory accounting.
			auto ContainerBytes = [](const Durin::FPreparedStaticMeshView& Prepared) {
				return Prepared.Primitives.capacity() * sizeof(Durin::FPreparedStaticMeshPrimitive)
					+ (Prepared.Opaque.capacity() + Prepared.Masked.capacity()
						+ Prepared.Translucent.capacity()) * sizeof(Durin::FPreparedStaticMeshDraw);
			};
			RecordProperty("baseline_primitives", std::to_string(PrimitiveCount));
			RecordProperty("baseline_draws", "256");
			RecordProperty("baseline_warmup_frames", std::to_string(WarmupFrames));
			RecordProperty("baseline_measured_frames", std::to_string(MeasuredFrames));
			RecordProperty("baseline_timing_authority", "diagnostic");
			for (size_t Run = 0; Run < Samples.size(); ++Run)
			{
				std::array<double, MeasuredFrames> Nanoseconds{};
				size_t PeakContainerBytes = 0;
				for (size_t Frame = 0; Frame < WarmupFrames + MeasuredFrames; ++Frame)
				{
					Scene.UpdateAllPrimitiveSceneInfos();
					const auto Start = std::chrono::steady_clock::now();
					const auto Prepared = Durin::PrepareStaticMeshView_RenderThread(
						CommandList, Scene.GetPrimitiveSceneInfos(), Durin::FSceneView{},
						Durin::ERasterMode::Solid);
					const auto End = std::chrono::steady_clock::now();
					ASSERT_EQ(Prepared.Primitives.size(), PrimitiveCount);
					ASSERT_EQ(Prepared.Opaque.size(), 128u);
					ASSERT_EQ(Prepared.Masked.size(), 64u);
					ASSERT_EQ(Prepared.Translucent.size(), 64u);
					ASSERT_EQ(Prepared.RejectedPrimitives, 0u);
					ASSERT_EQ(Prepared.PreparedSplinePrimitives, 32u);
					if (Frame >= WarmupFrames)
					{
						const size_t SampleIndex = Frame - WarmupFrames;
						auto& Sample = Samples[Run][SampleIndex];
						Sample.Nanoseconds =
							std::chrono::duration<double, std::nano>(End - Start).count();
						Sample.ContainerBytes = ContainerBytes(Prepared);
						Nanoseconds[SampleIndex] = Sample.Nanoseconds;
						PeakContainerBytes = std::max(PeakContainerBytes, Sample.ContainerBytes);
					}
				}
				std::ranges::sort(Nanoseconds);
				const double Median = (Nanoseconds[59] + Nanoseconds[60]) / 2.0;
				const double P95 = Nanoseconds[113]; // Nearest rank: ceil(0.95 * 120).
				std::cout << std::format("[GeometryPreparationBaseline] run={} median_ns={} p95_ns={} peak_container_bytes={} authority=diagnostic\n",
					Run + 1, Median, P95, PeakContainerBytes);
				RecordProperty(std::format("baseline_run_{}_median_ns", Run + 1), std::to_string(Median));
				RecordProperty(std::format("baseline_run_{}_p95_ns", Run + 1), std::to_string(P95));
				RecordProperty(std::format("baseline_run_{}_peak_container_bytes", Run + 1), std::to_string(PeakContainerBytes));
			}
		});
	Durin::FlushRenderingCommands();
	SceneOwner.Reset();
	Durin::FlushRenderingCommands();
	Durin::EnqueueRenderCommand("InitializePreparedStaticMeshResources",
		[&](Durin::FRHICommandListImmediate&) { RenderData->ReleaseResources(); });
	Durin::FlushRenderingCommands();
	Durin::ShutdownRenderingThread();
	Durin::RHIExit();
	if (HasFatalFailure()) return;

	const auto Path = Durin::Testing::CreateTestFixtureDirectory("GeometryPreparationBaseline") / "samples.csv";
	std::string Csv = "run,sample,nanoseconds,container_bytes\n";
	for (size_t Run = 0; Run < Samples.size(); ++Run)
	{
		for (size_t Index = 0; Index < Samples[Run].size(); ++Index)
		{
			const auto& Sample = Samples[Run][Index];
			Csv += std::format("{},{},{},{}\n", Run + 1, Index, Sample.Nanoseconds, Sample.ContainerBytes);
		}
	}
	ASSERT_TRUE(Durin::FFileHelper::SaveArrayToFile(std::as_bytes(std::span(Csv)), Path));
	std::cout << "[GeometryPreparationBaseline] csv=" << Path.generic_string() << '\n';
}

TEST(FStaticMeshRenderPreparationQualificationTests, ReusesDrawDescriptionsAcrossDisjointViews)
{
	using namespace Durin;
	constexpr uint32 Extent = 192;
	constexpr std::array ViewCenters{-128.0, 128.0};
	ASSERT_TRUE(IsTaskSchedulerRunning() || InitializeTaskScheduler(2));
	Testing::InitializeAssetSystemForTests();
	ASSERT_EQ(GDynamicRHI, nullptr);
	FModuleManager::Get().LoadModule("RenderCore");
	RHIInit(Tests::GetVulkanEngineTestInitializationContext());
	ASSERT_NE(GDynamicRHI, nullptr);
	InitRenderingThread();
	FRendererModule Renderer;
	FModuleTestHarness RendererLifecycle("DisjointViewCacheReuse");
	RendererLifecycle.Start(Renderer);

	FSceneTestOwner Scene;
	const std::vector Materials{MakeMaterial(EMaterialBlendMode::Opaque, true)};
	std::array<std::unique_ptr<FStaticMeshRenderData>, ViewCenters.size()> Meshes;
	for (auto& Mesh : Meshes)
	{
		Mesh = MakeRenderData();
		Mesh->MaterialSlots.resize(1);
		Mesh->LODResources[0].Sections.resize(1);
		Mesh->LODResources[0].IndexBuffer.Init({0, 1, 2});
		Mesh->RecalculateBounds();
	}
	EnqueueRenderCommand("InitializePreparedStaticMeshResources", [&](FRHICommandListImmediate& Commands) {
		for (auto& Mesh : Meshes) ASSERT_TRUE(Mesh->InitResources(Commands));
	});
	FlushRenderingCommands();
	if (!HasFatalFailure())
	{
		for (size_t Index = 0; Index < ViewCenters.size(); ++Index)
			FSceneInterfaceTestAccess::AddPrimitiveProxy(*Scene, FPrimitiveComponentId(Index + 1),
				std::make_unique<FStaticMeshSceneProxy>(Meshes[Index].get(), Materials),
				Math::TranslationMatrix(FVector3(ViewCenters[Index], 0.0, 0.5)));

		EnqueueRenderCommand("CapturePreparedStaticMeshView", [&](FRHICommandListImmediate& Commands) {
			const auto Target = GDynamicRHI->RHICreateTexture(Commands,
				FRHITextureCreateDesc::Create2D("DisjointViewCacheReuse", Extent, Extent, EPixelFormat::SRGBA8_UNORM)
					.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource));
			ASSERT_TRUE(Target);
			FSceneViewRenderOptions Options;
			Options.bEnableDynamicInstancing = false;
			Options.bEnableGPUCulling = false;
			std::array<FSceneViewInitOptions, ViewCenters.size()> Views;
			for (size_t Index = 0; Index < Views.size(); ++Index)
			{
				auto& View = Views[Index];
				View.UnconstrainedViewRect.Width = View.UnconstrainedViewRect.Height = Extent;
				View.Settings.Mode.RenderMode = ERenderMode::Unlit;
				View.ViewLocation = FVector3(ViewCenters[Index], 0.0, 0.0);
				View.ViewMatrix = Math::TranslationMatrix(-View.ViewLocation);
				View.ProjectionMatrix[0][0] = View.ProjectionMatrix[1][1] = 1.0 / 50.0;
				ASSERT_TRUE(Tests::PrepareQualificationView(Renderer, Commands, FSceneViewFamily(Scene.Get(), View, Options), Target));
			}

			static thread_local std::optional<FViewRenderTelemetry> Observed;
			SetViewRenderTelemetrySink(+[](const FViewRenderTelemetry& Value) { Observed = Value; });
			struct FResetTelemetrySink
			{
				~FResetTelemetrySink() { SetViewRenderTelemetrySink(nullptr); Observed.reset(); }
			} ResetSink;

			// Prime each view, then revisit both after the other mesh was the sole visible draw.
			for (size_t Frame = 0; Frame < 2 * Views.size(); ++Frame)
			{
				Observed.reset();
				++GRenderFrameCounterRenderThread;
				Commands.GetExecutor().SubmitBeginFrame();
				Renderer.BeginFrame_RenderThread(Commands);
				const auto Result = Renderer.RenderViewFamily_RenderThread(Commands,
					FSceneViewFamily(Scene.Get(), Views[Frame % Views.size()], Options), Target).Result;
				Commands.GetExecutor().SubmitEndFrame();
				ASSERT_EQ(Result, ERenderViewResult::Success);
				ASSERT_TRUE(Observed);
				EXPECT_EQ(Observed->Visibility.VisiblePrimitives, 1u);
				EXPECT_EQ(Observed->Visibility.FrustumCulledPrimitives, 1u);
				EXPECT_EQ(Observed->StaticMesh.NativeDrawSubmissions, 1u);
				if (Frame >= Views.size())
				{
					EXPECT_EQ(Observed->StaticMesh.DrawDescriptionBuilds, 0u);
					EXPECT_EQ(Observed->StaticMesh.DrawDescriptionReuses, 1u);
				}
			}
		});
		FlushRenderingCommands();
	}
	Scene.Reset();
	FlushRenderingCommands();
	RendererLifecycle.Shutdown();
	EnqueueRenderCommand("InitializePreparedStaticMeshResources", [&](FRHICommandListImmediate&) {
		for (auto& Mesh : Meshes) Mesh->ReleaseResources();
	});
	FlushRenderingCommands();
	ShutdownRenderingThread();
	RHIExit();
}
