#pragma once

#include "NativeDerivedDataCacheEnvironment.h"
#include "NativeTestEnvironments.h"
#include "NativeTaskEnvironment.h"
#include "NativeAssetEnvironment.h"
#include "NativeRenderingEnvironment.h"
#include "../../SceneViewWarmup.h"
#include "Materials/MaterialInterface.h"
#include "RenderGraphAssertionTestSupport.h"
#include "PreDisplayReadbackTestSupport.h"
#include "GBufferReadbackTestSupport.h"
#include "TextureCopyReadbackTestSupport.h"
#include "Materials/MaterialExpressionTextureCoordinates.h"
#include "Materials/MaterialExpressionVector.h"
#include "QualificationViewPreparation.h"
#include "DObject/Package.h"
#include "AssetRegistry/Scan.h"
#include "Misc/MountPaths.h"
#include "AssetForge/Builtins/PBRMaterialParameters.h"
#include "AssetForge/Builtins/PBRSurfaceMaterial.h"
#include "CoreGlobals.h"
#include "Components/SkyLightComponent.h"
#include "SkyMeshTestSupport.h"
#include "EngineTestEnvironment.h"
#include "Actors/SkyLightActor.h"
#include "Engine/World.h"
#include "Engine/Level.h"
#include "Rendering/SkyLightSceneProxy.h"
#include "DynamicRHI.h"
#include "Asset/AssetCompilingManager.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/ObjectLifecycle.h"
#include "LightSceneTestSupport.h"
#include "Rendering/StaticMeshSceneProxy.h"
#include "Rendering/InstancedStaticMeshSceneProxy.h"
#include "GBufferContract.h"
#include "HAL/PlatformLTS.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstance.h"
#include "Hash/XxHash.h"
#include "Materials/MaterialRenderProxy.h"
#include "Materials/MaterialShaderMap.h"
#include "Math/Operations.h"
#include "Modules/ModuleManager.h"
#include "Modules/ModuleTestSupport.h"
#include "NativeTestSupport.h"
#include "RHICommandList.h"
#include "RDG/RDG.h"
#include "RDG/RDGParameterStruct.h"
#include "RendererModule.h"
#include "Resources/RendererResourceCoordinator.h"
#include "Renderers/ContactShadowVisibilityRendering.h"
#include "Renderers/DirectionalShadowView.h"
#include "Renderers/ShadowMapLayout.h"
#include "Renderers/MeshSelectionDiagnostics.h"
#include "Renderers/SceneRendererProfiling.h"
#include "Renderers/SceneRenderPlan.h"
#include "Renderers/ViewRenderTelemetry.h"
#include "RenderingThread.h"
#include "SceneTestAccess.h"
#include "SceneInfo.h"
#include "Renderers/SceneOcclusion.h"
#include "Renderers/MeshPassProcessor.h"
#include "Renderers/MeshDrawCommandPassSet.h"
#include "Renderers/ViewInfo.h"
#include "Scene.h"
#include "GPUScene.h"
#include "MeshReadbackTestSupport.h"
#include "Rendering/SplineMeshSceneProxy.h"
#include "SceneView.h"
#include "StaticMesh/StaticMeshResources.h"
#include "GeometryDepthCaptureTestSupport.h"
#include "Renderers/DirectionalShadowRenderer.h"
#include "ShaderBuild/ShaderPaths.h"
#include "Misc/FileHelper.h"

#include <gtest/gtest.h>

namespace
{
	class FDirectionalShadowAssetCompilingEnvironment final
		: public Durin::Testing::FAssetEnvironment
	{
	public:
		auto SetUp() -> void override
		{
			const auto Root = Durin::Testing::CreateTestFixtureDirectory("ShadowDepthQualification");
			std::filesystem::create_directories(Root / "Source");
			const auto Source = Durin::Tests::DepthCaptureSource;
			ASSERT_TRUE(Durin::FFileHelper::SaveArrayToFile(std::span(
				reinterpret_cast<const std::byte*>(Source.data()), Source.size()), Root / "Source/Depth.slang"));
			Durin::FShaderPaths::RegisterMountPoint("/GeometryQualification/",
				(Root / "Source").generic_string(), (Root / "Cache").generic_string());
			ASSERT_NO_FATAL_FAILURE(FAssetEnvironment::SetUp());
			ASSERT_TRUE(Durin::FMountPaths::InitDefaultMountPoints());
			ASSERT_TRUE(Durin::RefreshAssetRegistry());
			Durin::InitializeAssetCompilingManager();
			Durin::FModuleManager::Get().LoadModuleChecked("ShaderBuild");
			ASSERT_TRUE(Durin::Tests::PrepareGeometryDepthCaptureShadersSync());
		}

		auto TearDown() -> void override
		{
			Durin::Tests::GeometryDepthCaptureMap.Reset();
			Durin::ShutdownAssetCompilingManager();
			FAssetEnvironment::TearDown();
			Durin::FModuleManager::Get().UnloadModule("ShaderBuild", true);
		}
	};

