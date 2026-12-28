#include "../../../../Source/Runtime/Engine/Private/Materials/MaterialIRBuilder.h"
#include "SceneQualificationFrame.h"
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
#include "RenderingTest.h"
#include "InstanceSceneTestSupport.h"
#include "AssetForgeBuiltinsEnvironment.h"
#include "RHIGlobals.h"
#include "../../MaterialTestCompilation.h"
#include "RHITransition.h"
#include "ShaderCore.h"
#include "Tasks/TaskScheduler.h"
#include "Tasks/Task.h"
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
#include "Materials/MaterialExpressionVertexInterpolator.h"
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
#include "Renderers/MeshPassProcessor.h"
#include "Resources/RendererResourceCoordinator.h"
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
#include "Actors/SkyLightActor.h"
#include "Actors/SphereReflectionCaptureActor.h"
#include "Components/SphereReflectionCaptureComponent.h"
#include "Components/SkyLightComponent.h"
#include <glm/gtc/packing.hpp>
#include "Asset/AssetCompilingManager.h"
#include "LightSceneTestSupport.h"
#include "Renderers/MeshPassTypes.h"
#include "Modules/ModuleManager.h"
#include "Modules/ModuleTestSupport.h"
#include "Renderers/SceneVisibility.h"
#include "Renderers/ViewRenderTelemetry.h"
#include "Renderers/DirectionalShadowView.h"
#include "Renderers/DirectionalShadowRenderer.h"
#include "SceneView.h"
#include "SceneViewProjection.h"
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
#include "Renderers/ViewInfo.h"
#include "Renderers/SceneViewPreparation.h"
#include "RDG/RDG.h"
#include "Renderers/DirectionalShadowRendering.h"
#include "SceneTestAccess.h"
#include "SceneInfo.h"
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
	[[maybe_unused]] auto* Cache = testing::AddGlobalTestEnvironment(
		new Durin::Testing::FDerivedDataCacheEnvironment);
	[[maybe_unused]] auto* ShaderEnvironment = testing::AddGlobalTestEnvironment(
		new FMeshShaderEnvironment());
	[[maybe_unused]] auto* Builtins = testing::AddGlobalTestEnvironment(new Testing::FAssetForgeBuiltinsEnvironment);
}

namespace
{
	using namespace Durin::Tests::Preparation;

	auto PublishedMaterialRange(const Durin::FMaterialRenderProxy& Proxy) -> Durin::FRHIUniformBufferRange
	{
		const auto* Material = Proxy.GetMaterialNoFallback(Proxy.GetFeatureLevel());
		return Proxy.GetUniformExpressionCache().GetRetainedUniformRange(
			Material ? Material->GetRenderingThreadShaderMap().get() : nullptr);
	}
}

using FMaterialAnimationVulkanTests = Durin::Testing::FRenderingTest;
using Durin::Tests::FMaterialCustomDataVulkanTests;
using FMaterialParameterCollectionVulkanTests = Durin::Testing::FRenderingTest;
using FMaterialRenderingVulkanTests = Durin::Testing::FRenderingTest;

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
		ASSERT_EQ(Material->GetMaterialResourceStatus().State, EMaterialResourceState::Ready);
		FSceneTestOwner Owner;
		FProceduralGeometry Geometry;
		std::array<FMeshGeometryRecord::FRef, 2> Publications;
		FTextureReference Reference, CubeReference;
		Reference.BeginInit_GameThread();
		CubeReference.BeginInit_GameThread();
		std::array<FTextureRHIRef, 2> Textures;
		const auto MaterialProxy = Material->GetRenderProxy();
		const auto TextureField = Material->GetGameThreadShaderMap()->FindParameterInput({.Name = Sample->Metadata.Name});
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
			ReadGeometryColor(Commands, Target, Output);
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
		TStrongObjectPtr<DMaterialExpressionVertexInterpolator> Red(NewObject<DMaterialExpressionVertexInterpolator>());
		TStrongObjectPtr<DMaterialExpressionVertexInterpolator> Green(NewObject<DMaterialExpressionVertexInterpolator>());
		TStrongObjectPtr<DMaterialExpressionMakeVector3> Color(NewObject<DMaterialExpressionMakeVector3>());
		const std::array<DMaterialExpression*, 4> Expressions{Time.Get(), Red.Get(), Green.Get(), Color.Get()};
		for (auto* Expression : Expressions) Expression->Id = FGuid::NewGuid();
		Red->Input.Connection = Green->Input.Connection = {Time.Get()};
		Color->X.Connection = {Red.Get()};
		Color->Y.Connection = {Green.Get()};
		Color->Z.Connection = {Time.Get()};
		FMaterialRootInputs Outputs;
		Outputs.Get(EMaterialProperty::MP_BaseColor) = {Color.Get()};
		ASSERT_TRUE(Material->SetMaterialExpressions(Expressions, Outputs));
		Durin::FAssetCompilingManager::Get().FinishCompilationForObject(*Material);
		ASSERT_EQ(Material->GetMaterialResourceStatus().State, EMaterialResourceState::Ready);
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
				ReadGeometryColor(Commands, Target, Pixels[Frame]);
			}
			ASSERT_EQ(Pixels[0].size(), 192u * 108u * 4u);
			ASSERT_EQ(Pixels[0].size(), Pixels[1].size());
			EXPECT_EQ(Pixels[0], Pixels[2]);
			size_t BrighterPixels = 0;
			for (size_t Pixel = 0; Pixel < Pixels[0].size(); Pixel += 4)
			{
				const auto Channel = [&](size_t Lane) { return std::to_integer<int>(Pixels[1][Pixel + Lane]); };
				if (Channel(0) <= std::to_integer<int>(Pixels[0][Pixel]) + 32) continue;
				++BrighterPixels;
				// Both vertex reads share one crossing. Blue reads time directly in the pixel stage.
				ASSERT_NEAR(Channel(0), Channel(2), 1);
				ASSERT_NEAR(Channel(1), Channel(2), 1);
			}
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

