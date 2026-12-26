#include "UnitOrthoCameraTestSupport.h"
#include "VolumeTrackTestSupport.h"
#include "BufferVisualizationData.h"
#include "BufferVisualizationCapture.h"
#include "Misc/FileHelper.h"
#include "Image/ImageDecoder.h"
#include "Yaml/Yaml.h"
#include "PostProcessFadeTestSupport.h"
#include "EngineTestEnvironment.h"
#include "Actors/PostProcessVolume.h"
#include "Engine/World.h"
#include "NativeDerivedDataCacheEnvironment.h"
#include "VulkanRenderingTest.h"
#include "Threading/QueuedThreadPool.h"
#include "RenderTracing.h"
#include <iomanip>
#include "RHIGlobals.h"
#include "../../MaterialTestCompilation.h"
#include "PreDisplayReadbackTestSupport.h"
#include "RHITransition.h"
#include "ShaderCore.h"
#include "Tasks/TaskScheduler.h"
#include "Tasks/Task.h"
#include "GBufferGraphOutput.h"
#include "RDG/RDGTextureTransfer.h"
#include "GBufferReadbackTestSupport.h"
#include "GeometryDepthCaptureTestSupport.h"
#include "TextureCopyReadbackTestSupport.h"
#include "MaterialRenderProxyUpdateTestSupport.h"
#include "Rendering/StaticMeshBatchPublication.h"
#include "DObject/Package.h"
#include "Hash/XxHash.h"
#include "Threading/ThreadEvent.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionArithmetic.h"
#include "Materials/MaterialExpressionScene.h"
#include "MaterialCollectionRenderTestSupport.h"
#include "Materials/MaterialExpressionVector.h"
#include "Materials/MaterialExpressionSwitch.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialExpressionCustomData.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialExpressionTextureParameter.h"
#include "Materials/MaterialExpressionTextureSample.h"
#include "Materials/MaterialExpressionVector4Parameter.h"
#include "Misc/UnifiedError.h"
#include "StaticMeshRenderPreparationTestSupport.h"
#include "StaticMeshTestAccess.h"
#include "PSOPrecache.h"
#include "PSOPrecacheComponent.h"
#include "Renderers/MeshVertexFactory.h"
#include "Renderers/MeshPassProcessor.h"
#include "Renderers/MeshSelectionDiagnostics.h"
#include "Renderers/InstanceCulling.h"
#include "MeshReadbackTestSupport.h"
#include "Renderers/RendererRDGAllocator.h"
#include "Resources/RendererResourceCoordinator.h"
#include "Renderers/MaterialPSOPrecacheCollector.h"
#include "Materials/MaterialShaderMap.h"
#include "Materials/MaterialCompilationConfiguration.h"
#include "Materials/MaterialProgramCompiler.h"
#include "GeometrySubmissionTestSupport.h"
#include "InspectionMaterialQualification.h"
#include "CustomVisualizationTestSupport.h"
#include "Asset/PackageReload.h"
#include "QualificationViewPreparation.h"
#include "Texture/Texture2D.h"
#include "Texture/Texture2DCompilation.h"
#include "Texture/TextureCube.h"
#include "Texture/TextureCubeRenderResource.h"
#include "Image/Image.h"
#include "PBRLighting.h"
#include "GBufferContract.h"
#include "Actors/SkyLightActor.h"
#include "Components/SkyLightComponent.h"
#include <glm/gtc/packing.hpp>
#include "Asset/AssetCompilingManager.h"
#include "LightSceneTestSupport.h"
#include "Renderers/MeshPipelineDescription.h"
#include "Renderers/RendererProfilingSamples.h"
#include "Modules/ModuleManager.h"
#include "Modules/ModuleTestSupport.h"
#include "Renderers/SceneVisibility.h"
#include "Renderers/ViewRenderTelemetry.h"
#include "Renderers/DirectionalShadowView.h"
#include "Renderers/DirectionalShadowRenderer.h"
#include "SceneView.h"
#include "Asset/PackageSerialization.h"
#include "Asset/Load.h"
#include "Components/StaticMeshComponent.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Engine/Actor.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "Engine/Engine.h"
#include "DObject/Class.h"
#include "DObject/ObjectLifecycle.h"
#include "DynamicRHI.h"
#include "RHITextureReference.h"
#include "RenderResource.h"
#include "AssetRegistry/Scan.h"
#include "DObject/DObjectGlobals.h"
#include "Rendering/StaticMeshSceneProxy.h"
#include "Rendering/InstancedStaticMeshSceneProxy.h"
#include "Rendering/MeshBatch.h"
#include "Rendering/StaticMeshBatchBinding.h"
#include "Rendering/MeshGeometryRecord.h"
#include "CoreGlobals.h"
#include "HAL/PlatformLTS.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstance.h"
#include "Materials/MaterialParameterCollection.h"
#include "Materials/MaterialRenderProxy.h"
#include "Math/Operations.h"
#include "Misc/Paths.h"
#include "Misc/MountPaths.h"
#include "NativeTestSupport.h"
#include "RHICommandList.h"
#include "RenderingThread.h"
#include "RendererModule.h"
#include "../../SceneViewWarmup.h"
#include "Renderers/ViewInfo.h"
#include "Renderers/SceneViewPreparation.h"
#include "RDG/RDG.h"
#include "Renderers/DirectionalShadowRendering.h"
#include "SceneTestAccess.h"
#include "SceneInfo.h"
#include "GPUScene.h"
#include "StaticMesh/StaticMesh.h"
#include "StaticMesh/StaticMeshResources.h"
#include <barrier>
#include <gtest/gtest.h>
#include <vulkan/vulkan.hpp>
#include "VulkanRHIPrivate.h"
#include "Misc/MountPathTestSupport.h"
#include "GeometryViewTestSupport.h"

namespace Durin::Tests
{
	DURIN_IMPLEMENT_GLOBAL_SHADER(FDepthCaptureVertexShader);
	DURIN_IMPLEMENT_GLOBAL_SHADER(FDepthCaptureFragmentShader);

	auto MaterialTaskOptions() -> Durin::Testing::FTaskEnvironmentOptions
	{
		const char* Profile = std::getenv("DURIN_PROFILE_GBUFFER_TRANSLATION");
		if (!Profile) return {};
		const std::string_view Mode(Profile);
		if (Mode == "replay") return {.Workers = std::max(2u, GetDefaultThreadPoolThreadCount())};
		if (Mode == "trace" || Mode == "grouping" || Mode == "default") return {.Workers = 8};
		return {};
	}

	[[maybe_unused]] auto* Cache = testing::AddGlobalTestEnvironment(
		new Durin::Testing::FDerivedDataCacheEnvironment);
	[[maybe_unused]] auto* DepthEnvironment = testing::AddGlobalTestEnvironment(
		new FGeometryDepthEnvironment(MaterialTaskOptions()));
}

namespace
{
	using namespace Durin::Tests::Preparation;

	struct FScopedMeshDrawRecordingPolicy
	{
		std::string Previous;
		explicit FScopedMeshDrawRecordingPolicy(const char* Value)
		{
			if (const char* Existing = std::getenv("DURIN_MESH_DRAW_RECORDING")) Previous = Existing;
			Set(Value);
		}
		~FScopedMeshDrawRecordingPolicy() { Set(Previous.c_str()); }
		static auto Set(const char* Value) -> void
		{
#if defined(_WIN32)
			_putenv_s("DURIN_MESH_DRAW_RECORDING", Value);
#else
			if (*Value) setenv("DURIN_MESH_DRAW_RECORDING", Value, 1);
			else unsetenv("DURIN_MESH_DRAW_RECORDING");
#endif
		}
	};

}

using FMaterialAnimationVulkanTests = Durin::Testing::FVulkanRenderingTest;
using FMaterialCustomDataVulkanTests = Durin::Testing::FVulkanRenderingTest;
using FMaterialParameterCollectionVulkanTests = Durin::Testing::FVulkanRenderingTest;
using FMaterialRenderingVulkanTests = Durin::Testing::FVulkanRenderingTest;

TEST_F(FMaterialAnimationVulkanTests, DynamicBatchesReflectResourceAndNumericUpdates)
{
	using namespace Durin;
	using namespace Durin::Tests;
	if (!FAssetCompilingManager::Get().IsAcceptingRequests())
		InitializeAssetCompilingManager();
	ASSERT_TRUE(FMountPaths::InitDefaultMountPoints());
	ASSERT_TRUE(Durin::RefreshAssetRegistry());
	auto& Renderer = Rendering->GetRenderer();
	{
		TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
		TStrongObjectPtr<DMaterialExpressionTextureSampleParameter2D> Sample(
			NewObject<DMaterialExpressionTextureSampleParameter2D>());
		Sample->Id = FGuid::NewGuid();
		Sample->Metadata = {.Id = FGuid::NewGuid(), .Name = "EarlyCommandTexture"};
		TStrongObjectPtr<DMaterialExpressionScalarParameter> Brightness(
			NewObject<DMaterialExpressionScalarParameter>());
		Brightness->Id = FGuid::NewGuid();
		Brightness->Metadata = {.Id = FGuid::NewGuid(), .Name = "EarlyCommandBrightness"};
		Brightness->DefaultValue = 1.0f;
		TStrongObjectPtr<DMaterialExpressionMultiply> Product(NewObject<DMaterialExpressionMultiply>());
		Product->Id = FGuid::NewGuid();

		Product->A = {Sample.Get(), 1};
		Product->B = {Brightness.Get()};
		FMaterialRootInputs Outputs;
		Outputs.Get(EMaterialProperty::MP_BaseColor) = {Product.Get()};
		const std::array<DMaterialExpression*, 3> Expressions{Sample.Get(), Brightness.Get(), Product.Get()};
		ASSERT_TRUE(Material->SetMaterialExpressions(Expressions, Outputs));
		Durin::FAssetCompilingManager::Get().FinishCompilationForObject(*Material);
		ASSERT_EQ(Material->GetMaterialCompileStatus().State, EMaterialCompileState::Ready);
		FSceneTestOwner Owner;
		FProceduralGeometry Geometry;
		std::array<FMeshGeometryRecord::FRef, 2> Publications;
		FTextureReference Reference, CubeReference;
		Reference.BeginInit_GameThread();
		CubeReference.BeginInit_GameThread();
		std::array<FTextureRHIRef, 2> Textures;
		const auto MaterialProxy = Material->GetRenderProxy();
		const auto TextureField = Material->GetGameThreadShaderMap()->FindParameterField({.Name = Sample->Metadata.Name});
		ASSERT_TRUE(TextureField);
		const auto TextureIndex = *TextureField;
		TStrongObjectPtr<DMaterialInstanceDynamic> Bright(DMaterialInstanceDynamic::Create(Material.Get()));
		ASSERT_TRUE(Bright);
		const auto BrightProxy = Bright->GetRenderProxy();
		{
			TStrongObjectPtr<DTexture2D> Asset(NewObject<DTexture2D>());
			const FMaterialParameterInfo Info{.Name = Sample->Metadata.Name};
			ASSERT_TRUE(Bright->SetTextureParameterValue(Info.Name, Asset.Get()));
			FlushRenderingCommands();
			const auto External = Reference.GetTextureReferenceRHI();
			ASSERT_TRUE(External);
			ASSERT_TRUE(Asset->GetTextureReferenceRHI());
			ASSERT_NE(External, Asset->GetTextureReferenceRHI());
			const std::array Updates{FMaterialDynamicParameterUpdate::SetTextureReferenceByInfo(Info, External)};
			ASSERT_TRUE(Bright->ApplyDynamicParameterUpdates(Updates));
			FMaterialParameterValue Local;
			ASSERT_TRUE(Bright->GetLocalParameterValueByInfo(Info, Local));
			EXPECT_EQ(Local.GetTexture().TextureReference, External);
			EXPECT_FALSE(Material->SetParameterValueByInfo(Info, Local));
			EXPECT_FALSE(Bright->SetParameterValueByInfo(Info, Local));
			ASSERT_TRUE(Bright->SetTextureParameterValue(Info.Name, Asset.Get()));
			ASSERT_TRUE(Bright->GetLocalParameterValueByInfo(Info, Local));
			EXPECT_EQ(Local.GetTexture().Texture.Get(), Asset.Get());
			EXPECT_FALSE(Local.GetTexture().TextureReference);
			ASSERT_TRUE(Bright->ClearParameterValueByInfo(Info));
		}
		EnqueueRenderCommand("CapturePreparedStaticMeshView", [&](FRHICommandListImmediate& Commands) {
			const std::array<std::array<uint8, 4>, 2> Colors{{{255, 0, 0, 255}, {0, 255, 0, 255}}};
			for (size_t Index = 0; Index < Textures.size(); ++Index)
			{
				Textures[Index] = GDynamicRHI->RHICreateTexture(Commands,
					FRHITextureCreateDesc::Create2D("EarlyCommandTexture", 1, 1, EPixelFormat::RGBA8_UNORM)
						.SetFlags(ETextureCreateFlags::ShaderResource));
				ASSERT_TRUE(Textures[Index]);
				Commands.UpdateTexture2D(Textures[Index], 0, 0,
					{0, 0, 0, 0, 1, 1}, 4, std::as_bytes(std::span(Colors[Index])));
				Commands.Transition({Textures[Index], {Durin::ERHITextureAspect::Color, 0, 1, 0, 1},
					Durin::ERHIAccess::TransferWrite, Durin::ERHIAccess::GraphicsShaderRead});
			}
			Reference.SetReferencedTexture_RenderThread(Textures[0]);
			ASSERT_TRUE(MaterialProxy->EvaluateUniformExpressions_RenderThread());
			FMaterialTextureValue Texture;
			Texture.TextureReference = Reference.GetTextureReferenceRHI();
			MaterialProxy->UpdateParameter_RenderThread(TextureIndex, Texture);
			BrightProxy->UpdateParameter_RenderThread(TextureIndex, Texture);
			FProceduralProxy Proxy;
			Proxy.Geometry = FProceduralGeometry::Create(Commands, 1, false);
			Proxy.Materials = {MaterialProxy, MaterialProxy};
			ASSERT_TRUE(Proxy.PublishGeometry());
			Geometry = Proxy.Geometry;
			Publications = Proxy.Publications;
		});
		FlushRenderingCommands();
		FMatrix Transform(1.0);
		auto Publish = [&](FMaterialRenderProxy* FirstSection) {
			auto Proxy = std::make_unique<FProceduralProxy>();
			Proxy->Geometry = Geometry;
			Proxy->Publications = Publications;
			Proxy->Materials = {FirstSection, MaterialProxy};
			EXPECT_TRUE(FSceneInterfaceTestAccess::ReplacePrimitiveProxy(*Owner,
				FPrimitiveComponentId(410), std::move(Proxy), Transform, true));
			FlushRenderingCommands();
		};
		Publish(MaterialProxy);
		FSceneViewInitOptions View;
		View.UnconstrainedViewRect.Width = 192; View.UnconstrainedViewRect.Height = 108;
		View.Settings.Mode.RenderMode = ERenderMode::Unlit;
		View.Settings.Mode.VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled;
		View.MaterialTimeSeconds = 0;
		// Initial command creation belongs to asynchronous loading. The observed
		// sequence starts warm, then mutates only bindings/values, never shader programs.
		ASSERT_EQ(RenderPreparedGeometryView(Renderer, *Owner, View,
			FRHITextureCreateDesc::Create2D("EarlyCommandPreparation", 192, 108, EPixelFormat::SRGBA8_UNORM)
				.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy)),
			ERenderViewResult::Success);
		std::array<FByteBuffer, 12> Pixels;

		const auto WarmPSOs = GDynamicRHI->RHIGetPipelineCacheStatistics().GraphicsPipelines.NativeCreations;
		static FViewRenderTelemetry Telemetry;
		const auto DrawFamily = [&](FRHICommandListImmediate& Commands, FByteBuffer& Output) {
			const auto Target = GDynamicRHI->RHICreateTexture(Commands,
				FRHITextureCreateDesc::Create2D("EarlyCommandOutput", 192, 108, EPixelFormat::SRGBA8_UNORM)
					.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy));
			SetViewRenderTelemetrySink(+[](const FViewRenderTelemetry& Value) { Telemetry = Value; });
			const auto Result = Renderer.RenderViewFamily_RenderThread(Commands, Durin::FSceneViewFamily(&*Owner, View), Target).Result;
			SetViewRenderTelemetrySink(nullptr);
			ASSERT_EQ(Result, ERenderViewResult::Success);
			ReadGeometryTexture(Commands, Target, Output);
		};
		const auto Draw = [&](FRHICommandListImmediate& Commands, FByteBuffer& Output) {
			FGeometryQualificationFrame FrameScope(Commands);
			DrawFamily(Commands, Output);
		};
		for (size_t Frame = 0; Frame < Pixels.size(); ++Frame)
		{
			if (Frame == 5)
			{
				ASSERT_TRUE(Bright->SetScalarParameterValue(Brightness->Metadata.Name, 1.0f));
				ASSERT_TRUE(Material->SetScalarParameterValue(Brightness->Metadata.Name, 0.25f));
				Publish(MaterialProxy);
			}
			if (Frame == 6) { Transform = Math::ScaleMatrix(FVector3(0.5)); Owner->UpdatePrimitiveTransform(FPrimitiveComponentId(410), Transform); }
			if (Frame == 8) Owner->UpdatePrimitiveVisibility(FPrimitiveComponentId(410), false);
			if (Frame == 9) Owner->UpdatePrimitiveVisibility(FPrimitiveComponentId(410), true);
			if (Frame == 10 || Frame == 11)
			{
				EnqueueRenderCommand("ChangeMaterialTexture", [&](FRHICommandListImmediate& Commands) {
					FMaterialTextureValue Texture;
					if (Frame == 11)
					{
						// A cube cannot supply a 2D field. Expect the same pixels as an unresolved reference.
						auto Cube = GDynamicRHI->RHICreateTexture(Commands, FRHITextureCreateDesc::CreateCube("WrongDimension")
							.SetExtent(4).SetFormat(EPixelFormat::RGBA8_UNORM).SetFlags(ETextureCreateFlags::ShaderResource));
						ASSERT_TRUE(Cube);
						CubeReference.SetReferencedTexture_RenderThread(Cube);
						Texture.TextureReference = CubeReference.GetTextureReferenceRHI();
					}
					else Texture.TextureReference = Reference.GetTextureReferenceRHI();
					Texture.SamplerSource = ESamplerSourceMode::SharedClamp;
					MaterialProxy->UpdateParameter_RenderThread(TextureIndex, Texture);
				});
				FlushRenderingCommands();
				Publish(MaterialProxy);
			}
			EnqueueRenderCommand("CapturePreparedStaticMeshView", [&](FRHICommandListImmediate& Commands) {
				if (Frame == 2)
				{
					FGeometryQualificationFrame FrameScope(Commands);
					FByteBuffer Before;
					DrawFamily(Commands, Before);
					EXPECT_EQ(Before, Pixels[1]);
					Reference.SetReferencedTexture_RenderThread(Textures[1]);
					DrawFamily(Commands, Pixels[Frame]);
					return;
				}
				if (Frame == 4)
				{
					Reference.ResetToFallback_RenderThread();
					EXPECT_EQ(Reference.GetReferencedTexture_RenderThread(), FRHITextureReference::DefaultTexture.GetReference());
					// Re-evaluation chooses the material's white default for the missing texture.
					MaterialProxy->InvalidateUniformExpressionCache_RenderThread();
				}
				View.MaterialTimeSeconds = Frame;
				Draw(Commands, Pixels[Frame]);
				if (Frame == 11)
				{
					CubeReference.ResetToFallback_RenderThread();
					EXPECT_EQ(CubeReference.GetReferencedTexture_RenderThread(), FRHITextureReference::DefaultTexture.GetReference());
				}
			});
			FlushRenderingCommands();
			ASSERT_EQ(Pixels[Frame].size(), 192u * 108u * 4u) << Frame;
			// The provider supplies geometry during collection, so each frame builds its own draws.
			EXPECT_EQ(Telemetry.StaticMesh.PersistentCommandHits, 0u) << Frame;
			if (Frame == 8)
			{
				EXPECT_EQ(Telemetry.StaticMesh.StaticMeshSuccessfulDraws, 0u);
				EXPECT_NE(Pixels[Frame], Pixels[Frame - 1]);
			}
			else if (Frame == 5)
			{
				// Replacing the primitive replaces the resource owner, even with the same component ID.
				EXPECT_NE(Pixels[Frame], Pixels[Frame - 1]);
			}
			else if (Frame == 2 || Frame == 4)
			{
				// Stable texture references resolve their new target/fallback while recording.
				EXPECT_NE(Pixels[Frame], Pixels[Frame - 1]);
			}
			else if (Frame == 6)
			{
				EXPECT_NE(Pixels[Frame], Pixels[Frame - 1]);
			}
			else if (Frame == 0 || Frame == 1 || Frame == 3 || Frame == 7 || Frame == 9 || Frame == 11)
			{
				if (Frame != 0) EXPECT_EQ(Pixels[Frame], Pixels[Frame == 9 ? 7 : Frame - 1]) << Frame;
			}
			else
			{
				if (Frame == 10) EXPECT_EQ(Pixels[Frame], Pixels[Frame - 1]);
				else if (Frame != 0) EXPECT_NE(Pixels[Frame], Pixels[Frame - 1]) << Frame;
			}
			EXPECT_EQ(GDynamicRHI->RHIGetPipelineCacheStatistics().GraphicsPipelines.NativeCreations, WarmPSOs) << Frame;
		}
		Transform = FMatrix(1.0);
		Publish(BrightProxy);
		ASSERT_EQ(RenderPreparedGeometryView(Renderer, *Owner, View,
			FRHITextureCreateDesc::Create2D("MixedMaterialPublications", 192, 108, EPixelFormat::SRGBA8_UNORM)
				.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy)),
			ERenderViewResult::Success);
		auto Expected = Pixels[5];
		for (size_t Row = 0; Row < 108; ++Row)
			std::copy_n(Pixels[4].begin() + Row * 192 * 4, 96 * 4, Expected.begin() + Row * 192 * 4);
		EXPECT_NE(Expected, Pixels[4]);
		EXPECT_NE(Expected, Pixels[5]);
		// Each draw must see the override in effect when queued, even without a flush between edits.
		FByteBuffer BeforeClear, Inherited, Restored;
		EnqueueRenderCommand("DrawBeforeClear", [&](FRHICommandListImmediate& Commands) { Draw(Commands, BeforeClear); });
		const auto Cleared = Bright->ClearParameterValueByInfo({.Name = Brightness->Metadata.Name});
		EnqueueRenderCommand("DrawInherited", [&](FRHICommandListImmediate& Commands) { Draw(Commands, Inherited); });
		const auto Reapplied = Bright->SetScalarParameterValue(Brightness->Metadata.Name, 1.0f);
		BrightProxy->InvalidateUniformExpressionCache_GameThread();
		EnqueueRenderCommand("DrawRestored", [&](FRHICommandListImmediate& Commands) { Draw(Commands, Restored); });
		FlushRenderingCommands();
		ASSERT_TRUE(Cleared);
		ASSERT_TRUE(Reapplied);
		EXPECT_TRUE(BeforeClear == Expected);
		EXPECT_TRUE(Inherited == Pixels[5]);
		EXPECT_TRUE(Restored == Expected);
		Owner.Reset();
		Reference.BeginRelease_GameThread();
		CubeReference.BeginRelease_GameThread();
		FlushRenderingCommands();
	}
	CollectGarbage(EObjectFlags::Standalone);
	FlushRenderingCommands();
}

TEST_F(FMaterialAnimationVulkanTests, MaterialTimeChangesPixelsForPublishedDynamicGeometry)
{
	using namespace Durin;
	using namespace Durin::Tests;
	if (!FAssetCompilingManager::Get().IsAcceptingRequests())
		InitializeAssetCompilingManager();
	ASSERT_TRUE(FMountPaths::InitDefaultMountPoints());
	ASSERT_TRUE(Durin::RefreshAssetRegistry());
	auto& Renderer = Rendering->GetRenderer();
	{
		TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
		TStrongObjectPtr<DMaterialExpressionTime> Time(NewObject<DMaterialExpressionTime>());
		Time->Id = FGuid::NewGuid();
		FMaterialRootInputs Outputs;
		Outputs.Get(EMaterialProperty::MP_BaseColor) = {Time.Get()};
		const std::array<DMaterialExpression*, 1> Expressions{Time.Get()};
		ASSERT_TRUE(Material->SetMaterialExpressions(Expressions, Outputs));
		Durin::FAssetCompilingManager::Get().FinishCompilationForObject(*Material);
		ASSERT_EQ(Material->GetMaterialCompileStatus().State, EMaterialCompileState::Ready);
		FSceneTestOwner Owner;
		auto Proxy = std::make_unique<FProceduralProxy>();
		const auto MaterialProxy = Material->GetRenderProxy();
		EnqueueRenderCommand("CapturePreparedStaticMeshView", [&](FRHICommandListImmediate& Commands) {
			Proxy->Geometry = FProceduralGeometry::Create(Commands, 1, false);
			Proxy->Materials = {MaterialProxy, MaterialProxy};
			ASSERT_TRUE(Proxy->PublishGeometry());
		});
		FlushRenderingCommands();
		FSceneInterfaceTestAccess::AddPrimitiveProxy(*Owner,
			FPrimitiveComponentId(400), std::move(Proxy), FMatrix(1.0));
		FlushRenderingCommands();
		FSceneViewInitOptions PreparedView;
		PreparedView.UnconstrainedViewRect.Width = 192; PreparedView.UnconstrainedViewRect.Height = 108;
		PreparedView.Settings.Mode.RenderMode = ERenderMode::Unlit;
		PreparedView.Settings.Mode.VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled;
		PreparedView.MaterialTimeSeconds = 0.125;
		ASSERT_EQ(RenderPreparedGeometryView(Renderer, *Owner, PreparedView,
			FRHITextureCreateDesc::Create2D("MaterialTimePreparation", 192, 108, EPixelFormat::SRGBA8_UNORM)
				.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy)),
			ERenderViewResult::Success);
		EnqueueRenderCommand("CapturePreparedStaticMeshView", [&](FRHICommandListImmediate& Commands) {
			FSceneViewInitOptions View;
			View.UnconstrainedViewRect.Width = 192; View.UnconstrainedViewRect.Height = 108;
			View.Settings.Mode.RenderMode = ERenderMode::Unlit;
			View.Settings.Mode.VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled;
			const auto Target = GDynamicRHI->RHICreateTexture(Commands,
				FRHITextureCreateDesc::Create2D("MaterialTime", 192, 108, EPixelFormat::SRGBA8_UNORM)
					.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy));
			std::array<FByteBuffer, 3> Pixels;
			static FViewRenderTelemetry Observed;
			const std::array Times{0.125, 0.75, 0.125};
			for (size_t Frame = 0; Frame < Times.size(); ++Frame)
			{
				View.MaterialTimeSeconds = Times[Frame];
				FGeometryQualificationFrame FrameScope(Commands);
				Owner->UpdateAllPrimitiveSceneInfos();
				Observed = {};
				SetViewRenderTelemetrySink(+[](const FViewRenderTelemetry& Value) { Observed = Value; });
				const auto Result = Renderer.RenderViewFamily_RenderThread(Commands, Durin::FSceneViewFamily(&*Owner, View), Target);
				SetViewRenderTelemetrySink(nullptr);
				ASSERT_EQ(Result.Result, ERenderViewResult::Success);
				EXPECT_EQ(Observed.StaticMesh.ReceiverDynamicBuilds, 2u);
				EXPECT_EQ(Observed.StaticMesh.PersistentCommandHits, 0u);
				ReadGeometryTexture(Commands, Target, Pixels[Frame]);
			}
			ASSERT_EQ(Pixels[0].size(), 192u * 108u * 4u);
			ASSERT_EQ(Pixels[0].size(), Pixels[1].size());
			EXPECT_EQ(Pixels[0], Pixels[2]);
			size_t BrighterPixels = 0;
			for (size_t Pixel = 0; Pixel < Pixels[0].size(); Pixel += 4)
				BrighterPixels += std::to_integer<int>(Pixels[1][Pixel])
					> std::to_integer<int>(Pixels[0][Pixel]) + 32;
			EXPECT_GT(BrighterPixels, 1000u);
		});
		FlushRenderingCommands();
		Owner.Reset();
	}
}

namespace
{
	auto CountShadowPixels(const Durin::FByteBuffer& Pixels) -> size_t
	{
		size_t Count = 0;
		for (size_t Offset = 0; Offset < Pixels.size(); Offset += sizeof(float))
		{
			float Depth = 1.0f;
			std::memcpy(&Depth, Pixels.data() + Offset, sizeof(float));
			Count += Depth < 1.0f;
		}
		return Count;
	}
}

TEST_F(FMaterialCustomDataVulkanTests, StableInstancesMatchDynamicMaterialsAcrossPassesAndGPUGrouping)
{
	using namespace Durin;
	using namespace Durin::Tests;
	const char* Profile = std::getenv("DURIN_PROFILE_GBUFFER_TRANSLATION");
	const bool bTraceTranslation = Profile && std::string_view(Profile) == "trace";
	const bool bProfileGrouping = bTraceTranslation || (Profile && std::string_view(Profile) == "grouping");
	const bool bProfileReplay = Profile && std::string_view(Profile) == "replay";
	const bool bProfileDefault = bProfileReplay || (Profile && std::string_view(Profile) == "default");
	const auto* SampleProfile = std::getenv("DURIN_GPUSCENE_SAMPLE_PROFILE");
	const bool bReleaseSampling = SampleProfile && std::string_view(SampleProfile) == "release";
	const auto* FamilyFile = std::getenv("DURIN_GPUSCENE_FAMILY_SAMPLE_FILE");
	const auto* SceneFile = std::getenv("DURIN_GPUSCENE_SAMPLE_FILE");
#if !defined(NDEBUG) || DURIN_WITH_TRACY
	if (FamilyFile || (SceneFile && bReleaseSampling))
		FAIL() << "Release GPUScene sampling requires Release with Tracy disabled.";
#endif
	const bool bProfile = std::getenv("DURIN_PROFILE_MAIN_VIEW_CULLING") != nullptr;
	const bool bSampling = Profile || bProfile || FamilyFile || SceneFile;
	const char* CoverageFile = std::getenv("DURIN_MESH_COVERAGE_FILE");
	std::ofstream Coverage;
	if (CoverageFile)
	{
		ASSERT_FALSE(bSampling);
		const auto* Counts = std::getenv("DURIN_MESH_WORK_COUNTS");
		ASSERT_TRUE(Counts && std::string_view(Counts) == "1");
		Coverage.open(std::filesystem::path(CoverageFile));
		ASSERT_TRUE(Coverage.good());
	}
	if ((bProfileGrouping || bProfileDefault) && !bProfileReplay) ASSERT_EQ(GetTaskSchedulerWorkerCount(), 8u);
	if (!FAssetCompilingManager::Get().IsAcceptingRequests())
		InitializeAssetCompilingManager();
	ASSERT_TRUE(FMountPaths::InitDefaultMountPoints());
	ASSERT_TRUE(Durin::RefreshAssetRegistry());
	auto& Renderer = Rendering->GetRenderer();
	{
		TStrongObjectPtr<DMaterial> Custom(NewObject<DMaterial>()), Reference(NewObject<DMaterial>());
		TStrongObjectPtr<DMaterialExpressionInstanceCustomData> Color(NewObject<DMaterialExpressionInstanceCustomData>()),
			Mask(NewObject<DMaterialExpressionInstanceCustomData>()), Offset(NewObject<DMaterialExpressionInstanceCustomData>());
		TStrongObjectPtr<DMaterialExpressionPrimitiveCustomData> PrimitiveOffset(NewObject<DMaterialExpressionPrimitiveCustomData>());
		TStrongObjectPtr<DMaterialExpressionAdd> Sum(NewObject<DMaterialExpressionAdd>());
		Color->Id = FGuid::NewGuid(); Color->ComponentCount = 3; Color->DataIndex = 3;
		Mask->Id = FGuid::NewGuid(); Mask->DataIndex = 31;
		Offset->Id = FGuid::NewGuid(); Offset->ComponentCount = 3; Offset->DataIndex = 6;
		PrimitiveOffset->Id = FGuid::NewGuid(); PrimitiveOffset->ComponentCount = 3; PrimitiveOffset->DataIndex = 29;
		Sum->Id = FGuid::NewGuid();
		Sum->A = {Offset.Get()}; Sum->B = {PrimitiveOffset.Get()};
		FMaterialRootInputs Outputs;
		Outputs.Get(EMaterialProperty::MP_BaseColor) = {Color.Get()}; Outputs.Get(EMaterialProperty::MP_OpacityMask) = {Mask.Get()}; Outputs.Get(EMaterialProperty::MP_WorldPositionOffset) = {Sum.Get()};
		// Evaluate object-space data in the fragment stage too. A grouped draw must
		// fetch the selected instance instead of its representative primitive.
		TStrongObjectPtr<DMaterialExpressionObjectPosition> ObjectPosition(NewObject<DMaterialExpressionObjectPosition>());
		TStrongObjectPtr<DMaterialExpressionCameraPosition> CameraPosition(NewObject<DMaterialExpressionCameraPosition>());
		TStrongObjectPtr<DMaterialExpressionDistance> ObjectDistance(NewObject<DMaterialExpressionDistance>());
		TStrongObjectPtr<DMaterialExpressionMultiply> PixelColor(NewObject<DMaterialExpressionMultiply>());
		ObjectPosition->Id = FGuid::NewGuid(); CameraPosition->Id = FGuid::NewGuid();
		ObjectDistance->Id = FGuid::NewGuid(); ObjectDistance->A = {ObjectPosition.Get()}; ObjectDistance->B = {CameraPosition.Get()};
		PixelColor->Id = FGuid::NewGuid();
		PixelColor->A = {Color.Get()}; PixelColor->B = {ObjectDistance.Get()};
		Outputs.Get(EMaterialProperty::MP_EmissiveColor) = {PixelColor.Get()};
		const std::array<DMaterialExpression*, 9> Expressions{Color.Get(), Mask.Get(), Offset.Get(), PrimitiveOffset.Get(), Sum.Get(), ObjectPosition.Get(), CameraPosition.Get(), ObjectDistance.Get(), PixelColor.Get()};
		FMaterialStaticProperties Properties; Properties.BlendMode = EMaterialBlendMode::Masked;
		Properties.GeometryUsage = 5; Properties.PassUsage = 7;
		Properties.bTwoSided = true; Properties.OpacityMaskThreshold = .5f;
		ASSERT_TRUE(Custom->SetStaticProperties(Properties));
		ASSERT_TRUE(Custom->SetMaterialExpressions(Expressions, Outputs));
		TStrongObjectPtr<DMaterialExpressionVector4Parameter> Tint(NewObject<DMaterialExpressionVector4Parameter>());
		TStrongObjectPtr<DMaterialExpressionComponentMask> ColorChannels(NewObject<DMaterialExpressionComponentMask>());
		TStrongObjectPtr<DMaterialExpressionVector4Parameter> DynamicOffset(NewObject<DMaterialExpressionVector4Parameter>());
		TStrongObjectPtr<DMaterialExpressionComponentMask> OffsetChannels(NewObject<DMaterialExpressionComponentMask>());
		Tint->Id = FGuid::NewGuid(); Tint->Metadata = {.Id = FGuid::NewGuid(), .Name = "InstanceTint"};
		ColorChannels->Id = FGuid::NewGuid(); ColorChannels->Input = {Tint.Get()}; ColorChannels->SetChannels({true, true, true, false});
		DynamicOffset->Id = FGuid::NewGuid(); DynamicOffset->Metadata = {.Id = FGuid::NewGuid(), .Name = "InstanceOffset"};
		OffsetChannels->Id = FGuid::NewGuid(); OffsetChannels->Input = {DynamicOffset.Get()}; OffsetChannels->SetChannels({true, true, true, false});
		FMaterialRootInputs ReferenceOutputs;
		ReferenceOutputs.Get(EMaterialProperty::MP_BaseColor) = {ColorChannels.Get()}; ReferenceOutputs.Get(EMaterialProperty::MP_OpacityMask).SetConstant({1.f});
		ReferenceOutputs.Get(EMaterialProperty::MP_WorldPositionOffset) = {OffsetChannels.Get()};
		TStrongObjectPtr<DMaterialExpressionMultiply> ReferencePixelColor(NewObject<DMaterialExpressionMultiply>());
		ReferencePixelColor->Id = FGuid::NewGuid();
		ReferencePixelColor->A = {ColorChannels.Get()}; ReferencePixelColor->B = {ObjectDistance.Get()};
		ReferenceOutputs.Get(EMaterialProperty::MP_EmissiveColor) = {ReferencePixelColor.Get()};
		const std::array<DMaterialExpression*, 8> ReferenceExpressions{Tint.Get(), ColorChannels.Get(), DynamicOffset.Get(), OffsetChannels.Get(), ObjectPosition.Get(), CameraPosition.Get(), ObjectDistance.Get(), ReferencePixelColor.Get()};
		ASSERT_TRUE(Reference->SetStaticProperties(Properties));
		ASSERT_TRUE(Reference->SetMaterialExpressions(ReferenceExpressions, ReferenceOutputs));
		Durin::FAssetCompilingManager::Get().FinishCompilationForObject(*Custom);
		Durin::FAssetCompilingManager::Get().FinishCompilationForObject(*Reference);
		if (Custom->GetMaterialCompileStatus().State != EMaterialCompileState::Ready)
			for (const auto& Diagnostic : Custom->GetMaterialCompileDiagnostics()) ADD_FAILURE() << Diagnostic.Message;
		ASSERT_EQ(Custom->GetMaterialCompileStatus().State, EMaterialCompileState::Ready);
		ASSERT_EQ(Reference->GetMaterialCompileStatus().State, EMaterialCompileState::Ready);
		const auto Program = Custom->GetGameThreadShaderMap();
		auto Geometry = MakeRenderData();
		Geometry->LODResources[0].Sections.resize(1);
		Geometry->RecalculateBounds();
		EnqueueRenderCommand("InitializePreparedStaticMeshResources", [&](FRHICommandListImmediate& Commands) {
			ASSERT_TRUE(Geometry->InitResources(Commands));
		});
		FlushRenderingCommands();
		std::vector<FStaticMeshRenderInstance> Instances;
		std::vector<TStrongObjectPtr<DMaterialInstance>> Dynamics;
		FSceneTestOwner Instanced, Dynamic;
		FPrimitiveCustomData PrimitiveData;
		ASSERT_TRUE(PrimitiveData.Set(29, std::array{0.f, 0.f, .02f}));
		for (uint32 Index = 0; Index < 64; ++Index)
		{
			FStaticMeshRenderInstance Instance{.Id = Index + 1};
			Instance.LocalToPrimitive[0][0] = Instance.LocalToPrimitive[1][1] = Instance.LocalToPrimitive[2][2] = .09;
			Instance.LocalToPrimitive[3] = FVector4(-.85 + .24 * (Index % 8), -.85 + .24 * (Index / 8), .2, 1.0);
			const float Strength = .4f + .009f * Index;
			const std::array<float, 3> Value = Index % 2 ? std::array{0.f, Strength, 0.f} : std::array{Strength, 0.f, 0.f};
			ASSERT_TRUE(Instance.CustomData.Set(3, Value));
			const std::array OffsetValues{Index % 2 ? .005f : -.005f, 0.f, .02f + .0002f * Index};
			ASSERT_TRUE(Instance.CustomData.Set(6, OffsetValues));
			ASSERT_TRUE(Instance.CustomData.Set(31, std::array{1.f}));
			Instances.push_back(Instance);
			Dynamics.emplace_back(DMaterialInstanceDynamic::Create(Reference.Get(), nullptr, NAME_None));
			ASSERT_TRUE(Dynamics.back()->SetVectorParameterValue("InstanceTint", FVector4(Value[0], Value[1], Value[2], 1.0)));
			const float CombinedZ = .02f + OffsetValues[2];
			ASSERT_TRUE(Dynamics.back()->SetVectorParameterValue("InstanceOffset", FVector4(OffsetValues[0], 0.0, CombinedZ, 0.0)));
			FSceneInterfaceTestAccess::AddPrimitiveProxy(*Dynamic, FPrimitiveComponentId(2000 + Index),
				std::make_unique<FStaticMeshSceneProxy>(Geometry.get(), std::vector<Durin::FMaterialRenderProxy*>{Dynamics.back()->GetRenderProxy()}), Instance.LocalToPrimitive);
		}
		auto Proxy = std::make_unique<FInstancedStaticMeshSceneProxy>(Geometry.get(), std::vector<Durin::FMaterialRenderProxy*>{Custom->GetRenderProxy()},
			FStaticMeshRenderInstances::TryCreate(Instances).value());
		FSceneInterfaceTestAccess::AddPrimitiveProxy(*Instanced, FPrimitiveComponentId(1000), std::move(Proxy), FMatrix(1.0));
		Instanced->UpdatePrimitiveCustomData(FPrimitiveComponentId(1000), PrimitiveData);
		for (auto* Scene : {Instanced.Get(), Dynamic.Get()})
		{
			FDirectionalLightSceneData Light; Light.Intensity = 3.f;
			ASSERT_NE(PublishLightForTest<FDirectionalLightSceneProxy>(*Scene, FLightComponentId(1000), Light), nullptr);
		}
		FlushRenderingCommands();
		struct FObservation
		{
			FByteBuffer Pixels, Shadow;
			std::array<FByteBuffer, 5> GBuffer;
			size_t ExpectedDynamicRows = 0;
			FViewRenderTelemetry Telemetry;
			FGPUTimingQueryRHIRef RasterTime, CullTime, ShadowTime;
            uint64 WarmupNanoseconds = 0;
			uint64 RecordingNanoseconds = 0;
		};
		auto VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled;
		bool bInstanceRanges = true;
		bool bDynamicInstancing = true;
		bool bIndirectDraws = true;
        bool bAsyncCompute = false;
        FVector3 ViewOrigin(0.0);
		bool bTimePasses = false;
		bool bCaptureOutputs = true;
		bool bObserveDrawStats = true;
		FSceneViewStatistics* RequestedStatistics = nullptr;
        auto ShadowCascadeCount = 1u;
		bool bFirstReadyControl = false;
		enum class EReadback { All, NoShadow, ColorOnly };
		auto Render = [&](FScene* Scene, bool GPU, ERenderMode Mode, FObservation& Result, EReadback Readback = EReadback::All,
			FInstanceCullingCapture* OutCulling = nullptr, FRDGCapture* OutGraph = nullptr) {
			static FObservation* Sink = nullptr;
			FSceneViewInitOptions View; View.UnconstrainedViewRect.Width = 192; View.UnconstrainedViewRect.Height = 192;
			if (ShadowCascadeCount == 1)
				Durin::Tests::SetUnitOrthoCamera(View, ViewOrigin);
			else
            {
                // Cascades require positive +X camera depths. Map the fixture's XY
                // planes onto that camera basis, with near/far distances 1 and 11.
                View.ViewLocation = FVector3(0.0, 0.0, -2.0);
                View.ViewMatrix = FMatrix(0.0);
                View.ViewMatrix[2][0] = 1.0;
                View.ViewMatrix[0][1] = 1.0;
                View.ViewMatrix[1][2] = 1.0;
                View.ViewMatrix[3][0] = 2.0;
                View.ViewMatrix[3][3] = 1.0;
                View.ProjectionMatrix = FMatrix(0.0);
                View.ProjectionMatrix[1][0] = 1.0;
                View.ProjectionMatrix[2][1] = -1.0;
                View.ProjectionMatrix[0][2] = -0.1;
                View.ProjectionMatrix[3][2] = 1.1;
                View.ProjectionMatrix[3][3] = 1.0;
            }
			View.Settings.Mode.RenderMode = Mode;
			View.Settings.Mode.VisibilityMode = VisibilityMode;
			View.Settings.DirectionalShadow.MaxCascadeCount = ShadowCascadeCount;
			// Compare coverage on the 192 px fixture. Keep production resolution for profiling runs.
			if (!bSampling) View.Settings.DirectionalShadow.Resolution = FSceneViewDirectionalShadowSettings::MinimumResolution;
			FSceneViewRenderOptions Options; Options.bEnableGPUCulling = GPU; Options.bEnableInstanceRanges = bInstanceRanges;
			Options.bEnableDynamicInstancing = bDynamicInstancing; Options.bEnableIndirectDraws = bIndirectDraws; Options.bEnableAsyncCompute = bAsyncCompute;
			Durin::Tests::FPassCapture Reads;
			if (Result.ExpectedDynamicRows)
			{
				Reads.InspectView = [&](const FViewInfo& Snapshot) {
					EXPECT_TRUE(Snapshot.Logical.Visibility.BuildRequests.empty());
					const auto& Resolved = Snapshot.Resolved.Scene;
					ASSERT_EQ(Snapshot.NumVisibleLocalLights, 1u);
					EXPECT_TRUE(Resolved.Receiver.LitMeshPassMask & MeshPassMask(RendererPrivate::EMeshPipelinePass::GBuffer));
					EXPECT_NE(Resolved.Receiver.DynamicCommands.get(), nullptr);
					EXPECT_EQ(Resolved.Receiver.Observations.DynamicBuilds, 0u);
					const auto& Receiver = Resolved.Receiver.GPUSceneView;
					EXPECT_EQ(Receiver.NumDynamicInstances, Result.ExpectedDynamicRows);
					ASSERT_FALSE(Resolved.DirectionalShadows.empty());
					ASSERT_FALSE(Resolved.DirectionalShadows.front().Cascades.empty());
					const auto& Shadow = Resolved.DirectionalShadows.front().Cascades.front().Passes.GPUSceneView;
					EXPECT_EQ(Shadow.NumDynamicInstances, Result.ExpectedDynamicRows);
					EXPECT_TRUE(Receiver.FirstDynamicInstance + Receiver.NumDynamicInstances <= Shadow.FirstDynamicInstance
						|| Shadow.FirstDynamicInstance + Shadow.NumDynamicInstances <= Receiver.FirstDynamicInstance);
				};
			}
			if (bCaptureOutputs && Readback == EReadback::All)
			{
				CaptureFirstShadowCascade(Reads, Result.Shadow);
				Reads.TextureCaptures.back().Version = ShadowCascadeCount - 1;
			}
			if (bCaptureOutputs && Readback != EReadback::ColorOnly)
			{
				Reads.PostRenderBasePass = [&Result](FRDGBuilder& Graph, const FGBufferGraphOutput& Output) {
					auto& Pixels = Result.GBuffer;
					AddGBufferReadbackPass(Graph, Output, {&Pixels[0], &Pixels[1], &Pixels[2], &Pixels[3]});
					AddDepthReadbackPass(Graph, Output.Depth, Pixels[4]);
				};
			}
			Sink = &Result;
			auto GBufferSampling = RendererSamples::GBuffer.Observe(bTimePasses ? +[](const FGPUTimingQueryRHIRef& Q) { Sink->RasterTime = Q; } : nullptr);
			auto GPUCullingSampling = RendererSamples::GPUCulling.Observe(bTimePasses ? +[](const FGPUTimingQueryRHIRef& Q) { Sink->CullTime = Q; } : nullptr);
			auto ShadowDepthSampling = RendererSamples::ShadowDepth.Observe(bTimePasses ? +[](const FGPUTimingQueryRHIRef& Q) { Sink->ShadowTime = Q; } : nullptr);
			const auto Outcome = RenderPreparedGeometryView(Renderer, *Scene, View,
				FRHITextureCreateDesc::Create2D("CustomNumericData", 192, 192, EPixelFormat::SRGBA8_UNORM)
					.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy),
				[&] {
					if (bObserveDrawStats) SetViewRenderTelemetrySink(+[](const FViewRenderTelemetry& Value) { Sink->Telemetry = Value; });
					else SetViewRenderTelemetrySink(nullptr);
				},
				[&](FRHICommandListImmediate& Commands, FRHITexture* Target) {
					if (bCaptureOutputs) ReadGeometryTexture(Commands, Target, Result.Pixels);
				},
				{.Options = Options,
				.WarmupNanoseconds = &Result.WarmupNanoseconds, .RecordingNanoseconds = &Result.RecordingNanoseconds,
				.Statistics = RequestedStatistics, .Readbacks = &Reads, .CullingCapture = OutCulling, .OutGraph = OutGraph,
				.bCaptureFirstReadyFrame = !bSampling || bFirstReadyControl});
			Sink = nullptr;
			EXPECT_EQ(Outcome, ERenderViewResult::Success);
		};
		// Collect work separately from timing. Each scene here uses one section at LOD 0.
		auto ObserveCoverage = [&](const char* Scenario, FScene* Scene, ERenderMode Mode, bool GPU, const FObservation& Frame) {
			if (!CoverageFile) return;
			using namespace RendererPrivate;
			EnqueueRenderCommand("ObserveMeshCoverage", [&](FRHICommandListImmediate&) {
				const auto* Work = GetLastMeshWorkSample();
				ASSERT_TRUE(Work);
				const auto& T = Frame.Telemetry;
				const bool Deferred = Mode == ERenderMode::Lit;
				for (const bool Shadow : {false, true})
				{
					const auto Pass = Shadow ? EMeshPipelinePass::ShadowDepth
						: Deferred ? EMeshPipelinePass::GBuffer : EMeshPipelinePass::Forward;
					size_t Eligible = 0, Populated = 0, Bucketed = 0;
					std::unordered_set<const FMeshDrawCommand*> Unique;
					for (const auto* Info : Scene->GetPrimitiveSceneInfos())
					{
						const auto& List = Info->GetStaticMeshes();
						if (!List) continue;
						for (uint32 Index = 0; Index < List->Meshes.size(); ++Index)
						{
							const auto& Mesh = List->Meshes[Index];
							if (!(Shadow ? Mesh.CastShadow : Mesh.bUseForMaterial) || !Info->GetStaticMeshRelevance(Index).CanCache(Mesh)) continue;
							++Eligible;
							const auto Selected = Scene->SelectStaticCommand(*Info, *List, Index, Pass);
							if (!Selected.Command) continue;
							++Populated;
							Bucketed += Selected.Source.StateBucketId != INDEX_NONE;
							Unique.insert(Selected.Command);
						}
					}
					const auto& Culling = Shadow ? T.ShadowDepth : Deferred ? static_cast<const FInstanceCullingTelemetry&>(T.GBuffer) : T.Forward;
					const auto& S = T.DirectionalShadow;
					const auto& R = T.StaticMesh;
					const auto Native = Shadow ? S.ShadowNativeDrawSubmissions : R.NativeDrawSubmissions;
					const auto Indirect = Culling.GPUCullingIndirectDraws;
					ASSERT_LE(Indirect, Native);
					Coverage << Scenario << ',' << Deferred << ',' << bDynamicInstancing << ',' << bInstanceRanges << ',' << bIndirectDraws << ',' << GPU << ','
						<< (Shadow ? "shadow" : Deferred ? "gbuffer" : "forward") << ',' << Eligible << ',' << Populated
						<< ',' << Bucketed << ',' << Unique.size() << ',' << Unique.size() * sizeof(FMeshDrawCommand)
						<< ',' << (Shadow ? S.ShadowPersistentCommandHits : R.PersistentCommandHits)
						<< ',' << (Shadow ? S.ShadowPersistentCommandMisses : R.PersistentCommandMisses)
						<< ',' << (Shadow ? S.ShadowDynamicBuilds : R.ReceiverDynamicBuilds)
						<< ',' << Native << ',' << Native - Indirect << ',' << Indirect << ',' << Culling.GPUCullingCandidates
						<< ',' << Culling.GPUCullingBufferBytes << ',' << Work->ShaderSelections << ',' << Work->Pipelines << '\n';
				}
			});
			WaitForRenderCommand(ERenderCommandFenceMode::RenderThread);
			EXPECT_TRUE(Coverage.good());
		};
		if (CoverageFile)
		{
			Coverage << "scenario,deferred,merge,ranges,allow_indirect,gpu,pass,batch_eligible,populated,bucketed,unique_commands,command_object_bytes,"
				"hits,misses,builds,native,direct,indirect,candidates,culling_bytes,family_shader_selections,family_pipelines\n";
			for (auto* Scene : {Instanced.Get(), Dynamic.Get()})
			{
				FObservation First;
				Render(Scene, false, ERenderMode::Lit, First);
				ObserveCoverage(Scene == Instanced.Get() ? "ism_first" : "local_first", Scene, ERenderMode::Lit, false, First);
				for (auto Mode : {ERenderMode::Unlit, ERenderMode::Lit})
				for (bool Merge : {false, true})
				for (bool GPU : {false, true})
				{
					bDynamicInstancing = Merge;
					FObservation Warm;
					Render(Scene, GPU, Mode, Warm);
					ObserveCoverage(Scene == Instanced.Get() ? "ism" : "local", Scene, Mode, GPU, Warm);
				}
			}
			Coverage.flush();
			EXPECT_TRUE(Coverage.good());
		}
		const auto CheckIndirectDraw = [&](const FObservation& Frame, uint32 Visible) {
			ASSERT_TRUE(Frame.Telemetry.GBuffer.GPUCullingVisibility);
			const auto Args = FGPUCullingVisibilityQueryTestAccess::ReadSingleDraw(*Frame.Telemetry.GBuffer.GPUCullingVisibility);
			ASSERT_TRUE(Args);
			std::cout << "CULL_DRAW args=" << Args->IndexCount << ',' << Args->InstanceCount << ','
				<< Args->FirstIndex << ',' << Args->VertexOffset << ',' << Args->FirstInstance
				<< " color=" << FXxHash128::HashBuffer(Frame.Pixels).ToString() << " gbuffer=";
			for (const auto& Bytes : Frame.GBuffer)
				std::cout << FXxHash128::HashBuffer(Bytes).ToString() << ' ';
			std::cout << '\n';
			EXPECT_EQ(Args->IndexCount, Geometry->LODResources[0].Sections[0].IndexCount);
			EXPECT_EQ(Args->InstanceCount, Visible);
			EXPECT_EQ(Args->FirstIndex, Geometry->LODResources[0].Sections[0].FirstIndex);
			EXPECT_EQ(Args->VertexOffset, 0);
			EXPECT_EQ(Args->FirstInstance, 0u);
			EXPECT_EQ(Frame.Telemetry.GBuffer.GPUCullingIndirectDraws, 1u);
			EXPECT_EQ(Frame.Telemetry.GBuffer.GPUCullingDirectDraws, 0u);
		};
		FObservation Direct, Grouped, Baseline;
		for (const auto Mode : {ERenderMode::Unlit, ERenderMode::Lit})
		{
			bInstanceRanges = false;
			FSceneViewStatistics DirectStats;
			RequestedStatistics = &DirectStats;
			Render(Instanced.Get(), false, Mode, Direct);
			RequestedStatistics = nullptr;
			if (Mode == ERenderMode::Unlit)
			{
				EnqueueRenderCommand("SplitViewGPUSceneUpload", [&](FRHICommandListImmediate& Commands) {
					FGeometryQualificationFrame Frame(Commands);
					FSceneViewFamily Family;
					Family.Scene = Instanced.Get();
					Family.StatisticsScope = EViewStatisticsScope::AllViews;
					for (uint32 Eye = 0; Eye < 2; ++Eye)
					{
						FSceneViewInitOptions Options(Family);
						Options.Settings.Mode.RenderMode = Mode;
						Options.UnconstrainedViewRect = {96 * Eye, 0, 96, 96};
						AddSceneView(std::move(Options));
					}
					auto Target = GDynamicRHI->RHICreateTexture(Commands, FRHITextureCreateDesc::Create2D(
						"GPUScene.SplitView", 192, 96, EPixelFormat::SRGBA8_UNORM)
						.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource));
					ASSERT_TRUE(Target);
					auto& SceneData = *Instanced->GPUScene;
					// The preceding single-view draw already uploaded this scene.
					const auto Before = SceneData.GetStatistics();
					const auto Result = Renderer.RenderViewFamily_RenderThread(Commands, Family, Target);
					ASSERT_EQ(Result.Result, ERenderViewResult::Success);
					ASSERT_EQ(Result.PerViewStatistics.size(), 2u);
					for (const auto& Stats : Result.PerViewStatistics) EXPECT_GT(Stats.Summary.DrawCalls, 0u);
					const auto After = SceneData.GetStatistics();
					EXPECT_EQ(After.UploadRanges, Before.UploadRanges);
					EXPECT_EQ(After.UploadBytes, Before.UploadBytes);
				});
				FlushRenderingCommands();
			}
			// Force both policies on the same retained scene. Unlit exercises the
			// forward pass; Lit exercises GBuffer with nonzero custom instance data.
			FObservation SerialRecording, ParallelRecording;
			{
				FScopedMeshDrawRecordingPolicy Policy("serial");
				Render(Instanced.Get(), false, Mode, SerialRecording);
			}
			{
				FScopedMeshDrawRecordingPolicy Policy("parallel");
				Render(Instanced.Get(), false, Mode, ParallelRecording);
			}
			if (Mode == ERenderMode::Lit)
			{
				FScopedMeshDrawRecordingPolicy Policy("parallel");
				struct FSample { size_t Children, NativeChildren; uint64 Draws; double Microseconds; };
				static std::optional<FSample> Sample;
				auto Report = +[](FName Name, size_t Children, size_t NativeChildren, uint64 Draws, double Microseconds) {
					if (Name.ToString().ends_with("Scene.GBuffer")) Sample = {Children, NativeChildren, Draws, Microseconds};
				};
				std::array<std::vector<double>, 2> Timings;
				size_t ChildCount = 0;
				const bool bProfileTranslation = Profile && !bProfileDefault && !bTraceTranslation;
				const int Warmups = bProfileGrouping ? 3 : 1;
				const int Rounds = bProfileTranslation ? Warmups + 21 : 1;
				for (int Round = 0; Round < Rounds; ++Round)
				{
					for (int Order = 0; Order < 2; ++Order)
					{
						const int Variant = (Round + Order) % 2;
						const bool ForceSerial = !bProfileGrouping && Variant == 0;
						const int32 Budget = bProfileGrouping && Variant == 0 ? -1 : DefaultMaxCommandsPerTranslate;
						std::atomic<size_t> PrimaryLists = 0;
						const FRHIRenderPassTranslationProbe Probe{ForceSerial, Report, Budget,
							[&](size_t) { PrimaryLists.fetch_add(1, std::memory_order_relaxed); }};
						FObservation Frame;
						Sample.reset();
						{
							SetRenderPassTranslationProbe(&Probe);
							struct FResetProbe { ~FResetProbe() { SetRenderPassTranslationProbe(nullptr); } } Reset;
							Render(Instanced.Get(), false, Mode, Frame, EReadback::NoShadow);
						}
						ASSERT_TRUE(Sample);
						ASSERT_EQ(Sample->Draws, 64u);
						ASSERT_GE(Sample->Children, 2u);
						if (!ChildCount) ChildCount = Sample->Children;
						ASSERT_EQ(Sample->Children, ChildCount);
						if (ForceSerial) EXPECT_EQ(PrimaryLists.load(), 0u);
						if (bProfileGrouping)
						{
							ASSERT_EQ(ChildCount, 8u);
							// Prepared fullscreen passes must contribute ordinary primaries beyond
							// the two shadow lists. Scheduling overlap is measured separately.
							if (Round >= Warmups) EXPECT_GT(PrimaryLists.load(), 2u);
						}
						if (ForceSerial) ASSERT_EQ(Sample->NativeChildren, 0u);
						else if (Budget < 0) ASSERT_EQ(Sample->NativeChildren, ChildCount);
						else { ASSERT_GE(Sample->NativeChildren, 1u); ASSERT_LE(Sample->NativeChildren, ChildCount); }
						EXPECT_EQ(Frame.GBuffer, SerialRecording.GBuffer);
						EXPECT_EQ(Frame.Pixels, SerialRecording.Pixels);
						if (Round >= Warmups) Timings[Variant].push_back(Sample->Microseconds);
					}
				}
#if !DURIN_BUILD_SHIPPING
				if (bTraceTranslation)
				{
					const auto* Root = std::getenv("DURIN_RENDER_TRACE_DIR");
					ASSERT_NE(Root, nullptr);
					RenderTracing::FCapture Capture;
					std::ofstream Calls(std::filesystem::path(Root) / "calls.csv");
					std::ofstream Trace(std::filesystem::path(Root) / "render.drt", std::ios::binary);
					ASSERT_TRUE(Calls && Trace);
					Calls << "call,trial,run,round,variant,serial,budget,detail,ns,children,primary,pending,wait_ns,live,capacity,occupancy,allocations\n";
					using FClock = std::chrono::steady_clock;
					int Call = 0;
					for (const std::string_view Trial : {"noise", "overhead", "paired", "split", "firstReady"})
					for (int Run = 0; Run < (Trial == "split" ? 1 : 3); ++Run)
					for (int Round = -30; Round < (Trial == "split" ? 12 : 120); ++Round)
					for (int Order = 0; Order < 2; ++Order)
					{
						const int Variant = (Run + Round + 30 + Order) % 2;
						const bool Serial = Trial == "paired" && !Variant;
						const bool Detail = Trial == "paired" || Trial == "split" || Trial == "firstReady" || (Trial == "overhead" && Variant);
						bFirstReadyControl = Trial == "firstReady" && Variant;
						const int Budget = Trial == "split" && Variant ? -1 : DefaultMaxCommandsPerTranslate;
						std::atomic<size_t> Primary = 0;
						FRHIRenderPassTranslationProbe Probe{Serial, Report, Budget, [&](size_t) { ++Primary; }};
						FObservation Frame;
						Sample.reset();
						FClock::time_point Start, Stop;
						{
							if (Detail) ASSERT_TRUE(Capture.Start(Call));
							SetRenderPassTranslationProbe(&Probe);
							struct FReset
							{
								RenderTracing::FCapture& Capture;
								~FReset()
								{
									SetRenderPassTranslationProbe(nullptr);
									Capture.Stop();
								}
							} Reset{Capture};
							Start = FClock::now();
							Render(Instanced.Get(), false, Mode, Frame, EReadback::NoShadow);
							Stop = FClock::now();
						}
						ASSERT_TRUE(Sample);
						ASSERT_EQ(Sample->Draws, 64u);
						ASSERT_EQ(Sample->Children, 8u);
						ASSERT_EQ(Sample->NativeChildren == 0, Serial);
						ASSERT_EQ(Primary.load() == 0, Serial);
						ASSERT_EQ(Frame.GBuffer, SerialRecording.GBuffer);
						ASSERT_EQ(Frame.Pixels, SerialRecording.Pixels);
						if (Detail) EXPECT_EQ(Capture.Dropped(), 0u);
						if (Round < 0) continue;
						FRHIMemoryStatistics Memory;
						FRHIPipelineCacheStatistics Stats;
						GCommandListExecutor.ExecuteSynchronousOperation(false, [&] {
							Memory = GDynamicRHI->RHIGetMemoryStatistics();
							Stats = GDynamicRHI->RHIGetPipelineCacheStatistics();
						});
						uint64 Live = 0;
						for (const auto& Class : Memory.Classes) Live += Class.LiveBytes;
						Calls << Call << ',' << Trial << ',' << Run << ',' << Round << ',' << Variant << ','
							<< Serial << ',' << Budget << ',' << Detail << ','
							<< std::chrono::duration_cast<std::chrono::nanoseconds>(Stop - Start).count() << ','
							<< Sample->NativeChildren << ',' << Primary.load() << ','
							<< Memory.RetirementPendingCount << ',' << Memory.GPUWaitNanoseconds << ',' << Live << ','
							<< Stats.DescriptorValueCapacity << ',' << Stats.DescriptorValueOccupancy << ',' << Stats.DescriptorAllocations << '\n';
						if (Detail && Trial != "overhead") ASSERT_TRUE(Capture.Write(Trace));
						++Call;
					}
					// Keep snapshot construction and export out of the measured calls.
					bFirstReadyControl = true;
					FRDGCapture Graph;
					FObservation Audit;
					ASSERT_TRUE(Capture.Start(Call));
					Render(Instanced.Get(), false, Mode, Audit, EReadback::NoShadow, nullptr, &Graph);
					Capture.Stop();
					bFirstReadyControl = false;
					ASSERT_EQ(Audit.GBuffer, SerialRecording.GBuffer);
					ASSERT_EQ(Audit.Pixels, SerialRecording.Pixels);
					ASSERT_TRUE(Graph.bCompiled);
					ASSERT_EQ(Capture.Dropped(), 0u);
					std::ofstream StateTrace(std::filesystem::path(Root) / "states.drt", std::ios::binary);
					ASSERT_TRUE(Capture.Write(StateTrace));
					std::ofstream States(std::filesystem::path(Root) / "states.csv");
					States << "call,kind,pass,resource,name,aspects,mip,mips,layer,layers,before,after,discard\n";
					auto Write = [&](const char* Kind, uint32 Pass, uint32 Id, const FRHITextureSubresourceRange& Range,
						ERHIAccess Before, ERHIAccess After, bool Discard) {
						const auto& Resource = Graph.Resources.at(Id);
						EXPECT_EQ(Resource.ResourceId, Id);
						States << Call << ',' << Kind << ',' << Pass << ',' << Id << ',' << std::quoted(Resource.Name)
							<< ',' << static_cast<uint32>(Range.Aspects) << ',' << Range.FirstMip << ',' << Range.NumMips
							<< ',' << Range.FirstArrayLayer << ',' << Range.NumArrayLayers << ','
							<< static_cast<uint32>(Before) << ',' << static_cast<uint32>(After) << ',' << Discard << '\n';
					};
					for (const auto& Entry : Graph.Transitions)
						if (!Entry.bFinal && Entry.TextureRange.Aspects != ERHITextureAspect::None)
							Write("batch", Entry.PassIndex, Entry.ResourceId, Entry.TextureRange, Entry.Before, Entry.After, Entry.bDiscardTextureContents);
					std::vector<uint32> Scheduled(Graph.Statistics.DeclaredPasses, UINT32_MAX);
					for (uint32 Index = 0; Index < Graph.Passes.size(); ++Index)
						Scheduled.at(Graph.Passes[Index].DeclarationIndex) = Index;
					for (const auto& Field : Graph.Parameters)
						if (Field.bPresent && Field.ResourceKind == ERDGResourceKind::Texture &&
							Scheduled.at(Field.PassDeclarationIndex) != UINT32_MAX)
							Write("use", Scheduled[Field.PassDeclarationIndex], Field.ResourceId, Field.TextureRange,
								Field.Access, Field.ResultAccess, Field.bDiscard);
					ASSERT_TRUE(States.flush() && StateTrace.flush());
					Calls.flush();
					Trace.flush();
					ASSERT_TRUE(Calls && Trace);
				}
#endif
				if (bProfileTranslation)
				{
					for (auto& Times : Timings) std::ranges::sort(Times);
					std::printf("GBuffer CPU translation: 64 draws, %zu children, 21 samples, "
						"%s median %.1f us p95 %.1f us, %s median %.1f us p95 %.1f us\n",
						ChildCount, bProfileGrouping ? "split each list" : "serial", Timings[0][10], Timings[0][19],
						bProfileGrouping ? "default budget" : "parallel", Timings[1][10], Timings[1][19]);
				}
			}
			EXPECT_EQ(ParallelRecording.Pixels, SerialRecording.Pixels);
			EXPECT_EQ(ParallelRecording.GBuffer, SerialRecording.GBuffer);
			EXPECT_EQ(ParallelRecording.Shadow, SerialRecording.Shadow);
			EXPECT_EQ(ParallelRecording.Telemetry.StaticMesh.NativeDrawSubmissions, SerialRecording.Telemetry.StaticMesh.NativeDrawSubmissions);
			EXPECT_EQ(ParallelRecording.Telemetry.GBuffer.GBufferSuccessfulDraws, SerialRecording.Telemetry.GBuffer.GBufferSuccessfulDraws);
			Render(Dynamic.Get(), true, Mode, Baseline);
			bInstanceRanges = true;
			FSceneViewStatistics Exported;
			RequestedStatistics = &Exported;
			bObserveDrawStats = false;
			FObservation WithInstancing; Render(Instanced.Get(), false, Mode, WithInstancing);
			EXPECT_EQ(WithInstancing.Pixels, Direct.Pixels); EXPECT_EQ(WithInstancing.GBuffer, Direct.GBuffer); EXPECT_EQ(WithInstancing.Shadow, Direct.Shadow);
			EXPECT_EQ(DirectStats.StaticMesh.DrawCalls, 64u);
			// Both receiver paths consume the native range.
			EXPECT_EQ(Exported.StaticMesh.DrawCalls, 1u);
			// All 64 instances belong to one visible scene primitive.
			EXPECT_EQ(Exported.Visibility.SubmittedPrimitives, 1u);
			EXPECT_EQ(Exported.Visibility.VisiblePrimitives, 1u);
			RequestedStatistics = nullptr;
            FObservation Unobserved; Render(Instanced.Get(), false, Mode, Unobserved);
            EXPECT_EQ(Unobserved.Pixels, WithInstancing.Pixels); EXPECT_EQ(Unobserved.GBuffer, WithInstancing.GBuffer);
            EXPECT_EQ(Unobserved.Shadow, WithInstancing.Shadow);
            FObservation UnobservedGPU; Render(Instanced.Get(), true, Mode, UnobservedGPU);
            EXPECT_EQ(UnobservedGPU.Pixels, WithInstancing.Pixels); EXPECT_EQ(UnobservedGPU.GBuffer, WithInstancing.GBuffer);
            EXPECT_EQ(UnobservedGPU.Shadow, WithInstancing.Shadow);
			bObserveDrawStats = true;

			for (bool Merge : {false, true})
			for (bool Indirect : {false, true})
			{
				bDynamicInstancing = Merge;
				bIndirectDraws = Indirect;
				FObservation Native;
				Render(Instanced.Get(), false, Mode, Native);
				ObserveCoverage("native", Instanced.Get(), Mode, false, Native);
				EXPECT_EQ(Native.Pixels, Direct.Pixels);
				EXPECT_EQ(Native.GBuffer, Direct.GBuffer);
				EXPECT_EQ(Native.Shadow, Direct.Shadow);
				const auto& T = Native.Telemetry;
				EXPECT_EQ(T.StaticMesh.ReceiverDynamicBuilds, 0u);
				EXPECT_EQ(T.StaticMesh.PersistentCommandHits, 1u);
				EXPECT_EQ(T.StaticMesh.NativeDrawSubmissions, 1u);
				const bool Deferred = Mode == ERenderMode::Lit;
				EXPECT_EQ(Deferred ? T.GBuffer.GPUCullingIndirectDraws : T.Forward.GPUCullingIndirectDraws, Indirect ? 1u : 0u);
				EXPECT_EQ(T.GBuffer.GPUCullingCandidates, 0u);
				if (Deferred)
				{
					EXPECT_EQ(T.DirectionalShadow.ShadowNativeDrawSubmissions, 1u);
					EXPECT_EQ(T.ShadowDepth.GPUCullingIndirectDraws, Indirect ? 1u : 0u);
				}
			}
			bDynamicInstancing = bIndirectDraws = true;
			if (Mode == ERenderMode::Lit)
			{
				EXPECT_TRUE(Direct.Telemetry.GBuffer.bDetailedDrawStats);
				EXPECT_EQ(Exported.Shadow.DrawCalls, 1u);
				EXPECT_EQ(DirectStats.Shadow.DrawCalls, 64u);
			}
			Render(Instanced.Get(), true, Mode, Grouped);
			EXPECT_EQ(Grouped.Telemetry.StaticMesh.PersistentCommandHits, 1u);
			EXPECT_EQ(Direct.Pixels, Baseline.Pixels);
			EXPECT_EQ(Direct.Pixels, Grouped.Pixels);
			ASSERT_FALSE(Direct.Pixels.empty());
			std::array<size_t, 2> Dominant{};
			for (size_t Pixel = 0; Pixel + 3 < Direct.Pixels.size(); Pixel += 4)
			{
				const int Red = std::to_integer<int>(Direct.Pixels[Pixel]);
				const int Green = std::to_integer<int>(Direct.Pixels[Pixel + 1]);
				Dominant[0] += Red > 30 && Red > Green * 2;
				Dominant[1] += Green > 30 && Green > Red * 2;
			}
			EXPECT_GT(Dominant[0], 100u); EXPECT_GT(Dominant[1], 100u);
			if (Mode == ERenderMode::Lit)
			{
				EXPECT_EQ(Direct.GBuffer, Grouped.GBuffer); EXPECT_EQ(Direct.GBuffer, Baseline.GBuffer);
				ASSERT_FALSE(Direct.GBuffer[0].empty());
				EXPECT_EQ(Direct.Shadow, Grouped.Shadow); EXPECT_EQ(Direct.Shadow, Baseline.Shadow);
				ASSERT_GT(CountShadowPixels(Direct.Shadow), 0u);
				// Both collectors publish one source before pass-local draw setup.
				EXPECT_EQ(Grouped.Telemetry.StaticMesh.PreparedStaticMeshSections, 1u);
				EXPECT_EQ(Grouped.Telemetry.DirectionalShadow.ShadowDynamicBuilds, 0u);
				EXPECT_EQ(Grouped.Telemetry.DirectionalShadow.ShadowPersistentCommandHits, 1u);
				EXPECT_EQ(Grouped.Telemetry.ShadowDepth.GPUCullingCommands, 1u);
				EXPECT_EQ(Grouped.Telemetry.DirectionalShadow.ShadowPreparedTriangles, Direct.Telemetry.DirectionalShadow.ShadowPreparedTriangles);
				EXPECT_EQ(Grouped.Telemetry.GBuffer.GPUCullingCommands, 1u);
				EXPECT_EQ(Grouped.Telemetry.GBuffer.GPUCullingIndirectDraws, 1u);
				EXPECT_EQ(Grouped.Telemetry.GBuffer.GPUCullingCandidates, 64u);
				EXPECT_EQ(Baseline.Telemetry.GBuffer.GPUCullingIndirectDraws, 0u);
				EXPECT_EQ(Baseline.Telemetry.GBuffer.GBufferSuccessfulDraws, 64u);
				EXPECT_EQ(Direct.Telemetry.GBuffer.GBufferSuccessfulDraws, 64u);
				std::cout << "[CustomData] dynamic_draws=" << Baseline.Telemetry.GBuffer.GBufferSuccessfulDraws
					<< " direct_draws=" << Direct.Telemetry.GBuffer.GBufferSuccessfulDraws
					<< " grouped_indirect_draws=" << Grouped.Telemetry.GBuffer.GPUCullingIndirectDraws << '\n';
			}
		}
		if (bProfileDefault)
		{
			FScopedMeshDrawRecordingPolicy Policy("auto");
			bInstanceRanges = false;
			struct FSample { size_t Children, Contexts; uint64 Draws; double Microseconds; };
			static std::optional<FSample> Sample;
			auto Report = +[](FName Name, size_t Children, size_t Contexts, uint64 Draws, double Microseconds) {
				if (Name.ToString().ends_with("Scene.GBuffer")) Sample = {Children, Contexts, Draws, Microseconds};
			};
			for (const uint32 Count : {64u, 65u, 128u, 256u, 512u, 1024u})
			{
				if (Count == 65 && !bProfileReplay) continue;
				auto Layout = Instances;
				while (Layout.size() < Count)
				{
					auto Instance = Instances[Layout.size() % Instances.size()];
					Instance.Id = static_cast<uint32>(Layout.size()) + 1;
					Layout.push_back(Instance);
				}
				Instanced->UpdatePrimitiveInstances(FPrimitiveComponentId(1000),
					FStaticMeshRenderInstances::TryCreate(Layout).value());
				FObservation Reference;
				{
					FScopedMeshDrawRecordingPolicy Serial("serial");
					Render(Instanced.Get(), false, ERenderMode::Lit, Reference);
				}
				ASSERT_FALSE(Reference.GBuffer[0].empty());
				ASSERT_FALSE(Reference.Pixels.empty());
				const size_t Children = std::min({8u, GetTaskSchedulerWorkerCount(), (Count + 63) / 64});
				std::vector<int32> Budgets{DefaultMaxCommandsPerTranslate};
				if (Children > 1)
				{
					if (bProfileReplay) Budgets.push_back(DefaultMaxCommandsPerTranslate); // Force primary with identical inputs.
					else Budgets.insert(Budgets.end(), {-1, 0}); // One context per list, then one for the entire pass.
				}
				std::vector<size_t> NativeContexts(Budgets.size());
				std::vector<std::vector<uint64>> DescriptorCreations(Budgets.size());
				auto ReadDescriptorCreations = [] {
					uint64 Total = 0;
					GCommandListExecutor.ExecuteSynchronousOperation(false, [&] {
						Total = GDynamicRHI->RHIGetPipelineCacheStatistics().DescriptorSnapshots.NativeCreations;
					});
					return Total;
				};
				std::vector<std::vector<double>> Times(Budgets.size());
				for (size_t Round = 0; Round < (Children == 1 ? 1u : 24u); ++Round)
				{
					for (size_t Order = 0; Order < Budgets.size(); ++Order)
					{
						const size_t Variant = (Round + Order) % Budgets.size();
						const int32 Budget = Budgets[Variant];
						const bool ForcePrimary = bProfileReplay && Variant == 1;
						const auto Before = bProfileReplay ? ReadDescriptorCreations() : 0;
						const FRHIRenderPassTranslationProbe Probe{ForcePrimary, Report, Budget};
						FObservation Frame;
						Sample.reset();
						{
							SetRenderPassTranslationProbe(&Probe);
							struct FResetProbe { ~FResetProbe() { SetRenderPassTranslationProbe(nullptr); } } Reset;
							Render(Instanced.Get(), false, ERenderMode::Lit, Frame);
						}
						ASSERT_EQ(Frame.Telemetry.GBuffer.GBufferSuccessfulDraws, Count);
						ASSERT_EQ(Frame.GBuffer, Reference.GBuffer);
						ASSERT_EQ(Frame.Pixels, Reference.Pixels);
						if (Children == 1) { ASSERT_FALSE(Sample); continue; }
						ASSERT_TRUE(Sample);
						ASSERT_EQ(Sample->Draws, Count);
						ASSERT_EQ(Sample->Children, Children);
						NativeContexts[Variant] = Sample->Contexts;
						if (ForcePrimary) ASSERT_EQ(Sample->Contexts, 0u);
						else if (Budget < 0) ASSERT_EQ(Sample->Contexts, Children);
						else if (Budget == 0) ASSERT_EQ(Sample->Contexts, 1u);
						else { ASSERT_GE(Sample->Contexts, 1u); ASSERT_LE(Sample->Contexts, Children); }
						if (bProfileReplay && Round >= 3) DescriptorCreations[Variant].push_back(ReadDescriptorCreations() - Before);
						if (Round >= 3) Times[Variant].push_back(Sample->Microseconds);
					}
				}
				if (Children == 1) std::printf("GBuffer default: draws=%u inline primary\n", Count);
				for (size_t I = 0; I < Times.size(); ++I)
				{
					auto& T = Times[I];
					if (T.empty()) continue;
					std::ranges::sort(T);
					if (bProfileReplay)
					{
						auto& Sets = DescriptorCreations[I];
						std::ranges::sort(Sets);
						std::printf("GBuffer replay: draws=%u lists=%zu path=%s median_us=%.1f p95_us=%.1f frame_descriptor_creations=%llu\n",
							Count, Children, I ? "primary" : "secondary", T[10], T[19], static_cast<unsigned long long>(Sets[10]));
					}
					else std::printf("GBuffer default: draws=%u lists=%zu budget=%d contexts=%zu median_us=%.1f p95_us=%.1f\n",
						Count, Children, Budgets[I], NativeContexts[I], T[10], T[19]);
				}
			}
		}
		// Scene counts include singleton ISMs and cross a culling workgroup boundary.
		for (const uint32 Count : {1u, 3u, 65u})
		{
			auto Layout = Instances;
			if (Count < Layout.size()) Layout.resize(Count);
			else { auto Extra = Layout.back(); Extra.Id = 1001; Extra.LocalToPrimitive[3].x = 0.0; Layout.push_back(Extra); }
			Instanced->UpdatePrimitiveInstances(FPrimitiveComponentId(1000), FStaticMeshRenderInstances::TryCreate(Layout).value());
			FObservation D, CPU, Policy;
			bInstanceRanges = false; Render(Instanced.Get(), false, ERenderMode::Lit, D);
			bInstanceRanges = true; Render(Instanced.Get(), false, ERenderMode::Lit, CPU);
			EXPECT_EQ(D.Pixels, CPU.Pixels); EXPECT_EQ(D.GBuffer, CPU.GBuffer); EXPECT_EQ(D.Shadow, CPU.Shadow);
			EXPECT_EQ(D.Telemetry.StaticMesh.NativeDrawSubmissions, Count);
			EXPECT_EQ(CPU.Telemetry.StaticMesh.NativeDrawSubmissions, 1u);
			Render(Instanced.Get(), true, ERenderMode::Lit, Policy, EReadback::ColorOnly);
			EXPECT_EQ(Policy.Pixels, D.Pixels);
			EXPECT_EQ(Policy.Telemetry.StaticMesh.NativeDrawSubmissions, 1u);
			EXPECT_EQ(Policy.Telemetry.GBuffer.GPUCullingIndirectDraws, 1u);
			EXPECT_EQ(Policy.Telemetry.GBuffer.GPUCullingCandidates, Count);
			EXPECT_EQ(Policy.Telemetry.GBuffer.GPUCullingResourcesUnavailableViews, 0u);
		}
		Instanced->UpdatePrimitiveInstances(FPrimitiveComponentId(1000), FStaticMeshRenderInstances::TryCreate(Instances).value());
		// Independently created source descriptions with equal effective state
		// share GPU admission instead of partitioning by wrapper identity.
		{
			class FIndependentBindingProxy final : public FInstancedStaticMeshSceneProxy
			{
			public:
				using FInstancedStaticMeshSceneProxy::FInstancedStaticMeshSceneProxy;
				auto DrawStaticElements(FStaticPrimitiveDrawInterface*) const -> void override {}
				auto GetViewRelevance(const FSceneView& View) const -> FPrimitiveViewRelevance override
				{ return FPrimitiveSceneProxy::GetViewRelevance(View); }
                bool bDynamicSceneData = false;
				auto CollectMeshBatches(const FMeshCollectionContext& Context, FMeshBatchCollector& Collector) const -> void override
				{
					FMeshBatchCollector Collected(Context.Purpose);
					// Dynamic shader data allocates one fresh row per batch.
					auto Input = Context;
					if (bDynamicSceneData) Input.bAllowInstanceRanges = false;
					FInstancedStaticMeshSceneProxy::CollectMeshBatches(Input, Collected);
					for (auto Batch : Collected.GetBatches())
					{
						if (!Geometry)
						{
							const auto Record = Batch.GeometryRecord->WithBinding(std::make_unique<FStaticMeshBatchBinding>(
								static_cast<const FStaticMeshBatchBinding&>(*Batch.GeometryRecord->GetBinding())));
							ASSERT_TRUE(Record); Geometry = *Record;
						}
						Batch.GeometryRecord = Geometry; Batch.Binding = Geometry->GetBinding();
                        if (bDynamicSceneData) Batch.PrimitiveIdMode = EPrimitiveIdMode::PrimID_DynamicPrimitiveShaderData;
						EXPECT_EQ(Collector.Add(std::move(Batch)), EGeometrySubmissionOutcome::Submitted);
					}
				}
			private:
				mutable FMeshGeometryRecord::FRef Geometry;
			};
			{
				FSceneTestOwner CustomScene;
				auto Proxy = std::make_unique<FIndependentBindingProxy>(Geometry.get(), std::vector<Durin::FMaterialRenderProxy*>{Custom->GetRenderProxy()},
					FStaticMeshRenderInstances::TryCreate(std::vector{FStaticMeshRenderInstance{.Id = 1}}).value());
				Proxy->bDynamicSceneData = true;
				FSceneInterfaceTestAccess::AddPrimitiveProxy(*CustomScene, FPrimitiveComponentId(1003), std::move(Proxy), FMatrix(1.0));
				EnqueueRenderCommand("CheckCustomMeshCollection", [&](FRHICommandListImmediate& Commands) {
					CustomScene->UpdateAllPrimitiveSceneInfos();
					const auto* Info = CustomScene->GetPrimitiveSceneInfos().front();
					EXPECT_FALSE(Info->GetStaticMeshes());
					FPrimitiveViewWork Item;
					Item.bAllowInstanceRanges = false;
					EXPECT_EQ(GatherDynamicMeshElements(*Info, FSceneView{}, Item), 1u);
					ASSERT_TRUE(Item.Dynamic);
					ASSERT_EQ(Item.Dynamic->Batches.size(), 1u);
					EXPECT_EQ(Item.Dynamic->Batches.front().PrimitiveIdMode, EPrimitiveIdMode::PrimID_DynamicPrimitiveShaderData);
				});
				FlushRenderingCommands();
			}
			auto Small = std::vector<FStaticMeshRenderInstance>(Instances.begin(), Instances.begin() + 3);
			for (size_t Index = 0; Index < Small.size(); ++Index)
			{
				auto& Transform = Small[Index].LocalToPrimitive;
				Transform[0][0] = Transform[1][1] = Transform[2][2] = .03;
				Transform[3] = FVector4(-.7 + .4 * Index, .96, .2, 1.0);
			}
			auto Extra = std::make_unique<FIndependentBindingProxy>(Geometry.get(), std::vector<Durin::FMaterialRenderProxy*>{Custom->GetRenderProxy()},
				FStaticMeshRenderInstances::TryCreate(Small).value());
			FSceneInterfaceTestAccess::AddPrimitiveProxy(*Instanced, FPrimitiveComponentId(1001), std::move(Extra), FMatrix(1.0));
			Instanced->UpdatePrimitiveCustomData(FPrimitiveComponentId(1001), PrimitiveData);
			FObservation D, CPU, Mixed;
			bInstanceRanges = false; Render(Instanced.Get(), false, ERenderMode::Lit, D);
			bInstanceRanges = true; Render(Instanced.Get(), false, ERenderMode::Lit, CPU);
			Render(Instanced.Get(), true, ERenderMode::Lit, Mixed);
			ObserveCoverage("two_proxies", Instanced.Get(), ERenderMode::Lit, true, Mixed);
			EXPECT_EQ(CPU.Pixels, D.Pixels); EXPECT_EQ(CPU.GBuffer, D.GBuffer); EXPECT_EQ(CPU.Shadow, D.Shadow);
			EXPECT_EQ(Mixed.Pixels, D.Pixels); EXPECT_EQ(Mixed.GBuffer, D.GBuffer); EXPECT_EQ(Mixed.Shadow, D.Shadow);
			EXPECT_EQ(D.Telemetry.StaticMesh.NativeDrawSubmissions, 67u);
			// One range per proxy, even when both use the same material and geometry.
			EXPECT_EQ(CPU.Telemetry.StaticMesh.NativeDrawSubmissions, 2u);
			EXPECT_EQ(Mixed.Telemetry.GBuffer.GPUCullingIndirectDraws, 2u);
			EXPECT_EQ(Mixed.Telemetry.GBuffer.GPUCullingCandidates, 67u);
			EXPECT_EQ(Mixed.Telemetry.GBuffer.GPUCullingDirectDraws, 0u);
			EXPECT_EQ(Mixed.Telemetry.StaticMesh.NativeDrawSubmissions, 2u);

			// Expanding both proxies produces one unbucketed draw per row.
			bInstanceRanges = false;
			FObservation ExpandedGPU; Render(Instanced.Get(), true, ERenderMode::Lit, ExpandedGPU);
			EXPECT_EQ(ExpandedGPU.Pixels, D.Pixels); EXPECT_EQ(ExpandedGPU.GBuffer, D.GBuffer); EXPECT_EQ(ExpandedGPU.Shadow, D.Shadow);
			EXPECT_EQ(ExpandedGPU.Telemetry.StaticMesh.NativeDrawSubmissions, Instances.size() + Small.size());
			EXPECT_EQ(ExpandedGPU.Telemetry.GBuffer.GPUCullingIndirectDraws, Instances.size() + Small.size());
			bInstanceRanges = true;
			FSceneInterfaceTestAccess::RemovePrimitiveProxy(*Instanced, FPrimitiveComponentId(1001));
			FObservation Removed; Render(Instanced.Get(), true, ERenderMode::Lit, Removed, EReadback::NoShadow);
			EXPECT_EQ(Removed.Pixels, Grouped.Pixels); EXPECT_EQ(Removed.GBuffer, Grouped.GBuffer);
			EXPECT_EQ(Removed.Telemetry.StaticMesh.NativeDrawSubmissions, 1u);
            auto DynamicInstances = Instances;
            for (auto& Instance : DynamicInstances) { Instance.LocalToPrimitive[3].x += .1; Instance.LocalToPrimitive[3].z = .1; }
            auto DynamicProxy = std::make_unique<FIndependentBindingProxy>(Geometry.get(), std::vector<Durin::FMaterialRenderProxy*>{Custom->GetRenderProxy()},
                FStaticMeshRenderInstances::TryCreate(DynamicInstances).value());
            DynamicProxy->bDynamicSceneData = true;
            FSceneInterfaceTestAccess::AddPrimitiveProxy(*Instanced, FPrimitiveComponentId(1002), std::move(DynamicProxy), FMatrix(1.0));
            Instanced->UpdatePrimitiveCustomData(FPrimitiveComponentId(1002), PrimitiveData);
            FPointLightSceneData Local;
            Local.Position = {0, 0, 2};
            Local.Range = 8;
            Local.Intensity = 5;
            auto* Point = PublishLightForTest<FPointLightSceneProxy>(*Instanced, FLightComponentId(1001), Local);
            ASSERT_NE(Point, nullptr);
            FObservation DualDirect, DualGPU;
            DualDirect.ExpectedDynamicRows = DynamicInstances.size();
            bInstanceRanges = false; Render(Instanced.Get(), false, ERenderMode::Lit, DualDirect);
            FInstanceCullingCapture Capture;
            bInstanceRanges = true; bAsyncCompute = true; Render(Instanced.Get(), true, ERenderMode::Lit, DualGPU, EReadback::All, &Capture);
            ObserveCoverage("dynamic_rows", Instanced.Get(), ERenderMode::Lit, true, DualGPU);
            ASSERT_TRUE(FSceneInterfaceTestAccess::TryRemoveLightProxy(*Instanced, Point));
            EXPECT_GT(DualDirect.Telemetry.StaticMesh.ReceiverDynamicBuilds, 0u);
            EXPECT_EQ(DualGPU.Pixels, DualDirect.Pixels); EXPECT_EQ(DualGPU.GBuffer, DualDirect.GBuffer); EXPECT_EQ(DualGPU.Shadow, DualDirect.Shadow);
            // One range plus independent dynamic rows. Each argument needs its own packed item.
            const size_t Arguments = 1 + DynamicInstances.size();
            EXPECT_EQ(DualGPU.Telemetry.GBuffer.GPUCullingIndirectDraws, Arguments);
            EXPECT_EQ(DualGPU.Telemetry.GBuffer.GPUCullingDispatchedViews, 1u);
            const size_t IdCount = Instances.size() + DynamicInstances.size();
            EXPECT_EQ(DualGPU.Telemetry.GBuffer.GPUCullingBufferBytes,
                Arguments * (sizeof(FInstanceCullingLoadBalancer::FPackedItem) + sizeof(FRHIDrawIndexedIndirectArguments))
                + IdCount * sizeof(uint32) + 2u * 8u);
            EXPECT_GT(DualGPU.Telemetry.GBuffer.GPUCullingSceneCapacityBytes, 0u);
            EXPECT_EQ(DualGPU.Telemetry.GBuffer.GPUCullingStandaloneSceneCapacityBytes, 0u);
            const auto DualCounts = ReadVisibilityCounts(Capture); ASSERT_TRUE(DualCounts); EXPECT_EQ(DualCounts->Visible, 128u);
            bAsyncCompute = false;
            FSceneInterfaceTestAccess::RemovePrimitiveProxy(*Instanced, FPrimitiveComponentId(1002));

			// Distinct materials force two indirect records. Group two starts at byte 256.
			auto SecondMaterial = std::make_unique<FInstancedStaticMeshSceneProxy>(Geometry.get(),
				std::vector<Durin::FMaterialRenderProxy*>{Dynamics.front()->GetRenderProxy()},
				FStaticMeshRenderInstances::TryCreate(DynamicInstances).value());
			FSceneInterfaceTestAccess::AddPrimitiveProxy(*Instanced, FPrimitiveComponentId(1003), std::move(SecondMaterial), FMatrix(1.0));
			FObservation TwoDirect, TwoIndirect;
			bInstanceRanges = false; Render(Instanced.Get(), false, ERenderMode::Lit, TwoDirect);
			bInstanceRanges = true; Render(Instanced.Get(), true, ERenderMode::Lit, TwoIndirect);
			EXPECT_EQ(TwoIndirect.Telemetry.GBuffer.GPUCullingIndirectDraws, 2u);
			EXPECT_EQ(TwoIndirect.Telemetry.GBuffer.GPUCullingCandidates, 128u);
			EXPECT_NE(TwoDirect.GBuffer, Removed.GBuffer);
			EXPECT_EQ(TwoIndirect.Pixels, TwoDirect.Pixels);
			EXPECT_EQ(TwoIndirect.GBuffer, TwoDirect.GBuffer);
			EXPECT_EQ(TwoIndirect.Shadow, TwoDirect.Shadow);
			FSceneInterfaceTestAccess::RemovePrimitiveProxy(*Instanced, FPrimitiveComponentId(1003));

		}
		// Keep a single aggregate primitive intersecting the frustum so the CPU broad
		// phase cannot remove its off-screen instances before indirect submission.
		for (const uint32 Outside : {0u, 32u})
		{
			auto Layout = Instances;
			for (size_t I = 0; I < Outside; ++I) Layout[I].LocalToPrimitive[3].x += 4.0;
			Instanced->UpdatePrimitiveInstances(FPrimitiveComponentId(1000),
				FStaticMeshRenderInstances::TryCreate(Layout).value());
			for (const bool Enabled : {false, true})
			{
				VisibilityMode = Enabled ? EViewVisibilityMode::Normal : EViewVisibilityMode::FrustumCullingDisabled;
				bTimePasses = Enabled && bProfile;
				const int Pairs = bTimePasses ? 12 : 1;
				for (int Pair = 0; Pair < Pairs; ++Pair)
				{
					FObservation D, G;
					FInstanceCullingCapture Culling;
					for (bool Indirect : {Pair % 2 == 0, Pair % 2 != 0})
					{
						bInstanceRanges = Indirect;
						Render(Instanced.Get(), Indirect, ERenderMode::Lit, Indirect ? G : D, EReadback::NoShadow, Indirect ? &Culling : nullptr);
					}
					bInstanceRanges = true;
					EXPECT_EQ(D.Pixels, G.Pixels);
					EXPECT_EQ(D.GBuffer, G.GBuffer);
					EXPECT_EQ(D.Telemetry.GBuffer.GBufferSuccessfulDraws, 64u);
					EXPECT_EQ(G.Telemetry.GBuffer.GPUCullingIndirectDraws, 1u);
					EXPECT_EQ(G.Telemetry.GBuffer.GPUCullingDirectDraws, 0u);
					const auto Counts = ReadVisibilityCounts(Culling);
					ASSERT_TRUE(Counts);
					for (int Poll = 0; Poll < 60; ++Poll)
					{
						const auto Ready = [](const FGPUTimingQueryRHIRef& Q) {
							return Q && Q->GetResult().State == ERHIGPUTimingResultState::Ready;
						};
						if (!bTimePasses || (Ready(D.RasterTime) && Ready(G.RasterTime) && Ready(G.CullTime))) break;
						PollGeometryTimings();
					}
					EXPECT_EQ(Counts->Candidates, 64u);
					EXPECT_EQ(Counts->Culled, Enabled ? Outside : 0u);
					EXPECT_EQ(Counts->Visible, 64u - (Enabled ? Outside : 0u));
					CheckIndirectDraw(G, Counts->Visible);
					std::cout << "MAIN_VIEW_CULLING outside=" << Outside << " enabled=" << Enabled
						<< " pair=" << Pair << " direct_draws=" << D.Telemetry.GBuffer.GBufferSuccessfulDraws
						<< " indirect_draws=" << G.Telemetry.GBuffer.GPUCullingIndirectDraws
						<< " visible=" << Counts->Visible << " culled=" << Counts->Culled;
					if (bTimePasses)
					{
						for (const auto& Q : {D.RasterTime, G.RasterTime, G.CullTime})
						{
							ASSERT_TRUE(Q);
							ASSERT_EQ(Q->GetResult().State, ERHIGPUTimingResultState::Ready);
						}
						std::cout << " direct_raster_ns=" << D.RasterTime->GetResult().DurationNanoseconds
							<< " grouped_raster_ns=" << G.RasterTime->GetResult().DurationNanoseconds
							<< " compact_ns=" << G.CullTime->GetResult().DurationNanoseconds;
					}
					std::cout << '\n';
				}
			}
		}
		bTimePasses = false;
		VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled;
		Instanced->UpdatePrimitiveInstances(FPrimitiveComponentId(1000),
			FStaticMeshRenderInstances::TryCreate(Instances).value());
        {
            class FConservativeBoundsProxy final : public FInstancedStaticMeshSceneProxy
            {
            public:
                using FInstancedStaticMeshSceneProxy::FInstancedStaticMeshSceneProxy;
                auto GetLocalBounds() const -> FBox override { return FBox(FVector3(-10.0), FVector3(10.0)); }
            };
            auto Outside = Instances; for (auto& Instance : Outside) Instance.LocalToPrimitive[3].x += 4.0;
            FSceneTestOwner Zero;
            auto Proxy = std::make_unique<FConservativeBoundsProxy>(Geometry.get(), std::vector<Durin::FMaterialRenderProxy*>{Custom->GetRenderProxy()},
                FStaticMeshRenderInstances::TryCreate(Outside).value());
            FSceneInterfaceTestAccess::AddPrimitiveProxy(*Zero, FPrimitiveComponentId(5000), std::move(Proxy), FMatrix(1.0));
            Zero->UpdatePrimitiveCustomData(FPrimitiveComponentId(5000), PrimitiveData);
            VisibilityMode = EViewVisibilityMode::Normal;
            FObservation D, G;
            bInstanceRanges = false; Render(Zero.Get(), false, ERenderMode::Lit, D, EReadback::NoShadow);
            FInstanceCullingCapture Capture;
            bInstanceRanges = true; Render(Zero.Get(), true, ERenderMode::Lit, G, EReadback::NoShadow, &Capture);
            EXPECT_EQ(G.Pixels, D.Pixels); EXPECT_EQ(G.GBuffer, D.GBuffer);
            EXPECT_EQ(G.Telemetry.GBuffer.GPUCullingCandidates, 64u);
            const auto Counts = ReadVisibilityCounts(Capture); ASSERT_TRUE(Counts);
            EXPECT_EQ(Counts->Visible, 0u); EXPECT_EQ(Counts->Culled, 64u);
            CheckIndirectDraw(G, 0);
            Zero.Reset(); FlushRenderingCommands();
        }
        {
            // The conservative world-relative tolerance is 1e-9: move rejected
            // instances farther than that tolerance at the 1e12 world origin.
            auto Layout = Instances;
            for (size_t Index = 0; Index < 32; ++Index) Layout[Index].LocalToPrimitive[3].x += 4096.0;
            Instanced->UpdatePrimitiveInstances(FPrimitiveComponentId(1000), FStaticMeshRenderInstances::TryCreate(Layout).value());
            ViewOrigin = FVector3(1099511627776.0, -1099511627776.0, 1099511627776.0);
            Instanced->UpdatePrimitiveTransform(FPrimitiveComponentId(1000), Math::TranslationMatrix(ViewOrigin));
            VisibilityMode = EViewVisibilityMode::Normal;
            for (const bool Async : {false, true})
            {
                bAsyncCompute = Async;
                FObservation D, G;
                bInstanceRanges = false; Render(Instanced.Get(), false, ERenderMode::Lit, D, EReadback::NoShadow);
                FInstanceCullingCapture Capture;
                bInstanceRanges = true; Render(Instanced.Get(), true, ERenderMode::Lit, G, EReadback::NoShadow, &Capture);
                EXPECT_EQ(G.Pixels, D.Pixels); EXPECT_EQ(G.GBuffer, D.GBuffer);
                const auto Counts = ReadVisibilityCounts(Capture); ASSERT_TRUE(Counts);
                EXPECT_EQ(Counts->Visible, 32u); EXPECT_EQ(Counts->Culled, 32u);
                EXPECT_EQ(G.Telemetry.GBuffer.GPUCullingAsyncComputeEligibleViews, Async ? 1u : 0u);
            }
            bAsyncCompute = false; ViewOrigin = FVector3(0.0); VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled;
            Instanced->UpdatePrimitiveTransform(FPrimitiveComponentId(1000), FMatrix(1.0));
            Instanced->UpdatePrimitiveInstances(FPrimitiveComponentId(1000), FStaticMeshRenderInstances::TryCreate(Instances).value());
        }
        {
            const char* SampleFile = FamilyFile;
            constexpr uint32 Warmups = 30;
            constexpr uint32 Samples = 120;
            const uint32 TimedIterations = SampleFile ? Warmups + Samples : 0;
            const bool bSampleLargeISM = SampleFile && std::getenv("DURIN_GPUSCENE_FAMILY_1024");
            TStrongObjectPtr<DMaterial> Opaque(NewObject<DMaterial>());
            auto OpaqueProperties = Properties;
            OpaqueProperties.BlendMode = EMaterialBlendMode::Opaque;
            ASSERT_TRUE(Opaque->SetStaticProperties(OpaqueProperties));
            ASSERT_TRUE(Opaque->SetMaterialExpressions(Expressions, Outputs));
            Durin::FAssetCompilingManager::Get().FinishCompilationForObject(*Opaque);
            ASSERT_EQ(Opaque->GetMaterialCompileStatus().State, EMaterialCompileState::Ready);
            FSceneTestOwner OpaqueISM;
            auto Layout = Instances;
            if (bSampleLargeISM)
            {
                for (size_t Index = Layout.size(); Index < 1024; ++Index)
                {
                    auto Instance = Instances[Index % Instances.size()];
                    Instance.Id = static_cast<uint32>(Index) + 1;
                    Layout.push_back(Instance);
                }
            }
            auto OpaqueProxy = std::make_unique<FInstancedStaticMeshSceneProxy>(Geometry.get(), std::vector<Durin::FMaterialRenderProxy*>{Opaque->GetRenderProxy()},
                FStaticMeshRenderInstances::TryCreate(Layout).value());
            FSceneInterfaceTestAccess::AddPrimitiveProxy(*OpaqueISM, FPrimitiveComponentId(1100), std::move(OpaqueProxy), FMatrix(1.0));
            OpaqueISM->UpdatePrimitiveCustomData(FPrimitiveComponentId(1100), PrimitiveData);
            FDirectionalLightSceneData FamilyLight;
            FamilyLight.Intensity = 3.f;
            ASSERT_NE(PublishLightForTest<FDirectionalLightSceneProxy>(*OpaqueISM, FLightComponentId(1100), FamilyLight), nullptr);
            std::string CSV = "sample,submit_ns,init_views_ns,indirect_view_0,indirect_view_1,source_batches_view_0,source_batches_view_1\n";
            FByteBuffer FamilyPixels;
            EnqueueRenderCommand("SampleGPUSceneViewFamily", [&](FRHICommandListImmediate& Commands) {
                auto Target = GDynamicRHI->RHICreateTexture(Commands, FRHITextureCreateDesc::Create2D(
                    "GPUScene.FamilySample", 384, 192, EPixelFormat::SRGBA8_UNORM)
                    .SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy));
                ASSERT_TRUE(Target);
                static std::array<uint64, 2> IndirectDraws;
                static size_t SeenViews;
                static std::array<size_t, 2> SourceBatches;
                static uint64 InitViewsNanoseconds;
                auto InitViewsSampling = RendererSamples::SceneInitViews.Observe(SampleFile ? +[](uint64 Value) { InitViewsNanoseconds = Value; } : nullptr);
                for (uint32 Iteration = 0; Iteration <= TimedIterations; ++Iteration)
                {
                    FGeometryQualificationFrame Frame(Commands);
                    FSceneViewFamily Family;
                    const bool bVerifyBatch = Iteration == TimedIterations;
                    Family.Scene = OpaqueISM.Get();
                    Family.bCaptureGraph = bVerifyBatch;
                    Family.Options.bEnableGPUCulling = true;
                    Family.Options.bEnableDynamicInstancing = true;
                    Family.StatisticsScope = EViewStatisticsScope::AllViews;
                    for (uint32 Index = 0; Index < 2; ++Index)
                    {
                        FSceneViewInitOptions View(Family);
                        View.UnconstrainedViewRect = {192 * Index, 0, 192, 192};
                        View.ViewLocation = FVector3(.02 * Index, 0.0, 0.0);
                        View.ViewMatrix = Math::TranslationMatrix(-View.ViewLocation);
                        View.Settings.Mode.RenderMode = ERenderMode::Lit;
                        View.Settings.Mode.VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled;
                        AddSceneView(std::move(View));
                    }
                    SeenViews = 0;
                    SetViewRenderTelemetrySink(+[](const FViewRenderTelemetry& Value) {
                        if (SeenViews < IndirectDraws.size())
                        {
                            IndirectDraws[SeenViews] = Value.GBuffer.GPUCullingIndirectDraws;
                            // This fixture has exactly one section per source batch.
                            SourceBatches[SeenViews] = Value.StaticMesh.PreparedStaticMeshSections;
                        }
                        ++SeenViews;
                    });
                    const auto Start = std::chrono::steady_clock::now();
                    const auto Result = Renderer.RenderViewFamily_RenderThread(Commands, Family, Target);
                    const auto SubmitNanoseconds = std::chrono::duration_cast<std::chrono::nanoseconds>(
                        std::chrono::steady_clock::now() - Start).count();
                    ASSERT_EQ(Result.Result, ERenderViewResult::Success);
                    ASSERT_EQ(Result.PerViewStatistics.size(), 2u);
                    ASSERT_EQ(SeenViews, 2u);
                    ASSERT_EQ(IndirectDraws, (std::array<uint64, 2>{1, 1}));
                    if (bVerifyBatch)
                    {
                        const size_t ExpectedSources = bSampleLargeISM ? 1024 : Instances.size();
                        EXPECT_EQ(SourceBatches, (std::array<size_t, 2>{1, 1}));
                        EXPECT_EQ(OpaqueISM->GPUScene->GetStatistics().InstanceIdBufferCreates, 0u);
                        ReadGeometryTexture(Commands, Target, FamilyPixels);
                        {
                            Family.bCaptureGraph = false;
                            Family.Options.bEnableDynamicInstancing = false;
                            SeenViews = 0;
                            const auto Unmerged = Renderer.RenderViewFamily_RenderThread(Commands, Family, Target);
                            ASSERT_EQ(Unmerged.Result, ERenderViewResult::Success);
                            ASSERT_EQ(SeenViews, 2u);
                            EXPECT_EQ(SourceBatches, (std::array<size_t, 2>{1, 1}));
                            EXPECT_EQ(IndirectDraws, (std::array<uint64, 2>{1, 1}));
                            FByteBuffer UnmergedPixels;
                            ReadGeometryTexture(Commands, Target, UnmergedPixels);
                            EXPECT_EQ(FamilyPixels, UnmergedPixels);
                            Family.Options.bEnableInstanceRanges = false;
                            SeenViews = 0;
                            const auto Expanded = Renderer.RenderViewFamily_RenderThread(Commands, Family, Target);
                            ASSERT_EQ(Expanded.Result, ERenderViewResult::Success);
                            ASSERT_EQ(SeenViews, 2u);
                            EXPECT_EQ(SourceBatches, (std::array<size_t, 2>{ExpectedSources, ExpectedSources}));
                            EXPECT_EQ(IndirectDraws, (std::array<uint64, 2>{ExpectedSources, ExpectedSources}));
                            EXPECT_EQ(OpaqueISM->GPUScene->GetStatistics().InstanceIdBufferCreates, 0u);
                            EXPECT_EQ(OpaqueISM->GPUScene->GetStatistics().InstanceIdUploadBytes, 0u);
                            FByteBuffer ExpandedPixels;
                            ReadGeometryTexture(Commands, Target, ExpandedPixels);
                            EXPECT_EQ(FamilyPixels, ExpandedPixels);
                            Family.Options.bEnableDynamicInstancing = true;
                            Family.Options.bEnableGPUCulling = false;
                            Family.bCaptureGraph = true;
                            SeenViews = 0;
                            const auto Singles = Renderer.RenderViewFamily_RenderThread(Commands, Family, Target);
                            ASSERT_EQ(Singles.Result, ERenderViewResult::Success);
                            ASSERT_TRUE(Singles.GraphCapture);
                            ASSERT_EQ(SeenViews, 2u);
                            EXPECT_EQ(IndirectDraws, (std::array<uint64, 2>{0, 0}));
                            uint64 SingleBytes = 0;
                            for (const auto& Resource : Singles.GraphCapture->Resources)
                            {
                                // The fixed Generic bin has storage but no work in this frame.
                                if (Resource.Name.ends_with("Scene.InstanceCulling.IndirectArguments"))
                                    EXPECT_EQ(Resource.BufferSize, sizeof(FRHIDrawIndexedIndirectArguments));
                                if (Resource.Name.ends_with("Scene.InstanceCulling.Items"))
                                    EXPECT_EQ(Resource.BufferSize, sizeof(FInstanceCullingLoadBalancer::FPackedItem));
                                if (Resource.Name.ends_with("Scene.InstanceCulling.UnCulled.Items"))
                                    SingleBytes += Resource.BufferSize;
                            }
                            EXPECT_EQ(SingleBytes, 2u * ExpectedSources * sizeof(FInstanceCullingLoadBalancer::FPackedItem));
                            FByteBuffer SinglePixels;
                            ReadGeometryTexture(Commands, Target, SinglePixels);
                            EXPECT_EQ(FamilyPixels, SinglePixels);
                            Family.Options.bEnableInstanceRanges = true;
                            SeenViews = 0;
                            const auto Direct = Renderer.RenderViewFamily_RenderThread(Commands, Family, Target);
                            ASSERT_EQ(Direct.Result, ERenderViewResult::Success);
                            EXPECT_EQ(SeenViews, 2u);
                            EXPECT_EQ(IndirectDraws, (std::array<uint64, 2>{1, 1}));
                            EXPECT_EQ(SourceBatches, (std::array<size_t, 2>{1, 1}));
                            EXPECT_EQ(OpaqueISM->GPUScene->GetStatistics().InstanceIdUploadBytes, 0u);
                            ASSERT_TRUE(Direct.GraphCapture);
                            EXPECT_EQ(Direct.InstanceCulling.IndirectDraws, 1u);
                            EXPECT_FALSE(Direct.InstanceCulling.PollVisibility);
                            FByteBuffer DirectPixels;
                            ReadGeometryTexture(Commands, Target, DirectPixels);
                            EXPECT_EQ(FamilyPixels, DirectPixels);
                        }
                        ASSERT_TRUE(Result.GraphCapture);
                        const auto& Capture = *Result.GraphCapture;
                        // Compatible views share one dispatch regardless of setup completion order.
                        size_t ArgumentBuffers = 0;
                        std::vector<uint64> VisibleOffsets;
                        uint64 ItemBytes = 0, BatchBytes = 0, ArgumentBytes = 0;
                        size_t Consumers = 0;
                        for (const auto& Resource : Capture.Resources)
                        {
                            if (Resource.Name.ends_with("Scene.InstanceCulling.Items")) ItemBytes += Resource.BufferSize;
                            if (Resource.Name.ends_with("Scene.InstanceCulling.Batches")) BatchBytes += Resource.BufferSize;
                            if (Resource.Name.ends_with("Scene.InstanceCulling.VisibleInstances"))
                                for (const auto& Use : Capture.Parameters)
                                    if (Use.ResourceId == Resource.ResourceId && Use.Access == ERHIAccess::GraphicsShaderRead)
                                    {
                                        EXPECT_EQ(Use.BufferSize, ExpectedSources * sizeof(uint32));
                                        VisibleOffsets.push_back(Use.BufferOffset);
                                    }
                            if (!Resource.Name.ends_with("Scene.InstanceCulling.IndirectArguments")) continue;
                            ++ArgumentBuffers;
                            ArgumentBytes += Resource.BufferSize;
                            std::vector<uint64> Offsets;
                            for (const auto& Use : Capture.Parameters)
                            {
                                if (Use.ResourceId != Resource.ResourceId || Use.Access != ERHIAccess::IndirectArgumentRead) continue;
                                EXPECT_EQ(Use.BufferSize, sizeof(FRHIDrawIndexedIndirectArguments));
                                Offsets.push_back(Use.BufferOffset);
                            }
                            std::ranges::sort(Offsets);
                            for (size_t I = 0; I < Offsets.size(); ++I)
                                EXPECT_EQ(Offsets[I], I * sizeof(FRHIDrawIndexedIndirectArguments));
                            Consumers += Offsets.size();
                        }
                        std::ranges::sort(VisibleOffsets);
                        EXPECT_EQ(VisibleOffsets, (std::vector<uint64>{0, ExpectedSources * sizeof(uint32)}));
                        EXPECT_EQ(ArgumentBuffers, 1u);
                        EXPECT_EQ(Consumers, 2u);
                        EXPECT_EQ(ItemBytes, 2u * ((ExpectedSources + 63) / 64) * sizeof(FInstanceCullingLoadBalancer::FPackedItem));
                        EXPECT_EQ(BatchBytes, 2u * ((ExpectedSources + 63) / 64) * 8u);
                        EXPECT_EQ(ArgumentBytes, 2u * sizeof(FRHIDrawIndexedIndirectArguments));
                    }
                    else if (Iteration >= Warmups)
                        CSV += std::format("{},{},{},{},{},{},{}\n", Iteration - Warmups, SubmitNanoseconds, InitViewsNanoseconds,
                            IndirectDraws[0], IndirectDraws[1], SourceBatches[0], SourceBatches[1]);
                }
            });
            FlushRenderingCommands();
            if (!SampleFile)
            {
                FObservation BeforePatch, GroupedPatch, IndividualPatch;
                Render(OpaqueISM.Get(), true, ERenderMode::Lit, BeforePatch, EReadback::ColorOnly);
                auto Tint = Instances.front().CustomData;
                ASSERT_TRUE(Tint.Set(3, std::array{0.f, 0.f, 1.f}));
                OpaqueISM->UpdatePrimitiveInstances(FPrimitiveComponentId(1100),
                    FInstanceDataDelta{.CustomData = {{{Instances.front().Id}, Tint}}});
                Render(OpaqueISM.Get(), true, ERenderMode::Lit, GroupedPatch, EReadback::ColorOnly);
                EXPECT_NE(BeforePatch.Pixels, GroupedPatch.Pixels);
                bInstanceRanges = false;
                Render(OpaqueISM.Get(), false, ERenderMode::Lit, IndividualPatch, EReadback::ColorOnly);
                bInstanceRanges = true;
                EXPECT_EQ(GroupedPatch.Pixels, IndividualPatch.Pixels);
            }
            {
                std::vector<FStaticMeshRenderInstance> Mirrored;
                for (uint32 Index = 0; Index < 10; ++Index)
                {
                    auto Instance = Instances[Index % Instances.size()];
                    Instance.Id = Index + 10001;
                    if (Index % 2) Instance.LocalToPrimitive[0][0] *= -1.0;
                    Mirrored.push_back(Instance);
                }
                // Collection must follow stable-ID order in GPUScene even when
                // the proxy receives the instances out of order.
                std::ranges::reverse(Mirrored);
                OpaqueISM->UpdatePrimitiveInstances(FPrimitiveComponentId(1100),
                    FStaticMeshRenderInstances::TryCreate(Mirrored).value());
                if (!SampleFile)
                {
                    // Opaque WPO uses one source per winding in each selected cascade.
                    FObservation Expanded, Grouped;
                    ShadowCascadeCount = 3u;
                    bInstanceRanges = false;
                    Render(OpaqueISM.Get(), false, ERenderMode::Lit, Expanded);
                    bInstanceRanges = true;
                    Render(OpaqueISM.Get(), false, ERenderMode::Lit, Grouped);
                    ShadowCascadeCount = 1u;
                    ASSERT_GT(CountShadowPixels(Expanded.Shadow), 0u);
                    EXPECT_EQ(Grouped.Shadow, Expanded.Shadow);
                    EXPECT_EQ(Grouped.Pixels, Expanded.Pixels);
                    const auto& Ranges = Grouped.Telemetry.DirectionalShadow;
                    const auto& Individual = Expanded.Telemetry.DirectionalShadow;
                    EXPECT_GT(Ranges.ShadowPreparedTriangles, 0u);
                    EXPECT_EQ(Ranges.ShadowPreparedTriangles, Individual.ShadowPreparedTriangles);
                    EXPECT_EQ(Ranges.ShadowDynamicBuilds, 0u);
                    EXPECT_EQ(Ranges.ShadowPersistentCommandHits * 5, Individual.ShadowDynamicBuilds);
                    EXPECT_GT(Grouped.Telemetry.ShadowDepth.GPUCullingCommands, 0u);
                    EXPECT_EQ(Expanded.Telemetry.ShadowDepth.GPUCullingCommands, 0u);
                }
                // One ordinary draw must use the unculled tail of each view's shared output.
                FSceneInterfaceTestAccess::AddPrimitiveProxy(*OpaqueISM, FPrimitiveComponentId(1101),
                    std::make_unique<FStaticMeshSceneProxy>(Geometry.get(), std::vector<Durin::FMaterialRenderProxy*>{Dynamics.back()->GetRenderProxy()}),
                    Instances.back().LocalToPrimitive);
                EnqueueRenderCommand("VerifySparseISMInstanceRuns", [&](FRHICommandListImmediate& Commands) {
                    FGeometryQualificationFrame Frame(Commands);
                    auto Target = GDynamicRHI->RHICreateTexture(Commands, FRHITextureCreateDesc::Create2D(
                        "GPUScene.SparseISMRuns", 384, 192, EPixelFormat::SRGBA8_UNORM)
                        .SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy));
                    ASSERT_TRUE(Target);
                    FSceneViewFamily Family;
                    Family.Scene = OpaqueISM.Get();
                    Family.Options.bEnableGPUCulling = true;
                    Family.bCaptureGraph = true;
                    for (uint32 Index = 0; Index < 2; ++Index)
                    {
                        FSceneViewInitOptions View(Family);
                        View.UnconstrainedViewRect = {192 * Index, 0, 192, 192};
                        View.Settings.Mode.RenderMode = ERenderMode::Lit;
                        View.Settings.Mode.VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled;
                        AddSceneView(std::move(View));
                    }
                    static std::array<size_t, 4> Observed;
                    SetViewRenderTelemetrySink(+[](const FViewRenderTelemetry& Telemetry) {
                        const auto& G = Telemetry.GBuffer;
                        Observed = {Telemetry.StaticMesh.PreparedStaticMeshSections, G.GPUCullingCandidates,
                            G.GPUCullingDirectDraws, G.GPUCullingDispatchedViews};
                    });
                    const auto Before = OpaqueISM->GPUScene->GetStatistics().InstanceIdUploadBytes;
                    const auto Mixed = Renderer.RenderViewFamily_RenderThread(Commands, Family, Target);
                    ASSERT_EQ(Mixed.Result, ERenderViewResult::Success);
                    EXPECT_EQ(Observed, (std::array<size_t, 4>{3, 10, 1, 1}));
                    EXPECT_EQ(OpaqueISM->GPUScene->GetStatistics().InstanceIdUploadBytes, Before);
                    ASSERT_TRUE(Mixed.GraphCapture);
                    const auto& Resources = Mixed.GraphCapture->Resources;
                    const auto BufferBytes = [&](std::string_view Name) {
                        uint64 Bytes = 0;
                        for (const auto& Resource : Resources)
                            if (Resource.Name.ends_with(Name)) Bytes += Resource.BufferSize;
                        return Bytes;
                    };
                    // Each view has a partial Generic batch and a separate one-lane UnCulled batch.
                    constexpr size_t ItemSize = sizeof(FInstanceCullingLoadBalancer::FPackedItem);
                    EXPECT_EQ(BufferBytes("Scene.InstanceCulling.VisibleInstances"), 2u * 11u * sizeof(uint32));
                    EXPECT_EQ(BufferBytes("Scene.InstanceCulling.Items"), 2u * 10u * ItemSize);
                    EXPECT_EQ(BufferBytes("Scene.InstanceCulling.Batches"), 2u * 8u);
                    EXPECT_EQ(BufferBytes("Scene.InstanceCulling.UnCulled.Items"), 2u * ItemSize);
                    EXPECT_EQ(BufferBytes("Scene.InstanceCulling.UnCulled.Batches"), 2u * 8u);
                    Family.bCaptureGraph = false;
                    FByteBuffer GroupedPixels;
                    ReadGeometryTexture(Commands, Target, GroupedPixels);
                    Family.Options.bEnableGPUCulling = false;
                    Observed = {};
                    ASSERT_EQ(Renderer.RenderViewFamily_RenderThread(Commands, Family, Target).Result, ERenderViewResult::Success);
                    EXPECT_EQ(Observed, (std::array<size_t, 4>{3, 0, 1, 1}));
                    EXPECT_EQ(OpaqueISM->GPUScene->GetStatistics().InstanceIdUploadBytes, Before);
                    FByteBuffer DirectPixels;
                    ReadGeometryTexture(Commands, Target, DirectPixels);
                    EXPECT_EQ(GroupedPixels, DirectPixels);
                });
                FlushRenderingCommands();
            }
            if (SampleFile)
            {
                std::ofstream Output(std::filesystem::path(SampleFile), std::ios::binary);
                Output.write(CSV.data(), CSV.size());
                Output.flush();
                ASSERT_TRUE(Output.good());
                ASSERT_EQ(FamilyPixels.size(), 384u * 192u * 4u);
                std::ofstream Pixels(std::string(SampleFile) + ".rgba", std::ios::binary);
                Pixels.write(reinterpret_cast<const char*>(FamilyPixels.data()), FamilyPixels.size());
                ASSERT_TRUE(Pixels.good());
            }
        }
        if (const char* SampleFile = SceneFile)
        {
            if (bReleaseSampling)
            {
                FRHIDiagnosticAvailability Diagnostics;
                GCommandListExecutor.ExecuteSynchronousOperation(false, [&] {
                    Diagnostics = GDynamicRHI->RHIGetDiagnosticSnapshot().Availability;
                });
                ASSERT_FALSE(Diagnostics.bRequested);
                // Exclusive external GPU ownership is admitted by the operator;
                // neither this fixture nor a CTest resource lock can establish it.
            }
            const uint32 Warmups = bReleaseSampling ? 30 : 2;
            const uint32 Samples = bReleaseSampling ? 120 : 6;
			// Output parity is checked outside sampling. Readback would otherwise
			// turn the RenderView CPU span into a capture/synchronization measurement.
            bCaptureOutputs = false;
            std::string CSV = "scenario,sample,view,mode,update_ns,warmup_ns,gbuffer_ns,cull_ns,shadow_ns,attribute_upload_bytes,attribute_upload_ranges,buffer_rebuilds,scene_gpu_capacity_bytes,scene_mirror_capacity_bytes,native_draws,shadow_native_draws,persistent_hits,persistent_misses,culling_transient_bytes,shadow_cascades,shadow_target_backend_bytes,record_ns,instance_id_buffer_creates,instance_id_upload_bytes,cpu_primitive_update_visits,update_queue_capacity_bytes\n";
            auto Statistics = [&] {
                FGPUSceneStatistics Result;
                EnqueueRenderCommand("CapturePreparedStaticMeshView", [&](FRHICommandListImmediate&) { Result = Instanced->GPUScene->GetStatistics(); });
                WaitForRenderCommand(ERenderCommandFenceMode::RenderThread); return Result;
            };
            auto WaitTimings = [](const FObservation& Observation) {
                // Render-thread round trips can finish before one GPU submission.
                const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
                const auto Pending = [](const FGPUTimingQueryRHIRef& Query) {
                    return Query && Query->GetResult().State == ERHIGPUTimingResultState::Pending;
                };
                while (Pending(Observation.RasterTime) || Pending(Observation.CullTime) || Pending(Observation.ShadowTime))
                {
                    if (std::chrono::steady_clock::now() >= Deadline) return false;
                    PollGeometryTimings();
                }
                return true;
            };
            struct FWorkload { const char* Name; uint32 Count; bool Dynamic; uint32 Views; bool Cascades; };
            for (const auto Work : {FWorkload{"static-small", 3, false, 1, false}, FWorkload{"static-large", 256, false, 1, false},
                FWorkload{"dynamic-large", 256, true, 1, false}, FWorkload{"multi-view", 64, false, 2, false},
                FWorkload{"shadow-heavy", 64, false, 1, true}})
            {
                std::vector<FStaticMeshRenderInstance> Layout;
                for (uint32 Index = 0; Index < Work.Count; ++Index)
                {
                    auto Instance = Instances[Index % Instances.size()]; Instance.Id = Index + 1;
                    const uint32 Side = Work.Count > 64 ? 16 : 8;
                    const double Scale = Work.Count > 64 ? .04 : .09;
                    Instance.LocalToPrimitive = Math::ScaleMatrix(FVector3(Scale));
                    Instance.LocalToPrimitive[3] = FVector4(-.85 + 1.7 * (Index % Side) / (Side - 1), -.85 + 1.7 * (Index / Side) / (Side - 1), .2, 1.0);
                    Layout.push_back(Instance);
                }
                Instanced->UpdatePrimitiveInstances(FPrimitiveComponentId(1000), FStaticMeshRenderInstances::TryCreate(Layout).value());
                ShadowCascadeCount = Work.Cascades ? 3u : 1u;
                VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled; bTimePasses = true;
                for (uint32 Iteration = 0; Iteration < Warmups + Samples; ++Iteration)
                {
                    uint64 UpdateNanoseconds = 0;
                    if (Work.Dynamic)
                    {
                        const auto UpdateStart = std::chrono::steady_clock::now();
                        Layout[0].LocalToPrimitive[3].z = .2 + .0001 * (Iteration + 1);
                        ASSERT_TRUE(Layout[0].CustomData.Set(3, std::array{.7f + .001f * Iteration, 0.f, 0.f}));
                        Instanced->UpdatePrimitiveInstances(FPrimitiveComponentId(1000), FStaticMeshRenderInstances::TryCreate(Layout).value());
                        FlushRenderingCommands();
                        UpdateNanoseconds = std::chrono::duration_cast<std::chrono::nanoseconds>(
                            std::chrono::steady_clock::now() - UpdateStart).count();
                    }
                    for (uint32 ViewIndex = 0; ViewIndex < Work.Views; ++ViewIndex)
                    {
                        ViewOrigin = FVector3(.02 * ViewIndex, 0.0, 0.0);
                        for (uint32 Order = 0; Order < 3; ++Order)
                        {
                            const uint32 Mode = Iteration % 2 ? 2 - Order : Order;
                            bInstanceRanges = Mode != 0;
                            const auto Before = Statistics();
                            FObservation Observed; Render(Instanced.Get(), Mode == 2, ERenderMode::Lit, Observed);
                            const auto After = Statistics();
                            ASSERT_TRUE(WaitTimings(Observed)) << Work.Name << " iteration " << Iteration << " mode " << Mode;
                            const auto Duration = [](const FGPUTimingQueryRHIRef& Query) -> uint64 {
                                if (!Query) return 0;
                                EXPECT_EQ(Query->GetResult().State, ERHIGPUTimingResultState::Ready);
                                return Query->GetResult().DurationNanoseconds;
                            };
                            ASSERT_TRUE(Observed.RasterTime); ASSERT_TRUE(Observed.ShadowTime);
                            EXPECT_EQ(Observed.Telemetry.DirectionalShadow.MainLightCascadeCount, Work.Cascades ? 3u : 1u);
                            const auto Upload = After.UploadBytes - Before.UploadBytes;
                            if (Iteration >= Warmups)
                            {
                                if (!Work.Dynamic || Order != 0 || ViewIndex != 0) EXPECT_EQ(Upload, 0u);
                                else { EXPECT_GT(Upload, 0u); EXPECT_LE(Upload, sizeof(FPrimitiveSceneShaderData) + sizeof(FInstanceSceneShaderData) + sizeof(FPrimitiveCustomData)); }
								EXPECT_EQ(After.InstanceIdBufferCreates, Before.InstanceIdBufferCreates);
								EXPECT_EQ(After.InstanceIdUploadBytes, Before.InstanceIdUploadBytes);
                                CSV += std::format("{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{}\n", Work.Name, Iteration - Warmups, ViewIndex, Mode,
                                    Order == 0 && ViewIndex == 0 ? UpdateNanoseconds : 0, Observed.WarmupNanoseconds, Duration(Observed.RasterTime), Duration(Observed.CullTime), Duration(Observed.ShadowTime),
                                    Upload, After.UploadRanges - Before.UploadRanges, After.BufferRebuilds - Before.BufferRebuilds,
                                    After.CapacityBytes, After.MirrorCapacityBytes, Observed.Telemetry.StaticMesh.NativeDrawSubmissions,
                                    Observed.Telemetry.DirectionalShadow.ShadowNativeDrawSubmissions, Observed.Telemetry.StaticMesh.PersistentCommandHits,
                                    Observed.Telemetry.StaticMesh.PersistentCommandMisses, Observed.Telemetry.GBuffer.GPUCullingBufferBytes, Observed.Telemetry.DirectionalShadow.MainLightCascadeCount, Observed.Telemetry.DirectionalShadow.ShadowTargetBackendBytes, Observed.RecordingNanoseconds,
                                    After.InstanceIdBufferCreates - Before.InstanceIdBufferCreates, After.InstanceIdUploadBytes - Before.InstanceIdUploadBytes,
                                    After.CPUPrimitiveUpdateVisits - Before.CPUPrimitiveUpdateVisits, After.UpdateQueueCapacityBytes);
                            }
                        }
                    }
                }
                std::ofstream Output(std::filesystem::path(SampleFile), std::ios::binary);
                Output.write(CSV.data(), CSV.size()); Output.flush(); ASSERT_TRUE(Output.good());
            }
            std::cout << "GPUScene " << (bReleaseSampling ? "Release" : "diagnostic")
                << " samples: " << SampleFile << " warmups=" << Warmups << " samples=" << Samples
                << " per mode/view; external quiet-lane admission required\n";
            bCaptureOutputs = true; bTimePasses = false; bInstanceRanges = true; ViewOrigin = FVector3(0.0); ShadowCascadeCount = 1u;
            Instanced->UpdatePrimitiveInstances(FPrimitiveComponentId(1000), FStaticMeshRenderInstances::TryCreate(Instances).value());
        }
		auto ExpectMissingStage = [&](std::string_view FactoryName, RendererPrivate::EMeshPipelinePass Pass) {
			using namespace RendererPrivate;
			const auto Selected = Custom->GetGameThreadShaderMap();
			ASSERT_TRUE(Selected);
			const auto Factory = FindMeshVertexFactory(FXxHash64::HashBuffer(FactoryName.data(), FactoryName.size()));
			ASSERT_TRUE(Factory);
			const auto& Properties = Selected->GetCompilationOutput().StaticProperties;
			EnqueueRenderCommand("CheckMissingMaterialStage", [&](FRHICommandListImmediate&) {
				const auto& Processor = FPassProcessorManager::GetMeshPassProcessor(EShadingPath::Deferred, Pass);
				FMeshPassShaders Rejected;
				const auto Result = Processor.PrepareShaders(Properties, *Factory, Selected, Rejected);
				EXPECT_FALSE(Result);
				EXPECT_FALSE(Rejected.GetMaterialShaders());
			});
			FlushRenderingCommands();
		};
		// Local geometry uses the same entry for direct and GPU-selected instance IDs.
		EXPECT_EQ(Custom->GetGameThreadShaderMap(), Program);
		Properties.GeometryUsage = 1;
		ASSERT_TRUE(Custom->SetStaticProperties(Properties));
		Durin::FAssetCompilingManager::Get().FinishCompilationForObject(*Custom);
		// Independent factories also support local geometry. Count only the Local partition.
		auto CheckLocalStages = [&](size_t Expected) {
			const auto Selected = Custom->GetGameThreadShaderMap();
			ASSERT_TRUE(Selected);
			const auto* Local = FindMaterialShaderEntry("FStaticMeshVertexShader");
			ASSERT_TRUE(Local && Local->VertexFactory);
			FMaterialShaderTypes Query;
			const auto Factory = RendererPrivate::FindMeshVertexFactory(Local->VertexFactory()->GetStableKey());
			ASSERT_TRUE(Factory);
			Query.AddShaderType(Factory->GetShaderType(RendererPrivate::MaterialMeshPassForward));
			FMaterialShaders Stages;
			ASSERT_TRUE(Selected->TryGetShaders(Query, Local->VertexFactory(), Stages));
			const auto* Owner = Stages.GetShader(EShaderFrequency::Vertex)->GetShaderMap();
			ASSERT_NE(Owner->GetContent(Local->VertexFactory()), nullptr);
			EXPECT_EQ(Owner->GetContent(Local->VertexFactory())->GetNumShaders(), Expected);
		};
		CheckLocalStages(4);
		FObservation LocalOnly; Render(Instanced.Get(), true, ERenderMode::Lit, LocalOnly, EReadback::ColorOnly);
		EXPECT_EQ(LocalOnly.Pixels, Grouped.Pixels);
		EXPECT_EQ(LocalOnly.Telemetry.GBuffer.GPUCullingIndirectDraws, 1u);
		EXPECT_EQ(LocalOnly.Telemetry.GBuffer.GBufferSuccessfulDraws, 1u);
		EXPECT_EQ(LocalOnly.Telemetry.GBuffer.GPUCullingCandidates, 64u);
		ExpectMissingStage("SplineVertexFactory", RendererPrivate::EMeshPipelinePass::Forward);
		Properties.PassUsage = 1;
		ASSERT_TRUE(Custom->SetStaticProperties(Properties));
		Durin::FAssetCompilingManager::Get().FinishCompilationForObject(*Custom);
		CheckLocalStages(2);
		ExpectMissingStage("LocalVertexFactory", RendererPrivate::EMeshPipelinePass::ShadowDepth);
		Properties.GeometryUsage = 5; Properties.PassUsage = 7;
		ASSERT_TRUE(Custom->SetStaticProperties(Properties));
		Durin::FAssetCompilingManager::Get().FinishCompilationForObject(*Custom);
		const auto RestoredProgram = Custom->GetGameThreadShaderMap();
		ASSERT_TRUE(RestoredProgram);
		std::reverse(Instances.begin(), Instances.end());
		Instanced->UpdatePrimitiveInstances(FPrimitiveComponentId(1000), FStaticMeshRenderInstances::TryCreate(Instances).value());
		FObservation Reordered; Render(Instanced.Get(), true, ERenderMode::Lit, Reordered, EReadback::ColorOnly);
		EXPECT_EQ(Reordered.Pixels, Grouped.Pixels);
		ASSERT_TRUE(PrimitiveData.Set(29, std::array{.04f, 0.f, .02f}));
		Instanced->UpdatePrimitiveCustomData(FPrimitiveComponentId(1000), PrimitiveData);
		FObservation Moved; Render(Instanced.Get(), true, ERenderMode::Lit, Moved);
		EXPECT_NE(Moved.Pixels, Reordered.Pixels);
		EXPECT_EQ(Moved.Telemetry.GBuffer.GPUCullingIndirectDraws, 1u);
		ASSERT_TRUE(Instances.front().CustomData.Set(31, std::array{0.f}));
		Instanced->UpdatePrimitiveInstances(FPrimitiveComponentId(1000),
			FInstanceDataDelta{.CustomData = {{{Instances.front().Id}, Instances.front().CustomData}}});
		FObservation Masked; Render(Instanced.Get(), true, ERenderMode::Lit, Masked);
		EXPECT_EQ(Masked.Telemetry.GBuffer.GPUCullingIndirectDraws, 1u);
		EXPECT_NE(Masked.GBuffer[4], Moved.GBuffer[4]);
		EXPECT_NE(Masked.Shadow, Moved.Shadow);
		// Stable IDs are reversed in the proxy. Leave holes at the beginning
		// and inside both windings, including a masked-out active instance.
		auto Sparse = Instances;
		for (auto& Row : Sparse)
		{
			if (Row.Id % 4 == 1) Row.LocalToPrimitive = Math::ScaleMatrix(FVector3(1e-40, 1e20, 1e20));
			else if (Row.Id % 2 == 0) Row.LocalToPrimitive[0][0] *= -1;
		}
		Instanced->UpdatePrimitiveInstances(FPrimitiveComponentId(1000), FStaticMeshRenderInstances::TryCreate(Sparse).value());
		FObservation ExpandedSparse, GroupedSparse;
		bInstanceRanges = false;
		Render(Instanced.Get(), false, ERenderMode::Lit, ExpandedSparse);
		bInstanceRanges = true;
		bIndirectDraws = false;
		FObservation SparseDirect;
		Render(Instanced.Get(), false, ERenderMode::Lit, SparseDirect);
		EXPECT_EQ(SparseDirect.Pixels, ExpandedSparse.Pixels);
		EXPECT_EQ(SparseDirect.GBuffer, ExpandedSparse.GBuffer);
		EXPECT_EQ(SparseDirect.Shadow, ExpandedSparse.Shadow);
		EXPECT_EQ(SparseDirect.Telemetry.StaticMesh.ReceiverDynamicBuilds, 0u);
		EXPECT_EQ(SparseDirect.Telemetry.StaticMesh.PersistentCommandHits, 2u);
		bIndirectDraws = true;
		Render(Instanced.Get(), true, ERenderMode::Lit, GroupedSparse);
		ObserveCoverage("sparse", Instanced.Get(), ERenderMode::Lit, true, GroupedSparse);
		EXPECT_EQ(GroupedSparse.Pixels, ExpandedSparse.Pixels);
		EXPECT_EQ(GroupedSparse.GBuffer, ExpandedSparse.GBuffer);
		EXPECT_EQ(GroupedSparse.Shadow, ExpandedSparse.Shadow);
		EXPECT_EQ(ExpandedSparse.Telemetry.StaticMesh.PreparedStaticMeshSections, 48u);
		EXPECT_EQ(GroupedSparse.Telemetry.StaticMesh.PreparedStaticMeshSections, 2u);
		EXPECT_EQ(GroupedSparse.Telemetry.GBuffer.GPUCullingCandidates, 48u);
		EXPECT_EQ(GroupedSparse.Telemetry.DirectionalShadow.ShadowDynamicBuilds, 0u);
		EXPECT_EQ(GroupedSparse.Telemetry.DirectionalShadow.ShadowPersistentCommandHits, 2u);
		EXPECT_EQ(GroupedSparse.Telemetry.ShadowDepth.GPUCullingCommands, 2u);
		EXPECT_EQ(GroupedSparse.Telemetry.DirectionalShadow.ShadowPreparedTriangles, 48u);
		Instances.pop_back();
		Instanced->UpdatePrimitiveInstances(FPrimitiveComponentId(1000), FStaticMeshRenderInstances::TryCreate(Instances).value());
		FObservation Changed, Repeated;
		Render(Instanced.Get(), false, ERenderMode::Lit, Changed, EReadback::ColorOnly);
		ObserveCoverage("resize", Instanced.Get(), ERenderMode::Lit, false, Changed);
		Render(Instanced.Get(), false, ERenderMode::Lit, Repeated, EReadback::ColorOnly);
		ObserveCoverage("repeat", Instanced.Get(), ERenderMode::Lit, false, Repeated);
		EXPECT_NE(Changed.Pixels, Grouped.Pixels); EXPECT_EQ(Changed.Pixels, Repeated.Pixels);
		EXPECT_EQ(Changed.Telemetry.GBuffer.GBufferSuccessfulDraws, 1u);
		EXPECT_EQ(Changed.Telemetry.StaticMesh.PreparedStaticMeshTriangles, 63u);
		EXPECT_EQ(Custom->GetGameThreadShaderMap(), RestoredProgram);
		Instanced->UpdatePrimitiveInstances(FPrimitiveComponentId(1000), FStaticMeshRenderInstances{});
		FObservation Empty; Render(Instanced.Get(), false, ERenderMode::Unlit, Empty);
		EXPECT_EQ(Empty.Telemetry.StaticMesh.PreparedStaticMeshPrimitives, 0u);
		Instanced.Reset(); Dynamic.Reset();
		FlushRenderingCommands();
		EnqueueRenderCommand("InitializePreparedStaticMeshResources", [&](FRHICommandListImmediate&) { Geometry->ReleaseResources(); });
		FlushRenderingCommands();
	}

}

TEST_F(FMaterialParameterCollectionVulkanTests,
	WorldSnapshotsDriveForwardGBufferAndMaskedShadowValues)
{
	using namespace Durin;
	using namespace Durin::Tests;
	if (!FAssetCompilingManager::Get().IsAcceptingRequests())
		InitializeAssetCompilingManager();
	ASSERT_TRUE(FMountPaths::InitDefaultMountPoints());
	ASSERT_TRUE(Durin::RefreshAssetRegistry());
	auto& Renderer = Rendering->GetRenderer();
	{
		FCollectionRenderMaterial Inputs;
		ASSERT_NO_FATAL_FAILURE(Inputs.Initialize());
		const auto RedSnapshot = Inputs.MakeSnapshot({1, 0, 0, 0});
		const auto GreenSnapshot = Inputs.MakeSnapshot({0, 1, 0, 0});
		const auto BlueSnapshot = Inputs.MakeSnapshot({0, 0, 1, 0});
		const auto MaskedSnapshot = Inputs.MakeSnapshot({0, 1, 0, 0}, 0.0f);
		const auto Incompatible = Inputs.MakeSnapshot({0, 1, 0, 0});
		++Incompatible->Layout.SchemaVersion;
		FSceneTestOwner RedWorld, GreenWorld;
		RedWorld->UpdateMaterialParameterCollection(RedSnapshot);
		GreenWorld->UpdateMaterialParameterCollection(GreenSnapshot);
		const auto MaterialProxy = Inputs.Material->GetRenderProxy();
		FProceduralGeometry Geometry;
		EnqueueRenderCommand("CapturePreparedStaticMeshView",
			[&](FRHICommandListImmediate& Commands) {
				Geometry = FProceduralGeometry::Create(Commands, 901, false);
				const auto* Resolved = MaterialProxy->GetMaterialNoFallback(MaterialProxy->GetFeatureLevel());
				// Exercise proxy retirement and a second invalidation arriving during the drain.
				auto Pending = FMaterialRenderProxy::Create();
				Durin::Testing::InstallTestShaderMap_RenderThread(*Pending, nullptr, {}, true);
				EXPECT_FALSE(Pending->EvaluateUniformExpressions_RenderThread());
				auto Deleted = FMaterialRenderProxy::Create();
				auto Resource = std::make_shared<FMaterialResource>(FMaterialCompilationConfiguration{});
				Resource->SetRenderingThreadShaderMap(Resolved->GetRenderingThreadShaderMap(), Resolved->GetRenderingThreadProperties(), false);
				Deleted->SetMaterial_RenderThread(Resource, {});
				ASSERT_TRUE(Deleted->EvaluateUniformExpressions_RenderThread());
				const auto* DeletedCache = &Deleted->GetUniformExpressionCache();
				Deleted = nullptr;
				// Whichever request publishes first destroys its peer
				// while the drain still holds both raw pointers outside the global set.
				auto Left = FMaterialRenderProxy::Create();
				auto Right = FMaterialRenderProxy::Create();
				for (auto* Peer : {Left.get(), Right.get()})
				{
					Peer->SetMaterial_RenderThread(Resource, {});
					ASSERT_TRUE(Peer->EvaluateUniformExpressions_RenderThread());
				}
				const auto* LeftCache = &Left->GetUniformExpressionCache();
				const auto* RightCache = &Right->GetUniformExpressionCache();
				uint32 Published = 0;
				auto* Cache = &Pending->GetUniformExpressionCache();
				uint32 Refreshes = 0;
				auto Drain = [&] {
					FMaterialRenderProxy::UpdateDeferredCachedUniformExpressions(Commands, [&](const auto& Map, FUniformExpressionCache& Target) {
						EXPECT_NE(&Target, DeletedCache);
						if (&Target == LeftCache || &Target == RightCache)
						{
							++Published;
							(&Target == LeftCache ? Right : Left) = nullptr;
						}
						if (&Target != Cache) return;
						++Refreshes;
						Target.UpdateUniformBuffer(Commands, Map);
						if (Refreshes == 1) Pending->InvalidateUniformExpressionCache_RenderThread();
					});
				};
				Drain();
				EXPECT_EQ(Published, 1u);
				Left = nullptr;
				Right = nullptr;
				EXPECT_EQ(Refreshes, 0u);
				// Installation alone must restore demand after the mapless drain.
				Pending->SetMaterial_RenderThread(Resource, {});
				Drain();
				ASSERT_EQ(Refreshes, 1u);
				const auto First = Cache->GetRetainedUniformRange();
				ASSERT_TRUE(First.Buffer);
				EXPECT_FALSE(Cache->IsUpToDate(Resource->GetRenderingThreadShaderMap().get()));
				Drain();
				Drain();
				EXPECT_EQ(Refreshes, 2u);
				EXPECT_TRUE(Cache->IsUpToDate(Resource->GetRenderingThreadShaderMap().get()));
				EXPECT_EQ(Cache->GetRetainedUniformRange().Buffer, First.Buffer);

				// Program installation while the CPU snapshot is invalid still
				// compares against the layout of the published Uniform.
				Pending->InvalidateUniformExpressionCache_RenderThread();
				Pending->SetMaterial_RenderThread(Resource, {});
				Drain();
				EXPECT_EQ(Cache->GetRetainedUniformRange().Buffer, First.Buffer);

				Tasks::FTaskEvent Gate("Material.Record");
				FRHISubCommandList Child(std::make_shared<FRHIParallelRenderPassInfo>(FRHIRenderPassInfo{}, FName("MaterialReader")));
				auto Reader = FRDGBuilder::LaunchParallelRecording("Material.Reader", Commands, Child,
					[First](FRHISubCommandList& List) {
						EXPECT_TRUE(First.ResourceOwner);
						List.FinishRecording();
					}, Tasks::Prerequisites(Gate));
				EXPECT_FALSE(Reader.IsCompleted());
				Gate.Trigger();
				Pending->ReleaseResource();
				EXPECT_TRUE(Reader.IsCompleted());
				EXPECT_FALSE(Cache->GetRetainedUniformRange().Buffer);
				EXPECT_TRUE(First.ResourceOwner);
				ASSERT_TRUE(Pending->EvaluateUniformExpressions_RenderThread());
				Drain();
				EXPECT_TRUE(Pending->IsInitialized());
				EXPECT_EQ(Refreshes, 4u);
				EXPECT_NE(Cache->GetRetainedUniformRange().Buffer, First.Buffer);
				for (FScene* Scene : {RedWorld.Get(), GreenWorld.Get()})
					AddCollectionGeometry(*Scene, Geometry, MaterialProxy);
			});
		FlushRenderingCommands();
		for (FScene* Scene : {RedWorld.Get(), GreenWorld.Get()})
			ASSERT_NO_FATAL_FAILURE(AddCollectionLight(*Scene));
		FlushRenderingCommands();

		std::unordered_set<FScene*> PreparedCollectionScenes;
		std::optional<FGeometryQualificationFrame> SharedFrame;
		const auto View = CollectionView();
		auto RenderCollection = [&](FScene* Scene, FByteBuffer& Pixels) -> FStaticMeshRenderTelemetry {
			FStaticMeshRenderTelemetry Mesh;
			if (PreparedCollectionScenes.insert(Scene).second)
			{
				// Prime each scene's fixed program before observing collection-only mutations.
				const auto Outcome = RenderPreparedGeometryView(Renderer, *Scene, View,
					FRHITextureCreateDesc::Create2D("CollectionCachePreparation", 192, 108, EPixelFormat::SRGBA8_UNORM)
						.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy));
				EXPECT_EQ(Outcome, ERenderViewResult::Success);
				if (Outcome != ERenderViewResult::Success) return Mesh;
			}
			EnqueueRenderCommand("CapturePreparedStaticMeshView", [&](FRHICommandListImmediate& Commands) {
				const auto Target = GDynamicRHI->RHICreateTexture(Commands,
					FRHITextureCreateDesc::Create2D("CollectionCacheCorrectness", 192, 108, EPixelFormat::SRGBA8_UNORM)
						.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy));
				ASSERT_TRUE(Target);
				static FStaticMeshRenderTelemetry* Sink = nullptr;
				Sink = &Mesh;
				SetViewRenderTelemetrySink(+[](const FViewRenderTelemetry& Value) { *Sink = Value.StaticMesh; });
				std::optional<FGeometryQualificationFrame> FrameScope;
				if (!SharedFrame) FrameScope.emplace(Commands);
				const auto Result = Renderer.RenderViewFamily_RenderThread(Commands, Durin::FSceneViewFamily(Scene, View), Target).Result;
				SetViewRenderTelemetrySink(nullptr);
				Sink = nullptr;
				EXPECT_EQ(Result, ERenderViewResult::Success);
				if (Result == ERenderViewResult::Success) ReadGeometryTexture(Commands, Target, Pixels);
			});
			FlushRenderingCommands();
			return Mesh;
		};
		// Share one material across persistent draws in two worlds and a default-only scene.
		{
			using namespace RendererPrivate;
			auto Mesh = MakeRenderData();
			Mesh->LODResources[0].Sections.resize(1);
			Mesh->RecalculateBounds();
			EnqueueRenderCommand("InitCollectionMesh", [&](FRHICommandListImmediate& Commands) {
				ASSERT_TRUE(Mesh->InitResources(Commands));
			});
			FlushRenderingCommands();
			FSceneTestOwner A, B, Defaults;
			A->UpdateMaterialParameterCollection(RedSnapshot);
			B->UpdateMaterialParameterCollection(GreenSnapshot);
			for (auto* Scene : {A.Get(), B.Get(), Defaults.Get()})
				FSceneInterfaceTestAccess::AddPrimitiveProxy(*Scene, FPrimitiveComponentId(951),
					std::make_unique<FStaticMeshSceneProxy>(Mesh.get(), std::vector<Durin::FMaterialRenderProxy*>{MaterialProxy}), FMatrix(1.0));
			FlushRenderingCommands();
			TRefCountPtr<FRHIUniformBuffer> MaterialBuffer;
			struct FBinding
			{
				FRHIUniformBufferRange Collection;
				uint64 Revision = 0;
				FCachedMeshDrawCommandInfo Slot;
			};
			auto Observe = [&](FScene* Scene, FByteBuffer& Pixels) {
				FBinding Binding;
				const auto Stats = RenderCollection(Scene, Pixels);
				EXPECT_GT(Stats.PersistentCommandHits, 0u);
				EnqueueRenderCommand("InspectCollectionCommand", [&](FRHICommandListImmediate&) {
					ASSERT_EQ(Scene->GetPrimitiveSceneInfos().size(), 1u);
					const auto* Owner = Scene->GetPrimitiveSceneInfos().front();
					ASSERT_TRUE(Owner->GetStaticMeshes());
					const auto& Metadata = Owner->GetStaticMeshRelevance(0).Metadata;
					EXPECT_EQ(Metadata.InstanceCount, 1u);
					EXPECT_TRUE(Metadata.bSupportsDynamicInstancing);
					EXPECT_FALSE(Metadata.SupportsInstanceCulling());
					const auto Selected = Scene->SelectStaticCommand(*Owner, *Owner->GetStaticMeshes(), 0,
						EMeshPipelinePass::Forward);
					const auto& MaterialData = MaterialProxy->GetUniformExpressionCache();
					ASSERT_TRUE(MaterialData.UniformBuffer);
					auto* Uniform = MaterialData.UniformBuffer->GetRHI();
					ASSERT_TRUE(Uniform);
					if (!MaterialBuffer) MaterialBuffer = Uniform;
					EXPECT_EQ(MaterialBuffer.GetReference(), Uniform);
					EXPECT_TRUE(Uniform->GetResourceTable().empty());
					const auto* Draw = Selected.Command;
					ASSERT_TRUE(Draw);
					Binding.Slot = Selected.Source;
					Binding.Revision = Owner->GetStaticMeshCommandRevision();
					if (auto Override = Scene->GetParameterCollectionBuffer(Inputs.Layout))
					{
						ASSERT_TRUE(Override->ResourceOwner);
						Binding.Collection = std::move(*Override);
						EXPECT_TRUE(std::ranges::any_of(Draw->FragmentBindings.Parameters, [&](const auto& Parameter) {
							return Parameter.Resource == Binding.Collection.Buffer && Parameter.ResourceIndex == INDEX_NONE_U32;
						}));
					}
				});
				FlushRenderingCommands();
				return Binding;
			};
			FByteBuffer First, Second, Current;
			auto InitialA = Observe(A.Get(), First);
			const auto InitialB = Observe(B.Get(), Second);
			EXPECT_NE(InitialA.Collection.Buffer, InitialB.Collection.Buffer);
			Observe(Defaults.Get(), Current);
			EXPECT_EQ(Current, First);
			EXPECT_NE(First, Second);
			// Publish through the game thread between two families in one render frame.
			EnqueueRenderCommand("BeginCollectionEdit", [&](FRHICommandListImmediate& Commands) { SharedFrame.emplace(Commands); });
			Observe(B.Get(), Current);
			EXPECT_EQ(Current, Second);
			B->UpdateMaterialParameterCollection(BlueSnapshot);
			const auto Edited = Observe(B.Get(), Current);
			EnqueueRenderCommand("EndCollectionEdit", [&](FRHICommandListImmediate&) { SharedFrame.reset(); });
			FlushRenderingCommands();
			EXPECT_NE(Current, Second);
			FByteBuffer Next;
			Observe(B.Get(), Next);
			EXPECT_EQ(Current, Next);
			EXPECT_EQ(Edited.Collection.Buffer, InitialB.Collection.Buffer);
			EXPECT_EQ(Edited.Slot, InitialB.Slot);
			EXPECT_EQ(Edited.Revision, InitialB.Revision);
			Observe(A.Get(), Current);
			EXPECT_EQ(Current, First);
			// A detached build retains the override while its primitive moves back to the default.
			using FDeferred = FCachedPassMeshDrawListContextDeferred;
			FDeferred::FContexts Pending;
			const auto Config = Renderer.GetSceneRenderPreparationConfig(B->GetFeatureLevel());
			EnqueueRenderCommand("CaptureCollectionOverride", [&](FRHICommandListImmediate&) {
				Pending = FDeferred::Capture(*B, B->GetPrimitiveSceneInfos(), Config);
				ASSERT_EQ(Pending.size(), 1u);
				ASSERT_GT(Pending.front().Build(), 0u);
			});
			B->RemoveMaterialParameterCollection(Inputs.Layout.CollectionId);
			EnqueueRenderCommand("RejectRetiredCollectionOverride", [&](FRHICommandListImmediate&) {
				const auto& Owner = *B->GetPrimitiveSceneInfos().front();
				ASSERT_GT(Owner.GetStaticMeshCommandRevision(), Edited.Revision);
				FDeferred::DeferredFinalizeMeshDrawCommands(Pending, *B);
				EXPECT_FALSE(B->SelectStaticCommand(Owner, *Owner.GetStaticMeshes(), 0, EMeshPipelinePass::Forward).Command);
			});
			FlushRenderingCommands();
			const auto Fallback = Observe(B.Get(), Current);
			EXPECT_FALSE(Fallback.Collection.Buffer);
			EXPECT_GT(Fallback.Revision, Edited.Revision);
			EXPECT_EQ(Current, First);
			B->UpdateMaterialParameterCollection(GreenSnapshot);
			const auto Restored = Observe(B.Get(), Current);
			EXPECT_GT(Restored.Revision, Fallback.Revision);
			EXPECT_EQ(Current, Second);
			B->UpdateMaterialParameterCollection(Incompatible);
			EXPECT_EQ(RenderCollection(B.Get(), Current).StaticMeshSuccessfulDraws, 0u);
			B->UpdateMaterialParameterCollection(GreenSnapshot);
			Observe(B.Get(), Current);
			EXPECT_EQ(Current, Second);

			FHitProxyRenderRequest Picking;
			Picking.View.ViewRect.Width = Picking.View.ViewRect.Height = 64;
			Picking.View.ProjectionMatrix = FMatrix(1.0);
			Picking.View.ProjectionMatrix[3][2] = 0.5;
			Picking.View.ViewProjectionMatrix = Picking.View.ProjectionMatrix;
			Picking.Primitives = {{951, {17}}};
			auto Pick = [&]() -> uint32 {
				std::shared_ptr<const FHitProxyMap> Map;
				const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
				do
				{
					EnqueueRenderCommand("PickCollectionMesh", [&](FRHICommandListImmediate& Commands) {
						FGeometryQualificationFrame Frame(Commands);
						Map = Renderer.RenderHitProxies(Commands, B.Get(), Picking);
					});
					FlushRenderingCommands();
				} while (!Map && std::chrono::steady_clock::now() < Deadline);
				FHitProxyPixel Pixel;
				if (!Map || !Map->ReadPixel(32, 32, Pixel)) return INDEX_NONE_U32;
				return Pixel.Id.Value;
			};
			EXPECT_EQ(Pick(), 17u);
			B->UpdateMaterialParameterCollection(MaskedSnapshot);
			EXPECT_EQ(Pick(), 0u);

			for (auto* Scene : {A.Get(), B.Get(), Defaults.Get()}) PreparedCollectionScenes.erase(Scene);
			// A pending CPU reader keeps just the published range, never the scene map.
			std::atomic<bool> Released = false;
			std::jthread Reader([Range = std::move(InitialA.Collection), &Released] {
				Released.wait(false);
				ASSERT_TRUE(Range.ResourceOwner);
				EXPECT_EQ(Range.ResourceOwner.GetReference(), Range.Buffer);
				EXPECT_EQ(static_cast<FRHIUniformBuffer*>(Range.Buffer)->GetSize(), Range.Size);
			});
			A.Reset();
			FlushRenderingCommands();
			Released.store(true);
			Released.notify_one();
			Reader.join();
			B.Reset();
			Defaults.Reset();
			EnqueueRenderCommand("ReleaseCollectionMesh", [&](FRHICommandListImmediate&) { Mesh->ReleaseResources(); });
			FlushRenderingCommands();
		}
		auto CountDominant = [](const FByteBuffer& Pixels, size_t Channel) {
			size_t Count = 0;
			for (size_t Offset = 0; Offset < Pixels.size(); Offset += 4)
				Count += std::to_integer<int>(Pixels[Offset + Channel]) > 100
					&& std::to_integer<int>(Pixels[Offset + (Channel + 1) % 3]) < 50
					&& std::to_integer<int>(Pixels[Offset + (Channel + 2) % 3]) < 50;
			return Count;
		};
		FByteBuffer Red, Green, Repeated, Blue;
		RenderCollection(RedWorld.Get(), Red);
		RenderCollection(GreenWorld.Get(), Green);
		EXPECT_GT(CountDominant(Red, 0), 1000u);
		EXPECT_GT(CountDominant(Green, 1), 1000u);
		for (auto* Scene : {RedWorld.Get(), GreenWorld.Get()})
		{
			const auto Stats = RenderCollection(Scene, Repeated);
			EXPECT_EQ(Stats.StaticMeshSuccessfulDraws, 2u);
			EXPECT_EQ(Stats.PersistentCommandHits, 0u);
			EXPECT_EQ(Repeated, Scene == RedWorld.Get() ? Red : Green);
		}
		GreenWorld->UpdateMaterialParameterCollection(BlueSnapshot);
		EXPECT_EQ(RenderCollection(GreenWorld.Get(), Blue).StaticMeshSuccessfulDraws, 2u);
		EXPECT_GT(CountDominant(Blue, 2), 1000u);
		EXPECT_EQ(RenderCollection(GreenWorld.Get(), Repeated).StaticMeshSuccessfulDraws, 2u);
		EXPECT_EQ(Repeated, Blue);
		RenderCollection(RedWorld.Get(), Repeated);
		EXPECT_EQ(Repeated, Red);
		GreenWorld->UpdateMaterialParameterCollection(Incompatible);
		const auto Rejected = RenderCollection(GreenWorld.Get(), Repeated);
		EXPECT_EQ(Rejected.StaticMeshSuccessfulDraws, 0u);
		GreenWorld->RemoveMaterialParameterCollection(Inputs.Layout.CollectionId);
		RenderCollection(GreenWorld.Get(), Repeated);
		EXPECT_EQ(Repeated, Red);
		GreenWorld->UpdateMaterialParameterCollection(GreenSnapshot);
		RenderCollection(GreenWorld.Get(), Repeated);
		EXPECT_EQ(Repeated, Green);

		auto LitView = View;
		LitView.Settings.Mode.RenderMode = ERenderMode::Lit;
		Durin::Tests::SetUnitOrthoCamera(LitView);
		LitView.Settings.DirectionalShadow.MaxCascadeCount = 1;
		for (auto* Scene : {RedWorld.Get(), GreenWorld.Get()})
			ASSERT_EQ(RenderPreparedGeometryView(Renderer, *Scene, LitView,
				FRHITextureCreateDesc::Create2D("CollectionLitPreparation", 192, 108, EPixelFormat::SRGBA8_UNORM)
					.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy)),
				ERenderViewResult::Success);
		EnqueueRenderCommand("CapturePreparedStaticMeshView",
			[&](FRHICommandListImmediate& Commands) {
				std::array<FByteBuffer, 2> GBufferMaterial;
				std::array<FByteBuffer, 2> ShadowDepth;
				for (size_t I = 0; I < 2; ++I)
				{
					const auto Target = GDynamicRHI->RHICreateTexture(Commands,
						FRHITextureCreateDesc::Create2D("CollectionDeferred", 192, 108,
							EPixelFormat::SRGBA8_UNORM).SetFlags(
								ETextureCreateFlags::RenderTargetable
								| ETextureCreateFlags::ShaderResource
								| ETextureCreateFlags::SourceCopy));
					Durin::Tests::FPassCapture Reads;
					Reads.PostRenderBasePass = [&Pixels = GBufferMaterial[I]](FRDGBuilder& Graph, const FGBufferGraphOutput& Output) {
						AddEnqueueCopyPass(Graph, RDG_EVENT_NAME("Test.ReadCollectionMaterial"),
							{Output.Textures->Colors[0], {ERHITextureAspect::Color, 0, 1, 0, 1}},
							[&Pixels](FRHICommandListImmediate& LocalCommands, FRHITexture* Material, FRHITextureSubresourceRange) {
								Durin::Tests::ReadCopySourcePixels(LocalCommands, Material, Pixels);
							});
					};
					CaptureFirstShadowCascade(Reads, ShadowDepth[I]);
					FGeometryQualificationFrame FrameScope(Commands);
					FSceneViewFamily Family(I == 0 ? RedWorld.Get() : GreenWorld.Get(), LitView);
					Reads.AttachTo(Family);
					Family.StatisticsScope = EViewStatisticsScope::PrimaryView;
					const auto Result = Renderer.RenderViewFamily_RenderThread(Commands, Family, Target);
					ASSERT_EQ(Result.Result, ERenderViewResult::Success);
					ASSERT_EQ(Result.PerViewStatistics.size(), 1u);
					EXPECT_GT(Result.PerViewStatistics.front().Shadow.DrawCalls, 0u);
				}
				for (const auto& Pixels : GBufferMaterial)
					ASSERT_EQ(Pixels.size(), 192u * 108u * 4u);
				EXPECT_NE(GBufferMaterial[0], GBufferMaterial[1]);
				EXPECT_GT(CountShadowPixels(ShadowDepth[0]), 100u);
				EXPECT_GT(CountShadowPixels(ShadowDepth[1]), 100u);
			});
		FlushRenderingCommands();

		GreenWorld->UpdateMaterialParameterCollection(MaskedSnapshot);
		FlushRenderingCommands();
		EnqueueRenderCommand("CapturePreparedStaticMeshView",
			[&](FRHICommandListImmediate& Commands) {
				const auto Target = GDynamicRHI->RHICreateTexture(Commands,
					FRHITextureCreateDesc::Create2D("CollectionMaskedOut", 192, 108,
						EPixelFormat::SRGBA8_UNORM).SetFlags(
							ETextureCreateFlags::RenderTargetable
							| ETextureCreateFlags::ShaderResource
							| ETextureCreateFlags::SourceCopy));
				FByteBuffer MaskedShadow;
				Durin::Tests::FPassCapture Reads;
				CaptureFirstShadowCascade(Reads, MaskedShadow);
				FSceneViewFamily Family(GreenWorld.Get(), LitView);
				Reads.AttachTo(Family);
				FGeometryQualificationFrame FrameScope(Commands);
				ASSERT_EQ(Renderer.RenderViewFamily_RenderThread(Commands, Family, Target).Result, ERenderViewResult::Success);
				ASSERT_FALSE(MaskedShadow.empty());
				EXPECT_EQ(CountShadowPixels(MaskedShadow), 0u);
			});
		FlushRenderingCommands();
		// Identical local layouts must not merge different Collection contracts.
		FCollectionRenderMaterial Other{Inputs.ColorId, Inputs.MaskId};
		ASSERT_NO_FATAL_FAILURE(Other.Initialize(FVector4(0, 0, 1, 0)));
		const auto OtherProxy = Other.Material->GetRenderProxy();
		FSceneTestOwner MixedWorld;
		EnqueueRenderCommand("CapturePreparedStaticMeshView", [&](FRHICommandListImmediate&) {
			auto Proxy = std::make_unique<FProceduralProxy>();
			Proxy->Geometry = Geometry;
			Proxy->Materials = {MaterialProxy, OtherProxy};
			for (const auto& Slot : Proxy->Materials) ASSERT_TRUE(Slot->EvaluateUniformExpressions_RenderThread());
			EXPECT_EQ(Proxy->Materials[0]->GetUniformExpressionCache().Representation.GetLayout(), Proxy->Materials[1]->GetUniformExpressionCache().Representation.GetLayout());
			ASSERT_TRUE(Proxy->PublishGeometry());
			FSceneInterfaceTestAccess::AddPrimitiveProxy(*MixedWorld, FPrimitiveComponentId(902), std::move(Proxy), FMatrix(1.0));
		});
		FByteBuffer MixedPixels;
		RenderCollection(MixedWorld.Get(), MixedPixels);
		EXPECT_GT(CountDominant(MixedPixels, 0), 100u);
		EXPECT_GT(CountDominant(MixedPixels, 2), 100u);
		MixedWorld->UpdateMaterialParameterCollection(Incompatible);
		const auto Partial = RenderCollection(MixedWorld.Get(), Repeated);
		EXPECT_EQ(Partial.StaticMeshSuccessfulDraws, 1u);
		EXPECT_EQ(Partial.StaticMeshResourceAttemptedDraws, 2u);
		EXPECT_EQ(Partial.StaticMeshResourceSuccessfulDraws, 1u);
		EXPECT_EQ(Partial.StaticMeshResourceRejectedDraws, 1u);
		EXPECT_EQ(CountDominant(Repeated, 0), 0u);
		EXPECT_GT(CountDominant(Repeated, 2), 100u);
		FSceneTestOwner PartialWorld;
		EnqueueRenderCommand("CapturePreparedStaticMeshView", [&](FRHICommandListImmediate&) {
			for (uint32 Index = 0; Index < 2; ++Index)
			{
				auto Proxy = std::make_unique<FProceduralProxy>(); Proxy->Geometry = Geometry;
				Proxy->Materials = Index == 0
					? std::array<FMaterialRenderProxy*, 2>{MaterialProxy, MaterialProxy}
					: std::array<FMaterialRenderProxy*, 2>{OtherProxy, OtherProxy};
				ASSERT_TRUE(Proxy->PublishGeometry());
				FSceneInterfaceTestAccess::AddPrimitiveProxy(*PartialWorld, FPrimitiveComponentId(920 + Index), std::move(Proxy), FMatrix(1.0));
			}
		});
		EXPECT_EQ(RenderCollection(PartialWorld.Get(), Repeated).StaticMeshSuccessfulDraws, 4u);
		PartialWorld->UpdateMaterialParameterCollection(Incompatible);
		const auto OtherComponent = RenderCollection(PartialWorld.Get(), Repeated);
		EXPECT_EQ(OtherComponent.StaticMeshSuccessfulDraws, 2u);
		EXPECT_EQ(OtherComponent.StaticMeshResourceAttemptedDraws, 4u);
		EXPECT_EQ(OtherComponent.StaticMeshResourceSuccessfulDraws, 2u);
		EXPECT_EQ(OtherComponent.StaticMeshResourceRejectedDraws, 2u);
		MixedWorld->RemoveMaterialParameterCollection(Inputs.Layout.CollectionId);
		EXPECT_EQ(RenderCollection(MixedWorld.Get(), Repeated).StaticMeshSuccessfulDraws, 2u);
		EXPECT_EQ(Repeated, MixedPixels);
		MixedWorld->UpdateMaterialParameterCollection(Other.MakeSnapshot({0, 1, 0, 0}));
		EXPECT_EQ(RenderCollection(MixedWorld.Get(), Repeated).StaticMeshSuccessfulDraws, 2u);
		EXPECT_GT(CountDominant(Repeated, 0), 100u);
		EXPECT_GT(CountDominant(Repeated, 1), 100u);
		EXPECT_EQ(CountDominant(Repeated, 2), 0u);
		// An authored default edit affects existing bindings after the world override is removed.
		ASSERT_TRUE(Other.Collection->SetDefaultValue(Other.ColorId, FVector4(1,0,0,0)));
		FlushRenderingCommands();
		EXPECT_EQ(RenderCollection(MixedWorld.Get(), Repeated).StaticMeshSuccessfulDraws, 2u);
		EXPECT_GT(CountDominant(Repeated, 1), 100u);
		MixedWorld->RemoveMaterialParameterCollection(Other.Layout.CollectionId);
		EXPECT_EQ(RenderCollection(MixedWorld.Get(), Repeated).StaticMeshSuccessfulDraws, 2u);
		EXPECT_GT(CountDominant(Repeated, 0), 100u);
		EXPECT_EQ(CountDominant(Repeated, 1), 0u);
		EXPECT_EQ(CountDominant(Repeated, 2), 0u);
		MixedWorld.Reset();
		RedWorld.Reset();
		GreenWorld.Reset();
	}

}

TEST_F(FMaterialRenderingVulkanTests, TextureCompletionBatchRefreshesEffectiveUsers)
{
	using namespace Durin;
	ASSERT_TRUE(FMountPaths::InitDefaultMountPoints());
	ASSERT_TRUE(RefreshAssetRegistry());
	if (!FAssetCompilingManager::Get().IsAcceptingRequests()) InitializeAssetCompilingManager();
	FModuleManager::Get().LoadModuleChecked("TextureCompressor");
	{
		TStrongObjectPtr<DMaterial> Root(NewObject<DMaterial>());
		Root->SetEditCompileMode(EMaterialEditCompileMode::Manual);
		TStrongObjectPtr<DTexture2D> A(NewObject<DTexture2D>()), B(NewObject<DTexture2D>()), Other(NewObject<DTexture2D>());
		auto* First = NewObject<DMaterialExpressionTextureSampleParameter2D>(Root.Get());
		auto* Second = NewObject<DMaterialExpressionTextureSampleParameter2D>(Root.Get());
		First->Id = FGuid::NewGuid();
		Second->Id = FGuid::NewGuid();
		First->Metadata = {.Id = FGuid::NewGuid(), .Name = "First"};
		Second->Metadata = {.Id = FGuid::NewGuid(), .Name = "Second"};
		First->DefaultValue = FMaterialParameterValue::MakeTexture(A.Get()).GetTexture();
		Second->DefaultValue = FMaterialParameterValue::MakeTexture(B.Get()).GetTexture();
		auto* Product = NewObject<DMaterialExpressionMultiply>(Root.Get());
		Product->Id = FGuid::NewGuid();
		Product->A = {First, 1};
		Product->B = {Second, 1};
		FMaterialRootInputs Outputs;
		Outputs.Get(EMaterialProperty::MP_BaseColor) = {Product};
		ASSERT_TRUE(Root->SetMaterialExpressions(std::array<DMaterialExpression*, 3>{First, Second, Product}, Outputs));
		ASSERT_TRUE(RequestMaterialRecompile(*Root));
		FAssetCompilingManager::Get().FinishCompilationForObject(*Root);
		ASSERT_TRUE(Root->GetGameThreadShaderMap());
		TStrongObjectPtr<DMaterialInstanceDynamic> Inherited(DMaterialInstanceDynamic::Create(Root.Get()));
		TStrongObjectPtr<DMaterialInstanceDynamic> Overridden(DMaterialInstanceDynamic::Create(Root.Get()));
		ASSERT_TRUE(Overridden->SetTextureParameterValue("First", Other.Get()));
		ASSERT_TRUE(Overridden->SetTextureParameterValue("Second", Other.Get()));
		const std::array Proxies{Root->GetRenderProxy(), Inherited->GetRenderProxy(), Overridden->GetRenderProxy()};
		for (auto* Asset : {A.Get(), B.Get()})
		{
			auto ImageData = Image::FImage::TryCreate({.Width = 4, .Height = 4,
				.Format = Image::ERawImageFormat::RGBA8, .GammaSpace = Image::EImageGammaSpace::SRGB},
				FByteBuffer(64, std::byte{0x42}));
			ASSERT_TRUE(ImageData);
			FTextureSource Source;
			ASSERT_TRUE(Source.Init2D(ImageData->GetView(), 4));
			Asset->Filter = ETextureFilter::Nearest;
			Asset->SetSource(std::move(Source));
			Asset->BeginCachePlatformData();
			ASSERT_TRUE(Asset->GetResource() && Asset->GetResource()->IsProxy());
		}
		FMaterialRenderRepresentation OverrideBindings;
		EnqueueRenderCommand("BeforeTextureBatch", [&](FRHICommandListImmediate&) {
			ASSERT_TRUE(Proxies[2]->EvaluateUniformExpressions_RenderThread());
			OverrideBindings = Proxies[2]->GetUniformExpressionCache().Representation;
			ASSERT_EQ(OverrideBindings.GetResources().size(), 2u);
		});
		FlushRenderingCommands();
		const std::array<DObject*, 2> Batch{A.Get(), B.Get()};
		FAssetCompilingManager::Get().FinishCompilationForObjects(Batch);
		ASSERT_TRUE(A->HasPlatformData() && B->HasPlatformData());
		FlushRenderingCommands();
		TStrongObjectPtr<DMaterialInstanceDynamic> Late(DMaterialInstanceDynamic::Create(Root.Get()));
		const auto LateProxy = Late->GetRenderProxy();
		EnqueueRenderCommand("AfterTextureBatch", [&](FRHICommandListImmediate&) {
			ASSERT_TRUE(Proxies[2]->EvaluateUniformExpressions_RenderThread());
			EXPECT_TRUE(std::ranges::equal(Proxies[2]->GetUniformExpressionCache().Representation.GetResources(),
				OverrideBindings.GetResources()));
			for (auto* Proxy : {Proxies[0], Proxies[1], LateProxy})
			{
				ASSERT_TRUE(Proxy->EvaluateUniformExpressions_RenderThread());
				const auto Textures = Proxy->GetUniformExpressionCache().Representation.GetResources();
				ASSERT_EQ(Textures.size(), 2u);
				for (const auto& Binding : Textures)
					EXPECT_EQ(Binding.Sampler, FTextureResource::GetOrCreateSamplerState(FRHISamplerDesc::PointRepeat()));
			}
		});
		FlushRenderingCommands();

		// A failed or canceled rebuild leaves the installed allocation available until retry.
		const auto Installed = A->GetResource()->GetTextureRHI_GameThread();
		ASSERT_TRUE(Installed);
		for (const auto Expected : {ETextureCompilationStatus::Failed, ETextureCompilationStatus::Canceled,
			ETextureCompilationStatus::Succeeded})
		{
			auto Request = A->CreateBuildRequest({});
			ASSERT_TRUE(Request);
			if (Expected == ETextureCompilationStatus::Failed)
				Request->Settings.Usage = static_cast<ETextureUsage>(255);
			std::optional<ETextureCompilationStatus> Status;
			ASSERT_TRUE(A->BeginCachePlatformData({.Build = std::move(*Request), .ResultApplication = {.bMarkPackageDirty = false}},
				[&](FTextureOperationResult Result) {
					Status = Result.Status;
					if (Result.Succeeded())
					{
						EXPECT_TRUE(A->GetResource());
						A->ReleaseResource();
					}
				}));
			if (Expected == ETextureCompilationStatus::Canceled)
				FAssetCompilingManager::Get().MarkCompilationAsCanceled(*A);
			FAssetCompilingManager::Get().FinishCompilationForObject(*A);
			FlushRenderingCommands();
			ASSERT_EQ(Status, Expected);
			if (Expected != ETextureCompilationStatus::Succeeded)
			{
				ASSERT_TRUE(A->GetResource());
				EXPECT_EQ(A->GetResource()->GetTextureRHI_GameThread(), Installed);
			}
		}
		// A release inside the callback must survive the batch notification.
		EXPECT_FALSE(A->GetResource());
		A->UpdateResource();
		FlushRenderingCommands();
		ASSERT_TRUE(A->GetResource());
		EXPECT_NE(A->GetResource()->GetTextureRHI_GameThread(), Installed);

		const auto Surviving = B->GetTextureReferenceRHI();
		ASSERT_TRUE(Surviving);
		const std::array External{FMaterialDynamicParameterUpdate::SetTextureReferenceByInfo({.Name = "Second"}, Surviving)};
		ASSERT_TRUE(Overridden->ApplyDynamicParameterUpdates(External));
		ASSERT_TRUE(Late->SetTextureParameterValue("Second", A.Get()));
		auto Resource = std::const_pointer_cast<FMaterial>(Root->GetMaterialResource()->shared_from_this());
		const auto Config = Resource->Configuration;
		const auto Configured = Root->GetRenderProxy(Config.FeatureLevel, Config.Quality);
		const auto Map = Resource->GetGameThreadShaderMap();
		auto* Retired = A.Get();
		auto Gate = std::make_shared<std::atomic<bool>>(false);
		EnqueueRenderCommand("BlockTextureRetirement", [Gate](FRHICommandListImmediate&) {
			Gate->wait(false);
		});
		EXPECT_TRUE(Inherited->SetTextureParameterValue("First", B.Get()));
		EnqueueRenderCommand("DrainWithoutShaderMap", [Resource, LateProxy, Configured](FRHICommandListImmediate& Commands) {
			EXPECT_FALSE(Configured->IsInitialized());
			LateProxy->ReleaseResource();
			Resource->SetRenderingThreadShaderMap(nullptr, {}, false);
			EXPECT_FALSE(LateProxy->EvaluateUniformExpressions_RenderThread());
			FMaterialRenderProxy::UpdateDeferredCachedUniformExpressions(Commands, [](const auto&, FUniformExpressionCache&) {});
			EXPECT_FALSE(LateProxy->IsInitialized());
		});
		A.Reset();
		MarkAsGarbage(Retired);
		CollectGarbage(EObjectFlags::Standalone, false);
		Durin::FinalizeIncrementalReachabilityAnalysis();
		Durin::UnhashUnreachableObjects(false);
		EXPECT_TRUE(IsIncrementalPurgePending());
		EXPECT_FALSE(Retired->IsReadyForFinishDestroy());
		Gate->store(true);
		Gate->notify_all();
		EnqueueRenderCommand("CheckTextureRebinding", [=](FRHICommandListImmediate&) {
			Resource->SetRenderingThreadShaderMap(Map, Map->GetCompilationOutput().StaticProperties, false);
			auto Check = [&](const FMaterialRenderProxy* Proxy, int ExpectedSurvivors) {
				ASSERT_TRUE(Proxy->EvaluateUniformExpressions_RenderThread());
				const auto Bindings = Proxy->GetUniformExpressionCache().Representation.GetResources();
				ASSERT_EQ(Bindings.size(), 2u);
				EXPECT_EQ(std::ranges::count_if(Bindings, [&](const auto& Binding) {
					return Binding.Reference == Surviving;
				}), ExpectedSurvivors);
				EXPECT_EQ(std::ranges::count_if(Bindings, [](const auto& Binding) {
					return !Binding.Reference && !Binding.Sampler;
				}), 2 - ExpectedSurvivors);
			};
			Check(Proxies[0], 1);
			Check(Configured, 1);
			Check(Proxies[1], 2);
			Check(Proxies[2], 1);
			Check(LateProxy, 0);
		});
		FlushRenderingCommands();
		IncrementalPurgeGarbage(false);
		EXPECT_FALSE(IsIncrementalPurgePending());
	}
	CollectGarbage(EObjectFlags::Standalone);
	FlushRenderingCommands();
}

TEST_F(FMaterialRenderingVulkanTests, OrderedSamplerChangesPreserveCompatibleDraws)
{
	using namespace Durin;
	using namespace Durin::Tests;
	using namespace RendererPrivate;
	ASSERT_TRUE(FMountPaths::InitDefaultMountPoints());
	ASSERT_TRUE(RefreshAssetRegistry());
	if (!FAssetCompilingManager::Get().IsAcceptingRequests()) InitializeAssetCompilingManager();
	FModuleManager::Get().LoadModuleChecked("TextureCompressor");
	auto& Renderer = Rendering->GetRenderer();
	Durin::Testing::FEngineTestEnvironment Defaults;
	ASSERT_TRUE(Defaults.InitDefaultMaterials());
	// U=.49 selects the last red texel with point filtering and blends in blue
	// with linear filtering. All six faces use the same mip-zero footprint.
	FByteBuffer Pixels(8 * 8 * 4);
	for (uint32 I = 0; I < 64; ++I)
	{
		Pixels[I * 4 + (I % 8 < 4 ? 0 : 2)] = std::byte{255};
		Pixels[I * 4 + 3] = std::byte{255};
	}
	auto ImageData = Image::FImage::TryCreate({.Width = 8, .Height = 8,
		.Format = Image::ERawImageFormat::RGBA8}, std::move(Pixels));
	ASSERT_TRUE(ImageData);
	for (bool Cube : {false, true})
	{
		SCOPED_TRACE(Cube ? "Cube" : "2D");
		TStrongObjectPtr<DTexture> Asset(Cube ? static_cast<DTexture*>(NewObject<DTextureCube>()) : NewObject<DTexture2D>());
		auto SetFilter = [&](ETextureFilter Filter) {
			if (Cube) Cast<DTextureCube>(Asset.Get())->Filter = Filter;
			else Cast<DTexture2D>(Asset.Get())->Filter = Filter;
		};
		SetFilter(ETextureFilter::Nearest);
		TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
		Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
		TStrongObjectPtr<DMaterialExpressionTextureParameter> Sample(Cube
			? static_cast<DMaterialExpressionTextureParameter*>(NewObject<DMaterialExpressionTextureSampleParameterCube>())
			: NewObject<DMaterialExpressionTextureSampleParameter2D>());
		Sample->Id = FGuid::NewGuid();
		Sample->Metadata = {.Id = FGuid::NewGuid(), .Name = "Bands"};
		Sample->DefaultValue = FMaterialParameterValue::MakeTexture(Asset.Get()).GetTexture();
		if (Cube) Cast<DMaterialExpressionTextureSampleParameterCube>(Sample.Get())->Direction.SetConstant({1, 0, .02f});
		else Cast<DMaterialExpressionTextureSampleParameter2D>(Sample.Get())->UV.SetConstant({.49f, .5f});
		FMaterialStaticProperties Properties;
		Properties.ShadingModel = EMaterialShadingModel::Unlit;
		Properties.bTwoSided = true;
		ASSERT_TRUE(Material->SetStaticProperties(Properties));
		FMaterialRootInputs Outputs;
		Outputs.Get(EMaterialProperty::MP_EmissiveColor) = {Sample.Get(), 1};
		ASSERT_TRUE(Material->SetMaterialExpressions(std::array<DMaterialExpression*, 1>{Sample.Get()}, Outputs));
		ASSERT_TRUE(RequestMaterialRecompile(*Material));
		FAssetCompilingManager::Get().FinishCompilationForObject(*Material);
		const auto Program = Material->GetGameThreadShaderMap();
		ASSERT_TRUE(Program);

		FTextureSource Source;
		if (Cube)
		{
			const auto Face = ImageData->GetView();
			ASSERT_TRUE(Source.InitCube(std::array{Face, Face, Face, Face, Face, Face}, 4));
		}
		else ASSERT_TRUE(Source.Init2D(ImageData->GetView(), 4));
		Asset->SetSource(std::move(Source));
		Asset->BeginCachePlatformData();
		ASSERT_TRUE(Asset->GetResource() && Asset->GetResource()->IsProxy());
		const auto Reference = Asset->GetTextureReferenceRHI();
		ASSERT_TRUE(Reference);
		auto Mesh = MakeRenderData();
		FReleaseMesh ReleaseMesh{*Mesh};
		Mesh->LODResources[0].Sections.resize(1);
		Mesh->RecalculateBounds();
		EnqueueRenderCommand("InitSamplerMesh", [&](FRHICommandListImmediate& Commands) {
			ASSERT_TRUE(Mesh->InitResources(Commands));
		});
		FSceneTestOwner Scene;
		const auto Proxy = Material->GetRenderProxy();
		FSceneInterfaceTestAccess::AddPrimitiveProxy(*Scene, FPrimitiveComponentId(8010),
			std::make_unique<FStaticMeshSceneProxy>(Mesh.get(), std::vector<Durin::FMaterialRenderProxy*>{Proxy}), FMatrix(1.0));
		FSceneViewInitOptions View;
		View.UnconstrainedViewRect.Width = View.UnconstrainedViewRect.Height = 96;
		View.Settings.Mode.RenderMode = ERenderMode::Unlit;
		View.Settings.Mode.VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled;
		const auto Desc = FRHITextureCreateDesc::Create2D("SamplerOrder", 96, 96, EPixelFormat::SRGBA8_UNORM)
			.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy);
		TRefCountPtr<FRHIUniformBuffer> Initial;
		FCachedMeshDrawCommandInfo Slot;
		uint64 Revision = 0;
		FTextureRHIRef Prior;
		using FChannels = std::array<bool, 3>;
		FChannels PriorChannels{};
		constexpr FChannels Checker{true, true, true}, Red{true, false, false}, Blend{true, false, true};
		std::shared_ptr<const FStaticMeshBatchInputs> Prepared;
		FRHIUniformBufferRange Range;
		auto Check = [](FRHICommandListImmediate& Commands, FRHITexture* Output, FChannels Lit) {
			FByteBuffer Data;
			ReadGeometryTexture(Commands, Output, Data);
			ASSERT_EQ(Data.size(), 96u * 96u * 4u);
			for (uint32 C = 0; C < 3; ++C)
			{
				const auto Value = std::to_integer<int>(Data[4 * (48 * 96 + 48) + C]);
				if (Lit[C]) { EXPECT_GT(Value, 100) << C; }
				else { EXPECT_LT(Value, 20) << C; }
			}
		};
		const auto Draw = [&](FRHISamplerDesc Expected, FChannels Channels, bool LayoutChanged = false) {
			// Keep the previous output unread until the next draw has been recorded.
			const auto* Resource = Asset->GetResource();
			ASSERT_TRUE(Resource);
			const auto Inspect = [&](FRHICommandListImmediate& Commands, FRHITexture* Target) {
				ASSERT_EQ(Scene->GetPrimitiveSceneInfos().size(), 1u);
				const auto* Owner = Scene->GetPrimitiveSceneInfos().front();
				const auto Selected = Scene->SelectStaticCommand(*Owner, *Owner->GetStaticMeshes(), 0, EMeshPipelinePass::Forward);
				const auto* Command = Selected.Command;
				ASSERT_TRUE(Command);
				const auto& Cache = Proxy->GetUniformExpressionCache();
				ASSERT_TRUE(Cache.UniformBuffer);
				auto* Uniform = Cache.UniformBuffer->GetRHI();
				ASSERT_TRUE(Uniform);
				EXPECT_TRUE(std::ranges::any_of(Command->FragmentBindings.Parameters, [&](const auto& Parameter) {
					return Parameter.Resource == Uniform && Parameter.ResourceIndex != INDEX_NONE_U32;
				}));
				const auto& Table = Uniform->GetResourceTable();
				ASSERT_EQ(Table.size(), 2u);
				EXPECT_EQ(Table[0].GetReference(), Reference.GetReference());
				EXPECT_EQ(Table[1].GetReference(), FTextureResource::GetOrCreateSamplerState(Expected));
				EXPECT_EQ(Reference->GetReferencedTexture_RenderThread(), Resource->GetTextureRHI_RenderThread().GetReference());
				if (!Initial)
				{
					Initial = Uniform;
					Slot = Selected.Source;
					Revision = Owner->GetStaticMeshCommandRevision();
				}
				if (LayoutChanged)
				{
					EXPECT_NE(Initial.GetReference(), Uniform);
					EXPECT_GT(Owner->GetStaticMeshCommandRevision(), Revision);
					Prepared = Owner->GetStaticMeshes()->Meshes.front().MaterialInputs;
					Range = Cache.GetRetainedUniformRange();
				}
				else
				{
					EXPECT_EQ(Initial.GetReference(), Uniform);
					EXPECT_EQ(Selected.Source, Slot);
					EXPECT_EQ(Owner->GetStaticMeshCommandRevision(), Revision);
				}
				if (Prior) Check(Commands, Prior.GetReference(), PriorChannels);
				Prior = Target;
				PriorChannels = Channels;
			};
			ASSERT_EQ(RenderPreparedGeometryView(Renderer, *Scene, View, Desc, {}, Inspect), ERenderViewResult::Success);
		};
		const auto Linear = Cube ? FRHISamplerDesc::LinearClamp() : FRHISamplerDesc::LinearRepeat();
		const auto Point = Cube ? FRHISamplerDesc::PointClamp() : FRHISamplerDesc::PointRepeat();
		ASSERT_NO_FATAL_FAILURE(Draw(Linear, Checker));
		ASSERT_TRUE(Asset->FinishCachePlatformData());
		ASSERT_FALSE(Asset->GetResource()->IsProxy());
		ASSERT_NO_FATAL_FAILURE(Draw(Point, Red));
		SetFilter(ETextureFilter::Trilinear);
		Asset->UpdateResource();
		ASSERT_NO_FATAL_FAILURE(Draw(Linear, Blend));
		ASSERT_TRUE(Material->SetParameterValueByInfo({.Name = "Bands"},
			FMaterialParameterValue::MakeTexture(Asset.Get(), ESamplerSourceMode::SharedClamp)));
		SetFilter(ETextureFilter::Nearest);
		Asset->UpdateResource();
		ASSERT_NO_FATAL_FAILURE(Draw(FRHISamplerDesc::LinearClamp(), Blend));
		Asset->ReleaseResource();
		FlushRenderingCommands();
		ASSERT_FALSE(Asset->GetResource());
		EnqueueRenderCommand("CheckReleasedSampler", [Reference](FRHICommandListImmediate&) {
			EXPECT_TRUE(Reference->IsDefaultTexture());
		});
		Asset->UpdateResource();
		ASSERT_TRUE(Material->SetParameterValueByInfo({.Name = "Bands"}, FMaterialParameterValue::MakeTexture(Asset.Get())));
		ASSERT_NO_FATAL_FAILURE(Draw(Point, Red));
		EXPECT_EQ(Material->GetGameThreadShaderMap(), Program);

		// The published layout must survive CPU invalidation until the new program arrives.
		Proxy->InvalidateUniformExpressionCache_GameThread();
		auto* Gain = NewObject<DMaterialExpressionScalarParameter>(Material.Get());
		Gain->Id = FGuid::NewGuid();
		Gain->Metadata = {.Id = FGuid::NewGuid(), .Name = "Gain"};
		Gain->DefaultValue = 1.f;
		auto* Product = NewObject<DMaterialExpressionMultiply>(Material.Get());
		Product->Id = FGuid::NewGuid();
		Product->A = {Sample.Get(), 1};
		Product->B = {Gain};
		Outputs.Get(EMaterialProperty::MP_EmissiveColor) = {Product};
		ASSERT_TRUE(Material->SetMaterialExpressions(std::array<DMaterialExpression*, 3>{Sample.Get(), Gain, Product}, Outputs));
		ASSERT_TRUE(RequestMaterialRecompile(*Material));
		FAssetCompilingManager::Get().FinishCompilationForObject(*Material);
		ASSERT_TRUE(Material->GetGameThreadShaderMap());
		ASSERT_NE(Material->GetGameThreadShaderMap()->GetUniformExpressionSet().Layout.Identity,
			Program->GetUniformExpressionSet().Layout.Identity);
		ASSERT_NO_FATAL_FAILURE(Draw(Point, Red, true));

		// This fixture bypasses component ownership. End the scene borrow before GC.
		FSceneInterfaceTestAccess::RemovePrimitiveProxy(*Scene, FPrimitiveComponentId(8010));
		auto* Retiring = Material.Get();
		Material.Reset();
		MarkAsGarbage(Retiring);
		CollectGarbage(EObjectFlags::Standalone);
		EnqueueRenderCommand("CheckRetiredSamplerDraw", [&, Scene = Scene.Get()](FRHICommandListImmediate& Commands) {
			Scene->UpdateAllPrimitiveSceneInfos();
			EXPECT_TRUE(Scene->GetPrimitiveSceneInfos().empty());
			ASSERT_TRUE(Prepared && Prepared->Material);
			EXPECT_TRUE(Prepared->Material->IsRenderingThreadShaderMapComplete());
			ASSERT_TRUE(Range.ResourceOwner);
			const auto& Table = static_cast<FRHIUniformBuffer*>(Range.Buffer)->GetResourceTable();
			ASSERT_EQ(Table.size(), 2u);
			EXPECT_EQ(Table[0].GetReference(), Reference.GetReference());
			EXPECT_EQ(Table[1].GetReference(), FTextureResource::GetOrCreateSamplerState(Point));
			Prepared.reset();
			Range = {};
			Check(Commands, Prior.GetReference(), Red);
		});
		Scene.Reset();
		FlushRenderingCommands();
	}
	Defaults.Reset();
	CollectGarbage(EObjectFlags::Standalone);
	FlushRenderingCommands();
}

TEST_F(FMaterialRenderingVulkanTests, CubeMaterialFacesMipsInstanceReplacementAndFallbacks)
{
	using namespace Durin;
	using namespace Durin::Tests;
	ASSERT_TRUE(FMountPaths::InitDefaultMountPoints());
	ASSERT_TRUE(Durin::RefreshAssetRegistry());
	if (!FAssetCompilingManager::Get().IsAcceptingRequests()) InitializeAssetCompilingManager();
	auto& Renderer = Rendering->GetRenderer();
	{
		constexpr std::array<std::array<uint8,3>, 6> FaceColors{{{255,0,0},{0,255,0},{0,0,255},{255,255,0},{255,0,255},{0,255,255}}};
		const std::array<FVector4,6> Directions{FVector4(1,0,0,0), FVector4(-1,0,0,0), FVector4(0,1,0,0), FVector4(0,-1,0,0), FVector4(0,0,1,0), FVector4(0,0,-1,0)};
		std::array<TStrongObjectPtr<DTextureCube>, 3> Cubes;
		for (uint32 Variant = 0; Variant < Cubes.size(); ++Variant)
		{
			Cubes[Variant] = TStrongObjectPtr<DTextureCube>(NewObject<DTextureCube>());
			auto Platform = std::make_unique<FTextureCubePlatformData>();
			Platform->PixelFormat = EPixelFormat::RGBA8_UNORM;
			for (uint32 Face = 0; Face < 6; ++Face)
			{
				auto& Data = Platform->Faces[Face]; Data.PixelFormat = Platform->PixelFormat;
				for (uint32 Mip = 0; Mip < 2; ++Mip)
				{
					const uint32 Size = 2u >> Mip;
					FByteBuffer Pixels(Size * Size * 4);
					for (uint32 Pixel = 0; Pixel < Size * Size; ++Pixel)
					{
						for (uint32 C = 0; C < 3; ++C)
							Pixels[Pixel*4+C] = std::byte(Variant == 2 ? FaceColors[Pixel][C]
								: (Variant ^ Mip) ? 255-FaceColors[Face][C] : FaceColors[Face][C]);
						Pixels[Pixel*4+3] = std::byte{255};
					}
					Data.Mips.push_back({FSharedByteBuffer::Take(std::move(Pixels)), Size, Size, Size*4});
				}
			}
			ASSERT_TRUE(Platform->IsValid());
			Cubes[Variant]->Filter = ETextureFilter::Nearest;
			Cubes[Variant]->SetPlatformData(std::move(Platform));
			Cubes[Variant]->UpdateResource();
		}
		FlushRenderingCommands();
		TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
		Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
		TStrongObjectPtr<DMaterialExpressionTextureSampleParameterCube> Sample(NewObject<DMaterialExpressionTextureSampleParameterCube>());
		Sample->Id = FGuid::NewGuid(); Sample->Metadata = {.Id = FGuid::NewGuid(), .Name = "Cube"};
		Sample->DefaultValue = FMaterialParameterValue::MakeTextureCube(Cubes[0].Get()).GetTexture();
		Sample->ReadMode = EMaterialTextureReadMode::Level;
		TStrongObjectPtr<DMaterialExpressionVector4Parameter> Direction(NewObject<DMaterialExpressionVector4Parameter>());
		Direction->Id = FGuid::NewGuid(); Direction->Metadata = {.Id = FGuid::NewGuid(), .Name = "Direction"}; Direction->DefaultValue = Directions[0];
		TStrongObjectPtr<DMaterialExpressionComponentMask> XYZ(NewObject<DMaterialExpressionComponentMask>());
		XYZ->Id = FGuid::NewGuid(); XYZ->Input = {Direction.Get()}; XYZ->SetChannels({true, true, true, false}); Sample->Direction = {XYZ.Get()};
		TStrongObjectPtr<DMaterialExpressionScalarParameter> Mip(NewObject<DMaterialExpressionScalarParameter>());
		Mip->Id = FGuid::NewGuid(); Mip->Metadata = {.Id = FGuid::NewGuid(), .Name = "Mip"}; Sample->MipValue = {Mip.Get()};
		FMaterialRootInputs Outputs; Outputs.Get(EMaterialProperty::MP_EmissiveColor) = {Sample.Get(),1};
		FMaterialStaticProperties Properties; Properties.ShadingModel = EMaterialShadingModel::Unlit; Properties.bTwoSided = true;
		ASSERT_TRUE(Material->SetStaticProperties(Properties));
		ASSERT_TRUE(Material->SetMaterialExpressions(std::array<DMaterialExpression*,4>{Sample.Get(),Direction.Get(),XYZ.Get(),Mip.Get()}, Outputs));
		ASSERT_TRUE(RequestMaterialRecompile(*Material));
		Durin::FAssetCompilingManager::Get().FinishCompilationForObject(*Material);
		ASSERT_TRUE(Material->GetGameThreadShaderMap());
		const auto Program = Material->GetGameThreadShaderMap();
		TStrongObjectPtr<DMaterialInstance> Instance(DMaterialInstanceDynamic::Create(Material.Get()));
		ASSERT_TRUE(Instance);
		FSceneTestOwner Scene;
		FProceduralGeometry Geometry;
		EnqueueRenderCommand("CapturePreparedStaticMeshView", [&](FRHICommandListImmediate& Commands) { Geometry = FProceduralGeometry::Create(Commands,1,false); });
		FlushRenderingCommands();
		FSceneViewInitOptions View; View.UnconstrainedViewRect.Width = 96; View.UnconstrainedViewRect.Height = 96;
		View.Settings.Mode.RenderMode = ERenderMode::Unlit;
		View.Settings.Mode.VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled;
		using namespace RendererPrivate;
		auto Mesh = MakeRenderData();
		FReleaseMesh ReleaseMesh{*Mesh};
		Mesh->LODResources[0].Sections.resize(1);
		Mesh->RecalculateBounds();
		EnqueueRenderCommand("InitCubeMaterialMesh", [&](FRHICommandListImmediate& Commands) {
			ASSERT_TRUE(Mesh->InitResources(Commands));
		});
		FSceneTestOwner Persistent;
		const auto InstanceProxy = Instance->GetRenderProxy();
		FSceneInterfaceTestAccess::AddPrimitiveProxy(*Persistent, FPrimitiveComponentId(8002),
			std::make_unique<FStaticMeshSceneProxy>(Mesh.get(), std::vector<Durin::FMaterialRenderProxy*>{InstanceProxy}), FMatrix(1.0));
		TRefCountPtr<FRHIUniformBuffer> Held;
		FCachedMeshDrawCommandInfo Slot;
		uint64 Revision = 0;
		const auto Capture = [&](const std::array<uint8,3>& Expected, DMaterialInterface* PreviewInstance = nullptr,
			bool bExpectCached = true) {
			FlushRenderingCommands();
			const auto ProxyRef = PreviewInstance
				? PreviewInstance->GetRenderProxy(Scene->GetFeatureLevel(), EMaterialQualityLevel::High)
				: Instance->GetRenderProxy();
			EnqueueRenderCommand("CapturePreparedStaticMeshView", [&](FRHICommandListImmediate&) {
				auto Proxy = std::make_unique<FProceduralProxy>(); Proxy->Geometry = Geometry;
				Proxy->Materials = {ProxyRef,ProxyRef};
				ASSERT_TRUE(Proxy->Materials[0]->EvaluateUniformExpressions_RenderThread());
				if (PreviewInstance) EXPECT_EQ(Proxy->Materials[0]->GetMaterialNoFallback(Proxy->Materials[0]->GetFeatureLevel())->GetRenderingThreadShaderMap(), Program);
				ASSERT_TRUE(Proxy->PublishGeometry());
				ASSERT_TRUE(FSceneInterfaceTestAccess::ReplacePrimitiveProxy(*Scene, FPrimitiveComponentId(8001), std::move(Proxy), FMatrix(1.0)));
			});
			FlushRenderingCommands();
			FByteBuffer Pixels;
			FSceneViewStatistics Statistics;
			const auto TargetDesc = FRHITextureCreateDesc::Create2D("CubeMaterialPixel", 96, 96, EPixelFormat::SRGBA8_UNORM)
				.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy);
			const auto CheckPixel = [&](uint32 X) {
				ASSERT_EQ(Pixels.size(), 96u * 96u * 4u);
				const uint32 Pixel = (48 * 96 + X) * 4;
				for (uint32 C = 0; C < 3; ++C)
				{
					if (Expected[C]) { EXPECT_GT(std::to_integer<int>(Pixels[Pixel+C]), 100) << C; }
					else { EXPECT_LT(std::to_integer<int>(Pixels[Pixel+C]), 20) << C; }
				}
			};
			const auto Read = [&](FRHICommandListImmediate& Commands, FRHITexture* Target) {
				ReadGeometryTexture(Commands, Target, Pixels);
			};
			ASSERT_EQ(RenderPreparedGeometryView(Renderer, *Scene, View, TargetDesc, {}, Read, {.Statistics = &Statistics}),
				ERenderViewResult::Success);
			EXPECT_EQ(Statistics.StaticMesh.DrawCalls, 2u);
			CheckPixel(26);
			EXPECT_EQ(Material->GetGameThreadShaderMap(), Program);
			if (PreviewInstance) return;

			Pixels.clear();
			static uint64 Hits, Misses, Draws;
			Hits = Misses = Draws = 0;
			const auto Result = RenderPreparedGeometryView(Renderer, *Persistent, View, TargetDesc, [] {
				SetViewRenderTelemetrySink(+[](const FViewRenderTelemetry& Value) {
					Hits = Value.StaticMesh.PersistentCommandHits;
					Misses = Value.StaticMesh.PersistentCommandMisses;
					Draws = Value.StaticMesh.StaticMeshSuccessfulDraws;
				});
			}, Read);
			EnqueueRenderCommand("InspectCubeMaterialCommand", [&](FRHICommandListImmediate&) {
				SetViewRenderTelemetrySink(nullptr);
				ASSERT_EQ(Persistent->GetPrimitiveSceneInfos().size(), 1u);
				const auto* Owner = Persistent->GetPrimitiveSceneInfos().front();
				ASSERT_TRUE(Owner->GetStaticMeshes());
				const auto Selected = Persistent->SelectStaticCommand(*Owner, *Owner->GetStaticMeshes(), 0,
					EMeshPipelinePass::Forward);
				if (!bExpectCached)
				{
					EXPECT_FALSE(Selected.Source);
					EXPECT_FALSE(Selected.Command);
					return;
				}
				const auto* Draw = Selected.Command;
				ASSERT_TRUE(Draw);
				const auto& Data = InstanceProxy->GetUniformExpressionCache();
				ASSERT_TRUE(Data.UniformBuffer);
				auto* Uniform = Data.UniformBuffer->GetRHI();
				ASSERT_TRUE(Uniform);
				if (!Held)
				{
					Held = Uniform;
					Slot = Selected.Source;
					Revision = Owner->GetStaticMeshCommandRevision();
				}
				EXPECT_EQ(Held.GetReference(), Uniform);
				EXPECT_EQ(Slot, Selected.Source);
				EXPECT_EQ(Revision, Owner->GetStaticMeshCommandRevision());
				EXPECT_TRUE(std::ranges::any_of(Draw->FragmentBindings.Parameters, [&](const auto& Parameter) {
					return Parameter.Resource == Uniform && Parameter.ResourceIndex != INDEX_NONE_U32;
				}));
			});
			FlushRenderingCommands();
			ASSERT_EQ(Result, ERenderViewResult::Success);
			if (bExpectCached) { EXPECT_GT(Hits, 0u); }
			else
			{
				EXPECT_EQ(Hits, 0u);
				EXPECT_GT(Misses, 0u);
				EXPECT_EQ(Draws, 0u);
				ASSERT_EQ(Pixels.size(), 96u * 96u * 4u);
				for (uint32 C = 0; C < 3; ++C)
					EXPECT_EQ(Pixels[(48 * 96 + 48) * 4 + C], std::byte{0});
				return;
			}
			CheckPixel(48);
		};
		TStrongObjectPtr<DMaterialInstanceConstant> PreviewInstance(NewObject<DMaterialInstanceConstant>());
		ASSERT_TRUE(PreviewInstance->SetParentEditorOnly(Material.Get()));
		ASSERT_TRUE(PreviewInstance->SetTextureParameterValue("Cube", Cubes[1].Get()));
		const auto Low = PreviewInstance->RequestPreviewProgramCompile(EMaterialQualityLevel::Low, Scene->GetFeatureLevel());
		ASSERT_TRUE(Low);
		ASSERT_EQ(Low->GetCompileStatus().State, EMaterialCompileState::Running);
		Low->CancelCompilation();
		ASSERT_EQ(Low->GetCompileStatus().State, EMaterialCompileState::Canceled);
		ASSERT_EQ(PreviewInstance->GetMaterialResource(), Material->GetMaterialResource());
		ASSERT_NO_FATAL_FAILURE(Capture(FaceColors[5], PreviewInstance.Get()));

		// No game-thread completion pump between admission and the first draw.
		FModuleManager::Get().LoadModuleChecked("TextureCompressor");
		TStrongObjectPtr<DTextureCube> Loading(NewObject<DTextureCube>());
		FTextureCubeFaceImages Faces;
		Faces.SourceChannelCount = 4;
		for (auto& Face : Faces.Faces)
		{
			FByteBuffer Red(4 * 4 * 4);
			for (size_t I = 0; I < Red.size(); I += 4) Red[I] = Red[I + 3] = std::byte{255};
			auto ImageData = Image::FImage::TryCreate({.Width = 4, .Height = 4,
				.Format = Image::ERawImageFormat::RGBA8}, std::move(Red));
			ASSERT_TRUE(ImageData);
			Face = std::move(*ImageData);
		}
		FTextureSource Source;
		ASSERT_TRUE(Source.InitCube(Faces));
		Loading->Filter = ETextureFilter::Bilinear;
		Loading->SetSource(std::move(Source));
		Loading->BeginCachePlatformData();
		ASSERT_FALSE(Loading->IsAsyncCacheComplete());
		ASSERT_TRUE(Loading->GetResource());
		const auto* CubeProxy = static_cast<const FTextureCubeResource*>(Loading->GetResource());
		ASSERT_TRUE(CubeProxy->IsProxy());
		EXPECT_FALSE(CubeProxy->GetProxiedResource()->IsProxy());
		EXPECT_EQ(CubeProxy->GetSizeX(), 2u);
		EXPECT_EQ(CubeProxy->GetSizeY(), 2u);
		ASSERT_TRUE(Instance->SetTextureParameterValue("Cube", Loading.Get()));
		ASSERT_NO_FATAL_FAILURE(Capture({255,255,255})); // Both checker values light all channels.
		const auto LoadingHandle = Loading->GetTextureReferenceRHI();
		EnqueueRenderCommand("CheckPendingCubeBinding", [&](FRHICommandListImmediate&) {
			ASSERT_TRUE(Held);
			EXPECT_EQ(InstanceProxy->GetUniformExpressionCache().Representation.GetResources().front().Sampler,
				CubeProxy->GetSamplerStateRHI());
			ASSERT_GE(Held->GetResourceTable().size(), 2u);
			EXPECT_EQ(Held->GetResourceTable()[1].GetReference(), CubeProxy->GetSamplerStateRHI());
			EXPECT_EQ(CubeProxy->GetSamplerStateRHI(), CubeProxy->GetProxiedResource()->GetSamplerStateRHI());
			EXPECT_EQ(CubeProxy->GetSamplerStateRHI(), FTextureResource::GetOrCreateSamplerState(FRHISamplerDesc::LinearClamp()));
			EXPECT_EQ(Held->GetResourceTable().front().GetReference(), LoadingHandle.GetReference());
			EXPECT_EQ(LoadingHandle->GetReferencedTexture_RenderThread()->GetDimension(), ETextureDimension::TextureCube);
		});
		FlushRenderingCommands();
		ASSERT_TRUE(Loading->FinishCachePlatformData(30.0));
		ASSERT_TRUE(Loading->GetResource());
		EXPECT_FALSE(Loading->GetResource()->IsProxy());
		EXPECT_EQ(Loading->GetTextureReferenceRHI(), LoadingHandle);
		ASSERT_NO_FATAL_FAILURE(Capture(FaceColors[0]));
		EnqueueRenderCommand("CheckCubeSampler", [&, Real = Loading->GetResource()](FRHICommandListImmediate&) {
			auto Desc = FRHISamplerDesc::LinearClamp();
			Desc.MipmapMode = ESamplerMipmapMode::Nearest;
			EXPECT_EQ(Real->GetSamplerStateRHI(), FTextureResource::GetOrCreateSamplerState(Desc));
			ASSERT_TRUE(Held);
			EXPECT_EQ(Held->GetResourceTable()[1].GetReference(), Real->GetSamplerStateRHI());
			EXPECT_EQ(InstanceProxy->GetUniformExpressionCache().Representation.GetResources().front().Sampler,
				Real->GetSamplerStateRHI());
		});
		FlushRenderingCommands();
		ASSERT_TRUE(Instance->ClearParameterValueByInfo({.Name = Sample->Metadata.Name}));

		for (uint32 Face = 0; Face < 6; ++Face)
			for (uint32 Level = 0; Level < 2; ++Level)
			{
				SCOPED_TRACE(std::format("face {} mip {}", Face, Level));
				ASSERT_TRUE(Instance->SetParameterValueByInfo({.Name = Direction->Metadata.Name}, FMaterialParameterValue::MakeVector4(Directions[Face])));
				ASSERT_TRUE(Instance->SetScalarParameterValue("Mip", float(Level)));
				auto Expected = FaceColors[Face]; if (Level) for (auto& C : Expected) C = 255-C;
				Capture(Expected);
			}
		ASSERT_TRUE(Instance->SetTextureParameterValue("Cube",Cubes[1].Get()));
		Capture(FaceColors[5]); // Replacing the resource inverts mip 1 again.
		// Replace the allocation under the same reference without editing the material.
		const auto CubeHandle = Cubes[1]->GetTextureReferenceRHI();
		Cubes[1]->SetPlatformData(std::make_unique<FTextureCubePlatformData>(*Cubes[0]->GetPlatformData()));
		Cubes[1]->UpdateResource();
		ASSERT_NO_FATAL_FAILURE(Capture(FaceColors[0])); // Mip 1 inverts cyan to red.
		EXPECT_EQ(Cubes[1]->GetTextureReferenceRHI(), CubeHandle);
		ASSERT_TRUE(Instance->SetTextureParameterValue("Cube",Cubes[2].Get()));
		ASSERT_TRUE(Instance->SetScalarParameterValue("Mip", 0.f));
		// Independent cube projection inverse: sc/tc identify texel centers at
		// (u,v)=(.25/.75,.25/.75). Uniform face colors cannot detect these flips.
		for (uint32 Face = 0; Face < 6; ++Face)
		for (uint32 Corner = 0; Corner < 4; ++Corner)
		{
			SCOPED_TRACE(std::format("face {} corner {}", Face, Corner));
			const double S = (Corner & 1) ? .5 : -.5;
			const double T = (Corner & 2) ? .5 : -.5;
			const std::array<FVector4,6> CornerDirections{
				FVector4(1,-T,-S,0), FVector4(-1,-T,S,0),
				FVector4(S,1,T,0), FVector4(S,-1,-T,0),
				FVector4(S,-T,1,0), FVector4(-S,-T,-1,0)};
			ASSERT_TRUE(Instance->SetParameterValueByInfo({.Name = Direction->Metadata.Name},
				FMaterialParameterValue::MakeVector4(CornerDirections[Face])));
			Capture(FaceColors[Corner]);
		}
		ASSERT_FALSE(Instance->SetTextureParameterValue("Cube", NewObject<DTexture2D>()));
		ASSERT_TRUE(Instance->SetTextureParameterValue("Cube", nullptr));
		Capture({255,255,255});

		// A cacheable pass with no slot stays absent across views. Only the explicit
		// scene invalidation below may republish it. The dynamic control still draws.
		EnqueueRenderCommand("EvictVisibleStaticCommands", [&](FRHICommandListImmediate&) {
			Persistent->GetPrimitiveSceneInfos().front()->RemoveCachedMeshDrawCommands();
		});
		ASSERT_NO_FATAL_FAILURE(Capture({255,255,255}, nullptr, false));
		ASSERT_NO_FATAL_FAILURE(Capture({255,255,255}, nullptr, false));
		EnqueueRenderCommand("InvalidateVisibleStaticCommands", [&](FRHICommandListImmediate&) {
			EXPECT_TRUE(Persistent->UpdateStaticMeshes().empty());
			Persistent->GetPrimitiveSceneInfos().front()->BeginDeferredUpdateStaticMeshes();
		});
		Held = nullptr;
		ASSERT_NO_FATAL_FAILURE(Capture({255,255,255}));

		FResolvedMaterialParameter Resolved; ASSERT_TRUE(Instance->ResolveParameterValueByInfo({.Name = Sample->Metadata.Name}, Resolved));
		Resolved.Value.GetTexture().TextureFallback = EMaterialTextureFallback::Black;
		ASSERT_TRUE(Instance->SetParameterValueByInfo({.Name = Sample->Metadata.Name},Resolved.Value));
		Capture({0,0,0});
		Resolved.Value.GetTexture().TextureFallback = EMaterialTextureFallback::FlatRGNormal;
		EXPECT_FALSE(Instance->SetParameterValueByInfo({.Name = Sample->Metadata.Name},Resolved.Value));
		Scene.Reset(); FlushRenderingCommands();
		for (auto& Cube : Cubes) Cube->ReleaseResource();
		FlushRenderingCommands();
	}
	CollectGarbage(EObjectFlags::Standalone); FlushRenderingCommands();
}

TEST_F(FMaterialRenderingVulkanTests, ExplicitTextureLODVertexDisplacementMatchesNumericalDepth)
{
	using namespace Durin;
	using namespace Durin::Tests;
	ASSERT_TRUE(FMountPaths::InitDefaultMountPoints());
	ASSERT_TRUE(Durin::RefreshAssetRegistry());
	auto& Renderer = Rendering->GetRenderer();
	{
		// The identity view/projection maps world z directly to device depth.
		// Mip 0 supplies (0,0,1), mip 1 supplies zero, independently of UV/face.
		const auto MakePlatform = [] {
			auto Platform = std::make_unique<FTexturePlatformData>();
			Platform->PixelFormat = EPixelFormat::RGBA8_UNORM;
			for (uint32 Mip = 0; Mip < 2; ++Mip)
			{
				const uint32 Size = 2u >> Mip;
				FByteBuffer Pixels(Size * Size * 4);
				for (uint32 Pixel = 0; Pixel < Size * Size; ++Pixel)
				{
					Pixels[Pixel*4+2] = std::byte(Mip ? 0 : 255);
					Pixels[Pixel*4+3] = std::byte{255};
				}
				Platform->Mips.push_back({FSharedByteBuffer::Take(std::move(Pixels)), Size, Size, Size*4});
			}
			return Platform;
		};
		TStrongObjectPtr<DTexture2D> Texture(NewObject<DTexture2D>());
		Texture->Filter = ETextureFilter::Nearest;
		Texture->SetPlatformData(MakePlatform()); Texture->UpdateResource();
		TStrongObjectPtr<DTextureCube> Cube(NewObject<DTextureCube>());
		auto CubePlatform = std::make_unique<FTextureCubePlatformData>();
		CubePlatform->PixelFormat = EPixelFormat::RGBA8_UNORM;
		for (auto& Face : CubePlatform->Faces) Face = std::move(*MakePlatform());
		ASSERT_TRUE(CubePlatform->IsValid());
		Cube->Filter = ETextureFilter::Nearest;
		Cube->SetPlatformData(std::move(CubePlatform)); Cube->UpdateResource();
		FlushRenderingCommands();
		for (const bool bCube : {false, true})
		{
			SCOPED_TRACE(bCube ? "Cube" : "Texture2D");
			TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
			Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
			TStrongObjectPtr<DMaterialExpressionTextureSampleParameter2D> Sample2D(NewObject<DMaterialExpressionTextureSampleParameter2D>());
			TStrongObjectPtr<DMaterialExpressionTextureSampleParameterCube> SampleCube(NewObject<DMaterialExpressionTextureSampleParameterCube>());
			DMaterialExpressionTextureParameter* Sample = bCube
				? static_cast<DMaterialExpressionTextureParameter*>(SampleCube.Get()) : Sample2D.Get();
			Sample->Id = FGuid::NewGuid(); Sample->Metadata = {.Id = FGuid::NewGuid(), .Name = "Displacement"};
			Sample->DefaultValue = (bCube ? FMaterialParameterValue::MakeTextureCube(Cube.Get())
				: FMaterialParameterValue::MakeTexture(Texture.Get())).GetTexture();
			TStrongObjectPtr<DMaterialExpressionScalarParameter> Mip(NewObject<DMaterialExpressionScalarParameter>());
			Mip->Id = FGuid::NewGuid(); Mip->Metadata = {.Id = FGuid::NewGuid(), .Name = "Mip"};
			Sample2D->ReadMode = SampleCube->ReadMode = EMaterialTextureReadMode::Level;
			if (bCube) SampleCube->MipValue = {Mip.Get()};
			else Sample2D->MipValue = {Mip.Get()};
			TStrongObjectPtr<DMaterialExpressionTime> Time(NewObject<DMaterialExpressionTime>());
			Time->Id = FGuid::NewGuid();
			TStrongObjectPtr<DMaterialExpressionMultiply> Animated(NewObject<DMaterialExpressionMultiply>());
			Animated->Id = FGuid::NewGuid();
			Animated->A = {Sample,1}; Animated->B = {Time.Get()};
			TStrongObjectPtr<DMaterialExpressionMultiply> Offset(NewObject<DMaterialExpressionMultiply>());
			Offset->Id = FGuid::NewGuid();
			Offset->A = {Animated.Get()}; Offset->ConstB = .25f;
			FMaterialRootInputs Outputs;
			Outputs.Get(EMaterialProperty::MP_WorldPositionOffset) = {Offset.Get()};
			FMaterialStaticProperties Properties; Properties.bTwoSided = true;
			ASSERT_TRUE(Material->SetStaticProperties(Properties));
			ASSERT_TRUE(Material->SetMaterialExpressions(std::array<DMaterialExpression*,5>{Sample,Mip.Get(),Time.Get(),Animated.Get(),Offset.Get()}, Outputs));
			ASSERT_TRUE(RequestMaterialRecompile(*Material));
			Durin::FAssetCompilingManager::Get().FinishCompilationForObject(*Material);
			for (const auto& Diagnostic : Material->GetMaterialCompileDiagnostics()) ADD_FAILURE() << Diagnostic.Message;
			ASSERT_TRUE(Material->GetGameThreadShaderMap());
			const auto Program = Material->GetGameThreadShaderMap();
			TStrongObjectPtr<DMaterialInstance> Instance(DMaterialInstanceDynamic::Create(Material.Get()));
			ASSERT_TRUE(Instance);
			FSceneTestOwner Scene;
			FProceduralGeometry Geometry;
			EnqueueRenderCommand("CapturePreparedStaticMeshView", [&](FRHICommandListImmediate& Commands) {
				Geometry = FProceduralGeometry::Create(Commands,1,false);
			});
			FlushRenderingCommands();
			for (const uint32 Level : {0u,1u})
			for (const double T : {0.,1.})
			{
				SCOPED_TRACE(std::format("mip {} time {}", Level, T));
				ASSERT_TRUE(Instance->SetScalarParameterValue("Mip", float(Level)));
				FlushRenderingCommands();
				const auto ProxyRef = Instance->GetRenderProxy();
				EnqueueRenderCommand("CapturePreparedStaticMeshView", [&](FRHICommandListImmediate&) {
					auto Proxy = std::make_unique<FProceduralProxy>(); Proxy->Geometry = Geometry;
					Proxy->Materials = {ProxyRef,ProxyRef};
					ASSERT_TRUE(Proxy->Materials[0]->EvaluateUniformExpressions_RenderThread());
					EXPECT_EQ(Proxy->Materials[0]->GetMaterialNoFallback(Proxy->Materials[0]->GetFeatureLevel())->GetRenderingThreadShaderMap(),Program);
					ASSERT_TRUE(Proxy->PublishGeometry());
					ASSERT_TRUE(FSceneInterfaceTestAccess::ReplacePrimitiveProxy(*Scene,FPrimitiveComponentId(8002),std::move(Proxy),FMatrix(1.0)));
				});
				FlushRenderingCommands();
				FSceneViewInitOptions View; View.UnconstrainedViewRect.Width = View.UnconstrainedViewRect.Height = 96;
				View.Settings.Mode.RenderMode = ERenderMode::Lit;
				View.Settings.Mode.VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled;
				View.MaterialTimeSeconds = T;
				FByteBuffer Depth;
				Durin::Tests::FPassCapture Reads;
				Reads.PostRenderBasePass = [&Depth](FRDGBuilder& Graph, const FGBufferGraphOutput& Output) {
					AddDepthReadbackPass(Graph, Output.Depth, Depth);
				};
				const auto Result = RenderPreparedGeometryView(Renderer,*Scene,View,
					FRHITextureCreateDesc::Create2D("VertexTextureDepth",96,96,EPixelFormat::SRGBA8_UNORM)
						.SetFlags(ETextureCreateFlags::RenderTargetable|ETextureCreateFlags::ShaderResource|ETextureCreateFlags::SourceCopy), {}, {}, {.Readbacks = &Reads});
				ASSERT_EQ(Result,ERenderViewResult::Success);
				ASSERT_EQ(Depth.size(),96u*96u*sizeof(float));
				if (const auto* Directory = std::getenv("DURIN_MATERIAL_STAGE3_EVIDENCE_DIR"))
					ASSERT_TRUE(FFileHelper::SaveArrayToFile(Depth, std::filesystem::path(Directory)
						/ std::format("vertex-lod-{}-mip{}-t{}.r32", bCube ? "cube" : "2d", Level, uint32(T))));
				const float Expected = .5f + (Level == 0 ? .25f * float(T) : 0.f);
				// Interior samples of both indexed and non-indexed triangles.
				for (const uint32 X : {24u,26u,68u,70u})
				{
					float Z; std::memcpy(&Z,Depth.data()+(48*96+X)*sizeof(float),sizeof(Z));
					EXPECT_NEAR(Z,Expected,1e-4f) << "pixel " << X;
				}
				EXPECT_EQ(Material->GetGameThreadShaderMap(),Program);
			}
			Scene.Reset(); FlushRenderingCommands();
		}
		Texture->ReleaseResource(); Cube->ReleaseResource(); FlushRenderingCommands();
	}
	CollectGarbage(EObjectFlags::Standalone); FlushRenderingCommands();
}

TEST_F(FMaterialRenderingVulkanTests, DefaultLitSpecularMatchesForwardDeferredDirectAndEnvironmentReferences)
{
    using namespace Durin;
    using namespace Durin::Tests;
    ASSERT_TRUE(FMountPaths::InitDefaultMountPoints()); ASSERT_TRUE(Durin::RefreshAssetRegistry());
    auto& Renderer = Rendering->GetRenderer();
    {
        std::array<TStrongObjectPtr<DMaterial>,3> Materials;
        for (uint32 Variant=0; Variant<Materials.size(); ++Variant)
        {
            auto& Material=Materials[Variant]; Material=TStrongObjectPtr<DMaterial>(NewObject<DMaterial>());
            Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
            FMaterialStaticProperties Properties; Properties.bTwoSided=true;
            if (Variant==1) Properties.BlendMode=EMaterialBlendMode::Translucent; // Solid forward draw with alpha one.
            ASSERT_TRUE(Material->SetStaticProperties(Properties));
            FMaterialRootInputs Root; Root.Get(EMaterialProperty::MP_BaseColor).SetConstant({.2f,.4f,.6f});
            Root.Get(EMaterialProperty::MP_Roughness).SetConstant({.6f});
            std::vector<DMaterialExpression*> Expressions;
            TStrongObjectPtr<DMaterialExpressionScalarParameter> Specular(NewObject<DMaterialExpressionScalarParameter>());
            TStrongObjectPtr<DMaterialExpressionScalarParameter> Metallic(NewObject<DMaterialExpressionScalarParameter>());
            if (Variant!=2)
            {
                Specular->Id=FGuid::NewGuid(); Specular->Metadata={.Id=FGuid::NewGuid(),.Name="Specular"}; Specular->DefaultValue=.5f;
                Metallic->Id=FGuid::NewGuid(); Metallic->Metadata={.Id=FGuid::NewGuid(),.Name="Metallic"};
                Root.Get(EMaterialProperty::MP_Specular)={Specular.Get()}; Root.Get(EMaterialProperty::MP_Metallic)={Metallic.Get()};
                Expressions={Specular.Get(),Metallic.Get()};
            }
            ASSERT_TRUE(Material->SetMaterialExpressions(Expressions,Root)); ASSERT_TRUE(RequestMaterialRecompile(*Material));
            Durin::FAssetCompilingManager::Get().FinishCompilationForObject(*Material);
            for (const auto& Diagnostic:Material->GetMaterialCompileDiagnostics()) ADD_FAILURE()<<Diagnostic.Message;
            ASSERT_TRUE(Material->GetGameThreadShaderMap());
            EXPECT_EQ(Durin::GenerateMaterialProgramSlang(*Material->GetGameThreadShaderMap()).Source.find("#define DURIN_MATERIAL_AUTHORED_SPECULAR 1")!=std::string::npos,Variant!=2);
        }
        std::array<TStrongObjectPtr<DMaterialInstance>,2> Instances{
            TStrongObjectPtr<DMaterialInstance>(DMaterialInstanceDynamic::Create(Materials[0].Get())),
            TStrongObjectPtr<DMaterialInstance>(DMaterialInstanceDynamic::Create(Materials[1].Get()))};

        TStrongObjectPtr<DWorld> World(NewObject<DWorld>(Durin::GetTransientPackage(),"SpecularWorld"));
        ASSERT_TRUE(World->InitWorld({.Renderer = &Renderer}));
        auto* Scene = static_cast<FScene*>(World->GetRenderScene());
        struct FWorldCleanup { DWorld* World; ~FWorldCleanup() { World->CleanupWorld(); } } WorldCleanup{World.Get()};
        auto* SkyLight=World->SpawnActor<ASkyLightActor>("SpecularSky")->GetSkyLightComponent();
        SkyLight->SetEnabled(false); SkyLight->SetRefreshPolicy(false,60.f);
        TStrongObjectPtr<DTextureCube> Sky(NewObject<DTextureCube>());
        auto SkyData=std::make_unique<FTextureCubePlatformData>(); SkyData->PixelFormat=EPixelFormat::RGBA32_FLOAT;
        for(auto& Face:SkyData->Faces)
        {
            Face.PixelFormat=SkyData->PixelFormat;
            const std::array<float,4> Color{.25f,.25f,.25f,1.f};
            FByteBuffer Bytes(sizeof(Color)); std::memcpy(Bytes.data(),Color.data(),sizeof(Color));
            Face.Mips.push_back({FSharedByteBuffer::Take(std::move(Bytes)),1,1,16});
        }
        Sky->SetPlatformData(std::move(SkyData)); Sky->UpdateResource(); FlushRenderingCommands();
        SkyLight->SetSource(ESkyLightSourceMode::SpecifiedCube,Sky.Get());
        FProceduralGeometry Geometry;
        EnqueueRenderCommand("SpecularGeometry",[&](FRHICommandListImmediate& C) { Geometry=FProceduralGeometry::Create(C,1,false); }); FlushRenderingCommands();
        FSceneViewInitOptions View; View.UnconstrainedViewRect.Width=View.UnconstrainedViewRect.Height=96; View.ViewLocation={0,0,2};
        View.Settings.Mode.RenderMode=ERenderMode::Lit; View.Settings.Mode.bEnableSpecularAA=false;
        View.Settings.Mode.VisibilityMode=EViewVisibilityMode::FrustumCullingDisabled;
        View.Settings.AmbientOcclusion.bEnabled=false;
        struct FObservation { FByteBuffer HDR,Surface; FViewRenderTelemetry Telemetry; };
        const auto Render=[&](FMaterialRenderProxy* Left,FMaterialRenderProxy* Right,FObservation& Observation) {
            FlushRenderingCommands();
            EnqueueRenderCommand("SpecularProxy",[&](FRHICommandListImmediate&) {
                auto Proxy=std::make_unique<FProceduralProxy>(); Proxy->Geometry=Geometry;
                Proxy->Materials={Left,Right};
                ASSERT_TRUE(Proxy->PublishGeometry());
                ASSERT_TRUE(FSceneInterfaceTestAccess::ReplacePrimitiveProxy(*Scene,FPrimitiveComponentId(8010),std::move(Proxy),FMatrix(1.0)));
            }); FlushRenderingCommands();
            Durin::Tests::FPassCapture Reads;
            Reads.PostRenderBasePass = [&Observation](FRDGBuilder& Graph, const FGBufferGraphOutput& Output) {
                AddEnqueueCopyPass(Graph, RDG_EVENT_NAME("Test.ReadSurface"),
                    {Output.Textures->Colors[2], {ERHITextureAspect::Color, 0, 1, 0, 1}},
                    [&Observation](FRHICommandListImmediate& Commands, FRHITexture* Surface, FRHITextureSubresourceRange) {
                        Durin::Tests::ReadCopySourcePixels(Commands, Surface, Observation.Surface);
                    });
            };
            Reads.PreDisplay = [&Observation](auto& Graph, const auto& Inputs) {
                return AddPreDisplayReadbackPass(Graph, Inputs, &Observation.HDR);
            };
            static FObservation* Sink=nullptr;
            const auto Result=RenderPreparedGeometryView(Renderer,*Scene,View,
                FRHITextureCreateDesc::Create2D("SpecularOutput",96,96,EPixelFormat::SRGBA8_UNORM).SetFlags(ETextureCreateFlags::RenderTargetable|ETextureCreateFlags::ShaderResource|ETextureCreateFlags::SourceCopy),
                [&] {
                    Sink=&Observation;
                    SetViewRenderTelemetrySink(+[](const FViewRenderTelemetry& T) { Sink->Telemetry=T; });
                }, {}, {.Readbacks = &Reads, .bCaptureFirstReadyFrame = true});
            Sink=nullptr; EXPECT_EQ(Result,ERenderViewResult::Success);
            ASSERT_EQ(Observation.HDR.size(),96u*96u*8u);
        };
        const auto Half=[](const FByteBuffer& Bytes,size_t Index) {
            uint16 Bits; std::memcpy(&Bits,Bytes.data()+Index*2,2); return glm::unpackHalf2x16(uint32(Bits)).x;
        };
        FDirectionalLightSceneData Sun; Sun.Direction={0,0,-1}; Sun.Intensity=1; Sun.bCastShadows=false;
        auto* SunToken=PublishLightForTest<FDirectionalLightSceneProxy>(*Scene,FLightComponentId(8011),Sun); ASSERT_NE(SunToken,nullptr);
        FlushRenderingCommands();
        FObservation DefaultOnly; Render(Materials[2]->GetRenderProxy(),Materials[2]->GetRenderProxy(),DefaultOnly);
        ASSERT_EQ(DefaultOnly.HDR.size(),96u*96u*8u);
		EXPECT_EQ(DefaultOnly.Telemetry.GBuffer.GBufferAttachmentBytes, 96u * 96u * 16u);
		FObservation Mixed; Render(Materials[2]->GetRenderProxy(),Instances[0]->GetRenderProxy(),Mixed);
        ASSERT_EQ(Mixed.HDR.size(),96u*96u*8u);
		EXPECT_EQ(Mixed.Telemetry.GBuffer.GBufferAttachmentBytes, 96u * 96u * 16u);
		for (uint32 Y=0;Y<96;++Y) for(uint32 X=0;X<48;++X) for(uint32 C=0;C<4;++C)
            EXPECT_EQ(Half(DefaultOnly.HDR,(Y*96+X)*4+C),Half(Mixed.HDR,(Y*96+X)*4+C));
        // Only the right section uses the instance. Clearing its override must restore the original frame.
        ASSERT_TRUE(Instances[0]->SetScalarParameterValue("Metallic", 1.0f));
        FObservation MetallicOverride;
        Render(Materials[2]->GetRenderProxy(), Instances[0]->GetRenderProxy(), MetallicOverride);
        ASSERT_EQ(MetallicOverride.HDR.size(), Mixed.HDR.size());
        EXPECT_TRUE(MetallicOverride.HDR != Mixed.HDR);
        for (uint32 Y = 0; Y < 96; ++Y)
            EXPECT_EQ(std::memcmp(Mixed.HDR.data() + Y * 96 * 8, MetallicOverride.HDR.data() + Y * 96 * 8, 48 * 8), 0);
        ASSERT_TRUE(Instances[0]->ClearParameterValueByInfo({.Name = "Metallic"}));
        FObservation Restored;
        Render(Materials[2]->GetRenderProxy(), Instances[0]->GetRenderProxy(), Restored);
        EXPECT_TRUE(Restored.HDR == Mixed.HDR);
        std::string Numerical="environment,metallic,specular,path,channel,expected,actual,error\n";
        if(const auto* Directory=std::getenv("DURIN_MATERIAL_SPECULAR_EVIDENCE_DIR")) {
            ASSERT_TRUE(FFileHelper::SaveArrayToFile(DefaultOnly.HDR,std::filesystem::path(Directory)/"default-only.rgba16f"));
            ASSERT_TRUE(FFileHelper::SaveArrayToFile(Mixed.HDR,std::filesystem::path(Directory)/"mixed.rgba16f"));
        }
        for (const bool Environment : {false,true})
        {
            if(Environment)
            {
                ASSERT_TRUE(FSceneInterfaceTestAccess::TryRemoveLightProxy(*Scene,SunToken)); SkyLight->SetEnabled(true); FlushRenderingCommands();
                const auto Deadline=std::chrono::steady_clock::now()+std::chrono::seconds(30); bool Ready=false;
                do { FObservation Warm; Render(Materials[2]->GetRenderProxy(),Materials[2]->GetRenderProxy(),Warm);
                    EnqueueRenderCommand("SpecularSkyReady",[&](FRHICommandListImmediate&) { Ready=bool(Scene->SkyLighting->Published); }); FlushRenderingCommands();
                } while(!Ready && std::chrono::steady_clock::now()<Deadline);
                ASSERT_TRUE(Ready);
            }
            FByteBuffer Lut,Irradiance,Prefiltered; uint32 LutWidth=0,LutHeight=0;
            if(Environment) { EnqueueRenderCommand("SpecularEnvironmentReference",[&](FRHICommandListImmediate& C) {
                const auto& G=*Scene->SkyLighting->Published; LutWidth=G.BrdfLut->GetSizeX(); LutHeight=G.BrdfLut->GetSizeY();
                ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(C,G.BrdfLut,0,0,Lut));
                ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(C,G.Irradiance,0,4,Irradiance));
                ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(C,G.Prefiltered,0,4,Prefiltered));
            }); FlushRenderingCommands(); }
            for(const float Metal:{0.f,1.f}) for(const float Spec:{-1.f,0.f,.25f,.5f,1.f,2.f})
            {
                SCOPED_TRACE(std::format("environment {} metallic {} specular {}",Environment,Metal,Spec));
                std::array<FObservation,2> Observations;
                for(uint32 Path=0;Path<2;++Path)
                {
                    ASSERT_TRUE(Instances[Path]->SetScalarParameterValue("Specular",Spec)); ASSERT_TRUE(Instances[Path]->SetScalarParameterValue("Metallic",Metal));
                    Render(Instances[Path]->GetRenderProxy(),Instances[Path]->GetRenderProxy(),Observations[Path]);
                    ASSERT_EQ(Observations[Path].HDR.size(),96u*96u*8u);
                    const auto Proxy=Instances[Path]->GetRenderProxy(); const auto Accepted=Materials[Path]->GetGameThreadShaderMap();
                    EnqueueRenderCommand("SpecularProgramReuse",[&](FRHICommandListImmediate&) { EXPECT_EQ(Proxy->GetMaterialNoFallback(Proxy->GetFeatureLevel())->GetRenderingThreadShaderMap(),Accepted); }); FlushRenderingCommands();
                    if(Path==0) {
                        ASSERT_EQ(Observations[Path].Surface.size(),96u*96u*4u);
                        const float Encoded=float(std::to_integer<uint8>(Observations[Path].Surface[(48*96+26)*4+1]))/255.f;
                        EXPECT_LE(std::abs(Encoded-std::clamp(Spec,0.f,1.f)),1.f/510.f+1e-7f);
                        EXPECT_LE(.08f*std::abs(Encoded-std::clamp(Spec,0.f,1.f)),.08f/510.f+1e-8f);
                    }
                    const FVector3f Position{(26.5f/48.f)-1.f,1.f-(48.5f/48.f),.5f};
                    const FVector3f ToView=Math::Normalize(FVector3f(0,0,2)-Position);
                    FVector3f Expected;
                    if(!Environment) {
                        FPBRDirectLightingInput Input; Input.BaseColor={.2f,.4f,.6f}; Input.Metallic=Metal; Input.Specular=Spec; Input.Roughness=.6f; Input.ToView=ToView;
                        Expected=EvaluatePBRDirectLighting(Input);
                    } else {
                        FPBREnvironmentLightingInput Input; Input.BaseColor={.2f,.4f,.6f}; Input.Metallic=Metal; Input.Specular=Spec; Input.Roughness=.6f; Input.NoV=ToView.z;
                        for(uint32 C=0;C<3;++C) { Input.Irradiance[C]=Half(Irradiance,C); Input.PrefilteredRadiance[C]=Half(Prefiltered,C); }
                        const float X=std::clamp(Input.NoV*LutWidth-.5f,0.f,float(LutWidth-1)); const float Y=std::clamp(.6f*LutHeight-.5f,0.f,float(LutHeight-1));
                        const uint32 X0=uint32(X),Y0=uint32(Y),X1=std::min(X0+1,LutWidth-1),Y1=std::min(Y0+1,LutHeight-1);
                        for(uint32 C=0;C<2;++C) { const auto Texel=[&](uint32 A,uint32 B) { return Half(Lut,(B*LutWidth+A)*4+C); };
                            Input.BrdfLut[C]=std::lerp(std::lerp(Texel(X0,Y0),Texel(X1,Y0),X-X0),std::lerp(Texel(X0,Y1),Texel(X1,Y1),X-X0),Y-Y0); }
                        Expected=EvaluatePBREnvironmentLighting(Input);
                    }
                    for(uint32 C=0;C<3;++C) {
                        const float Actual=Half(Observations[Path].HDR,(48*96+26)*4+C);
                        Numerical+=std::format("{},{},{},{},{},{},{},{}\n",Environment,Metal,Spec,Path,C,Expected[C],Actual,std::abs(Actual-Expected[C]));
                        EXPECT_NEAR(Actual,Expected[C],std::max(.005f,.01f*std::abs(Expected[C]))) << "path "<<Path<<" channel "<<C;
                    }
                    if(const auto* Directory=std::getenv("DURIN_MATERIAL_SPECULAR_EVIDENCE_DIR"))
                        ASSERT_TRUE(FFileHelper::SaveArrayToFile(Observations[Path].HDR,std::filesystem::path(Directory)/std::format("{}-metal{}-spec{}-{}.rgba16f",Environment?"ibl":"direct",uint32(Metal),Spec,Path?"forward":"deferred")));
                }
                for(uint32 C=0;C<3;++C) EXPECT_NEAR(Half(Observations[0].HDR,(48*96+26)*4+C),Half(Observations[1].HDR,(48*96+26)*4+C),.005f);
            }
        }
        if(const auto* Directory=std::getenv("DURIN_MATERIAL_SPECULAR_EVIDENCE_DIR"))
            ASSERT_TRUE(FFileHelper::SaveArrayToFile(std::as_bytes(std::span(Numerical)),std::filesystem::path(Directory)/"numerical.csv"));
        Sky->ReleaseResource(); FlushRenderingCommands();
    }
    CollectGarbage(EObjectFlags::Standalone); FlushRenderingCommands();
}

TEST_F(FMaterialRenderingVulkanTests, EmissiveSeedsSceneColorOnceAcrossLightingMaskTransparencyDebugAndResize)
{
	using namespace Durin;
	using namespace Durin::Tests;
	ASSERT_TRUE(FMountPaths::InitDefaultMountPoints());
	ASSERT_TRUE(Durin::RefreshAssetRegistry());
	auto& Renderer = Rendering->GetRenderer();
	{
		std::array<TStrongObjectPtr<DMaterial>, 4> Materials;
		std::array<TStrongObjectPtr<DMaterialInstance>, 4> Instances;
		for (uint32 V = 0; V < 4; ++V)
		{
			Materials[V] = TStrongObjectPtr<DMaterial>(NewObject<DMaterial>());
			auto& M = *Materials[V];
			M.SetEditCompileMode(EMaterialEditCompileMode::Manual);
			FMaterialStaticProperties Properties;
			Properties.bTwoSided = true;
			if (V == 1) Properties.BlendMode = EMaterialBlendMode::Masked;
			if (V >= 2) Properties.ShadingModel = EMaterialShadingModel::Unlit;
			if (V == 3) Properties.BlendMode = EMaterialBlendMode::Translucent;
			ASSERT_TRUE(M.SetStaticProperties(Properties));
			TStrongObjectPtr<DMaterialExpressionVector4Parameter> Emission(NewObject<DMaterialExpressionVector4Parameter>());
			Emission->Id = FGuid::NewGuid();
			Emission->Metadata = {.Id = FGuid::NewGuid(), .Name = "Emission"};
			TStrongObjectPtr<DMaterialExpressionComponentMask> ColorChannels(NewObject<DMaterialExpressionComponentMask>());
			ColorChannels->Id = FGuid::NewGuid();
			ColorChannels->Input = {Emission.Get()};
			ColorChannels->SetChannels({true, true, true, false});
			TStrongObjectPtr<DMaterialExpressionScalarParameter> Mask(NewObject<DMaterialExpressionScalarParameter>());
			Mask->Id = FGuid::NewGuid();
			Mask->Metadata = {.Id = FGuid::NewGuid(), .Name = "Mask"};
			Mask->DefaultValue = 1;
			FMaterialRootInputs Root;
			Root.Get(EMaterialProperty::MP_BaseColor).SetConstant({.2f, .4f, .6f});
			Root.Get(EMaterialProperty::MP_EmissiveColor) = {ColorChannels.Get()};
			Root.Get(EMaterialProperty::MP_Roughness).SetConstant({.6f});
			if (V == 1) Root.Get(EMaterialProperty::MP_OpacityMask) = {Mask.Get()};
			if (V == 3) Root.Get(EMaterialProperty::MP_Opacity).SetConstant({.25f});
			ASSERT_TRUE(M.SetMaterialExpressions(std::array<DMaterialExpression*, 3>{Emission.Get(), ColorChannels.Get(), Mask.Get()}, Root));
			ASSERT_TRUE(RequestMaterialRecompile(M));
			Durin::FAssetCompilingManager::Get().FinishCompilationForObject(M);
			ASSERT_TRUE(M.GetGameThreadShaderMap());
			Instances[V] = TStrongObjectPtr<DMaterialInstance>(DMaterialInstanceDynamic::Create(&M));
			ASSERT_TRUE(Instances[V]);
		}
		FSceneTestOwner Scene;
		FProceduralGeometry Geometry;
		EnqueueRenderCommand("EmissiveGeometry", [&](FRHICommandListImmediate& C) { Geometry = FProceduralGeometry::Create(C, 1, false); });
		FlushRenderingCommands();
		const FVector4 Emission(2.3, .37, 7.125, 1);
		const FVector4 Overlay(1.25, 3.5, .125, 1);
		const auto SetEmission = [&](uint32 V, const FVector4& Value) { EXPECT_TRUE(Instances[V]->SetParameterValueByInfo({.Name = "Emission"}, FMaterialParameterValue::MakeVector4(Value))); };
		const auto Publish = [&](uint32 V, bool bOverlay = false) {
			FlushRenderingCommands();
			const auto Proxy = Instances[V]->GetRenderProxy();
			const auto Top = Instances[3]->GetRenderProxy();
			EnqueueRenderCommand("EmissivePublish", [&](FRHICommandListImmediate&) {
				auto P = std::make_unique<FProceduralProxy>();
				P->Geometry = Geometry;
				P->Materials = {Proxy, Proxy};
				ASSERT_TRUE(P->PublishGeometry());
				ASSERT_TRUE(FSceneInterfaceTestAccess::ReplacePrimitiveProxy(*Scene, FPrimitiveComponentId(8020), std::move(P), FMatrix(1.0)));
				FSceneInterfaceTestAccess::RemovePrimitiveProxy(*Scene, FPrimitiveComponentId(8021));
				if (bOverlay)
				{
					auto P = std::make_unique<FProceduralProxy>();
					P->Geometry = Geometry;
					P->Materials = {Top, Top};
					ASSERT_TRUE(P->PublishGeometry());
					FMatrix Transform(1.0);
					Transform[3][2] = -.25;
					ASSERT_TRUE(FSceneInterfaceTestAccess::ReplacePrimitiveProxy(*Scene, FPrimitiveComponentId(8021), std::move(P), Transform));
				}
			});
			FlushRenderingCommands();
		};
		struct FCapture
		{
			FByteBuffer HDR, Seed;
			FRDGCapture Graph;
			FViewRenderTelemetry Telemetry;
		};
		const auto Half = [](const FByteBuffer& Bytes, size_t Index) { uint16 B; std::memcpy(&B,Bytes.data()+Index*2,2); return glm::unpackHalf2x16(uint32(B)).x; };
		const auto Render = [&](uint32 Extent, float EV, FCapture& Out) {
			FSceneViewInitOptions View;
			View.UnconstrainedViewRect.X = 8;
			View.UnconstrainedViewRect.Y = 4;
			View.ProjectionMatrix[2][2] = -1;
			View.ProjectionMatrix[3][2] = 1;
			View.UnconstrainedViewRect.Width = Extent - 16;
			View.UnconstrainedViewRect.Height = Extent - 8;
			View.ViewLocation = {0, 0, 2};
			View.ClearColor = {.07f, .11f, .13f, .3f};
			View.Settings.Mode.RenderMode = ERenderMode::Lit;
			View.Settings.Mode.bEnableSpecularAA = false;
			View.Settings.Mode.VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled;
			View.Settings.AmbientOcclusion.bEnabled = false;
			View.Settings.PostProcess.ExposureEV = EV;
			Durin::Tests::FPassCapture Reads;
			Reads.PostRenderBasePass = [&Out](FRDGBuilder& Graph, const FGBufferGraphOutput& Output) {
				AddEnqueueCopyPass(Graph, RDG_EVENT_NAME("Test.ReadEmissiveSeed"),
					{Output.BasePassColor, {ERHITextureAspect::Color, 0, 1, 0, 1}},
					[&Out](FRHICommandListImmediate& Commands, FRHITexture* Seed, FRHITextureSubresourceRange) {
						EXPECT_EQ(Seed->GetFormat(), EPixelFormat::RGBA16_FLOAT);
						Durin::Tests::ReadCopySourcePixels(Commands, Seed, Out.Seed);
					});
			};
			static FCapture* Sink = nullptr;
			Reads.PreDisplay = [&Out](auto& Graph, const auto& Inputs) {
				return AddPreDisplayReadbackPass(Graph, Inputs, &Out.HDR);
			};
			const auto Result = RenderPreparedGeometryView(Renderer, *Scene, View, FRHITextureCreateDesc::Create2D("EmissiveSceneColor", Extent, Extent, EPixelFormat::SRGBA8_UNORM).SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy), [&] {
                    Sink=&Out;
				SetViewRenderTelemetrySink(+[](const FViewRenderTelemetry& T) { Sink->Telemetry=T; });
			}, {}, {.Readbacks = &Reads, .OutGraph = &Out.Graph});
			Sink = nullptr;
			EXPECT_EQ(Result, ERenderViewResult::Success);
			ASSERT_EQ(Out.HDR.size(), size_t(Extent) * Extent * 8);
			EXPECT_EQ(std::ranges::find(Out.Graph.Resources, "Scene.GBuffer.Emissive", &FRDGResourceCapture::Name), Out.Graph.Resources.end());
			EXPECT_EQ(std::ranges::count_if(Out.Graph.Resources, [](const auto& R) { return R.Name.starts_with("Scene.GBuffer."); }), 4);
			EXPECT_EQ(Out.Telemetry.GBuffer.GBufferAttachmentBytes, size_t(Extent) * Extent * 16);
		};
		std::string Measurements = "extent,variant,ev,channel,expected,actual\n";
		for (const uint32 Extent : {64u, 96u})
		{
			const uint32 X = 8 + uint32(float(Extent - 16) * .275f), Y = Extent / 2;
			const size_t Pixel = (Y * Extent + X) * 4;
			for (const uint32 V : {0u, 1u, 2u})
			{
				SetEmission(V, Emission);
				Publish(V);
				for (const float EV : {-2.f, 0.f, 2.f})
				{
					SCOPED_TRACE(std::format("extent {} variant {} EV {}", Extent, V, EV));
					FCapture Out;
					Render(Extent, EV, Out);
					ASSERT_EQ(Out.HDR.size(), size_t(Extent) * Extent * 8);
					for (uint32 C = 0; C < 3; ++C)
					{
						const float Value = Half(Out.HDR, Pixel + C);
						EXPECT_NEAR(Value, float(Emission[C]), .005f);
						Measurements += std::format("{},{},{},{},{},{}\n", Extent, V, EV, C, Emission[C], Value);
					}
					EXPECT_FLOAT_EQ(Half(Out.HDR, Pixel + 3), 1.f);
					EXPECT_NEAR(Half(Out.HDR, 3), .3f, .001f); // Outside the view rectangle stays the clear value.
					if (V < 2)
					{
						ASSERT_EQ(Out.Seed.size(), Out.HDR.size());
						for (uint32 C = 0; C < 4; ++C)
							EXPECT_FLOAT_EQ(Half(Out.HDR, Pixel + C), Half(Out.Seed, Pixel + C));
					}
				}
			}
			ASSERT_TRUE(Instances[1]->SetScalarParameterValue("Mask", 0));
			Publish(1);
			FCapture Masked;
			Render(Extent, 0, Masked);
			const FVector4 Clear(.07, .11, .13, .3);
			for (uint32 C = 0; C < 4; ++C)
				EXPECT_NEAR(Half(Masked.HDR, Pixel + C), float(Clear[C]), .001f);
			ASSERT_TRUE(Instances[1]->SetScalarParameterValue("Mask", 1));
			// The procedural draw has two coincident instances: apply alpha .25 twice.
			SetEmission(3, Overlay);
			Publish(0, true);
			FCapture Transparent;
			Render(Extent, 0, Transparent);
			for (uint32 C = 0; C < 3; ++C)
				EXPECT_NEAR(Half(Transparent.HDR, Pixel + C), float(Emission[C] * .5625 + Overlay[C] * .4375), .005f);
			EXPECT_FLOAT_EQ(Half(Transparent.HDR, Pixel + 3), 1.f);
			FDirectionalLightSceneData Sun;
			Sun.Direction = {0, 0, -1};
			Sun.Intensity = 1;
			Sun.bCastShadows = false;
			auto* Light = PublishLightForTest<FDirectionalLightSceneProxy>(*Scene, FLightComponentId(8022), Sun);
			ASSERT_NE(Light, nullptr);
			SetEmission(0, FVector4(0));
			Publish(0);
			FCapture Lit;
			Render(Extent, 0, Lit);
			SetEmission(0, Emission);
			Publish(0);
			FCapture Combined;
			Render(Extent, 0, Combined);
			EXPECT_GT(Half(Lit.HDR, Pixel), .01f);
			for (uint32 C = 0; C < 3; ++C)
				EXPECT_NEAR(Half(Combined.HDR, Pixel + C), Half(Lit.HDR, Pixel + C) + float(Emission[C]), .01f);
			ASSERT_TRUE(FSceneInterfaceTestAccess::TryRemoveLightProxy(*Scene, Light));
			FlushRenderingCommands();
			if (const auto* Directory = std::getenv("DURIN_MATERIAL_EMISSIVE_EVIDENCE_DIR"))
			{
				ASSERT_TRUE(FFileHelper::SaveArrayToFile(Combined.HDR, std::filesystem::path(Directory) / std::format("combined-{}.rgba16f", Extent)));
			}
		}
		if (const auto* Directory = std::getenv("DURIN_MATERIAL_EMISSIVE_EVIDENCE_DIR")) ASSERT_TRUE(FFileHelper::SaveArrayToFile(std::as_bytes(std::span(Measurements)), std::filesystem::path(Directory) / "emissive.csv"));
		Scene.Reset();
		FlushRenderingCommands();
	}
	CollectGarbage(EObjectFlags::Standalone);
	FlushRenderingCommands();
}

TEST_F(FMaterialRenderingVulkanTests, ClearCoatMatchesForwardDeferredDirectAndEnvironmentReferences)
{
	using namespace Durin;
	using namespace Durin::Tests;
	ASSERT_TRUE(FMountPaths::InitDefaultMountPoints());
	ASSERT_TRUE(Durin::RefreshAssetRegistry());
	auto& Renderer = Rendering->GetRenderer();
	{
		std::array<TStrongObjectPtr<DMaterial>, 3> Materials;
		for (uint32 Variant = 0; Variant < Materials.size(); ++Variant)
		{
			auto& Material = Materials[Variant];
			Material = TStrongObjectPtr<DMaterial>(NewObject<DMaterial>());
			Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
			FMaterialStaticProperties Properties;
			Properties.bTwoSided = true;
			if (Variant != 2) Properties.ShadingModel = EMaterialShadingModel::ClearCoat;
			if (Variant == 1) Properties.BlendMode = EMaterialBlendMode::Masked;
			ASSERT_TRUE(Material->SetStaticProperties(Properties));
			FMaterialRootInputs Root;
			Root.Get(EMaterialProperty::MP_BaseColor).SetConstant({.2f, .4f, .6f});
			Root.Get(EMaterialProperty::MP_Roughness).SetConstant({.6f});
			std::vector<DMaterialExpression*> Expressions;
			TStrongObjectPtr<DMaterialExpressionScalarParameter> Specular(NewObject<DMaterialExpressionScalarParameter>());
			TStrongObjectPtr<DMaterialExpressionScalarParameter> CoatRoughness(NewObject<DMaterialExpressionScalarParameter>());
			TStrongObjectPtr<DMaterialExpressionScalarParameter> Metallic(NewObject<DMaterialExpressionScalarParameter>());
			if (Variant != 2)
			{
				Specular->Id = FGuid::NewGuid();
				Specular->Metadata = {.Id = FGuid::NewGuid(), .Name = "Coat"};
				Specular->DefaultValue = .5f;
				Metallic->Id = FGuid::NewGuid();
				Metallic->Metadata = {.Id = FGuid::NewGuid(), .Name = "Metallic"};
				Root.Get(EMaterialProperty::MP_ClearCoat) = {Specular.Get()};
				Root.Get(EMaterialProperty::MP_Metallic) = {Metallic.Get()};
				CoatRoughness->Id = FGuid::NewGuid();
				CoatRoughness->Metadata = {.Id = FGuid::NewGuid(), .Name = "CoatRoughness"};
				CoatRoughness->DefaultValue = .1f;
				Root.Get(EMaterialProperty::MP_ClearCoatRoughness) = {CoatRoughness.Get()};
				Expressions = {Specular.Get(), Metallic.Get(), CoatRoughness.Get()};
			}
			ASSERT_TRUE(Material->SetMaterialExpressions(Expressions, Root));
			ASSERT_TRUE(RequestMaterialRecompile(*Material));
			Durin::FAssetCompilingManager::Get().FinishCompilationForObject(*Material);
			for (const auto& Diagnostic : Material->GetMaterialCompileDiagnostics())
				ADD_FAILURE() << Diagnostic.Message;
			ASSERT_TRUE(Material->GetGameThreadShaderMap());
			EXPECT_EQ(Durin::GenerateMaterialProgramSlang(*Material->GetGameThreadShaderMap()).Source.find("#define DURIN_MATERIAL_AUTHORED_SPECULAR 1") != std::string::npos, false);
		}
		std::array<TStrongObjectPtr<DMaterialInstance>, 2> Instances{
			TStrongObjectPtr<DMaterialInstance>(DMaterialInstanceDynamic::Create(Materials[0].Get())),
			TStrongObjectPtr<DMaterialInstance>(DMaterialInstanceDynamic::Create(Materials[1].Get()))
		};

		TStrongObjectPtr<DWorld> World(NewObject<DWorld>(Durin::GetTransientPackage(), "SpecularWorld"));
		ASSERT_TRUE(World->InitWorld({.Renderer = &Renderer}));
		auto* Scene = static_cast<FScene*>(World->GetRenderScene());
		struct FWorldCleanup
		{
			DWorld* World;
			~FWorldCleanup()
			{
				World->CleanupWorld();
			}
		} WorldCleanup{World.Get()};
		auto* SkyLight = World->SpawnActor<ASkyLightActor>("SpecularSky")->GetSkyLightComponent();
		SkyLight->SetEnabled(false);
		SkyLight->SetRefreshPolicy(false, 60.f);
		TStrongObjectPtr<DTextureCube> Sky(NewObject<DTextureCube>());
		auto SkyData = std::make_unique<FTextureCubePlatformData>();
		SkyData->PixelFormat = EPixelFormat::RGBA32_FLOAT;
		for (auto& Face : SkyData->Faces)
		{
			Face.PixelFormat = SkyData->PixelFormat;
			const std::array<float, 4> Color{.25f, .25f, .25f, 1.f};
			FByteBuffer Bytes(sizeof(Color));
			std::memcpy(Bytes.data(), Color.data(), sizeof(Color));
			Face.Mips.push_back({FSharedByteBuffer::Take(std::move(Bytes)), 1, 1, 16});
		}
		Sky->SetPlatformData(std::move(SkyData));
		Sky->UpdateResource();
		FlushRenderingCommands();
		struct FSkyResourceScope
		{
			DTextureCube* Texture;
			~FSkyResourceScope()
			{
				Texture->ReleaseResource();
				FlushRenderingCommands();
			}
		} SkyResourceScope{Sky.Get()};
		SkyLight->SetSource(ESkyLightSourceMode::SpecifiedCube, Sky.Get());
		FProceduralGeometry Geometry;
		EnqueueRenderCommand("SpecularGeometry", [&](FRHICommandListImmediate& C) { Geometry = FProceduralGeometry::Create(C, 1, false); });
		FlushRenderingCommands();
		FSceneViewInitOptions View;
		View.UnconstrainedViewRect.Width = View.UnconstrainedViewRect.Height = 96;
		View.ViewLocation = {0, 0, 2};
		View.Settings.Mode.RenderMode = ERenderMode::Lit;
		View.Settings.Mode.bEnableSpecularAA = false;
		View.Settings.Mode.VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled;
		View.Settings.AmbientOcclusion.bEnabled = false;
		struct FObservation
		{
			FByteBuffer HDR, Surface, Normals, ModelData;
			FViewRenderTelemetry Telemetry;
			std::optional<FRDGCapture> ModelDataOnlyGraph;
		};
		const auto Render = [&](FMaterialRenderProxy* Left, FMaterialRenderProxy* Right, FObservation& Observation, bool bForward = false, bool bModelDataOnly = false) {
			FlushRenderingCommands();
			EnqueueRenderCommand("SpecularProxy", [&](FRHICommandListImmediate&) {
				auto Proxy = std::make_unique<FProceduralProxy>();
				Proxy->Geometry = Geometry;
				Proxy->Materials = {Left, Right};
				ASSERT_TRUE(Proxy->PublishGeometry());
				ASSERT_TRUE(FSceneInterfaceTestAccess::ReplacePrimitiveProxy(*Scene, FPrimitiveComponentId(8010), std::move(Proxy), FMatrix(1.0)));
			});
			FlushRenderingCommands();
			static FObservation* Sink = nullptr;
			auto DrawView = View;
			Durin::Tests::FPassCapture Reads;
			Reads.PostRenderBasePass = [&Observation, bModelDataOnly](FRDGBuilder& Graph, const FGBufferGraphOutput& Output) {
				const FRHITextureSubresourceRange ColorRange{ERHITextureAspect::Color, 0, 1, 0, 1};
				if (!bModelDataOnly)
				{
					const std::array<TRDGTextureAccess<ERHIAccess::TransferRead>, 2> Sources{{
						{Output.Textures->Colors[1], ColorRange}, {Output.Textures->Colors[2], ColorRange}}};
					AddEnqueueCopyPass(Graph, RDG_EVENT_NAME("Test.ReadNormalsAndSurface"), Sources,
						[&Observation](FRHICommandListImmediate& Commands, const auto& Resolved) {
							const auto& [Normals, Surface] = Resolved;
							Durin::Tests::ReadCopySourcePixels(Commands, Normals.Texture, Observation.Normals);
							Durin::Tests::ReadCopySourcePixels(Commands, Surface.Texture, Observation.Surface);
						});
				}
				if (const auto ModelData = Output.Textures->ModelData)
					AddEnqueueCopyPass(Graph, RDG_EVENT_NAME("Test.ReadModelData"),
						{ModelData, ColorRange},
						[&Observation](FRHICommandListImmediate& Commands, FRHITexture* Texture, FRHITextureSubresourceRange) {
							Durin::Tests::ReadCopySourcePixels(Commands, Texture, Observation.ModelData);
						});
			};
			if (bForward) DrawView.Settings.Mode.RasterMode = ERasterMode::Wireframe;
			Reads.PreDisplay = [&Observation](auto& Graph, const auto& Inputs) {
				return AddPreDisplayReadbackPass(Graph, Inputs, &Observation.HDR);
			};
			const auto Result = RenderPreparedGeometryView(Renderer, *Scene, DrawView, FRHITextureCreateDesc::Create2D("SpecularOutput", 96, 96, EPixelFormat::SRGBA8_UNORM).SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy), [&] {
				Sink = &Observation;
				SetViewRenderTelemetrySink(+[](const FViewRenderTelemetry& T) { Sink->Telemetry = T; });
			}, {},
				{.Readbacks = &Reads, .OutGraph = bModelDataOnly ? &Observation.ModelDataOnlyGraph.emplace() : nullptr, .bCaptureFirstReadyFrame = true});
			Sink = nullptr;
			EXPECT_EQ(Result, ERenderViewResult::Success);
			ASSERT_EQ(Observation.HDR.size(), 96u * 96u * 8u);
		};
		const auto Half = [](const FByteBuffer& Bytes, size_t Index) {
			uint16 Bits;
			std::memcpy(&Bits, Bytes.data() + Index * 2, 2);
			return glm::unpackHalf2x16(uint32(Bits)).x;
		};
		FDirectionalLightSceneData Sun;
		Sun.Direction = {0, 0, -1};
		Sun.Intensity = 1;
		Sun.bCastShadows = false;
		auto* SunToken = PublishLightForTest<FDirectionalLightSceneProxy>(*Scene, FLightComponentId(8011), Sun);
		ASSERT_NE(SunToken, nullptr);
		FlushRenderingCommands();
		FObservation DefaultOnly;
		Render(Materials[2]->GetRenderProxy(), Materials[2]->GetRenderProxy(), DefaultOnly);
		ASSERT_EQ(DefaultOnly.HDR.size(), 96u * 96u * 8u);
		EXPECT_EQ(DefaultOnly.Telemetry.GBuffer.GBufferAttachmentBytes, 96u * 96u * 16u);
		const auto DefaultProxy = Materials[2]->GetRenderProxy();
		const auto CoatProxy = Instances[0]->GetRenderProxy();
		Durin::Testing::FEngineTestEnvironment EngineEnv;
		ASSERT_TRUE(EngineEnv.InitForRendering(Renderer));
		EnqueueRenderCommand("CheckSharedGBufferLayout", [&](FRHICommandListImmediate& Commands) {
			const FPrimitiveComponentId CoatId(8099);
			constexpr double CoatX = 8.0;
			auto PendingCoat = FMaterialRenderProxy::Create();
			const auto PublishCoat = [&](bool bPending) {
				auto Proxy = std::make_unique<FProceduralProxy>();
				Proxy->Geometry = Geometry;
				Proxy->Materials = {DefaultProxy, CoatProxy};
				if (bPending)
				{
					Proxy->Materials[1] = PendingCoat.get();
					Durin::Testing::InstallTestShaderMap_RenderThread(*Proxy->Materials[1], nullptr, {}, true);
				}
				ASSERT_TRUE(Proxy->PublishGeometry());
				ASSERT_TRUE(FSceneInterfaceTestAccess::ReplacePrimitiveProxy(*Scene, CoatId, std::move(Proxy),
					Math::TranslationMatrix(FVector3(CoatX, 0, 0))));
			};
			const auto CheckLayouts = [&](std::initializer_list<double> CameraPositions) {
				FSceneViewFamily Family;
				Family.Scene = &*Scene;
				Family.bCaptureGraph = true;
				uint32 Width = 0;
				for (const double X : CameraPositions)
				{
					auto Eye = View;
					Eye.ViewFamily = &Family;
					Eye.UnconstrainedViewRect.X = Width;
					Width += Eye.UnconstrainedViewRect.Width;
					Eye.ViewLocation.x = X;
					Eye.ViewMatrix = Math::TranslationMatrix(FVector3(-X, 0, 0));
					Eye.Settings.Mode.VisibilityMode = EViewVisibilityMode::Normal;
					AddSceneView(std::move(Eye));
				}
				const auto Target = GDynamicRHI->RHICreateTexture(Commands,
					FRHITextureCreateDesc::Create2D("GBufferLayoutOutput", Width, 96, EPixelFormat::SRGBA8_UNORM)
						.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource));
				ASSERT_TRUE(Target);
				ASSERT_TRUE(Tests::PrepareQualificationView(Renderer, Commands, Family, Target));
				FGeometryQualificationFrame Frame(Commands);
				Renderer.BeginFrame_RenderThread(Commands);
				static std::vector<FViewRenderTelemetry> Observed;
				Observed.clear();
				SetViewRenderTelemetrySink(+[](const FViewRenderTelemetry& Value) { Observed.push_back(Value); });
				const auto Outcome = Renderer.RenderViewFamily_RenderThread(Commands, Family, Target);
				ASSERT_EQ(Outcome.Result, ERenderViewResult::Success);
				ASSERT_TRUE(Outcome.GraphCapture);
				const auto& Graph = *Outcome.GraphCapture;
				ASSERT_EQ(Observed.size(), CameraPositions.size());
				const FRDGResourceCapture* SharedModelData = nullptr;
				for (size_t Index = 0; Index < CameraPositions.size(); ++Index)
				{
					const auto Name = CameraPositions.size() == 1 ? "Scene.GBuffer" : std::format("View[{}]/Scene.GBuffer", Index);
					SCOPED_TRACE(Name);
					EXPECT_EQ(Observed[Index].StaticMesh.WithheldPrimitives, 0u);
					EXPECT_EQ(Observed[Index].GBuffer.GBufferRejectedDraws, 0u);
					const auto Pass = std::ranges::find(Graph.Passes, Name, &FRDGPassCapture::Name);
					EXPECT_GT(Observed[Index].GBuffer.GBufferSuccessfulDraws, 0u);
					ASSERT_NE(Pass, Graph.Passes.end());
					constexpr std::array ShaderOutputs{"Scene.GBuffer.Material", "Scene.GBuffer.Normals",
						"Scene.GBuffer.Surface", "Scene.Color", "Scene.GBuffer.ModelData"};
					uint32 ColorCount = 0;
					bool bBoundModelData = false;
					for (const auto& Use : Graph.Parameters)
					{
						if (!Use.bPresent || Use.PassDeclarationIndex != Pass->DeclarationIndex || Use.Access != ERHIAccess::ColorAttachmentReadWrite) continue;
						++ColorCount;
						const auto Resource = std::ranges::find(Graph.Resources, Use.ResourceId, &FRDGResourceCapture::ResourceId);
						ASSERT_NE(Resource, Graph.Resources.end());
						const auto Slot = std::ranges::find_if(ShaderOutputs, [&](const char* Output) { return Resource->Name.ends_with(Output); });
						ASSERT_NE(Slot, ShaderOutputs.end());
						EXPECT_TRUE(Use.FieldPath.ends_with(std::format(".RenderTargets.Output[{}]", Slot - ShaderOutputs.begin())));
						if (Resource->Name.ends_with("Scene.GBuffer.ModelData"))
						{
							bBoundModelData = true;
							EXPECT_EQ(Use.bDiscard, Index == 0);
							if (!Index) SharedModelData = &*Resource;
							EXPECT_EQ(SharedModelData, &*Resource);
						}
					}
					EXPECT_EQ(ColorCount, 5u);
					EXPECT_TRUE(bBoundModelData);
				}
			};
			PublishCoat(true);
			CheckLayouts({CoatX});
			PublishCoat(false);
			CheckLayouts({0.0});
			CheckLayouts({0.0, CoatX});
			CheckLayouts({CoatX, 0.0});
			FSceneInterfaceTestAccess::RemovePrimitiveProxy(*Scene, CoatId);
		});
		FlushRenderingCommands();
		FObservation DefaultForward;
		Render(Materials[2]->GetRenderProxy(), Materials[2]->GetRenderProxy(), DefaultForward, true);
		constexpr size_t CoatPixel = (48 * 96 + 26) * 4;
		FObservation CoatCapture;
		Render(CoatProxy, CoatProxy, CoatCapture, false, true);
		ASSERT_TRUE(CoatCapture.ModelDataOnlyGraph);
		const auto& CaptureGraph = *CoatCapture.ModelDataOnlyGraph;
		const auto CapturePass = std::ranges::find(CaptureGraph.Passes, "Test.ReadModelData", &FRDGPassCapture::Name);
		ASSERT_NE(CapturePass, CaptureGraph.Passes.end());
		const auto ModelData = std::ranges::find(CaptureGraph.Resources, "Scene.GBuffer.ModelData", &FRDGResourceCapture::Name);
		ASSERT_NE(ModelData, CaptureGraph.Resources.end());
		uint32 PresentFields = 0;
		for (const auto& Field : CaptureGraph.Parameters)
		{
			if (!Field.bPresent || Field.PassDeclarationIndex != CapturePass->DeclarationIndex) continue;
			EXPECT_EQ(Field.ResourceId, ModelData->ResourceId);
			EXPECT_EQ(Field.Access, ERHIAccess::TransferRead);
			++PresentFields;
		}
		EXPECT_EQ(PresentFields, 1u);
		const auto PassIndex = static_cast<uint32>(CapturePass - CaptureGraph.Passes.begin());
		for (const auto& Barrier : CaptureGraph.Transitions)
			if (Barrier.PassIndex == PassIndex && Barrier.After == ERHIAccess::TransferRead)
				EXPECT_EQ(Barrier.ResourceId, ModelData->ResourceId);
		ASSERT_EQ(CoatCapture.ModelData.size(), 96u * 96u * 4u);
		EXPECT_NE(CoatCapture.ModelData[CoatPixel + 1], std::byte{0});
		FObservation Mixed;
		Render(Materials[2]->GetRenderProxy(), Instances[0]->GetRenderProxy(), Mixed);
		ASSERT_EQ(Mixed.HDR.size(), 96u * 96u * 8u);
		EXPECT_EQ(Mixed.Telemetry.GBuffer.GBufferAttachmentBytes, 96u * 96u * 16u);
		for (uint32 Y = 0; Y < 96; ++Y)
			for (uint32 X = 0; X < 48; ++X)
				for (uint32 C = 0; C < 4; ++C)
					EXPECT_EQ(Half(DefaultOnly.HDR, (Y * 96 + X) * 4 + C), Half(Mixed.HDR, (Y * 96 + X) * 4 + C));
		FObservation OpaqueCoat, MaskedCoat;
		Render(Instances[0]->GetRenderProxy(), Instances[0]->GetRenderProxy(), OpaqueCoat);
		Render(Instances[1]->GetRenderProxy(), Instances[1]->GetRenderProxy(), MaskedCoat);
		EXPECT_EQ(OpaqueCoat.HDR, MaskedCoat.HDR);
		// Pick a fragment covered by the left triangle in both raster modes.
		constexpr uint32 SampleY = 48;
		uint32 SampleX = 0;
		for (; SampleX < 48; ++SampleX)
		{
			const auto Offset = (SampleY * 96 + SampleX) * 4;
			if (Half(DefaultOnly.HDR, Offset) > 0.f && Half(DefaultForward.HDR, Offset) > 0.f) break;
		}
		ASSERT_LT(SampleX, 48u);
		const size_t SampleOffset = (SampleY * 96 + SampleX) * 4;
		std::string Numerical = "lighting,metallic,weight,roughness,path,channel,expected,actual,error\n";
		if (const auto* Directory = std::getenv("DURIN_MATERIAL_CLEARCOAT_EVIDENCE_DIR"))
		{
			ASSERT_TRUE(FFileHelper::SaveArrayToFile(DefaultOnly.HDR, std::filesystem::path(Directory) / "default-only.rgba16f"));
			ASSERT_TRUE(FFileHelper::SaveArrayToFile(Mixed.HDR, std::filesystem::path(Directory) / "mixed.rgba16f"));
		}
		FLightSceneProxy* LocalToken = nullptr;
		for (uint32 LightMode = 0; LightMode < 4; ++LightMode)
		{
			const bool Environment = LightMode == 3;
			const char* ModeName = std::array{"directional", "point", "spot", "ibl"}[LightMode];
			if (LightMode == 1)
			{
				ASSERT_TRUE(FSceneInterfaceTestAccess::TryRemoveLightProxy(*Scene, SunToken));
				FPointLightSceneData Point;
				Point.Position = {0, 0, 2};
				Point.Range = 8;
				Point.Intensity = 5;
				LocalToken = PublishLightForTest<FPointLightSceneProxy>(*Scene, FLightComponentId(8030), Point);
				ASSERT_NE(LocalToken, nullptr);
			}
			if (LightMode == 2)
			{
				ASSERT_TRUE(FSceneInterfaceTestAccess::TryRemoveLightProxy(*Scene, LocalToken));
				FSpotLightSceneData Spot;
				Spot.Position = {0, 0, 2};
				Spot.Direction = {0, 0, -1};
				Spot.Range = 8;
				Spot.Intensity = 5;
				Spot.InnerConeAngle = 10;
				Spot.OuterConeAngle = 45;
				LocalToken = PublishLightForTest<FSpotLightSceneProxy>(*Scene, FLightComponentId(8031), Spot);
				ASSERT_NE(LocalToken, nullptr);
			}
			if (Environment)
			{
				ASSERT_TRUE(FSceneInterfaceTestAccess::TryRemoveLightProxy(*Scene, LocalToken));
				SkyLight->SetEnabled(true);
				FlushRenderingCommands();
				const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
				bool Ready = false;
				do
				{
					FObservation Warm;
					Render(Materials[2]->GetRenderProxy(), Materials[2]->GetRenderProxy(), Warm);
					EnqueueRenderCommand("SpecularSkyReady", [&](FRHICommandListImmediate&) { Ready = bool(Scene->SkyLighting->Published); });
					FlushRenderingCommands();
				} while (!Ready && std::chrono::steady_clock::now() < Deadline);
				ASSERT_TRUE(Ready);
			}
			FByteBuffer Lut, Irradiance, Prefiltered;
			uint32 LutWidth = 0, LutHeight = 0;
			if (Environment)
			{
				EnqueueRenderCommand("SpecularEnvironmentReference", [&](FRHICommandListImmediate& C) {
					const auto& G = *Scene->SkyLighting->Published;
					LutWidth = G.BrdfLut->GetSizeX();
					LutHeight = G.BrdfLut->GetSizeY();
					ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(C, G.BrdfLut, 0, 0, Lut));
					ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(C, G.Irradiance, 0, 4, Irradiance));
					ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(C, G.Prefiltered, 0, 4, Prefiltered));
				});
				FlushRenderingCommands();
			}
			for (const float Metal : {0.f, 1.f})
				for (const float Spec : {0.f, .5f, 1.f})
					for (const float CoatR : {.045f, .1f, .4f, 1.f})
					{
						SCOPED_TRACE(std::format("lighting {} metallic {} coat {} roughness {}", ModeName, Metal, Spec, CoatR));
						std::array<FObservation, 2> Observations;
						std::array<FVector3f, 2> References;
						for (uint32 Path = 0; Path < 2; ++Path)
						{
							ASSERT_TRUE(Instances[Path]->SetScalarParameterValue("Coat", Spec));
							ASSERT_TRUE(Instances[Path]->SetScalarParameterValue("Metallic", Metal));
							ASSERT_TRUE(Instances[Path]->SetScalarParameterValue("CoatRoughness", CoatR));
							Render(Instances[Path]->GetRenderProxy(), Instances[Path]->GetRenderProxy(), Observations[Path], Path == 1);
							EXPECT_EQ(Observations[Path].Telemetry.GBuffer.GBufferAttachmentBytes, Path ? 0u : 96u * 96u * 16u);
							if (LightMode == 0 && Metal == 0 && Spec == 0) EXPECT_EQ(Observations[Path].HDR, Path ? DefaultForward.HDR : DefaultOnly.HDR);
							ASSERT_EQ(Observations[Path].HDR.size(), 96u * 96u * 8u);
							const auto Proxy = Instances[Path]->GetRenderProxy();
							const auto Accepted = Materials[Path]->GetGameThreadShaderMap();
							EnqueueRenderCommand("SpecularProgramReuse", [&](FRHICommandListImmediate&) { EXPECT_EQ(Proxy->GetMaterialNoFallback(Proxy->GetFeatureLevel())->GetRenderingThreadShaderMap(), Accepted); });
							FlushRenderingCommands();
							if (Path == 0)
							{
								ASSERT_EQ(Observations[Path].Surface.size(), 96u * 96u * 4u);
								ASSERT_EQ(Observations[Path].ModelData.size(), 96u * 96u * 4u);
								const size_t P = SampleOffset;
								const float Weight = float(std::to_integer<uint8>(Observations[Path].ModelData[P])) / 255.f;
								const float Rough = float(std::to_integer<uint8>(Observations[Path].ModelData[P + 1])) / 255.f;
								EXPECT_LE(std::abs(Weight - Spec), 1.f / 510.f + 1e-7f);
								EXPECT_LE(std::abs(Rough - CoatR), 1.f / 510.f + 1e-7f);
								EXPECT_EQ(std::to_integer<uint8>(Observations[Path].Surface[P + 3]), 2u);
								EXPECT_EQ(Observations[Path].ModelData[P + 2], std::byte{0});
								EXPECT_EQ(Observations[Path].ModelData[P + 3], std::byte{0});
							}
							const FVector3f Position{((SampleX + .5f) / 48.f) - 1.f, 1.f - ((SampleY + .5f) / 48.f), .5f};
							const FVector3f ToView = Math::Normalize(FVector3f(0, 0, 2) - Position);
							float ResolvedWeight = Spec, ResolvedRough = CoatR;
							FVector3f ResolvedNormal{0, 0, 1};
							if (Path == 0)
							{
								const size_t P = SampleOffset;
								const auto UNorm = [](std::byte B) { return float(std::to_integer<uint8>(B)) / 255.f; };
								const auto& N = Observations[Path].Normals;
								ResolvedNormal = GBufferContract::DecodeOctahedralNormal({UNorm(N[P]), UNorm(N[P + 1])});
								const float Angle = std::acos(std::clamp(ResolvedNormal.z, -1.f, 1.f)) * 180.f / 3.14159265358979323846f;
								EXPECT_LE(Angle, 1.f);
								ResolvedWeight = UNorm(Observations[Path].ModelData[P]);
								ResolvedRough = std::clamp(UNorm(Observations[Path].ModelData[P + 1]), .045f, 1.f);
							}
							FVector3f Expected;
							if (!Environment)
							{
								FPBRDirectLightingInput Input;
								Input.BaseColor = {.2f, .4f, .6f};
								Input.Metallic = Metal;
								Input.Specular = .5f;
								Input.ClearCoat = ResolvedWeight;
								Input.Roughness = .6f;
								Input.ToView = ToView;
								Input.Normal = ResolvedNormal;
								Input.ClearCoatRoughness = ResolvedRough;
								if (LightMode == 1 || LightMode == 2)
								{
									const FVector3f Delta = FVector3f(0, 0, 2) - Position;
									const float DistanceSquared = Math::Dot(Delta, Delta);
									Input.ToLight = Math::Normalize(Delta);
									float Attenuation = EvaluatePointLightAttenuation(DistanceSquared, 8.f);
									if (LightMode == 2) Attenuation *= EvaluateSpotLightConeAttenuation(Input.ToLight.z, std::cos(10.f * 3.14159265358979323846f / 180.f), std::cos(45.f * 3.14159265358979323846f / 180.f));
									Input.LightRadiance = FVector3f(5.f * Attenuation);
								}
								Expected = EvaluatePBRDirectLighting(Input);
							}
							else
							{
								FPBREnvironmentLightingInput Input;
								Input.BaseColor = {.2f, .4f, .6f};
								Input.Metallic = Metal;
								Input.Specular = .5f;
								Input.ClearCoat = ResolvedWeight;
								Input.Roughness = .6f;
								Input.NoV = std::clamp(Math::Dot(ResolvedNormal, ToView), 0.f, 1.f);
								for (uint32 C = 0; C < 3; ++C)
								{
									Input.Irradiance[C] = Half(Irradiance, C);
									Input.PrefilteredRadiance[C] = Half(Prefiltered, C);
								}
								const float X = std::clamp(Input.NoV * LutWidth - .5f, 0.f, float(LutWidth - 1));
								const float Y = std::clamp(.6f * LutHeight - .5f, 0.f, float(LutHeight - 1));
								const uint32 X0 = uint32(X), Y0 = uint32(Y), X1 = std::min(X0 + 1, LutWidth - 1), Y1 = std::min(Y0 + 1, LutHeight - 1);
								for (uint32 C = 0; C < 2; ++C)
								{
									const auto Texel = [&](uint32 A, uint32 B) { return Half(Lut, (B * LutWidth + A) * 4 + C); };
									Input.BrdfLut[C] = std::lerp(std::lerp(Texel(X0, Y0), Texel(X1, Y0), X - X0), std::lerp(Texel(X0, Y1), Texel(X1, Y1), X - X0), Y - Y0);
								}
								Input.CoatPrefilteredRadiance = Input.PrefilteredRadiance;
								const float CY = std::clamp(ResolvedRough * LutHeight - .5f, 0.f, float(LutHeight - 1));
								const uint32 CY0 = uint32(CY), CY1 = std::min(CY0 + 1, LutHeight - 1);
								for (uint32 C = 0; C < 2; ++C)
								{
									const auto Texel = [&](uint32 A, uint32 B) { return Half(Lut, (B * LutWidth + A) * 4 + C); };
									Input.CoatBrdfLut[C] = std::lerp(std::lerp(Texel(X0, CY0), Texel(X1, CY0), X - X0), std::lerp(Texel(X0, CY1), Texel(X1, CY1), X - X0), CY - CY0);
								}
								Expected = EvaluatePBREnvironmentLighting(Input);
							}
							References[Path] = Expected;
							for (uint32 C = 0; C < 3; ++C)
							{
								const float Actual = Half(Observations[Path].HDR, SampleOffset + C);
								Numerical += std::format("{},{},{},{},{},{},{},{},{}\n", LightMode, Metal, Spec, CoatR, Path, C, Expected[C], Actual, std::abs(Actual - Expected[C]));
								EXPECT_NEAR(Actual, Expected[C], std::max(.005f, .01f * std::abs(Expected[C]))) << "path " << Path << " channel " << C;
							}
							if (const auto* Directory = std::getenv("DURIN_MATERIAL_CLEARCOAT_EVIDENCE_DIR"))
							{
								ASSERT_TRUE(FFileHelper::SaveArrayToFile(Observations[Path].HDR, std::filesystem::path(Directory) / std::format("{}-metal{}-coat{}-rough{}-{}.rgba16f", ModeName, uint32(Metal), Spec, CoatR, Path ? "forward" : "deferred")));
								if (Path == 0)
								{
									const auto Stem = std::format("{}-metal{}-coat{}-rough{}", ModeName, uint32(Metal), Spec, CoatR);
									ASSERT_TRUE(FFileHelper::SaveArrayToFile(Observations[Path].ModelData, std::filesystem::path(Directory) / (Stem + "-model.rgba8")));
									ASSERT_TRUE(FFileHelper::SaveArrayToFile(Observations[Path].Normals, std::filesystem::path(Directory) / (Stem + "-normals.rgba8")));
									ASSERT_TRUE(FFileHelper::SaveArrayToFile(Observations[Path].Surface, std::filesystem::path(Directory) / (Stem + "-surface.rgba8")));
								}
							}
						}
						for (uint32 C = 0; C < 3; ++C)
							EXPECT_NEAR(Half(Observations[0].HDR, SampleOffset + C) - Half(Observations[1].HDR, SampleOffset + C), References[0][C] - References[1][C], .005f);
					}
		}
		if (const auto* Directory = std::getenv("DURIN_MATERIAL_CLEARCOAT_EVIDENCE_DIR"))
			ASSERT_TRUE(FFileHelper::SaveArrayToFile(std::as_bytes(std::span(Numerical)), std::filesystem::path(Directory) / "clearcoat.csv"));
	}
	CollectGarbage(EObjectFlags::Standalone);
	FlushRenderingCommands();
}

TEST_F(FMaterialRenderingVulkanTests, ProjectVisualizationSurvivesQueuedPackageReplacementAndCatalogReload)
{
	using namespace Durin;
	const auto Root = Testing::CreateTestFixtureDirectory("VisualizationProject");
	Testing::FScopedMountRegistryFixture DefaultMounts;
	ASSERT_TRUE(FMountPaths::InitDefaultMountPoints());
	const auto Defaults = FMountPaths::GetRegisteredMountPoints();
	std::vector<FMountPoint> Mounts(Defaults.begin(), Defaults.end());
	Mounts.push_back({.VirtualRoot = "/MaterialTests/", .Owner = EMountOwner::Test,
		.Root = Root, .bAutoScan = true, .bContentWritable = true});
	Testing::FScopedMountRegistryFixture Registry(Mounts);
	ASSERT_TRUE(Registry.IsValid()) << Registry.GetError();
	ASSERT_TRUE(RefreshAssetRegistry());
	if (!FAssetCompilingManager::Get().IsAcceptingRequests()) InitializeAssetCompilingManager();
	Testing::FEngineTestEnvironment Materials;
	ASSERT_TRUE(Materials.InitDefaultMaterials());
	Tests::FVisualizationProject Project;
	ASSERT_NO_FATAL_FAILURE(Project.Create(Root));
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	auto& Data = GetBufferVisualizationData();
	struct FCleanup { ~FCleanup() { GetBufferVisualizationData().Shutdown(); } } Cleanup;
	Tests::Inspection::FFixture Fixture;
	ASSERT_NO_FATAL_FAILURE(Fixture.Init());
	auto& Renderer = Rendering->GetRenderer();
	ASSERT_NO_FATAL_FAILURE(Tests::Inspection::VerifyProject(Renderer, Fixture));
	auto* Before = Data.GetMaterial("SurfaceMix");
	FPackageReloadRequest Request{.Packages = {Before->GetPackage()}};
	{
		auto View = Tests::Inspection::MakeView(64, 64);
		View.FeatureLevel = Fixture.Scene->GetFeatureLevel();
		ASSERT_TRUE(Data.SetVisualizationTarget(View.Settings, "SurfaceMix"));
		FSceneViewFamily QueuedFamily(&*Fixture.Scene, std::move(View));
		QueuedFamily.GetViews().front().MaterialQualityOverride = EMaterialQualityLevel::High;
		QueuedFamily.bCaptureGraph = true;
		std::optional<Tests::Water::FGeometryQualificationFrame> Frame;
		bool Rendered = false;
		FViewFamilyOutput Output;
		Output.AcquireOutput = [&](FRHICommandListImmediate& Commands) {
			Frame.emplace(Commands);
			Renderer.BeginFrame_RenderThread(Commands);
			return GDynamicRHI->RHICreateTexture(Commands,
				Tests::Inspection::TargetDesc(64, 64));
		};
		Output.FinishOutput = [&](FRHICommandListImmediate&, FRHITexture*, FSceneViewFamilyResult Result) {
			Frame.reset();
			EXPECT_EQ(Result.Result, ERenderViewResult::Success);
			Rendered = Result.GraphCapture && std::ranges::find(Result.GraphCapture->Passes,
				"Scene.PostProcessMaterial", &FRDGPassCapture::Name) != Result.GraphCapture->Passes.end();
		};
		Renderer.BeginRenderingViewFamily(std::move(QueuedFamily), std::move(Output));
		const auto Reloaded = ReloadPackages(Request).Wait();
		FlushRenderingCommands();
		EXPECT_TRUE(Rendered);
		ASSERT_TRUE(Reloaded.Succeeded());
	}
	ASSERT_NE(Data.GetMaterial("M_Mix"), Before);
	ASSERT_NO_FATAL_FAILURE(Tests::Inspection::VerifyProject(Renderer, Fixture));
	auto* Current = Data.GetMaterial("SurfaceMix");
	Project.Write("Engine.BufferVisualizationMaterials: []");
	EXPECT_FALSE(Data.Reload());
	EXPECT_EQ(Data.GetMaterial("SurfaceMix"), Current);
	Project.Write("r.ForceDebugViewModes: 2");
	EXPECT_FALSE(Data.Reload());
	EXPECT_FALSE(Data.GetMaterial("Specular"));
	Project.Write("Engine.BufferVisualizationMaterials: {}");
	ASSERT_TRUE(Data.Reload());
	EXPECT_FALSE(Data.GetMaterial("SurfaceMix"));
	EXPECT_TRUE(Data.GetMaterial("Specular"));
	Data.Shutdown();
	EXPECT_FALSE(Data.IsInitialized());
	EXPECT_FALSE(Data.GetMaterial("Specular"));
}

// Reference for two 2x reductions of a 64x64 sRGB image in display-linear space.
static float FilterTileChannel(const Durin::FByteBuffer& Pixels, int X, int Y, int C)
{
	float Sum = 0;
	for (int J = 0; J < 4; ++J)
		for (int I = 0; I < 4; ++I)
		{
			const float V = std::to_integer<int>(Pixels[((4*Y+J)*64 + 4*X+I)*4+C]) / 255.f;
			Sum += V <= .04045f ? V / 12.92f : std::pow((V+.055f)/1.055f, 2.4f);
		}
	const float V = Sum / 16;
	return V <= .0031308f ? V*12.92f : 1.055f*std::pow(V, 1.f/2.4f)-.055f;
}

TEST_F(FMaterialRenderingVulkanTests, BufferVisualizationPreservesDataAcrossDisplayAndRouteChanges)
{
	using namespace Durin;
	ASSERT_TRUE(FMountPaths::InitDefaultMountPoints());
	ASSERT_TRUE(RefreshAssetRegistry());
	if (!FAssetCompilingManager::Get().IsAcceptingRequests()) InitializeAssetCompilingManager();
	Testing::FEngineTestEnvironment Defaults;
	ASSERT_TRUE(Defaults.InitDefaultMaterials());
	auto& Data = GetBufferVisualizationData();
	struct FCleanup
	{
		~FCleanup() { GetBufferVisualizationData().Shutdown(); }
	} Cleanup;
	ASSERT_TRUE(Data.Initialize());
	Tests::Inspection::FFixture Fixture;
	ASSERT_NO_FATAL_FAILURE(Fixture.Init());
	const auto Level = Fixture.Scene->GetFeatureLevel();
	for (const auto* Name : {"Specular", "GeometricNormal", "ShadingModel", "SceneDepthWorldUnits",
		"DeviceDepth", "SceneColor", "PreTonemapHDRColor", "PostTonemapHDRColor", "FinalImage", "AmbientOcclusion"})
	{
		SCOPED_TRACE(Name);
		auto* Material = Data.GetMaterial(Name);
		ASSERT_TRUE(Material);
		Material->CacheResourceShadersForRendering(Level, EMaterialShaderPrecompileMode::Synchronous);
		for (const auto& Diagnostic : Material->GetMaterialCompileDiagnostics()) ADD_FAILURE() << Diagnostic.Message;
		ASSERT_TRUE(Material->GetGameThreadShaderMap());
	}
	auto View = Tests::Inspection::MakeView(64, 64);
	View.MaterialTimeSeconds = 0;
	auto& Renderer = Rendering->GetRenderer();
	const auto Capture = [&](const char* Name, FByteBuffer& Out, int PassCount = 1, int Reductions = 0,
		FByteBuffer* SceneOutput = nullptr) {
		SCOPED_TRACE(Name);
		const bool bOverview = std::string_view(Name) == "Overview";
		if (*Name) { ASSERT_TRUE(Data.SetVisualizationTarget(View.Settings, Name)); }
		else View.Settings.bVisualizeBuffer = false;
		FRDGCapture Graph;
		const auto Size = View.UnconstrainedViewRect.Width;
		FByteBuffer Production;
		Tests::FPassCapture Reads;
		Reads.PreDisplay = [&](auto& Builder, const auto& Inputs) {
			return Tests::AddPreDisplayReadbackPass(Builder, Inputs, nullptr, &Production);
		};
		ASSERT_EQ(RenderPreparedGeometryView(Renderer, *Fixture.Scene, View,
			Tests::Inspection::TargetDesc(Size, Size), {},
			[&](auto& Cmd, auto* Target) { Tests::Water::ReadWaterPixels(Cmd, Target, Out); },
			{.Readbacks = bOverview && !SceneOutput ? nullptr : &Reads, .OutGraph = &Graph}), ERenderViewResult::Success);
		if (SceneOutput)
		{
			ASSERT_EQ(Production.size(), Size * Size * 8u);
			*SceneOutput = Production;
			EXPECT_EQ(std::ranges::count(Graph.Passes, "Scene.AmbientOcclusion.Evaluate", &FRDGPassCapture::Name), 0);
		}
		if (bOverview)
		{
			if (!SceneOutput)
				for (const auto& Pass : Graph.Passes) EXPECT_EQ(Pass.Name.find("Readback"), std::string::npos);
			if (View.Settings.Mode.UsesDeferredSceneColor())
				EXPECT_EQ(std::ranges::count(Graph.Passes, "Scene.GBuffer", &FRDGPassCapture::Name), 1);
			for (const auto* Stage : {"Scene.MaterialHalfSize", "Scene.MaterialQuarterSize"})
				EXPECT_EQ(std::ranges::count(Graph.Passes, Stage, &FRDGPassCapture::Name), Reductions);
		}
		else ASSERT_EQ(Production.size(), Size * Size * 8u);
		ASSERT_EQ(Out.size(), Size * Size * 4u);
		EXPECT_EQ(std::ranges::count(Graph.Passes, "Scene.PostProcessMaterial", &FRDGPassCapture::Name), PassCount);
	};
	FByteBuffer Linear, Device, FarLinear, FarDevice;
	View.NearClipDistance = 0;
	View.FarClipDistance = 1;
	ASSERT_NO_FATAL_FAILURE(Capture("SceneDepthWorldUnits", Linear));
	ASSERT_NO_FATAL_FAILURE(Capture("DeviceDepth", Device));
	View.FarClipDistance = 2;
	View.ProjectionMatrix[2][2] = -.5;
	ASSERT_NO_FATAL_FAILURE(Capture("SceneDepthWorldUnits", FarLinear));
	ASSERT_NO_FATAL_FAILURE(Capture("DeviceDepth", FarDevice));
	EXPECT_EQ(Linear, FarLinear);
	EXPECT_EQ(Linear, Device);
	EXPECT_NE(Device, FarDevice);
	size_t Receivers = 0;
	for (size_t I = 0; I < Linear.size(); I += 4)
	{
		if (Linear[I] == std::byte{})
		{
			ASSERT_EQ(FarDevice[I], std::byte{});
			continue;
		}
		++Receivers;
		ASSERT_NEAR(std::to_integer<int>(Linear[I]), 188, 1);
		ASSERT_NEAR(std::to_integer<int>(FarDevice[I]), 225, 1);
	}
	EXPECT_GT(Receivers, 0u);
	EXPECT_LT(Receivers, 64u * 64u);

	FByteBuffer Specular, Model, Normal;
	ASSERT_NO_FATAL_FAILURE(Capture("Specular", Specular));
	ASSERT_NO_FATAL_FAILURE(Capture("ShadingModel", Model));
	ASSERT_NO_FATAL_FAILURE(Capture("GeometricNormal", Normal));
	for (size_t I = 0; I < Linear.size(); I += 4)
	{
		const bool Lit = Linear[I] != std::byte{};
		ASSERT_NEAR(std::to_integer<int>(Specular[I]), Lit ? 188 : 0, 1);
		ASSERT_EQ(Model[I], std::byte{});
		ASSERT_EQ(std::to_integer<int>(Model[I+1]), Lit ? 255 : 0);
		ASSERT_EQ(Model[I+2], std::byte{});
		ASSERT_NEAR(std::to_integer<int>(Normal[I]), 188, 2);
		ASSERT_NEAR(std::to_integer<int>(Normal[I+1]), 188, 2);
	}

	TStrongObjectPtr<DMaterial> Chart(NewObject<DMaterial>());
	Chart->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	FMaterialStaticProperties Properties;
	Properties.bTwoSided = true;
	Properties.ShadingModel = EMaterialShadingModel::ClearCoat;
	ASSERT_TRUE(Chart->SetStaticProperties(Properties));
	FMaterialRootInputs Root;
	Root.Get(EMaterialProperty::MP_EmissiveColor).SetConstant({.25f, .4f, .6f});
	Root.Get(EMaterialProperty::MP_Specular).SetConstant({.25f});
	Root.Get(EMaterialProperty::MP_ClearCoat).SetConstant({.5f});
	ASSERT_TRUE(Chart->SetMaterialExpressions({}, Root));
	ASSERT_TRUE(RequestMaterialRecompile(*Chart));
	FAssetCompilingManager::Get().FinishCompilationForObject(*Chart);
	ASSERT_TRUE(Chart->GetGameThreadShaderMap());
	auto* Coat = Chart->GetRenderProxy();
	auto* Standard = DMaterial::GetDefaultMaterial()->GetRenderProxy();
	EnqueueRenderCommand("InspectionChart", [&](FRHICommandListImmediate& Cmd) {
		auto Primitive = std::make_unique<Tests::FProceduralProxy>();
		Primitive->Geometry = Tests::FProceduralGeometry::Create(Cmd, 1, false);
		Primitive->Materials = {Standard, Coat};
		ASSERT_TRUE(Primitive->PublishGeometry());
		ASSERT_TRUE(FSceneInterfaceTestAccess::ReplacePrimitiveProxy(*Fixture.Scene, FPrimitiveComponentId(1), std::move(Primitive), FMatrix(1.0)));
	});
	FlushRenderingCommands();
	ASSERT_NO_FATAL_FAILURE(Capture("ShadingModel", Model));
	ASSERT_NO_FATAL_FAILURE(Capture("Specular", Specular));
	size_t Coated = 0;
	for (size_t I = 0; I < Model.size(); I += 4)
	{
		if (Model[I] == std::byte{}) continue;
		++Coated;
		for (size_t C = 0; C < 3; ++C)
		{
			ASSERT_EQ(Model[I+C], std::byte{255});
			ASSERT_NEAR(std::to_integer<int>(Specular[I+C]), 137, 2);
		}
	}
	EXPECT_GT(Coated, 0u);
	EXPECT_LT(Coated, Receivers);

	FByteBuffer Plain, Scene, Pre, Post;
	View.Settings.PostProcess.ExposureEV = -2.f;
	ASSERT_NO_FATAL_FAILURE(Capture("", Plain, 0));
	ASSERT_NO_FATAL_FAILURE(Capture("SceneColor", Scene));
	ASSERT_NO_FATAL_FAILURE(Capture("PreTonemapHDRColor", Pre));
	ASSERT_NO_FATAL_FAILURE(Capture("PostTonemapHDRColor", Post));
	EXPECT_EQ(Scene, Plain);
	EXPECT_EQ(Pre, Plain);
	EXPECT_EQ(Post, Plain);
	FByteBuffer Final;
	ASSERT_NO_FATAL_FAILURE(Capture("M_PP_FinalImage", Final));
	for (size_t I = 0; I < Plain.size(); ++I)
		if (I % 4 != 3) ASSERT_NEAR(std::to_integer<int>(Final[I]), std::to_integer<int>(Plain[I]), 1);

	// Input0 at the first HDR location precedes the production BaseColor effect.
	// Fixed inputs 2 and 3 include that effect, with exactly one display transform.
	View.Settings.PostProcess.Materials.emplace_back(*Fixture.Assets.front(), Level, EMaterialQualityLevel::High);
	FByteBuffer Processed;
	ASSERT_NO_FATAL_FAILURE(Capture("", Processed, 1));
	ASSERT_NO_FATAL_FAILURE(Capture("SceneColor", Scene, 2));
	ASSERT_NO_FATAL_FAILURE(Capture("PreTonemapHDRColor", Pre, 2));
	ASSERT_NO_FATAL_FAILURE(Capture("PostTonemapHDRColor", Post, 2));
	EXPECT_NE(Plain, Processed);
	EXPECT_EQ(Scene, Plain);
	EXPECT_EQ(Pre, Processed);
	EXPECT_EQ(Post, Processed);

	FByteBuffer Grid;
	ASSERT_NO_FATAL_FAILURE(Capture("Overview", Grid, 12, 11));
	EXPECT_NE(Grid, Processed);
	Data.SetCurrentOverviewMaterialNames("");
	ASSERT_NO_FATAL_FAILURE(Capture("Overview", Grid, 1));
	EXPECT_EQ(Grid, Processed);
	Data.SetCurrentOverviewMaterialNames("Specular,SceneColor,PreTonemapHDRColor,PostTonemapHDRColor,"
		"SceneColor,M_PP_Specular,PostTonemapHDRColor,PreTonemapHDRColor,"
		"PreTonemapHDRColor,PostTonemapHDRColor,Specular,SceneColor,"
		"PostTonemapHDRColor,PreTonemapHDRColor,SceneColor,Specular,DeviceDepth");
	ASSERT_NO_FATAL_FAILURE(Capture("Overview", Grid, 5, 4));
	const FByteBuffer* Singles[] = {&Specular, &Scene, &Pre, &Post};
	for (int Slot = 0; Slot < 16; ++Slot)
	{
		const auto& Single = *Singles[(Slot / 4) ^ (Slot % 4)];
		for (int Y = 1; Y < 15; ++Y)
			for (int X = 1; X < 15; ++X)
				for (int C = 0; C < 3; ++C)
				{
					const float Expected = FilterTileChannel(Single, X, Y, C);
					const auto Offset = ((Slot/4*16+Y)*64 + Slot%4*16+X)*4+C;
					ASSERT_NEAR(std::to_integer<int>(Grid[Offset]), Expected * 255, 2) << Slot << " " << X << " " << Y;
				}
	}

	View.Settings.PostProcess.ExposureEV = 3.f;
	View.Settings.PostProcess.bEnableFXAA = true;
	View.Settings.PostProcess.bEnableBloom = true;
	View.Settings.DirectionalShadow.DiagnosticMode = EDirectionalShadowDiagnosticMode::ContactShadowContribution;
	View.EditorGrid.bVisible = true;
	FByteBuffer Selected;
	ASSERT_NO_FATAL_FAILURE(Capture("Specular", Selected, 2));
	EXPECT_EQ(Selected, Specular);
	View.Settings.PostProcess.Materials.clear();
	View.Settings.Mode.RasterMode = ERasterMode::Wireframe;
	FByteBuffer Missing;
	ASSERT_NO_FATAL_FAILURE(Capture("Specular", Missing, 0));
	EXPECT_FALSE(Data.GetUnavailableReason(View.Settings).empty());
	for (size_t I = 0; I < Missing.size(); I += 4)
	{
		ASSERT_EQ(Missing[I], std::byte{255});
		ASSERT_EQ(Missing[I+1], std::byte{});
		ASSERT_EQ(Missing[I+2], std::byte{255});
	}
	Data.SetCurrentOverviewMaterialNames(",Specular");
	ASSERT_NO_FATAL_FAILURE(Capture("Overview", Grid, 0, 1));
	const auto Pink = (8 * 64 + 24) * 4;
	EXPECT_EQ(Grid[Pink], std::byte{255});
	EXPECT_EQ(Grid[Pink+1], std::byte{});
	EXPECT_EQ(Grid[Pink+2], std::byte{255});
	View = Tests::Inspection::MakeView(80, 80);
	FByteBuffer Resized, Restored;
	ASSERT_NO_FATAL_FAILURE(Capture("", Resized, 0));
	ASSERT_NO_FATAL_FAILURE(Capture("Specular", Selected));
	EXPECT_NE(Selected, Resized);
	ASSERT_NO_FATAL_FAILURE(Capture("", Restored, 0));
	EXPECT_EQ(Restored, Resized);

	// Visualizing disabled AO must leave production lighting unchanged.
	View.Settings.AmbientOcclusion.bEnabled = false;
	FByteBuffer Reference, Mixed, AO;
	ASSERT_NO_FATAL_FAILURE(Capture("AmbientOcclusion", AO, 1, 0, &Reference));
	EXPECT_TRUE(std::ranges::all_of(AO, [](auto Byte) { return Byte == std::byte{255}; }));
	Data.SetCurrentOverviewMaterialNames("WorldNormal,,,AmbientOcclusion,,,,,WorldNormal");
	View.Settings.DirectionalShadow.DiagnosticMode = EDirectionalShadowDiagnosticMode::Classification;
	View.Settings.VolumetricCloud.DebugMode = EVolumetricCloudDebugMode::Radiance;
	ASSERT_NO_FATAL_FAILURE(Capture("Overview", Grid, 2, 2, &Mixed));
	EXPECT_EQ(Reference, Mixed);
	EXPECT_EQ(View.Settings.DirectionalShadow.DiagnosticMode, EDirectionalShadowDiagnosticMode::Classification);
	EXPECT_EQ(View.Settings.VolumetricCloud.DebugMode, EVolumetricCloudDebugMode::Radiance);
	for (int Y = 1; Y < 19; ++Y)
		for (int X = 1; X < 19; ++X)
		{
			const auto Offset = (Y * 80 + X) * 4;
			ASSERT_EQ(Grid[Offset], Grid[Offset + 40 * 80 * 4]);
			ASSERT_EQ(Grid[Offset + 60 * 4], std::byte{255});
		}
	View.Settings.Mode.RasterMode = ERasterMode::Wireframe;
	ASSERT_NO_FATAL_FAILURE(Capture("AmbientOcclusion", Grid, 0));
	EXPECT_FALSE(Data.GetUnavailableReason(View.Settings).empty());
	EXPECT_EQ(Grid[0], std::byte{255});
	EXPECT_EQ(Grid[1], std::byte{});
	EXPECT_EQ(Grid[2], std::byte{255});
	View = Tests::Inspection::MakeView(80, 80);

	// Simulate a pending render resource after the game-thread selection.
	auto* Asset = Data.GetMaterial("DeviceDepth");
	auto* Proxy = Asset->GetRenderProxy();
	const auto Map = Asset->GetGameThreadShaderMap();
	Testing::QueueTestShaderMap(*Proxy, nullptr, {}, true);
	FByteBuffer Pending;
	Capture("DeviceDepth", Pending, 0);
	Data.SetCurrentOverviewMaterialNames("DeviceDepth,,Specular");
	Capture("Overview", Grid, 1, 1);
	Testing::QueueTestShaderMap(*Proxy, nullptr, {}, false);
	FByteBuffer Failed;
	Capture("Overview", Failed, 1, 1);
	EXPECT_EQ(Failed, Grid);
	Testing::QueueTestShaderMap(*Proxy, Map, Asset->GetStaticProperties());
	FlushRenderingCommands();
	EXPECT_EQ(Pending, Resized);
	ASSERT_EQ(Grid.size(), Resized.size());
	EXPECT_NE(Grid, Resized);
	for (int Y = 0; Y < 80; ++Y)
		for (int X = 0; X < 80; ++X)
			if (Y >= 20 || X < 40 || X >= 60)
				for (int C = 0; C < 4; ++C)
					ASSERT_EQ(Grid[(Y*80+X)*4+C], Resized[(Y*80+X)*4+C]);
}

TEST_F(FMaterialRenderingVulkanTests, BufferVisualizationResolvesIndependentViews)
{
	using namespace Durin;
	ASSERT_TRUE(FMountPaths::InitDefaultMountPoints());
	ASSERT_TRUE(RefreshAssetRegistry());
	if (!FAssetCompilingManager::Get().IsAcceptingRequests()) InitializeAssetCompilingManager();
	Testing::FEngineTestEnvironment Defaults;
	ASSERT_TRUE(Defaults.InitDefaultMaterials());
	auto& Data = GetBufferVisualizationData();
	struct FCleanup
	{
		~FCleanup() { GetBufferVisualizationData().Shutdown(); }
	} Cleanup;
	ASSERT_TRUE(Data.Initialize());
	struct FIterator
	{
		std::vector<FName> Names;
		void ProcessValue(FName Name, DMaterialInterface*, const std::string&) { Names.push_back(Name); }
	} Iterator;
	Data.IterateOverAvailableMaterials(Iterator);
	EXPECT_EQ(Iterator.Names, (std::vector<FName>{"BaseColor", "WorldNormal", "Roughness", "Metallic", "SceneDepth", "MaterialAO",
		"Specular", "GeometricNormal", "ShadingModel", "SceneDepthWorldUnits", "DeviceDepth", "SceneColor",
		"PreTonemapHDRColor", "PostTonemapHDRColor", "FinalImage", "AmbientOcclusion"}));
	ASSERT_EQ(Data.GetOverviewMaterials().size(), 16u);
	EXPECT_EQ(Data.GetOverviewMaterials()[9], FName("AmbientOcclusion"));
	EXPECT_EQ(Data.GetOverviewMaterials()[12], FName("SceneDepth"));
	EXPECT_EQ(Data.GetRecord("WorldNormal"), Data.GetRecord("M_PP_WorldNormal"));
	EXPECT_EQ(Data.GetMaterialDisplayName("M_PP_WorldNormal"), "World Normal");
	EXPECT_TRUE(Data.GetRecord("WorldNormal")->bEnableOnMobile);
	EXPECT_FALSE(Data.GetRecord("WorldNormal")->bApplyAutoExposure);
	EXPECT_EQ(Data.GetRecord("SceneDepth")->InspectionTarget, FName("SceneDepthWorldUnits"));
	EXPECT_EQ(Data.GetRecord("M_PP_WorldNormal")->DecodePixel({0.f, .5f, 1.f, .25f}), FVector4f(-1, 0, 1, .25f));

	FYamlDocument Config;
	ASSERT_TRUE(Config.Parse(R"(
Engine.BufferVisualizationMaterials:
  Test: {Material: /Engine/BufferVisualization/M_PP_BaseColor.M_PP_BaseColor, ApplyAutoExposure: true, EnableOnMobile: false}
  Test: {Material: /Engine/BufferVisualization/M_PP_Metallic.M_PP_Metallic}
  Alias: {Material: /Engine/BufferVisualization/M_PP_BaseColor.M_PP_BaseColor}
  M_PP_BaseColor: {Material: /Engine/BufferVisualization/M_PP_Metallic.M_PP_Metallic}
  Overview: {Material: /Engine/BufferVisualization/M_PP_Metallic.M_PP_Metallic}
  Hidden: {Material: /Engine/BufferVisualization/M_PP_Metallic.M_PP_Metallic, Display: false}
  Gated: {Material: /Engine/BufferVisualization/M_PP_Metallic.M_PP_Metallic, Display: r.ShowTest}
  Surface: {Material: /Engine/Materials/DefaultMaterial.DefaultMaterial}
r.ShowTest: false
)"));
	FBufferVisualizationData Local;
	ASSERT_TRUE(Local.Initialize(Config.GetRootView()));
	EXPECT_EQ(Local.GetMaterial("Test"), Data.GetMaterial("BaseColor"));
	EXPECT_TRUE(Local.GetRecord("Test")->bApplyAutoExposure);
	EXPECT_EQ(Local.GetRecord("Test")->InspectionTarget, FName("Test"));
	EXPECT_TRUE(Local.GetRecord("Test")->Units.empty());
	EXPECT_EQ(Local.GetRecord("Test")->DecodePixel({0.f, .5f, 1.f, .25f}), FVector4f(0, .5f, 1, .25f));
	EXPECT_FALSE(Local.GetRecord("Test")->bEnableOnMobile);
	Iterator.Names.clear();
	Local.IterateOverAvailableMaterials(Iterator);
	ASSERT_FALSE(Iterator.Names.empty());
	EXPECT_EQ(Iterator.Names.front(), FName("Test"));
	EXPECT_EQ(std::ranges::count_if(Iterator.Names, [&](FName Name) { return Local.GetMaterial(Name) != nullptr; }), 1);

	Tests::Inspection::FFixture Fixture;
	ASSERT_NO_FATAL_FAILURE(Fixture.Init());
	// These captures use additional materials beyond the fixture's inspection set.
	for (const auto* Name : {"PreTonemapHDRColor", "PostTonemapHDRColor", "SceneDepthWorldUnits", "SceneColor", "Specular"})
	{
		auto* Material = Data.GetMaterial(Name);
		ASSERT_TRUE(Material) << Name;
		Material->CacheResourceShadersForRendering(Fixture.Scene->GetFeatureLevel(), EMaterialShaderPrecompileMode::Synchronous);
		ASSERT_TRUE(Material->GetGameThreadShaderMap()) << Name;
	}
	FSceneView Snapshot;
	Snapshot.FeatureLevel = Fixture.Scene->GetFeatureLevel();
	Snapshot.MaterialQualityOverride = EMaterialQualityLevel::High;
	ASSERT_TRUE(Data.SetVisualizationTarget(Snapshot.Settings, "Overview"));
	Snapshot.ConfigureBufferVisualizationSettings();
	Data.SetCurrentOverviewMaterialNames(" SceneDepth, ,M_PP_WorldNormal");
	const auto& Visualization = Snapshot.GetBufferVisualizationSettings();
	ASSERT_EQ(Visualization.OverviewSlotCount, 16u);
	ASSERT_GE(Visualization.Materials.size(), 4u);
	EXPECT_EQ(Visualization.Materials[3].Name, FName("WorldNormal"));
	EXPECT_EQ(Visualization.Materials[3].OverviewSlots, std::vector<size_t>{3});
	EXPECT_EQ(Visualization.Materials.size(), 11u);
	Snapshot.ConfigureBufferVisualizationSettings();
	ASSERT_EQ(Visualization.OverviewSlotCount, 3u);
	ASSERT_EQ(Visualization.Materials.size(), 2u);
	EXPECT_EQ(Visualization.Materials[0].OverviewSlots, std::vector<size_t>{0});
	EXPECT_EQ(Visualization.Materials[1].OverviewSlots, std::vector<size_t>{2});
	EXPECT_EQ(Visualization.Materials[0].Material, Fixture.Proxies[4]);
	EXPECT_EQ(Visualization.Materials[1].Material, Fixture.Proxies[1]);
	Snapshot.Settings.CurrentBufferVisualizationMode = "Retired";
	Snapshot.ConfigureBufferVisualizationSettings();
	EXPECT_FALSE(Snapshot.Settings.bVisualizeBuffer);
	EXPECT_TRUE(Visualization.Materials.empty());
	EXPECT_EQ(Visualization.OverviewSlotCount, 0u);

	auto& Renderer = Rendering->GetRenderer();
	struct FResult
	{
		FByteBuffer Image;
		size_t Passes = 0, Resources = 0;
		uint64 Frame = 0;
	};
	const auto Render = [&](bool Left, bool Right, FResult& Out, bool Overview = false,
		std::shared_ptr<FBufferVisualizationCapture> Capture = {}, uint32 Size = 64, FVector2f Range = {0, 1},
		const char* RightTarget = " SceneDepth ", float EV = 0.f) {
		FSceneViewFamily Family;
		Family.Scene = &*Fixture.Scene;
		Family.bCaptureGraph = true;
		for (int I = 0; I < 2; ++I)
		{
			auto Eye = Overview ? Tests::Inspection::MakeView(Size - 1, Size - 3) : Tests::Inspection::MakeView(Size, Size);
			Eye.ViewFamily = &Family;
			Eye.UnconstrainedViewRect.X = I * Size;
			Eye.MaterialTimeSeconds = 0;
			ASSERT_TRUE(Data.SetVisualizationTarget(Eye.Settings, Overview ? "Overview" : I ? RightTarget : "M_PP_WorldNormal"));
			EXPECT_FALSE(Data.SetVisualizationTarget(Eye.Settings, "Missing"));
			Eye.Settings.bVisualizeBuffer = I ? Right : Left;
			if (I)
			{
				Eye.Settings.BufferCapture = Capture;
				Eye.Settings.BufferVisualizationRange = Range;
				Eye.Settings.PostProcess.ExposureEV = EV;
			}
			AddSceneView(std::move(Eye));
		}
		for (auto& View : Family.GetViews()) View.ResolvePostProcessMaterials_GameThread();
		EnqueueRenderCommand("InspectViewPair", [&](FRHICommandListImmediate& Commands) {
			auto Target = GDynamicRHI->RHICreateTexture(Commands, Tests::Inspection::TargetDesc(2 * Size, Size));
			ASSERT_TRUE(Target);
			Family.GetViews().back().Settings.BufferCapture.reset();
			ASSERT_TRUE(Tests::PrepareQualificationView(Renderer, Commands, Family, Target));
			Family.GetViews().back().Settings.BufferCapture = Capture;
			FGeometryQualificationFrame Frame(Commands);
			Out.Frame = GRenderFrameCounterRenderThread;
			const auto Result = Renderer.RenderViewFamily_RenderThread(Commands, Family, Target);
			ASSERT_EQ(Result.Result, ERenderViewResult::Success);
			ASSERT_TRUE(Result.GraphCapture);
			const auto& Graph = *Result.GraphCapture;
			EXPECT_EQ(std::ranges::count(Graph.Passes, "View[1]/Scene.BufferReadback", &FRDGPassCapture::Name), Capture ? 2 : 0);
			if (Right && std::string_view(RightTarget) == "Overview")
				for (const auto* Stage : {"View[1]/Scene.MaterialHalfSize", "View[1]/Scene.MaterialQuarterSize"})
					EXPECT_EQ(std::ranges::count(Graph.Passes, Stage, &FRDGPassCapture::Name), 1);
			Out.Passes = Graph.Passes.size();
			Out.Resources = Graph.Resources.size();
			for (int I = 0; I < 2; ++I)
				EXPECT_EQ(std::ranges::count(Graph.Passes, std::format("View[{}]/Scene.PostProcessMaterial", I),
					&FRDGPassCapture::Name), I && Capture ? 2 : int(I ? Right : Left));
			Tests::Water::ReadWaterPixels(Commands, Target, Out.Image);
		});
		FlushRenderingCommands();
		ASSERT_EQ(Out.Image.size(), 2u * Size * Size * 4);
	};
	FResult Plain, Both, Single, Restored;
	ASSERT_NO_FATAL_FAILURE(Render(false, false, Plain));
	ASSERT_NO_FATAL_FAILURE(Render(true, true, Both));
	ASSERT_NO_FATAL_FAILURE(Render(true, false, Single));
	ASSERT_NO_FATAL_FAILURE(Render(false, false, Restored));
	EXPECT_EQ(Plain.Image, Restored.Image);
	EXPECT_EQ(Plain.Passes, Restored.Passes);
	EXPECT_EQ(Plain.Resources, Restored.Resources);
	EXPECT_EQ(Single.Passes, Plain.Passes + 1);
	EXPECT_EQ(Single.Resources, Plain.Resources + 1);
	EXPECT_EQ(Both.Passes, Plain.Passes + 2);
	EXPECT_EQ(Both.Resources, Plain.Resources + 2);
	EXPECT_NE(Plain.Image, Single.Image);
	EXPECT_NE(Both.Image, Single.Image);
	bool SawPlane = false;
	for (size_t I = 0; I < Single.Image.size(); ++I)
	{
		const bool Left = I % 512 < 256;
		ASSERT_EQ(Single.Image[I], (Left ? Both : Plain).Image[I]) << I;
		if (I % 4 == 3) continue;
		const int Value = std::to_integer<uint8>(Both.Image[I]);
		// Background normals encode 0.5. Plane depth encodes 0.5 / 100 in sRGB.
		if (Left && I < 256) ASSERT_NEAR(Value, 188, 1);
		if (!Left && Value)
		{
			ASSERT_NEAR(Value, 16, 1);
			SawPlane = true;
		}
	}
	EXPECT_TRUE(SawPlane);

	// Both views use identical input with different origins. Compare every tile and gap.
	Data.SetCurrentOverviewMaterialNames("WorldNormal,,,,,,,,,,,,,,,WorldNormal");
	FResult Pair, RightOnly;
	ASSERT_NO_FATAL_FAILURE(Render(true, true, Pair, true));
	ASSERT_NO_FATAL_FAILURE(Render(false, true, RightOnly, true));
	EXPECT_NE(Pair.Image, RightOnly.Image);
	for (int Y = 0; Y < 61; ++Y)
		for (int X = 0; X < 63*4; ++X)
		{
			const auto Offset = Y*512 + X;
			ASSERT_EQ(Pair.Image[Offset], Pair.Image[Offset+256]) << X << " " << Y;
			ASSERT_EQ(Pair.Image[Offset+256], RightOnly.Image[Offset+256]);
		}

	using Tests::Inspection::Wait;
	FResult Adjusted;
	ASSERT_NO_FATAL_FAILURE(Render(true, true, Adjusted, true, {}, 64, {.5f, 1.f}));
	EXPECT_NE(Adjusted.Image, Pair.Image);
	for (uint32 Y = 0; Y < 64; ++Y)
		EXPECT_EQ(std::memcmp(Adjusted.Image.data() + Y * 512, Pair.Image.data() + Y * 512, 256), 0);
	FBufferCaptureRequest Request{.Targets = {"WorldNormal", "SceneDepthWorldUnits", "M_PP_WorldNormal"}};
	auto Raw = std::make_shared<FBufferVisualizationCapture>(Request);
	FResult Captured;
	auto Tone = std::make_shared<FBufferVisualizationCapture>(
		FBufferCaptureRequest{.Targets = {"PreTonemapHDRColor", "PostTonemapHDRColor"}});
	ASSERT_NO_FATAL_FAILURE(Render(false, false, Captured, false, Tone));
	ASSERT_EQ(Wait(Tone), EBufferCaptureState::Complete) << Tone->GetResult().Error;
	EXPECT_EQ(Plain.Image, Captured.Image);
	ASSERT_NO_FATAL_FAILURE(Render(true, true, Captured, true, Raw));
	ASSERT_EQ(Wait(Raw), EBufferCaptureState::Complete) << Raw->GetResult().Error;
	const auto& Batch = Raw->GetResult();
	ASSERT_EQ(Batch.Images.size(), 3u);
	EXPECT_EQ(Batch.Frame, Captured.Frame);
	EXPECT_EQ(Batch.ViewIndex, 1u);
	EXPECT_EQ(Captured.Image, Pair.Image);
	EXPECT_EQ(Batch.Width, 63u);
	EXPECT_EQ(Batch.Height, 61u);
	EXPECT_EQ(Batch.Images[0].Name, FName("WorldNormal"));
	EXPECT_EQ(Batch.Images[1].Name, FName("SceneDepthWorldUnits"));
	EXPECT_EQ(Batch.Images[2].Name, Batch.Images[0].Name);
	EXPECT_EQ(Batch.Images[0].Pixels, Batch.Images[2].Pixels);
	ASSERT_EQ(Batch.Images[1].Pixels.size(), 63u * 61 * 16);
	const auto Read = [](const FByteBuffer& Data, size_t Offset) {
		float Value;
		std::memcpy(&Value, Data.data() + Offset * 16, sizeof(Value));
		return Value;
	};
	EXPECT_FLOAT_EQ(Read(Batch.Images[0].Pixels, 0), .5f);
	size_t Hit = 0;
	while (Hit < 63 * 61 && Read(Batch.Images[1].Pixels, Hit) == 0.f) ++Hit;
	ASSERT_LT(Hit, 63 * 61);
	EXPECT_NEAR(Read(Batch.Images[1].Pixels, Hit), .5f, .001f);
	Request.Pixel = FIntPoint{int32(Hit % 63), int32(Hit / 63)};
	auto Pixel = std::make_shared<FBufferVisualizationCapture>(Request);
	ASSERT_NO_FATAL_FAILURE(Render(false, false, Captured, true, Pixel));
	ASSERT_EQ(Wait(Pixel), EBufferCaptureState::Complete) << Pixel->GetResult().Error;
	ASSERT_EQ(Pixel->GetResult().Images[1].Pixels.size(), 16u);
	EXPECT_FLOAT_EQ(Read(Pixel->GetResult().Images[1].Pixels, 0), Read(Batch.Images[1].Pixels, Hit));
	Request.Pixel.reset();
	Request.Directory = std::filesystem::current_path() / "BufferVisualization";
	Request.Output = EBufferCaptureOutput::PNG;
	auto PNG = std::make_shared<FBufferVisualizationCapture>(Request);
	ASSERT_NO_FATAL_FAILURE(Render(false, false, Captured, true, PNG));
	ASSERT_EQ(Wait(PNG), EBufferCaptureState::Complete) << PNG->GetResult().Error;
	const auto File = PNG->GetResult().Images.front().File;
	auto Decoded = Image::DecodeImageFromFile(File.string());
	ASSERT_TRUE(Decoded);
	EXPECT_EQ(Decoded->Width, 63u);
	EXPECT_NEAR(std::to_integer<int>(Decoded->Pixels[0]), 188, 1);
	// Compare the right view at full resolution with the first tile and its PNG.
	Data.SetCurrentOverviewMaterialNames("SceneColor,,M_PP_SceneColor");
	for (float EV : {-2.f, 3.f})
	{
		const FVector2f Range{0.f, 2.f};
		auto Export = Request;
		Export.Targets = {"M_PP_SceneColor", "Specular", "SceneColor"};
		auto Images = std::make_shared<FBufferVisualizationCapture>(Export);
		FResult SingleColor, Tiles;
		ASSERT_NO_FATAL_FAILURE(Render(false, true, SingleColor, false, {}, 64, Range, "SceneColor", EV));
		ASSERT_NO_FATAL_FAILURE(Render(false, true, Tiles, false, Images, 64, Range, "Overview", EV));
		ASSERT_EQ(Wait(Images), EBufferCaptureState::Complete) << Images->GetResult().Error;
		auto Color = Image::DecodeImageFromFile(Images->GetResult().Images.front().File.string());
		ASSERT_TRUE(Color);
		ASSERT_EQ(Color->Pixels.size(), 64u * 64 * 4);
		for (int Y = 0; Y < 64; ++Y)
			for (int X = 0; X < 64; ++X)
				for (int C = 0; C < 3; ++C)
					ASSERT_NEAR(std::to_integer<int>(Color->Pixels[(Y*64+X)*4+C]),
						std::to_integer<int>(SingleColor.Image[(Y*128+64+X)*4+C]), 2);
		for (int Y = 1; Y < 15; ++Y)
			for (int X = 1; X < 15; ++X)
				for (int C = 0; C < 3; ++C)
				{
					const auto Offset = (Y*128+64+X)*4+C;
					EXPECT_EQ(Tiles.Image[Offset], Tiles.Image[Offset+32*4]);
					const float Expected = FilterTileChannel(Color->Pixels, X, Y, C);
					ASSERT_NEAR(std::to_integer<int>(Tiles.Image[Offset]), Expected * 255, 2);
				}
	}
	Request.Output = EBufferCaptureOutput::LinearPFM;
	auto Linear = std::make_shared<FBufferVisualizationCapture>(Request);
	ASSERT_NO_FATAL_FAILURE(Render(false, false, Captured, true, Linear));
	ASSERT_EQ(Wait(Linear), EBufferCaptureState::Complete) << Linear->GetResult().Error;
	const auto PFM = FFileHelper::LoadFileToArray(Linear->GetResult().Images[1].File);
	ASSERT_TRUE(PFM);
	EXPECT_EQ(PFM->size(), 63u * 61 * 12 + std::string_view("PF\n63 61\n-1.0\n").size());
	Request.Directory = File;
	auto Failed = std::make_shared<FBufferVisualizationCapture>(Request);
	ASSERT_NO_FATAL_FAILURE(Render(false, false, Captured, true, Failed));
	EXPECT_EQ(Wait(Failed), EBufferCaptureState::Failed);
	EXPECT_FALSE(Failed->GetResult().Error.empty());
	auto Canceled = std::make_shared<FBufferVisualizationCapture>(Request);
	Canceled->Begin({.Width = 1, .Height = 1, .Images = {{FName("WorldNormal")}}});
	Canceled->Cancel();
	Canceled->Receive({0}, FByteBuffer(16));
	EXPECT_EQ(Canceled->GetState(), EBufferCaptureState::Canceled);

	// An invalid submission must not leave the caller waiting for a future frame.
	auto Rejected = std::make_shared<FBufferVisualizationCapture>(Request);
	FSceneViewFamily InvalidFamily;
	auto InvalidView = Tests::Inspection::MakeView(64, 64);
	InvalidView.ViewFamily = &InvalidFamily;
	InvalidView.Settings.BufferCapture = Rejected;
	AddSceneView(std::move(InvalidView));
	EnqueueRenderCommand("RejectCapture", [&](FRHICommandListImmediate& Commands) {
		(void)Renderer.RenderViewFamily_RenderThread(Commands, InvalidFamily, nullptr);
	});
	FlushRenderingCommands();
	EXPECT_EQ(Rejected->GetState(), EBufferCaptureState::Failed);

	// More slots than a UI grid still issue only two unique material readbacks.
	Request.Output = EBufferCaptureOutput::Pipe;
	Request.Targets.resize(17, "WorldNormal");
	auto Large = std::make_shared<FBufferVisualizationCapture>(Request);
	ASSERT_NO_FATAL_FAILURE(Render(false, false, Captured, false, Large, 384));
	ASSERT_EQ(Wait(Large), EBufferCaptureState::Complete) << Large->GetResult().Error;
	const auto& Images = Large->GetResult().Images;
	ASSERT_EQ(Images.size(), 17u);
	ASSERT_EQ(Images.front().Pixels.size(), 384u * 384u * 16);
	EXPECT_EQ(Images.front().Pixels, Images.back().Pixels);
	EXPECT_FLOAT_EQ(Read(Images.back().Pixels, 0), .5f);
}

TEST_F(FMaterialRenderingVulkanTests, InspectionGraphsReadOneDeferredViewIndependently)
{
	using namespace Durin;
	ASSERT_TRUE(FMountPaths::InitDefaultMountPoints());
	ASSERT_TRUE(RefreshAssetRegistry());
	if (!FAssetCompilingManager::Get().IsAcceptingRequests()) InitializeAssetCompilingManager();
	Testing::FEngineTestEnvironment Defaults;
	ASSERT_TRUE(Defaults.InitDefaultMaterials());
	Tests::Inspection::FFixture Fixture;
	ASSERT_NO_FATAL_FAILURE(Fixture.Init());
	ASSERT_NO_FATAL_FAILURE(Tests::Inspection::Verify(Rendering->GetRenderer(), Fixture));

	// Toggle BaseColor in the production chain at the same origin and exposure.
	TStrongObjectPtr<DWorld> World(NewObject<DWorld>());
	ASSERT_TRUE(World->InitWorld());
	auto* Volume = World->SpawnActor<APostProcessVolume>();
	ASSERT_TRUE(Volume);
	Volume->SetUnbound(true);
	Volume->AddOrUpdateBlendable(Fixture.Assets.front().Get());
	auto View = Tests::Inspection::MakeView(64, 64);
	View.Settings.PostProcess.ExposureEV = 0.f;
	View.PostProcessWorld = World.Get();
	const auto ShaderMap = Fixture.Assets.front()->GetGameThreadShaderMap();
	ASSERT_TRUE(ShaderMap);
	FByteBuffer Baseline;
	for (const bool Enabled : {false, true, true, false})
	{
		Volume->bEnabled = Enabled;
		FRDGCapture Graph;
		FByteBuffer Pixels;
		ASSERT_EQ(RenderPreparedGeometryView(Rendering->GetRenderer(), *Fixture.Scene, View,
			Tests::Inspection::TargetDesc(64, 64), {},
			[&](auto& Cmd, auto* Target) { Tests::Water::ReadWaterPixels(Cmd, Target, Pixels); },
			{.OutGraph = &Graph}), ERenderViewResult::Success);
		EXPECT_EQ(std::ranges::count(Graph.Passes, "Scene.PostProcessMaterial", &FRDGPassCapture::Name), Enabled ? 1 : 0);
		EXPECT_FALSE(Fixture.Assets.front()->IsCompiling());
		EXPECT_EQ(Fixture.Assets.front()->GetGameThreadShaderMap(), ShaderMap);
		ASSERT_EQ(Pixels.size(), 64u * 64 * 4);
		if (Baseline.empty()) Baseline = std::move(Pixels);
		else EXPECT_EQ(Pixels != Baseline, Enabled);
	}
	TStrongObjectPtr<DMaterial> Parent(NewObject<DMaterial>());
	ASSERT_NO_FATAL_FAILURE(Tests::BuildFadeMaterial(Parent.Get()));
	FAssetCompilingManager::Get().FinishCompilationForObject(*Parent);
	FPostProcessSettings Camera;
	for (int I = 0; I < 2; ++I)
	{
		auto* Local = World->SpawnActor<APostProcessVolume>();
		ASSERT_TRUE(Local);
		ASSERT_TRUE(Local->GetBox()->SetBoxHalfExtent({1., 1., 1.}));
		Local->SetPriority(float(I));
		auto* Instance = DMaterialInstanceDynamic::Create(Parent.Get());
		ASSERT_TRUE(Instance);
		ASSERT_TRUE(Instance->SetScalarParameterValue("Amount", 1.f));
		ASSERT_TRUE(Instance->SetVectorParameterValue("Tint", FVector3(I == 0, I == 1, 0)));
		Local->AddOrUpdateBlendable(Instance, I ? .5f : .25f);
		if (!I) Camera.AddBlendable(Instance, .25f);
	}
	ASSERT_NO_FATAL_FAILURE(Tests::VerifyVolumeTrack(Rendering->GetRenderer(), Fixture, *World, Camera));
	auto Properties = Parent->GetStaticProperties();
	Properties.bIsBlendable = false;
	ASSERT_TRUE(Parent->SetStaticProperties(Properties));
	ASSERT_NO_FATAL_FAILURE(Tests::VerifyVolumeTrack(Rendering->GetRenderer(), Fixture, *World, Camera, true));
	if (const auto* Directory = std::getenv("DURIN_BUFFER_VISUALIZATION_EVIDENCE_DIR"))
	{
		struct FCleanup { ~FCleanup() { GetBufferVisualizationData().Shutdown(); } } Cleanup;
		Tests::Inspection::Measure(Rendering->GetRenderer(), Fixture, Directory, true);
	}
	if (const auto* Directory = std::getenv("DURIN_INSPECTION_EVIDENCE_DIR"))
		Tests::Inspection::Measure(Rendering->GetRenderer(), Fixture, Directory);
}

TEST_F(FMaterialRenderingVulkanTests, PostProcessMaterialsRunBeforeDisplayMappingAndBypassFailedOrDiagnosticSlots)
{
	using namespace Durin;
	using namespace Durin::Tests;
	ASSERT_TRUE(FMountPaths::InitDefaultMountPoints()); ASSERT_TRUE(Durin::RefreshAssetRegistry());
	auto& Renderer = Rendering->GetRenderer();
	{
		using Id = EMaterialSceneTextureId;
		constexpr std::array Sources{Id::PostProcessInput0, Id::PostProcessInput0, Id::SceneDepth,
			Id::PostProcessInput2, Id::PostProcessInput3, Id::PostProcessInput0};
		std::array<std::shared_ptr<const FMaterialShaderMap>, Sources.size()> Programs;
		for (uint32 Mode = 0; Mode < Programs.size(); ++Mode)
		{
			using Type = EMaterialProgramValueType;
			MIR::FCompilerInput Input; Input.IR.Domain = EMaterialDomain::PostProcess;
			Input.StaticProperties.ShadingModel = EMaterialShadingModel::Unlit;
			ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input.Environment));
			Input.IR.Nodes = {
				{.Instruction=MIR::EExternal::ScreenPosition, .ResultType=Type::Float2, .LegalStages=EMaterialEvaluationStage::Pixel},
				{.Instruction=MIR::FSceneTextureRead{
						Sources[Mode],
						Mode == 2 ? EMaterialSceneTextureFilter::Point : EMaterialSceneTextureFilter::Linear, Mode == 2 ? MIR::ESceneTexture::SceneDepth : MIR::ESceneTexture::SceneTexture}, .ResultType=Mode == 2 ? Type::Float3 : Type::Float4,
					.LegalStages=EMaterialEvaluationStage::Pixel, .Inputs={0}}};
			uint32 Color = 1;
			if (Mode != 2)
			{
				Color = 2; Input.IR.Nodes.push_back({.Instruction=MIR::FSwizzle{3,{0,1,2}}, .ResultType=Type::Float3,
					.LegalStages=EMaterialEvaluationStage::Pixel, .Inputs={1}});
				if (Mode == 1)
				{
					Input.IR.Nodes.push_back({.Instruction=MIR::FConstant{FMaterialProgramLiteral{.5f,1.f,2.f}}, .ResultType=Type::Float3});
					Color=4; Input.IR.Nodes.push_back({.Instruction=MIR::FOperator{MIR::EOperator::Multiply}, .ResultType=Type::Float3, .LegalStages=EMaterialEvaluationStage::Pixel, .Inputs={2,3}});
				}
			}
			auto& Root=Input.IR.GetAttribute(EMaterialProperty::MP_EmissiveColor); Root.bExpression=true; Root.ExpressionIndex=Color;
			if (Mode == 5)
			{
				Input.StaticProperties.bBlendableOutputAlpha = true;
				Input.IR.GetAttribute(EMaterialProperty::MP_Opacity).Literal = FMaterialProgramLiteral{.375f};
			}
			const auto Compiled=Testing::CompileMaterial(Input); ASSERT_TRUE(Compiled);
			Programs[Mode] = Compiled;
			EXPECT_FALSE(Programs[Mode]->GetCompilationOutput().Entries[0].Mesh);
		}
		TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
		Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
		FMaterialStaticProperties Properties; Properties.ShadingModel=EMaterialShadingModel::Unlit; Properties.bTwoSided=true;
		ASSERT_TRUE(Material->SetStaticProperties(Properties));
		FMaterialRootInputs Root; Root.Get(EMaterialProperty::MP_EmissiveColor).SetConstant({.25f,.5f,1.f});
		ASSERT_TRUE(Material->SetMaterialExpressions({},Root)); ASSERT_TRUE(RequestMaterialRecompile(*Material));
		Durin::FAssetCompilingManager::Get().FinishCompilationForObject(*Material); ASSERT_TRUE(Material->GetGameThreadShaderMap());
		TStrongObjectPtr<DMaterial> Translucent(NewObject<DMaterial>());
		Translucent->SetEditCompileMode(EMaterialEditCompileMode::Manual);
		Properties.BlendMode=EMaterialBlendMode::Translucent; ASSERT_TRUE(Translucent->SetStaticProperties(Properties));
		Root.Get(EMaterialProperty::MP_EmissiveColor).SetConstant({.8f,.2f,.1f});
		Root.Get(EMaterialProperty::MP_Opacity).SetConstant({.25f});
		ASSERT_TRUE(Translucent->SetMaterialExpressions({},Root)); ASSERT_TRUE(RequestMaterialRecompile(*Translucent));
		Durin::FAssetCompilingManager::Get().FinishCompilationForObject(*Translucent);
		FSceneTestOwner Scene; FProceduralGeometry Geometry;
		const auto Surface=Material->GetRenderProxy();
		const auto Overlay=Translucent->GetRenderProxy();
		EnqueueRenderCommand("PostProcessInputGeometry",[&](FRHICommandListImmediate& C) {
			Geometry=FProceduralGeometry::Create(C,1,false);
			auto P=std::make_unique<FProceduralProxy>(); P->Geometry=Geometry;
			P->Materials={Surface,Surface}; ASSERT_TRUE(P->PublishGeometry());
			ASSERT_TRUE(FSceneInterfaceTestAccess::ReplacePrimitiveProxy(*Scene,FPrimitiveComponentId(8040),std::move(P),FMatrix(1.0)));
			auto Top=std::make_unique<FProceduralProxy>(); Top->Geometry=Geometry;
			Top->Materials={Overlay,Overlay}; ASSERT_TRUE(Top->PublishGeometry());
			FMatrix Transform(1.0); Transform[3][2]=-.25;
			ASSERT_TRUE(FSceneInterfaceTestAccess::ReplacePrimitiveProxy(*Scene,FPrimitiveComponentId(8041),std::move(Top),Transform));
		}); FlushRenderingCommands();
		TStrongObjectPtr<DMaterial> SlotOwner(NewObject<DMaterial>());
		std::optional<FPostProcessMaterialNode> Slot;
		const auto Publish=[&](std::shared_ptr<const FMaterialShaderMap> Program,bool Pending=false) {
			if (!Slot) Slot.emplace(*SlotOwner);
			Durin::Testing::QueueTestShaderMap(*Slot->GetProxy_GameThread(), std::move(Program), {}, Pending);
			FlushRenderingCommands();
		};
		struct FCapture { FByteBuffer HDR,Input,Final; FRDGCapture Graph; };
		enum class EReadback { All, FinalOnly };
		const auto Render=[&](uint32 Extent,float EV,bool FXAA,FCapture& Out, EReadback Readback,
			bool Bloom=false, std::vector<FPostProcessMaterialNode> Nodes = {}) {
			FSceneViewInitOptions View; View.UnconstrainedViewRect.Width=Extent; View.UnconstrainedViewRect.Height=Extent; View.AspectRatioConstraint=2;
			View.ClearColor={.07f,.11f,.13f,.3f}; View.Settings.AmbientOcclusion.bEnabled=false;
			View.Settings.Mode.VisibilityMode=EViewVisibilityMode::FrustumCullingDisabled;
			if (Nodes.empty() && Slot) Nodes.push_back(*Slot);
			View.Settings.PostProcess.Materials = std::move(Nodes);
			View.Settings.PostProcess.ExposureEV=EV; View.Settings.PostProcess.bEnableFXAA=FXAA;
			View.Settings.PostProcess.bEnableBloom = Bloom;
			View.ProjectionMatrix[2][2] = -1;
			View.ProjectionMatrix[3][2] = 1;
			Durin::Tests::FPassCapture Reads;
			if (Readback == EReadback::All)
			{
				Reads.PreDisplay = [&Out](auto& Graph, const auto& Inputs) {
					return AddPreDisplayReadbackPass(Graph, Inputs, &Out.HDR, &Out.Input);
				};
			}
			const auto Result=RenderPreparedGeometryView(Renderer,*Scene,View,
				FRHITextureCreateDesc::Create2D("PostProcessMaterialTest",Extent,Extent,EPixelFormat::SRGBA8_UNORM)
					.SetFlags(ETextureCreateFlags::RenderTargetable|ETextureCreateFlags::ShaderResource|ETextureCreateFlags::SourceCopy), {},
				[&](FRHICommandListImmediate& C, FRHITexture* Target) {
					ReadGeometryTexture(C, Target, Out.Final);
				},
				{.Readbacks = &Reads, .OutGraph = &Out.Graph, .bCaptureFirstReadyFrame = true});
			EXPECT_EQ(Result,ERenderViewResult::Success);
		};
		const auto Half=[](const FByteBuffer& B,size_t I) { uint16 H; std::memcpy(&H,B.data()+I*2,2); return glm::unpackHalf2x16(H).x; };
		const auto EffectPass=[](const FCapture& C) { return std::ranges::find(C.Graph.Passes,"Scene.PostProcessMaterial",&FRDGPassCapture::Name)!=C.Graph.Passes.end(); };
		const auto SaveEvidence = [](const std::string& Name, const FByteBuffer& Pixels) {
			if (const auto* Directory = std::getenv("DURIN_MATERIAL_POSTPROCESS_EVIDENCE_DIR"))
				EXPECT_TRUE(FFileHelper::SaveArrayToFile(Pixels, std::filesystem::path(Directory) / Name));
		};
		std::string Measurements="extent,ev,fxaa,reversed,mode,channel,expected,actual\n";
		for (const auto Extent : {64u,96u}) for (const float EV : {-2.f,0.f,2.f})
		for (const bool FXAA : {false,true})
		{
			SCOPED_TRACE(std::format("extent {} EV {} FXAA {} reverse {}",Extent,EV,FXAA,true));
			Slot.reset(); FCapture Baseline; Render(Extent, EV, FXAA,  Baseline, EReadback::All);
			ASSERT_EQ(Baseline.HDR.size(),Extent*Extent*8u); ASSERT_EQ(Baseline.Final.size(),Extent*Extent*4u); EXPECT_FALSE(EffectPass(Baseline));
			EXPECT_EQ(std::ranges::count(Baseline.Graph.Resources,"Material.PostProcessOutput",&FRDGResourceCapture::Name),0);
			// Leave the accepted tint installed for the pending/recovery checks.
			FByteBuffer AcceptedPixels;
			for (uint32 Mode : {0u, 2u, 1u})
			{
				Publish(Programs[Mode]); FCapture Out; Render(Extent, EV, FXAA,  Out, EReadback::All); EXPECT_TRUE(EffectPass(Out));
				const auto Effect=std::ranges::find(Out.Graph.Passes,"Scene.PostProcessMaterial",&FRDGPassCapture::Name);
				const auto Display=std::ranges::find(Out.Graph.Passes,"Scene.PostProcess",&FRDGPassCapture::Name);
				EXPECT_LT(Effect,Display);
				ASSERT_EQ(std::ranges::count(Out.Graph.Resources,"Material.PostProcessOutput",&FRDGResourceCapture::Name),1);
				const auto Target=std::ranges::find(Out.Graph.Resources,"Material.PostProcessOutput",&FRDGResourceCapture::Name);
				EXPECT_FALSE(Target->bExternal); EXPECT_EQ(Target->TextureFormat,EPixelFormat::RGBA16_FLOAT);
				EXPECT_EQ(Target->TextureExtent,FIntPoint(Extent,Extent));
				EXPECT_EQ(Out.HDR,Baseline.HDR); // The composed input remains read-only.
				ASSERT_EQ(Out.Input.size(),Baseline.HDR.size()); ASSERT_EQ(Out.Final.size(),Baseline.Final.size());
				if (Mode==0) { EXPECT_EQ(Out.Input,Baseline.HDR); EXPECT_EQ(Out.Final,Baseline.Final); }
				const size_t Pixel=(Extent/2*Extent+uint32(Extent*.275f))*4;
				for (uint32 C=0;C<4;++C)
				{
					const float Expected=C==3 ? 1.f : Mode==2 ? (C==2 ? 1.f : .5f) : Half(Baseline.HDR,Pixel+C)*(Mode==1 ? (C==0 ? .5f : C==2 ? 2.f : 1.f) : 1.f);
					EXPECT_NEAR(Half(Out.Input,Pixel+C),Expected,.002f);
					Measurements+=std::format("{},{},{},{},{},{},{},{}\n",Extent,EV,FXAA,true,Mode,C,Expected,Half(Out.Input,Pixel+C));
					EXPECT_EQ(Half(Out.Input,C),Half(Baseline.HDR,C)); // Letterbox and alpha.
					if (C==3) EXPECT_EQ(Out.Final[Pixel+C],Baseline.Final[Pixel+C]);
					else { const double X=Expected*std::exp2(EV); const double L=std::clamp((X*(2.51*X+.03))/(X*(2.43*X+.59)+.14),0.,1.);
						const double SRGB=L<=.0031308 ? L*12.92 : 1.055*std::pow(L,1./2.4)-.055;
						EXPECT_NEAR(std::to_integer<int>(Out.Final[Pixel+C]),std::round(SRGB*255),1); }
				}
				if (Mode==2) { const size_t ClearPixel=(Extent/2*Extent+Extent/2)*4; EXPECT_EQ(Half(Out.Input,ClearPixel+1),0); EXPECT_EQ(Half(Out.Input,ClearPixel+2),0); }
				if (const auto* Directory=std::getenv("DURIN_MATERIAL_POSTPROCESS_EVIDENCE_DIR")) {
					const auto Name=std::format("{}-ev{}-fxaa{}-reverse{}-mode{}",Extent,EV,FXAA,true,Mode);
					ASSERT_TRUE(FFileHelper::SaveArrayToFile(Out.Input,std::filesystem::path(Directory)/(Name+".rgba16f")));
					ASSERT_TRUE(FFileHelper::SaveArrayToFile(Out.Final,std::filesystem::path(Directory)/(Name+".rgba8"))); }
				if (Mode == 1) AcceptedPixels = std::move(Out.Final);
			}
			Publish(Programs[1], true);
			FlushRenderingCommands();
			FCapture Pending;
			Render(Extent, EV, FXAA,  Pending, EReadback::FinalOnly);
			EXPECT_TRUE(EffectPass(Pending));
			EXPECT_EQ(Pending.Final, AcceptedPixels);

			Publish(nullptr);
			FCapture Failed;
			Render(Extent, EV, FXAA,  Failed, EReadback::All);
			EXPECT_FALSE(EffectPass(Failed));
			EXPECT_EQ(std::ranges::find(Failed.Graph.Resources, "Material.PostProcessOutput", &FRDGResourceCapture::Name),
				Failed.Graph.Resources.end());
			EXPECT_EQ(Failed.Final, Baseline.Final);
			EXPECT_EQ(Failed.Input, Baseline.HDR);

			Publish(Programs[1]);
			FCapture Recovered;
			Render(Extent, EV, FXAA,  Recovered, EReadback::FinalOnly);
			EXPECT_TRUE(EffectPass(Recovered));
			EXPECT_EQ(Recovered.Final, AcceptedPixels);
		}
		Publish(Programs[1]);
		{
			using L = EBlendableLocation;
			const auto Before = L::BL_SceneColorBeforeBloom;
			TStrongObjectPtr<DMaterial> DepthOwner(NewObject<DMaterial>());
			const FPostProcessMaterialNode Depth(*DepthOwner);
			const auto At = [](FPostProcessMaterialNode Node, L Location, int32 Priority = 0) {
				Node.Location = Location;
				Node.Priority = Priority;
				return Node;
			};
			Durin::Testing::QueueTestShaderMap(*Depth.GetProxy_GameThread(), Programs[2], {}, false);
			FlushRenderingCommands();
			const size_t Sample = (32 * 64 + 17) * 4;
			FCapture Sorted, Reversed, Repeated;
			Render(64, 0, false, Sorted, EReadback::All, false, {At(*Slot, Before, 1), At(Depth, Before, -1)});
			Render(64, 0, false, Reversed, EReadback::All, false, {At(*Slot, Before, 0), At(Depth, Before, 0)});
			Render(64, 0, false, Repeated, EReadback::All, false, {Depth, *Slot, *Slot});
			ASSERT_GT(Sorted.Input.size(), Sample*2);
			ASSERT_EQ(Sorted.Input.size(), Reversed.Input.size());
			ASSERT_EQ(Sorted.Input.size(), Repeated.Input.size());
			EXPECT_NEAR(Half(Sorted.Input,Sample),.25f,.002f);
			EXPECT_NEAR(Half(Reversed.Input,Sample),.5f,.002f);
			EXPECT_NEAR(Half(Repeated.Input,Sample),.125f,.002f);
			for (bool FXAA : {false,true})
			{
				FCapture Replacement, After;
				Render(64, 2, FXAA, Replacement, EReadback::All, true,
					{At(*Slot, L::BL_ReplacingTonemapper, 2), At(Depth, L::BL_ReplacingTonemapper, -2)});
				Render(64, 2, FXAA, After, EReadback::All, true,
					{At(Depth, L::BL_ReplacingTonemapper), At(*Slot, L::BL_SceneColorAfterTonemapping)});
				ASSERT_GT(Replacement.Final.size(), Sample);
				ASSERT_GT(After.Final.size(), Sample);
				EXPECT_NEAR(std::to_integer<int>(Replacement.Final[Sample]),188,1);
				EXPECT_NEAR(std::to_integer<int>(After.Final[Sample]),137,1);
			}
			Durin::Testing::QueueTestShaderMap(*Depth.GetProxy_GameThread(), Programs[4], {}, false);
			FlushRenderingCommands();
			FCapture Middle, Pair, Fallback, Stock, Snapshot;
			Render(64, 0, false, Middle, EReadback::All, false, {*Slot, Depth, *Slot});
			Render(64, 0, false, Pair, EReadback::All, false, {*Slot, *Slot});
			EXPECT_EQ(Middle.Final, Pair.Final);
			EXPECT_EQ(std::ranges::count(Middle.Graph.Passes,"Scene.PostProcessMaterial",&FRDGPassCapture::Name),2);
			Render(64, 0, false, Fallback, EReadback::All, false, {At(Depth, L::BL_ReplacingTonemapper)});
			Render(64, 0, false, Stock, EReadback::All, false, {At(*Slot, L::BL_SSRInput)});
			EXPECT_EQ(Fallback.Final, Stock.Final);
			Render(64, 0, false, Snapshot, EReadback::All, false,
				{At(*Slot, L::BL_SceneColorAfterTonemapping), At(Depth, L::BL_SceneColorAfterTonemapping)});
			ASSERT_GT(Snapshot.Final.size(), Sample);
			ASSERT_GT(Stock.Final.size(), Sample);
			EXPECT_NEAR(std::to_integer<int>(Snapshot.Final[Sample]),std::to_integer<int>(Stock.Final[Sample]),1);
			Durin::Testing::QueueTestShaderMap(*Depth.GetProxy_GameThread(), Programs[3], {}, false);
			FlushRenderingCommands();
			FCapture Black;
			Render(64, 0, false, Black, EReadback::All, false, {At(Depth, L::BL_ReplacingTonemapper)});
			ASSERT_GT(Black.Final.size(), Sample);
			EXPECT_EQ(Black.Final[Sample], std::byte{0});
			Durin::Testing::QueueTestShaderMap(*Depth.GetProxy_GameThread(), Programs[5], {}, false);
			FlushRenderingCommands();
			FCapture Alpha;
			Render(64, 0, false, Alpha, EReadback::All, false, {{Depth}});
			ASSERT_GT(Alpha.Input.size(), (Sample+3)*2);
			EXPECT_NEAR(Half(Alpha.Input, Sample+3), .375f, .002f);
		}
		constexpr uint32 EyeWidth = 64, Height = 64, Width = 2 * EyeWidth;
		const auto MakeSplit = [&](std::array<bool, 2> HasMaterial) {
			FSceneViewFamily Family;
			Family.Scene = &*Scene;
			Family.bCaptureGraph = true;
			for (uint32 Eye = 0; Eye < 2; ++Eye)
			{
				FSceneViewInitOptions View(Family);
				View.UnconstrainedViewRect = {Eye * EyeWidth, 0, EyeWidth, Height};
				View.Settings.Mode.VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled;
				if (HasMaterial[Eye]) View.Settings.PostProcess.Materials.push_back(*Slot);
				AddSceneView(std::move(View));
				Family.GetViews().back().ResolvePostProcessMaterials_GameThread();
			}
			return Family;
		};
		EnqueueRenderCommand("CheckSplitPostProcessMaterialOutputs",
			[&, LeftFamily = MakeSplit({true, false}), BothFamily = MakeSplit({true, true})](FRHICommandListImmediate& Commands) mutable {
			const auto RenderSplit = [&](FSceneViewFamily& Family, FByteBuffer& Pixels) {
				const auto Target = GDynamicRHI->RHICreateTexture(Commands,
					FRHITextureCreateDesc::Create2D("SplitPostProcessOutput", Width, Height, EPixelFormat::SRGBA8_UNORM)
						.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy));
				ASSERT_TRUE(Target);
				ASSERT_TRUE(PrepareQualificationView(Renderer, Commands, Family, Target));
				FGeometryQualificationFrame Frame(Commands);
				Renderer.BeginFrame_RenderThread(Commands);
				const auto Result = Renderer.RenderViewFamily_RenderThread(Commands, Family, Target);
				ASSERT_EQ(Result.Result, ERenderViewResult::Success);
				ASSERT_TRUE(Result.GraphCapture);
				const auto& Resources = Result.GraphCapture->Resources;
				for (uint32 Eye = 0; Eye < 2; ++Eye)
				{
					const auto Output = std::ranges::find(Resources, std::format("View[{}]/Material.PostProcessOutput", Eye),
						&FRDGResourceCapture::Name);
					if (Family.GetViews()[Eye].Settings.PostProcess.Materials.empty()) { EXPECT_EQ(Output, Resources.end()); continue; }
					ASSERT_NE(Output, Resources.end());
					EXPECT_FALSE(Output->bExternal);
					EXPECT_EQ(Output->TextureExtent, FIntPoint(Width, Height));
				}
				ReadGeometryTexture(Commands, Target, Pixels);
			};
			FByteBuffer LeftOnly, Both;
			RenderSplit(LeftFamily, LeftOnly);
			RenderSplit(BothFamily, Both);
			SaveEvidence("split-both.rgba8", Both);
			ASSERT_EQ(LeftOnly.size(), Width * Height * 4u);
			ASSERT_EQ(Both.size(), LeftOnly.size());
			bool bRightChanged = false;
			for (uint32 Y = 0; Y < Height; ++Y)
			{
				const auto Row = size_t(Y) * Width * 4;
				const auto Left = std::span(LeftOnly).subspan(Row, Width * 4);
				const auto Pair = std::span(Both).subspan(Row, Width * 4);
				EXPECT_TRUE(std::ranges::equal(Left.first(EyeWidth * 4), Pair.first(EyeWidth * 4)));
				bRightChanged |= !std::ranges::equal(Left.last(EyeWidth * 4), Pair.last(EyeWidth * 4));
			}
			EXPECT_TRUE(bRightChanged);
		});
		FlushRenderingCommands();
		FCapture WithoutBloom, WithBloom;
		Render(64, 2, false, WithoutBloom, EReadback::All);
		Render(64, 2, false, WithBloom, EReadback::All, true);
		const auto& Passes = WithBloom.Graph.Passes;
		const auto MaterialPass = std::ranges::find(Passes, "Scene.PostProcessMaterial", &FRDGPassCapture::Name);
		const auto ExtractPass = std::ranges::find(Passes, "Scene.Bloom.Extract", &FRDGPassCapture::Name);
		const auto DisplayPass = std::ranges::find(Passes, "Scene.PostProcess", &FRDGPassCapture::Name);
		ASSERT_NE(DisplayPass, Passes.end());
		EXPECT_LT(MaterialPass, ExtractPass);
		EXPECT_LT(ExtractPass, DisplayPass);
		const auto CheckDisplayInputs = [](const FRDGCapture& Graph, bool bBloom) {
			const auto Display = std::ranges::find(Graph.Passes, "Scene.PostProcess", &FRDGPassCapture::Name);
			ASSERT_NE(Display, Graph.Passes.end());
			for (const auto Name : {"SceneColor", "Bloom"})
			{
				const auto Field = std::ranges::find_if(Graph.Parameters, [&](const FRDGParameterCapture& P) {
					return P.PassDeclarationIndex == Display->DeclarationIndex && P.ShaderBindingName == Name;
				});
				ASSERT_NE(Field, Graph.Parameters.end()) << Name;
				EXPECT_EQ(Field->Kind, ERDGParameterMemberKind::TextureSRV);
				EXPECT_EQ(Field->bPresent, bBloom || std::string_view(Name) == "SceneColor");
				if (Field->bPresent)
					EXPECT_EQ(Field->TextureRange, (FRHITextureSubresourceRange{ERHITextureAspect::Color, 0, 1, 0, 1}));
			}
		};
		CheckDisplayInputs(WithoutBloom.Graph, false);
		CheckDisplayInputs(WithBloom.Graph, true);
		EXPECT_EQ(WithBloom.Input, WithoutBloom.Input);
		ASSERT_EQ(WithBloom.Final.size(), 64u * 64u * 4u);
		ASSERT_EQ(WithoutBloom.Final.size(), WithBloom.Final.size());
		EXPECT_NE(WithBloom.Final, WithoutBloom.Final);
		EXPECT_TRUE(std::equal(WithBloom.Final.begin(), WithBloom.Final.begin() + 64 * 4, WithoutBloom.Final.begin()));
		// The submitted family borrows until RT consumes it, ahead of owner retirement.
		FSceneViewInitOptions QueuedView;
		QueuedView.UnconstrainedViewRect = {0, 0, 64, 64};
		QueuedView.Settings.Mode.VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled;
		QueuedView.Settings.AmbientOcclusion.bEnabled = false;
		QueuedView.Settings.PostProcess.Materials = {*Slot};
		FSceneViewFamily QueuedFamily(&*Scene, std::move(QueuedView));
		QueuedFamily.bCaptureGraph = true;
		std::optional<FGeometryQualificationFrame> Frame;
		bool Rendered = false;
		FViewFamilyOutput Output;
		Output.AcquireOutput = [&](FRHICommandListImmediate& Commands) {
			Frame.emplace(Commands);
			Renderer.BeginFrame_RenderThread(Commands);
			return GDynamicRHI->RHICreateTexture(Commands,
				FRHITextureCreateDesc::Create2D("QueuedMaterialOutput", 64, 64, EPixelFormat::SRGBA8_UNORM)
					.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy));
		};
		Output.FinishOutput = [&](FRHICommandListImmediate&, FRHITexture*, FSceneViewFamilyResult Result) {
			Frame.reset();
			EXPECT_EQ(Result.Result, ERenderViewResult::Success);
			Rendered = Result.GraphCapture && std::ranges::find(Result.GraphCapture->Passes,
				"Scene.PostProcessMaterial", &FRDGPassCapture::Name) != Result.GraphCapture->Passes.end();
		};
		Renderer.BeginRenderingViewFamily(std::move(QueuedFamily), std::move(Output));
		SlotOwner.Reset();
		CollectGarbage(EObjectFlags::Standalone);
		FlushRenderingCommands();
		EXPECT_TRUE(Rendered);
		EXPECT_FALSE(Slot->GetProxy_GameThread());
		FCapture RetiredBloom;
		Render(64, 2, false, RetiredBloom, EReadback::FinalOnly, true);
		EXPECT_FALSE(EffectPass(RetiredBloom));
		FCapture BaselineBloom;
		Slot.reset();
		Render(64, 2, false, BaselineBloom, EReadback::FinalOnly, true);
		EXPECT_EQ(RetiredBloom.Final, BaselineBloom.Final);
		EXPECT_FALSE(EffectPass(BaselineBloom));
		SaveEvidence("bloom-accepted.rgba8", WithBloom.Final);
		if (const auto* Directory=std::getenv("DURIN_MATERIAL_POSTPROCESS_EVIDENCE_DIR")) ASSERT_TRUE(FFileHelper::SaveArrayToFile(std::as_bytes(std::span(Measurements)),std::filesystem::path(Directory)/"postprocess.csv"));
		EnqueueRenderCommand("PostProcessRemoveInputs", [&](FRHICommandListImmediate&) {
			FSceneInterfaceTestAccess::RemovePrimitiveProxy(*Scene, FPrimitiveComponentId(8041));
			FSceneInterfaceTestAccess::RemovePrimitiveProxy(*Scene, FPrimitiveComponentId(8040));
		});
		FlushRenderingCommands();
	}
	CollectGarbage(EObjectFlags::Standalone); FlushRenderingCommands();
}