	struct FPrimitivePlacement
	{
		Durin::FVector3 Translation{0.0};
		Durin::FVector3 Scale{1.0};
		double RotationYDegrees = 0.0;
		double RotationZDegrees = 0.0;
		bool bMasked = false;
		bool bSingleSidedBox = false;
	};

	Durin::FViewRenderTelemetry GLastTelemetry;

	auto CaptureTelemetry(const Durin::FViewRenderTelemetry& Telemetry) -> void
	{
		GLastTelemetry = Telemetry;
	}


	auto MakeQuadRenderData() -> std::unique_ptr<Durin::FStaticMeshRenderData>
	{
		auto Data = std::make_unique<Durin::FStaticMeshRenderData>();
		Data->MaterialSlots = {{"Surface", 0}};
		auto& LOD = Data->LODResources.emplace_back();
		const std::vector<Durin::FVector3f> Positions{
			{-1.0f, -1.0f, 0.0f},
			{1.0f, -1.0f, 0.0f},
			{1.0f, 1.0f, 0.0f},
			{-1.0f, 1.0f, 0.0f}
		};
		LOD.VertexBuffers.PositionVertexBuffer.Init(Positions);
		LOD.VertexBuffers.StaticMeshVertexBuffer.TangentsVertexBuffer.Init(
			std::vector<Durin::FVector3f>(4, {0.0f, 0.0f, 1.0f}),
			std::vector<Durin::FVector4f>(4, {1.0f, 0.0f, 0.0f, 1.0f})
		);
		std::array<std::vector<Durin::FVector2f>, Durin::MaxStaticMeshUVChannels>
			UVs;
		UVs[0] = {{0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}, {0.0f, 1.0f}};
		LOD.VertexBuffers.StaticMeshVertexBuffer.TexCoordVertexBuffer.Init(
			std::move(UVs), 4, 1
		);
		LOD.VertexBuffers.ColorVertexBuffer.Init(
			std::vector<Durin::FVector4f>(4, Durin::FVector4f(1.0f)), 4
		);
		LOD.IndexBuffer.Init({0, 1, 2, 0, 2, 3});
		LOD.Sections.push_back({.Name = "Surface", .FirstIndex = 0, .IndexCount = 6, .MinVertexIndex = 0, .MaxVertexIndex = 3, .MaterialSlotIndex = 0, .LocalBounds = Durin::FBox({-1.0, -1.0, 0.0}, {1.0, 1.0, 0.0})});
		LOD.LocalBounds = LOD.Sections[0].LocalBounds;
		LOD.NumTexCoords = 1;
		LOD.bHasColorVertexData = true;
		Data->LODVertexFactories.resize(1);
		Data->RecalculateBounds();
		return Data;
	}

	auto MakeBoxRenderData() -> std::unique_ptr<Durin::FStaticMeshRenderData>
	{
		auto Data = MakeQuadRenderData();
		auto& LOD = Data->LODResources[0];
		LOD.VertexBuffers.PositionVertexBuffer.Init({
			{-1,-1,-1}, {1,-1,-1}, {1,1,-1}, {-1,1,-1},
			{-1,-1,1}, {1,-1,1}, {1,1,1}, {-1,1,1}});
		LOD.VertexBuffers.StaticMeshVertexBuffer.TangentsVertexBuffer.Init(
			std::vector<Durin::FVector3f>(8, {0,0,1}), std::vector<Durin::FVector4f>(8, {1,0,0,1}));
		std::array<std::vector<Durin::FVector2f>, Durin::MaxStaticMeshUVChannels> UVs;
		UVs[0].resize(8);
		LOD.VertexBuffers.StaticMeshVertexBuffer.TexCoordVertexBuffer.Init(std::move(UVs), 8, 1);
		LOD.VertexBuffers.ColorVertexBuffer.Init(std::vector<Durin::FVector4f>(8, Durin::FVector4f(1)), 8);
		LOD.IndexBuffer.Init({0,2,1,0,3,2,4,5,6,4,6,7,0,1,5,0,5,4,3,7,6,3,6,2,0,4,7,0,7,3,1,2,6,1,6,5});
		LOD.Sections[0].IndexCount = 36;
		LOD.Sections[0].MaxVertexIndex = 7;
		LOD.LocalBounds = Durin::FBox({-1,-1,-1},{1,1,1});
		LOD.Sections[0].LocalBounds = LOD.LocalBounds;
		Data->RecalculateBounds();
		return Data;
	}