TEST_F(FMaterialCustomDataVulkanTests, InstanceTintChangesAndRestoresTheImage)
{
	using namespace Durin;
	FByteBuffer Original, Changed, Restored;
	ASSERT_NO_FATAL_FAILURE(Capture(Original));
	size_t Red = 0, Green = 0;
	for (size_t Pixel = 0; Pixel < Original.size(); Pixel += 4)
	{
		const auto R = uint8(Original[Pixel]);
		const auto G = uint8(Original[Pixel + 1]);
		Red += R > 30 && R > 2 * G;
		Green += G > 30 && G > 2 * R;
	}
	EXPECT_GT(Red, 0u);
	EXPECT_GT(Green, 0u);
	ASSERT_TRUE(Mesh->SetInstanceCustomData(1, 0, std::array{0.f, 0.f, 1.f}));
	ASSERT_NO_FATAL_FAILURE(Capture(Changed));
	size_t Blue = 0;
	for (size_t Pixel = 0; Pixel < Changed.size(); Pixel += 4)
		Blue += Changed[Pixel + 2] > Changed[Pixel] && Original[Pixel] > Original[Pixel + 2];
	EXPECT_GT(Blue, 0u);
	ASSERT_TRUE(Mesh->SetInstanceCustomData(1, 0, std::array{1.f, 0.f, 0.f}));
	ASSERT_NO_FATAL_FAILURE(Capture(Restored));
	EXPECT_EQ(Original, Restored);
}

