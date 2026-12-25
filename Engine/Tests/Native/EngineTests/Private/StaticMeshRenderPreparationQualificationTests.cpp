#include "NativeDerivedDataCacheEnvironment.h"
#include "NativeTestEnvironments.h"
#include "NativeTaskEnvironment.h"
#include "NativeAssetEnvironment.h"
#include "NativeAuthoredShaderEnvironment.h"
#include "NativeRenderingEnvironment.h"
#include "NativeAssetRuntimeTestSupport.h"
#include "Tasks/TaskScheduler.h"
#include "StaticMeshRenderPreparationTestSupport.h"
#include "MixedGeometryPreparationTestSupport.h"
#include "NativeDObjectTestSupport.h"
#include "NativeTestSupport.h"
#include "QualificationViewPreparation.h"
#include "CoreGlobals.h"
#include "Misc/FileHelper.h"
#include "Modules/ModuleManager.h"
#include "Modules/ModuleTestSupport.h"
#include "DynamicRHI.h"
#include "RenderingThread.h"
#include "RHICommandList.h"
#include "Rendering/StaticMeshSceneProxy.h"
#include "Rendering/SplineMeshSceneProxy.h"
#include "RendererModule.h"
#include "Renderers/ViewRenderTelemetry.h"
#include "SceneTestAccess.h"
#include "SceneInfo.h"
#include "SceneView.h"

namespace Durin::Testing
{
	static TTestEnvironments<FDerivedDataCacheEnvironment, FTaskEnvironment, FAssetEnvironment, FAuthoredShaderEnvironment> Environments;
}

using namespace Durin::Tests::Preparation;

TEST(FStaticMeshRenderPreparationQualificationTests, SelectsCachedCommandsAcrossDisjointAndMixedViews)
{
	using namespace Durin;
	constexpr uint32 Extent = 192;
	constexpr std::array ViewCenters{-128.0, 128.0};
	ASSERT_EQ(GDynamicRHI, nullptr);
	FModuleManager::Get().LoadModule("RenderCore");
	Durin::Testing::FScopedRenderingEnvironment Rendering(Durin::ERHIBackend::Vulkan);
	auto& Renderer = Rendering.GetRenderer();

	FSceneTestOwner Scene;
	const std::vector Materials{MakeMaterial(EMaterialBlendMode::Opaque, true)};
	struct FDynamicProxy final : FStaticMeshSceneProxy
	{
		using FStaticMeshSceneProxy::FStaticMeshSceneProxy;
		auto GetViewRelevance(const FSceneView& View) const -> FPrimitiveViewRelevance override
		{ return FPrimitiveSceneProxy::GetViewRelevance(View); }
		void DrawStaticElements(FStaticPrimitiveDrawInterface*) const override {}
	};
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

		// Only the right view sees the dynamic provider alongside its cached mesh.
		FSceneInterfaceTestAccess::AddPrimitiveProxy(*Scene, FPrimitiveComponentId(3),
			std::make_unique<FDynamicProxy>(Meshes.back().get(), Materials),
			Math::TranslationMatrix(FVector3(ViewCenters.back(), 10.0, 0.5)));
		EnqueueRenderCommand("VerifyReceiverRelevance", [&](FRHICommandListImmediate& Commands) {
			const auto Target = GDynamicRHI->RHICreateTexture(Commands,
				FRHITextureCreateDesc::Create2D("DisjointViewCacheReuse", Extent, Extent, EPixelFormat::SRGBA8_UNORM)
					.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource));
			ASSERT_TRUE(Target);
			FSceneViewRenderOptions Options;
			Options.bEnableDynamicInstancing = false;
			Options.bEnableInstanceRanges = false;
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

			// Revisit both views so the previous frame cannot supply the visible list.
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
				const size_t Dynamic = Frame % Views.size();
				EXPECT_EQ(Observed->Visibility.VisiblePrimitives, 1u + Dynamic);
				EXPECT_EQ(Observed->Visibility.FrustumCulledPrimitives, 2u - Dynamic);
				const auto& Mesh = Observed->StaticMesh;
				EXPECT_EQ(Mesh.NativeDrawSubmissions, 1u + Dynamic);
				EXPECT_EQ(Mesh.PersistentCommandHits, 1u);
				EXPECT_EQ(Mesh.PersistentCommandMisses, Dynamic);
				EXPECT_EQ(Mesh.ReceiverDynamicBuilds, Dynamic);
			}
		});
		FlushRenderingCommands();
	}
	Scene.Reset();
	FlushRenderingCommands();
	Rendering.ReleaseRenderer();
	EnqueueRenderCommand("InitializePreparedStaticMeshResources", [&](FRHICommandListImmediate&) {
		for (auto& Mesh : Meshes) Mesh->ReleaseResources();
	});
	FlushRenderingCommands();
}