	auto MakeMaterialInstance(Durin::EMaterialBlendMode BlendMode, const Durin::FVector3& BaseColor,
		Durin::EMaterialShadingModel ShadingModel, const Durin::FVector3& Emissive, float Opacity, bool bTwoSided)
		-> Durin::DMaterialInstanceConstant*
	{
		static uint64 MaterialIndex = 0;
		++MaterialIndex;
		static Durin::FObjectKey RootHandle;
		auto* Root = Durin::Cast<Durin::DMaterial>(RootHandle.ResolveObjectPtr());
		if (!Durin::IsValid(Root))
		{
			Root = Durin::NewObject<Durin::DMaterial>();
			if (!Root || !Durin::AssetForge::Builtins::MakePBRSurfaceMaterialMRExpressions().Apply(*Root))
			{
				ADD_FAILURE() << "Failed to create the shared variant graph.";
				return {};
			}
			// Instances with the root's static properties use its shader map.
			EXPECT_TRUE(Durin::RequestMaterialRecompile(*Root));
			Durin::DObject* RootObject = Root;
			Durin::FAssetCompilingManager::Get().FinishCompilationForObjects(
				std::span<Durin::DObject* const>(&RootObject, 1));
			RootHandle = Durin::FObjectKey(Root);
		}
		auto* Material = Durin::NewObject<Durin::DMaterialInstanceConstant>(Durin::GetTransientPackage(), std::format("DirectionalShadowMaterial{}", MaterialIndex));
		Durin::FMaterialPropertyOverrides Overrides;
		Overrides.bOverrideBlendMode = true;
		Overrides.bOverrideShadingModel = true;
		Overrides.bOverrideTwoSided = true;
		Overrides.bOverrideOpacityMaskThreshold = true;
		Overrides.Values.BlendMode = BlendMode;
		Overrides.Values.ShadingModel = ShadingModel;
		Overrides.Values.bTwoSided = bTwoSided;
		Overrides.Values.OpacityMaskThreshold = 0.4f;
		EXPECT_TRUE(Material->SetParentAndPropertyOverrides(Root, Overrides));
		// Recreate the old Unlit color explicitly; the new execution root is EmissiveColor.
		const auto AuthoredEmissive = ShadingModel == Durin::EMaterialShadingModel::Unlit
			? Durin::FVector3(std::clamp(BaseColor.x, 0.0, 1.0), std::clamp(BaseColor.y, 0.0, 1.0), std::clamp(BaseColor.z, 0.0, 1.0)) + Emissive
			: Emissive;
		EXPECT_TRUE(Material->SetVectorParameterValue(
			Durin::AssetForge::Builtins::MaterialParameters::EmissiveName(), AuthoredEmissive));
		EXPECT_TRUE(Material->SetVectorParameterValue(
			Durin::AssetForge::Builtins::MaterialParameters::BaseColorName(), BaseColor));
		if (BlendMode == Durin::EMaterialBlendMode::Translucent)
			EXPECT_TRUE(Material->SetScalarParameterValue(
				Durin::AssetForge::Builtins::MaterialParameters::OpacityName(), Opacity));
		if (BlendMode == Durin::EMaterialBlendMode::Masked)
			EXPECT_TRUE(Material->SetScalarParameterValue(
				Durin::AssetForge::Builtins::MaterialParameters::OpacityMaskName(), 1.0f));
		if (Material->GetMaterialResourceStatus().State == Durin::EMaterialResourceState::Unrequested)
			EXPECT_TRUE(Durin::RequestMaterialRecompile(*Material));
		Durin::DObject* Object = Material;
		Durin::FAssetCompilingManager::Get().FinishCompilationForObjects(
			std::span<Durin::DObject* const>(&Object, 1));
		if (!Material->GetMaterialResourceStatus().IsReady()
			|| !Material->GetGameThreadShaderMap())
		{
			std::string Errors;
			for (const auto& Diagnostic : Material->GetMaterialResourceDiagnostics())
				Errors += Diagnostic.Message + "\n";
			ADD_FAILURE() << "Directional-shadow test material " << MaterialIndex
				<< " failed (blend=" << static_cast<int>(BlendMode)
				<< ", state=" << static_cast<int>(Material->GetMaterialResourceStatus().State) << "). " << Errors;
			return {};
		}
		return Material;
	}

	auto MakeMaterial(Durin::EMaterialBlendMode BlendMode, const Durin::FVector3& BaseColor,
		Durin::EMaterialShadingModel ShadingModel = Durin::EMaterialShadingModel::DefaultLit,
		const Durin::FVector3& Emissive = Durin::FVector3(0.0), float Opacity = 1.0f, bool bTwoSided = true)
		-> Durin::FMaterialRenderProxy*
	{
		auto* Instance = MakeMaterialInstance(BlendMode, BaseColor, ShadingModel, Emissive, Opacity, bTwoSided);
		return Instance ? Instance->GetRenderProxy() : nullptr;
	}

	auto MakeTransform(const FPrimitivePlacement& Placement) -> Durin::FMatrix
	{
		Durin::FMatrix Transform = Durin::Math::TranslationMatrix(Placement.Translation);
		if (Placement.RotationYDegrees != 0.0)
		{
			Transform = Durin::Math::RotateDegrees(
				Transform, Placement.RotationYDegrees, Durin::FVectorConstants::Right);
		}
		if (Placement.RotationZDegrees != 0.0)
		{
			Transform = Durin::Math::RotateDegrees(
				Transform, Placement.RotationZDegrees, Durin::FVectorConstants::Up);
		}
		return Durin::Math::Scale(Transform, Placement.Scale);
	}

}