TEST_F(FMaterialParameterCollectionVulkanTests,
	WorldSnapshotsDriveMaterialColorsAndMasking)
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
				Resource->SetRenderingThreadShaderMap(Resolved->GetRenderingThreadShaderMap(), Resolved->GetEffectiveProperties(), false);
				const FMaterialUniformInputs Bound(Resolved->GetRenderingThreadShaderMap()->GetUniformProgram());
				Deleted->SetMaterial_RenderThread(Resource, Bound);
				ASSERT_TRUE(Deleted->EvaluateUniformExpressions_RenderThread());
				const auto* DeletedCache = &Deleted->GetUniformExpressionCache();
				Deleted = nullptr;
				// Whichever request publishes first destroys its peer
				// while the drain still holds both raw pointers outside the global set.
				auto Left = FMaterialRenderProxy::Create();
				auto Right = FMaterialRenderProxy::Create();
				for (auto* Peer : {Left.get(), Right.get()})
				{
					Peer->SetMaterial_RenderThread(Resource, Bound);
					ASSERT_TRUE(Peer->EvaluateUniformExpressions_RenderThread());
				}
				const auto* LeftCache = &Left->GetUniformExpressionCache();
				const auto* RightCache = &Right->GetUniformExpressionCache();
				uint32 Published = 0;
				auto* Cache = &Pending->GetUniformExpressionCache();
				uint32 Refreshes = 0;
				FRHIUniformBufferRange First;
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
						if (Refreshes == 1)
						{
							First = Target.GetRetainedUniformRange(Map.get());
							Pending->InvalidateUniformExpressionCache_RenderThread();
						}
					});
				};
				Drain();
				EXPECT_EQ(Published, 1u);
				Left = nullptr;
				Right = nullptr;
				EXPECT_EQ(Refreshes, 0u);
				// Installation alone must restore demand after the mapless drain.
				Pending->SetMaterial_RenderThread(Resource, Bound);
				Drain();
				ASSERT_EQ(Refreshes, 1u);
				EXPECT_FALSE(Cache->GetRetainedUniformRange(Resource->GetRenderingThreadShaderMap().get()).Buffer);
				ASSERT_TRUE(First.Buffer);
				EXPECT_FALSE(Cache->IsUpToDate(Resource->GetRenderingThreadShaderMap().get()));
				Drain();
				Drain();
				EXPECT_EQ(Refreshes, 2u);
				EXPECT_TRUE(Cache->IsUpToDate(Resource->GetRenderingThreadShaderMap().get()));
				EXPECT_EQ(Cache->GetRetainedUniformRange(Resource->GetRenderingThreadShaderMap().get()).Buffer, First.Buffer);

				// Program installation while the CPU snapshot is invalid still
				// compares against the layout of the published Uniform.
				Pending->InvalidateUniformExpressionCache_RenderThread();
				Pending->SetMaterial_RenderThread(Resource, Bound);
				Drain();
				EXPECT_EQ(Cache->GetRetainedUniformRange(Resource->GetRenderingThreadShaderMap().get()).Buffer, First.Buffer);

				FRHISubCommandList Child(std::make_shared<FRHIParallelRenderPassInfo>(FRHIRenderPassInfo{}, FName("MaterialReader")));
				auto Reader = FRDGBuilder::LaunchParallelRecording("Material.Reader", Commands, Child,
					[First](FRHISubCommandList& List) {
						EXPECT_TRUE(First.ResourceOwner);
						List.FinishRecording();
					}, {});
				Pending->ReleaseResource();
				EXPECT_TRUE(Reader.Wait());
				EXPECT_FALSE(Cache->GetRetainedUniformRange(Resource->GetRenderingThreadShaderMap().get()).Buffer);
				EXPECT_TRUE(First.ResourceOwner);
				ASSERT_TRUE(Pending->EvaluateUniformExpressions_RenderThread());
				Drain();
				EXPECT_TRUE(Pending->IsInitialized());
				EXPECT_EQ(Refreshes, 4u);
				EXPECT_NE(Cache->GetRetainedUniformRange(Resource->GetRenderingThreadShaderMap().get()).Buffer, First.Buffer);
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
				if (Result == ERenderViewResult::Success) ReadGeometryColor(Commands, Target, Pixels);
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
					const auto Selected = Scene->SelectStaticCommand(*Owner, *Owner->GetStaticMeshes(), 0,
						EMeshPipelinePass::Forward);
					const auto Published = PublishedMaterialRange(*MaterialProxy);
					auto* Uniform = static_cast<FRHIUniformBuffer*>(Published.Buffer);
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
					}
					const auto Range = Binding.Collection.Buffer ? Binding.Collection
						: DMaterialParameterCollection::FindDefaultResource(Inputs.Layout);
					ASSERT_TRUE(Range.Buffer);
					EXPECT_TRUE(std::ranges::any_of(Draw->FragmentBindings.Parameters, [&](const auto& Parameter) {
						return Parameter.Resource == Range.Buffer && Parameter.ResourceIndex == INDEX_NONE_U32;
					}));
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
			B->RemoveMaterialParameterCollection(Inputs.Layout.CollectionId);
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

		GreenWorld->UpdateMaterialParameterCollection(MaskedSnapshot);
		RenderCollection(GreenWorld.Get(), Repeated);
		EXPECT_NE(Repeated, Green);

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
			EXPECT_EQ(Proxy->Materials[0]->GetUniformExpressionCache().GetRepresentation().GetLayout(), Proxy->Materials[1]->GetUniformExpressionCache().GetRepresentation().GetLayout());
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
			OverrideBindings = Proxies[2]->GetUniformExpressionCache().GetRepresentation();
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
			EXPECT_TRUE(std::ranges::equal(Proxies[2]->GetUniformExpressionCache().GetRepresentation().GetResources(),
				OverrideBindings.GetResources()));
			for (auto* Proxy : {Proxies[0], Proxies[1], LateProxy})
			{
				ASSERT_TRUE(Proxy->EvaluateUniformExpressions_RenderThread());
				const auto Textures = Proxy->GetUniformExpressionCache().GetRepresentation().GetResources();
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
				const auto Bindings = Proxy->GetUniformExpressionCache().GetRepresentation().GetResources();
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
		FRHIUniformBufferRange Range;
		auto Check = [](FRHICommandListImmediate& Commands, FRHITexture* Output, FChannels Lit) {
			FByteBuffer Data;
			ReadGeometryColor(Commands, Output, Data);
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
				const auto Published = PublishedMaterialRange(*Proxy);
				auto* Uniform = static_cast<FRHIUniformBuffer*>(Published.Buffer);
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
					Range = Published;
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
			ASSERT_TRUE(Range.ResourceOwner);
			const auto& Table = static_cast<FRHIUniformBuffer*>(Range.Buffer)->GetResourceTable();
			ASSERT_EQ(Table.size(), 2u);
			EXPECT_EQ(Table[0].GetReference(), Reference.GetReference());
			EXPECT_EQ(Table[1].GetReference(), FTextureResource::GetOrCreateSamplerState(Point));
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
		const auto Capture = [&](const std::array<uint8,3>& Expected, DMaterialInterface* PreviewInstance = nullptr) {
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
				ReadGeometryColor(Commands, Target, Pixels);
			};
			ASSERT_EQ(RenderPreparedGeometryView(Renderer, *Scene, View, TargetDesc, {}, Read),
				ERenderViewResult::Success);
			CheckPixel(26);
			EXPECT_EQ(Material->GetGameThreadShaderMap(), Program);
			if (PreviewInstance) return;

			Pixels.clear();
			static uint64 Hits;
			Hits = 0;
			const auto Result = RenderPreparedGeometryView(Renderer, *Persistent, View, TargetDesc, [] {
				SetViewRenderTelemetrySink(+[](const FViewRenderTelemetry& Value) {
					Hits = Value.StaticMesh.PersistentCommandHits;
				});
			}, Read);
			EnqueueRenderCommand("InspectCubeMaterialCommand", [&](FRHICommandListImmediate&) {
				SetViewRenderTelemetrySink(nullptr);
				ASSERT_EQ(Persistent->GetPrimitiveSceneInfos().size(), 1u);
				const auto* Owner = Persistent->GetPrimitiveSceneInfos().front();
				ASSERT_TRUE(Owner->GetStaticMeshes());
				const auto Selected = Persistent->SelectStaticCommand(*Owner, *Owner->GetStaticMeshes(), 0,
					EMeshPipelinePass::Forward);
				const auto* Draw = Selected.Command;
				ASSERT_TRUE(Draw);
				const auto Published = PublishedMaterialRange(*InstanceProxy);
				auto* Uniform = static_cast<FRHIUniformBuffer*>(Published.Buffer);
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
			EXPECT_GT(Hits, 0u);
			CheckPixel(48);
		};
		TStrongObjectPtr<DMaterialInstanceConstant> PreviewInstance(NewObject<DMaterialInstanceConstant>());
		ASSERT_TRUE(PreviewInstance->SetParentEditorOnly(Material.Get()));
		ASSERT_TRUE(PreviewInstance->SetTextureParameterValue("Cube", Cubes[1].Get()));
		const auto Low = PreviewInstance->RequestPreviewProgramCompile(EMaterialQualityLevel::Low, Scene->GetFeatureLevel());
		ASSERT_TRUE(Low);
		ASSERT_EQ(Low->GetResourceStatus().State, EMaterialResourceState::Preparing);
		Low->CancelCompilation();
		ASSERT_EQ(Low->GetResourceStatus().State, EMaterialResourceState::Unrequested);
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
			EXPECT_EQ(InstanceProxy->GetUniformExpressionCache().GetRepresentation().GetResources().front().Sampler,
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
			EXPECT_EQ(InstanceProxy->GetUniformExpressionCache().GetRepresentation().GetResources().front().Sampler,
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
	Testing::FEngineTestEnvironment Defaults;
	ASSERT_TRUE(Defaults.InitDefaultMaterials());
	struct FCleanup { ~FCleanup() { GetBufferVisualizationData().Shutdown(); } } Cleanup;
	ASSERT_TRUE(GetBufferVisualizationData().Initialize());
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
			for (const auto& Diagnostic : Material->GetMaterialResourceDiagnostics()) ADD_FAILURE() << Diagnostic.Message;
			ASSERT_TRUE(Material->GetGameThreadShaderMap());
			const auto Program = Material->GetGameThreadShaderMap();
			TStrongObjectPtr<DMaterialInstance> Instance(DMaterialInstanceDynamic::Create(Material.Get()));
			ASSERT_TRUE(Instance);
			FSceneTestOwner Scene;
			auto* Depth = GetBufferVisualizationData().GetMaterial("DeviceDepth");
			ASSERT_TRUE(Depth);
			Depth->CacheResourceShadersForRendering(Scene->GetFeatureLevel(), EMaterialShaderPrecompileMode::Synchronous);
			ASSERT_TRUE(Depth->GetGameThreadShaderMap());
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
				ASSERT_TRUE(GetBufferVisualizationData().SetVisualizationTarget(View.Settings, "DeviceDepth"));
				FByteBuffer Pixels;
				ASSERT_EQ(RenderPreparedGeometryView(Renderer, *Scene, View,
					FRHITextureCreateDesc::Create2D("VertexDisplacement", 96, 96, EPixelFormat::SRGBA8_UNORM)
						.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy),
					{}, [&](auto& Commands, auto* Target) { ReadGeometryColor(Commands, Target, Pixels); }),
					ERenderViewResult::Success);
				ASSERT_EQ(Pixels.size(), 96u * 96u * 4u);
				// Device depth 0.75 or 0.5 encoded in the final sRGB image.
				const int Expected = Level == 0 && T == 1. ? 225 : 188;
				for (const uint32 X : {24u, 26u, 68u, 70u})
					EXPECT_NEAR(std::to_integer<int>(Pixels[(48 * 96 + X) * 4]), Expected, 1) << "pixel " << X;
				EXPECT_EQ(Material->GetGameThreadShaderMap(),Program);
			}
			Scene.Reset(); FlushRenderingCommands();
		}
		Texture->ReleaseResource(); Cube->ReleaseResource(); FlushRenderingCommands();
	}
	CollectGarbage(EObjectFlags::Standalone); FlushRenderingCommands();
}

