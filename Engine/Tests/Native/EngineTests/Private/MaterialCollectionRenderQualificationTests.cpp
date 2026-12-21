#include "NativeDerivedDataCacheEnvironment.h"
#include "NativeTestEnvironments.h"
#include "NativeTaskEnvironment.h"
#include "NativeAssetEnvironment.h"
#include "NativeAuthoredShaderEnvironment.h"
#include "NativeRenderingEnvironment.h"
#include "QualificationViewPreparation.h"
#include "CoreMinimal.h"
#include "MaterialCollectionRenderTestSupport.h"
#include <gtest/gtest.h>
#include "AssetRegistry/Scan.h"
#include "NativeTestSupport.h"
#include "Asset/AssetCompilingManager.h"
#include "Misc/FileHelper.h"
#include "Misc/MountPaths.h"
#include "Modules/ModuleManager.h"
#include "RendererModule.h"
#include "Renderers/SceneRendererProfiling.h"
#include "Renderers/ViewRenderTelemetry.h"
#include "SceneTestAccess.h"
#include "SceneView.h"
#include "DynamicRHI.h"
#include "RenderingThread.h"
#include "RHICommandList.h"

namespace Durin::Testing
{
	static TTestEnvironments<FDerivedDataCacheEnvironment, FTaskEnvironment, FAssetEnvironment, FAuthoredShaderEnvironment> Environments;
}

TEST(FMaterialCollectionRenderQualificationTests, RecordsStableWorldRenderViewBaseline)
{
	using namespace Durin;
	using namespace Durin::Tests;
	if (!FAssetCompilingManager::Get().IsAcceptingRequests())
		InitializeAssetCompilingManager();
	ASSERT_TRUE(FMountPaths::InitDefaultMountPoints());
	ASSERT_TRUE(RefreshAssetRegistry());
	FModuleManager::Get().LoadModule("RenderCore");
	Durin::Testing::FScopedRenderingEnvironment Rendering(Durin::ERHIBackend::Vulkan);
	auto& Renderer = Rendering.GetRenderer();
	{
		FCollectionRenderMaterial Inputs;
		ASSERT_NO_FATAL_FAILURE(Inputs.Initialize());
		FSceneTestOwner RedWorld;
		RedWorld->UpdateMaterialParameterCollection(Inputs.MakeSnapshot({1, 0, 0, 0}));
		const auto MaterialProxy = Inputs.Material->GetRenderProxy();
		EnqueueRenderCommand("PrepareCollectionBaseline", [&](FRHICommandListImmediate& Commands) {
			AddCollectionGeometry(*RedWorld, FProceduralGeometry::Create(Commands, 901, false), MaterialProxy);
		});
		FlushRenderingCommands();
		ASSERT_NO_FATAL_FAILURE(AddCollectionLight(*RedWorld));
		FlushRenderingCommands();
		const auto Root = Testing::CreateTestFixtureDirectory("MaterialCollectionBaseline");
		std::string Csv = "run,sample,render_view_ns,command_hits,command_misses\n";
		EnqueueRenderCommand("CaptureMaterialCollectionView", [&](FRHICommandListImmediate& Commands) {
			const auto View = CollectionView();
			const auto Target = GDynamicRHI->RHICreateTexture(Commands,
				FRHITextureCreateDesc::Create2D("CollectionBenchmark", 192, 108, EPixelFormat::SRGBA8_UNORM)
					.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource));
			ASSERT_TRUE(Target);
			static FViewRenderTelemetry Telemetry;
			for (uint32 Run = 0; Run < 3; ++Run)
			{
				ASSERT_TRUE(PrepareQualificationView(Renderer, Commands, Durin::FSceneViewFamily(RedWorld.Get(), View), Target));
				SetViewRenderTelemetrySink(+[](const FViewRenderTelemetry& Value) { Telemetry = Value; });
				std::vector<int64> Samples;
				for (int32 Sample = -30; Sample < 120; ++Sample)
				{
					++GRenderFrameCounterRenderThread;
					Commands.GetExecutor().SubmitBeginFrame();
					Renderer.BeginFrame_RenderThread(Commands);
					Telemetry.StaticMesh = {};
					const auto Begin = std::chrono::steady_clock::now();
					const auto Result = Renderer.RenderViewFamily_RenderThread(Commands, Durin::FSceneViewFamily(RedWorld.Get(), View), Target).Result;
					const auto Ns = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - Begin).count();
					EXPECT_EQ(Result, ERenderViewResult::Success);
					Commands.GetExecutor().SubmitEndFrame();
					if (Sample < 0) continue;
					EXPECT_EQ(Telemetry.StaticMesh.StaticMeshSuccessfulDraws, 2u);
					Samples.push_back(Ns);
					Csv += std::format("{},{},{},{},{}\n", Run, Sample, Ns,
						Telemetry.StaticMesh.PersistentCommandHits, Telemetry.StaticMesh.PersistentCommandMisses);
				}
				SetViewRenderTelemetrySink(nullptr);
				std::ranges::sort(Samples);
				std::cout << "[MaterialCollectionBaseline] run=" << Run << " median_ns=" << Samples[59]
					<< " p95_ns=" << Samples[113] << '\n';
			}
		});
		FlushRenderingCommands();
		ASSERT_TRUE(FFileHelper::SaveArrayToFile(std::as_bytes(std::span(Csv)), Root / "samples.csv"));
		RecordProperty("authority", "diagnostic-host-build");
		std::cout << "[MaterialCollectionBaseline] csv=" << (Root / "samples.csv").generic_string() << '\n';
		RedWorld.Reset();
	}
	FlushRenderingCommands();
}