TEST_F(FMaterialRenderingVulkanTests, LitMaterialOverridesChangeAndRestoreTheImage)
{
	using namespace Durin;
	using namespace Durin::Tests;
	ASSERT_TRUE(FMountPaths::InitDefaultMountPoints());
	ASSERT_TRUE(RefreshAssetRegistry());
	auto& Renderer = Rendering->GetRenderer();
	for (const auto Property : {EMaterialProperty::MP_Specular, EMaterialProperty::MP_ClearCoat, EMaterialProperty::MP_EmissiveColor})
	{
		SCOPED_TRACE(static_cast<int>(Property));
		TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
		Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
		FMaterialStaticProperties Properties;
		Properties.bTwoSided = true;
		if (Property == EMaterialProperty::MP_ClearCoat) Properties.ShadingModel = EMaterialShadingModel::ClearCoat;
		ASSERT_TRUE(Material->SetStaticProperties(Properties));
		TStrongObjectPtr<DMaterialExpressionScalarParameter> Value(NewObject<DMaterialExpressionScalarParameter>());
		Value->Id = FGuid::NewGuid();
		Value->Metadata = {.Id = FGuid::NewGuid(), .Name = "Amount"};
		Value->DefaultValue = 0.f;
		FMaterialRootInputs Root;
		Root.Get(EMaterialProperty::MP_BaseColor).SetConstant({.2f, .4f, .6f});
		Root.Get(EMaterialProperty::MP_Roughness).SetConstant({.6f});
		Root.Get(Property) = {Value.Get()};
		const std::array<DMaterialExpression*, 1> Expressions{Value.Get()};
		ASSERT_TRUE(Material->SetMaterialExpressions(Expressions, Root));
		ASSERT_TRUE(RequestMaterialRecompile(*Material));
		FAssetCompilingManager::Get().FinishCompilationForObject(*Material);
		ASSERT_TRUE(Material->GetGameThreadShaderMap());
		TStrongObjectPtr<DMaterialInstance> Instance(DMaterialInstanceDynamic::Create(Material.Get()));
		ASSERT_TRUE(Instance);
		FSceneTestOwner Scene;
		const auto ProxyRef = Instance->GetRenderProxy();
		EnqueueRenderCommand("LitMaterialGeometry", [&](FRHICommandListImmediate& Commands) {
			auto Proxy = std::make_unique<FProceduralProxy>();
			Proxy->Geometry = FProceduralGeometry::Create(Commands, 1, false);
			Proxy->Materials = {ProxyRef, ProxyRef};
			ASSERT_TRUE(Proxy->PublishGeometry());
			ASSERT_TRUE(FSceneInterfaceTestAccess::ReplacePrimitiveProxy(*Scene, FPrimitiveComponentId(8010), std::move(Proxy), FMatrix(1.0)));
		});
		FlushRenderingCommands();
		FDirectionalLightSceneData Sun;
		Sun.Direction = {0, 0, -1};
		Sun.Intensity = 1.f;
		Sun.bCastShadows = false;
		ASSERT_TRUE(PublishLightForTest<FDirectionalLightSceneProxy>(*Scene, FLightComponentId(8011), Sun));
		FSceneViewInitOptions View;
		View.UnconstrainedViewRect.Width = View.UnconstrainedViewRect.Height = 96;
		View.ViewLocation = {0, 0, 2};
		View.Settings.Mode.RenderMode = ERenderMode::Lit;
		const auto Capture = [&](FByteBuffer& Pixels) {
			ASSERT_EQ(RenderPreparedGeometryView(Renderer, *Scene, View,
				FRHITextureCreateDesc::Create2D("LitMaterial", 96, 96, EPixelFormat::SRGBA8_UNORM)
					.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy),
				{}, [&](auto& Commands, auto* Target) { ReadGeometryColor(Commands, Target, Pixels); }),
				ERenderViewResult::Success);
			ASSERT_EQ(Pixels.size(), 96u * 96u * 4u);
		};
		FByteBuffer Original, Changed, Restored;
		ASSERT_NO_FATAL_FAILURE(Capture(Original));
		ASSERT_TRUE(Instance->SetScalarParameterValue("Amount", 1.f));
		ASSERT_NO_FATAL_FAILURE(Capture(Changed));
		EXPECT_NE(Original, Changed);
		ASSERT_TRUE(Instance->ClearParameterValueByInfo({.Name = "Amount"}));
		ASSERT_NO_FATAL_FAILURE(Capture(Restored));
		EXPECT_EQ(Original, Restored);
		Scene.Reset();
		FlushRenderingCommands();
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
	auto Mounts = FMountPaths::GetRegisteredMountPoints();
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
		std::optional<Tests::FSceneQualificationFrame> Frame;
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
			Rendered = Result.Result == ERenderViewResult::Success;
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
		for (const auto& Diagnostic : Material->GetMaterialResourceDiagnostics()) ADD_FAILURE() << Diagnostic.Message;
		ASSERT_TRUE(Material->GetGameThreadShaderMap());
	}
	auto View = Tests::Inspection::MakeView(64, 64);
	View.MaterialTimeSeconds = 0;
	auto& Renderer = Rendering->GetRenderer();
	const auto Capture = [&](const char* Name, FByteBuffer& Out) {
		SCOPED_TRACE(Name);
		if (*Name) { ASSERT_TRUE(Data.SetVisualizationTarget(View.Settings, Name)); }
		else View.Settings.bVisualizeBuffer = false;
		const auto Size = View.UnconstrainedViewRect.Width;
		ASSERT_EQ(RenderPreparedGeometryView(Renderer, *Fixture.Scene, View,
			Tests::Inspection::TargetDesc(Size, Size), {},
			[&](auto& Cmd, auto* Target) { ReadGeometryColor(Cmd, Target, Out); }), ERenderViewResult::Success);
		ASSERT_EQ(Out.size(), Size * Size * 4u);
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

	// Sample the right triangle at x = 0.45, forward distance 0.5, across the horizon.
	const auto OriginalView = View;
	View.ViewMatrix = FMatrix({0, 1, 0, 0}, {0, 0, -1, 0}, {1, 0, 0, 0}, {0, 0, 0, 1});
	View.NearClipDistance = .1;
	View.FarClipDistance = 100;
	ASSERT_TRUE(SceneViewProjection::BuildPerspectiveProjection(90., 1., .1, 100., View.ProjectionMatrix));
	FByteBuffer Perspective;
	ASSERT_NO_FATAL_FAILURE(Capture("SceneDepthWorldUnits", Perspective));
	for (int Y : {16, 31, 32, 47})
		ASSERT_NEAR(std::to_integer<int>(Perspective[(Y * 64 + 60) * 4]), 188, 1);
	View = OriginalView;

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
	ASSERT_NO_FATAL_FAILURE(Capture("", Plain));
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
	ASSERT_NO_FATAL_FAILURE(Capture("", Processed));
	ASSERT_NO_FATAL_FAILURE(Capture("SceneColor", Scene));
	ASSERT_NO_FATAL_FAILURE(Capture("PreTonemapHDRColor", Pre));
	ASSERT_NO_FATAL_FAILURE(Capture("PostTonemapHDRColor", Post));
	EXPECT_NE(Plain, Processed);
	EXPECT_EQ(Scene, Plain);
	EXPECT_EQ(Pre, Processed);
	EXPECT_EQ(Post, Processed);

	FByteBuffer Grid;
	ASSERT_NO_FATAL_FAILURE(Capture("Overview", Grid));
	EXPECT_NE(Grid, Processed);
	Data.SetCurrentOverviewMaterialNames("");
	ASSERT_NO_FATAL_FAILURE(Capture("Overview", Grid));
	EXPECT_EQ(Grid, Processed);
	Data.SetCurrentOverviewMaterialNames("Specular,SceneColor,PreTonemapHDRColor,PostTonemapHDRColor,"
		"SceneColor,M_PP_Specular,PostTonemapHDRColor,PreTonemapHDRColor,"
		"PreTonemapHDRColor,PostTonemapHDRColor,Specular,SceneColor,"
		"PostTonemapHDRColor,PreTonemapHDRColor,SceneColor,Specular,DeviceDepth");
	ASSERT_NO_FATAL_FAILURE(Capture("Overview", Grid));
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
	ASSERT_NO_FATAL_FAILURE(Capture("Specular", Selected));
	EXPECT_EQ(Selected, Specular);
	View.Settings.PostProcess.Materials.clear();
	View.Settings.Mode.RasterMode = ERasterMode::Wireframe;
	FByteBuffer Missing;
	ASSERT_NO_FATAL_FAILURE(Capture("Specular", Missing));
	EXPECT_FALSE(Data.GetUnavailableReason(View.Settings).empty());
	for (size_t I = 0; I < Missing.size(); I += 4)
	{
		ASSERT_EQ(Missing[I], std::byte{255});
		ASSERT_EQ(Missing[I+1], std::byte{});
		ASSERT_EQ(Missing[I+2], std::byte{255});
	}
	Data.SetCurrentOverviewMaterialNames(",Specular");
	ASSERT_NO_FATAL_FAILURE(Capture("Overview", Grid));
	const auto Pink = (8 * 64 + 24) * 4;
	EXPECT_EQ(Grid[Pink], std::byte{255});
	EXPECT_EQ(Grid[Pink+1], std::byte{});
	EXPECT_EQ(Grid[Pink+2], std::byte{255});
	View = Tests::Inspection::MakeView(80, 80);
	FByteBuffer Resized, Restored;
	ASSERT_NO_FATAL_FAILURE(Capture("", Resized));
	ASSERT_NO_FATAL_FAILURE(Capture("Specular", Selected));
	EXPECT_NE(Selected, Resized);
	ASSERT_NO_FATAL_FAILURE(Capture("", Restored));
	EXPECT_EQ(Restored, Resized);

	View.Settings.AmbientOcclusion.bEnabled = false;
	FByteBuffer AO;
	ASSERT_NO_FATAL_FAILURE(Capture("AmbientOcclusion", AO));
	EXPECT_TRUE(std::ranges::all_of(AO, [](auto Byte) { return Byte == std::byte{255}; }));
	Data.SetCurrentOverviewMaterialNames("WorldNormal,,,AmbientOcclusion,,,,,WorldNormal");
	View.Settings.DirectionalShadow.DiagnosticMode = EDirectionalShadowDiagnosticMode::Classification;
	View.Settings.VolumetricCloud.DebugMode = EVolumetricCloudDebugMode::Radiance;
	ASSERT_NO_FATAL_FAILURE(Capture("Overview", Grid));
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
	ASSERT_NO_FATAL_FAILURE(Capture("AmbientOcclusion", Grid));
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
	Capture("DeviceDepth", Pending);
	Data.SetCurrentOverviewMaterialNames("DeviceDepth,,Specular");
	Capture("Overview", Grid);
	Testing::QueueTestShaderMap(*Proxy, nullptr, {}, false);
	FByteBuffer Failed;
	Capture("Overview", Failed);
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
		uint64 Frame = 0;
	};
	const auto Render = [&](bool Left, bool Right, FResult& Out, bool Overview = false,
		std::shared_ptr<FBufferVisualizationCapture> Capture = {}, uint32 Size = 64, FVector2f Range = {0, 1},
		const char* RightTarget = " SceneDepth ", float EV = 0.f) {
		FSceneViewFamily Family;
		Family.Scene = &*Fixture.Scene;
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
			ReadGeometryColor(Commands, Target, Out.Image);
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
		FByteBuffer Pixels;
		ASSERT_EQ(RenderPreparedGeometryView(Rendering->GetRenderer(), *Fixture.Scene, View,
			Tests::Inspection::TargetDesc(64, 64), {},
			[&](auto& Cmd, auto* Target) { ReadGeometryColor(Cmd, Target, Pixels); }), ERenderViewResult::Success);
		EXPECT_TRUE(Fixture.Assets.front()->GetMaterialResourceStatus().IsReady());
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
			Id::PostProcessInput2, Id::PostProcessInput3};
		std::array<std::shared_ptr<const FMaterialShaderMap>, Sources.size()> Programs;
		for (uint32 Mode = 0; Mode < Programs.size(); ++Mode)
		{
			using Type = EMaterialProgramValueType;
			MIR::FCompilerInput Input;
			Testing::FDetachedGraph Graph;
			Graph.Roots.Domain = EMaterialDomain::PostProcess;
			Input.StaticProperties.ShadingModel = EMaterialShadingModel::Unlit;
			ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input.Environment));
			Graph.Append(MIR::FExternal{Type::Float2, MIR::EExternal::ScreenPosition, {}, EMaterialEvaluationStage::Pixel});
			Graph.Append(MIR::FSceneTextureRead{
				Mode == 2 ? Type::Float3 : Type::Float4, Sources[Mode],
				Mode == 2 ? EMaterialSceneTextureFilter::Point : EMaterialSceneTextureFilter::Linear,
				Mode == 2 ? MIR::ESceneTexture::SceneDepth : MIR::ESceneTexture::SceneTexture, {0}, EMaterialEvaluationStage::Pixel});
			uint32 Color = 1;
			if (Mode != 2)
			{
				Color = 2; Graph.Append(MIR::FSwizzle{Type::Float3, 3,{0,1,2}, {1}, EMaterialEvaluationStage::Pixel});
				if (Mode == 1)
				{
					Graph.Append(MIR::FConstant{Type::Float3, FMaterialProgramLiteral{.5f,1.f,2.f}});
					Color=4; Graph.Append(MIR::FOperator{Type::Float3, MIR::EOperator::Multiply, {2,3}, EMaterialEvaluationStage::Pixel});
				}
			}
			auto& Root=Graph.Roots.Attribute(EMaterialProperty::MP_EmissiveColor); Root.bExpression=true; Root.ExpressionIndex=Color;
			Input.IR = Graph.Freeze();
			const auto Compiled=Testing::CompileMaterial(Input); ASSERT_TRUE(Compiled);
			Programs[Mode] = Compiled;
			EXPECT_TRUE(Programs[Mode]->GetCompilationOutput().Entries[0].VertexFactoryType.empty());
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
		const auto Render=[&](uint32 Extent,float EV,bool FXAA,FByteBuffer& Out,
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
			const auto Result=RenderPreparedGeometryView(Renderer,*Scene,View,
				FRHITextureCreateDesc::Create2D("PostProcessMaterialTest",Extent,Extent,EPixelFormat::SRGBA8_UNORM)
					.SetFlags(ETextureCreateFlags::RenderTargetable|ETextureCreateFlags::ShaderResource|ETextureCreateFlags::SourceCopy), {},
				[&](FRHICommandListImmediate& C, FRHITexture* Target) {
					ReadGeometryColor(C, Target, Out);
				});
			EXPECT_EQ(Result,ERenderViewResult::Success);
		};
		for (const auto Extent : {64u,96u}) for (const float EV : {-2.f,0.f,2.f})
		for (const bool FXAA : {false,true})
		{
			SCOPED_TRACE(std::format("extent {} EV {} FXAA {} reverse {}",Extent,EV,FXAA,true));
			Slot.reset(); FByteBuffer Baseline; Render(Extent, EV, FXAA, Baseline);
			ASSERT_EQ(Baseline.size(), Extent * Extent * 4u);
			// Leave the accepted tint installed for the pending/recovery checks.
			FByteBuffer AcceptedPixels;
			for (uint32 Mode : {0u, 2u, 1u})
			{
				Publish(Programs[Mode]);
				FByteBuffer Out;
				Render(Extent, EV, FXAA, Out);
				ASSERT_EQ(Out.size(), Baseline.size());
				if (Mode == 0) { EXPECT_EQ(Out, Baseline); }
				else { EXPECT_NE(Out, Baseline); }
				if (Mode == 1) AcceptedPixels = std::move(Out);
			}
			Publish(Programs[1], true);
			FlushRenderingCommands();
			FByteBuffer Pending;
			Render(Extent, EV, FXAA, Pending);
			EXPECT_EQ(Pending, AcceptedPixels);

			Publish(nullptr);
			FByteBuffer Failed;
			Render(Extent, EV, FXAA, Failed);
			EXPECT_EQ(Failed, Baseline);

			Publish(Programs[1]);
			FByteBuffer Recovered;
			Render(Extent, EV, FXAA, Recovered);
			EXPECT_EQ(Recovered, AcceptedPixels);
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
			FByteBuffer Sorted, Reversed, Repeated;
			Render(64, 0, false, Sorted, false, {At(*Slot, Before, 1), At(Depth, Before, -1)});
			Render(64, 0, false, Reversed, false, {At(*Slot, Before, 0), At(Depth, Before, 0)});
			Render(64, 0, false, Repeated, false, {Depth, *Slot, *Slot});
			ASSERT_GT(Sorted.size(), Sample);
			ASSERT_EQ(Sorted.size(), Reversed.size());
			ASSERT_EQ(Sorted.size(), Repeated.size());
			EXPECT_LT(Repeated[Sample], Sorted[Sample]);
			EXPECT_LT(Sorted[Sample], Reversed[Sample]);
			for (bool FXAA : {false,true})
			{
				FByteBuffer Replacement, After;
				Render(64, 2, FXAA, Replacement, true,
					{At(*Slot, L::BL_ReplacingTonemapper, 2), At(Depth, L::BL_ReplacingTonemapper, -2)});
				Render(64, 2, FXAA, After, true,
					{At(Depth, L::BL_ReplacingTonemapper), At(*Slot, L::BL_SceneColorAfterTonemapping)});
				ASSERT_GT(Replacement.size(), Sample);
				ASSERT_GT(After.size(), Sample);
				EXPECT_NEAR(std::to_integer<int>(Replacement[Sample]),188,1);
				EXPECT_NEAR(std::to_integer<int>(After[Sample]),137,1);
			}
			Durin::Testing::QueueTestShaderMap(*Depth.GetProxy_GameThread(), Programs[4], {}, false);
			FlushRenderingCommands();
			FByteBuffer Middle, Pair, Fallback, Stock, Snapshot;
			Render(64, 0, false, Middle, false, {*Slot, Depth, *Slot});
			Render(64, 0, false, Pair, false, {*Slot, *Slot});
			EXPECT_EQ(Middle, Pair);
			Render(64, 0, false, Fallback, false, {At(Depth, L::BL_ReplacingTonemapper)});
			Render(64, 0, false, Stock, false, {At(*Slot, L::BL_SSRInput)});
			EXPECT_EQ(Fallback, Stock);
			Render(64, 0, false, Snapshot, false,
				{At(*Slot, L::BL_SceneColorAfterTonemapping), At(Depth, L::BL_SceneColorAfterTonemapping)});
			ASSERT_GT(Snapshot.size(), Sample);
			ASSERT_GT(Stock.size(), Sample);
			EXPECT_NEAR(std::to_integer<int>(Snapshot[Sample]),std::to_integer<int>(Stock[Sample]),1);
			Durin::Testing::QueueTestShaderMap(*Depth.GetProxy_GameThread(), Programs[3], {}, false);
			FlushRenderingCommands();
			FByteBuffer Black;
			Render(64, 0, false, Black, false, {At(Depth, L::BL_ReplacingTonemapper)});
			ASSERT_GT(Black.size(), Sample);
			EXPECT_EQ(Black[Sample], std::byte{0});
		}
		constexpr uint32 EyeWidth = 64, Height = 64, Width = 2 * EyeWidth;
		const auto MakeSplit = [&](std::array<bool, 2> HasMaterial) {
			FSceneViewFamily Family;
			Family.Scene = &*Scene;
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
				ReadGeometryColor(Commands, Target, Pixels);
			};
			FByteBuffer LeftOnly, Both;
			RenderSplit(LeftFamily, LeftOnly);
			RenderSplit(BothFamily, Both);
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
		FByteBuffer WithoutBloom, WithBloom;
		Render(64, 2, false, WithoutBloom);
		Render(64, 2, false, WithBloom, true);
		ASSERT_EQ(WithBloom.size(), 64u * 64u * 4u);
		ASSERT_EQ(WithoutBloom.size(), WithBloom.size());
		EXPECT_NE(WithBloom, WithoutBloom);
		EXPECT_TRUE(std::equal(WithBloom.begin(), WithBloom.begin() + 64 * 4, WithoutBloom.begin()));
		// The submitted family borrows until RT consumes it, ahead of owner retirement.
		FSceneViewInitOptions QueuedView;
		QueuedView.UnconstrainedViewRect = {0, 0, 64, 64};
		QueuedView.Settings.Mode.VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled;
		QueuedView.Settings.AmbientOcclusion.bEnabled = false;
		QueuedView.Settings.PostProcess.Materials = {*Slot};
		FSceneViewFamily QueuedFamily(&*Scene, std::move(QueuedView));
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
			Rendered = Result.Result == ERenderViewResult::Success;
		};
		Renderer.BeginRenderingViewFamily(std::move(QueuedFamily), std::move(Output));
		SlotOwner.Reset();
		CollectGarbage(EObjectFlags::Standalone);
		FlushRenderingCommands();
		EXPECT_TRUE(Rendered);
		EXPECT_FALSE(Slot->GetProxy_GameThread());
		FByteBuffer RetiredBloom;
		Render(64, 2, false, RetiredBloom, true);
		FByteBuffer BaselineBloom;
		Slot.reset();
		Render(64, 2, false, BaselineBloom, true);
		EXPECT_EQ(RetiredBloom, BaselineBloom);
		EnqueueRenderCommand("PostProcessRemoveInputs", [&](FRHICommandListImmediate&) {
			FSceneInterfaceTestAccess::RemovePrimitiveProxy(*Scene, FPrimitiveComponentId(8041));
			FSceneInterfaceTestAccess::RemovePrimitiveProxy(*Scene, FPrimitiveComponentId(8040));
		});
		FlushRenderingCommands();
	}
	CollectGarbage(EObjectFlags::Standalone); FlushRenderingCommands();
}
