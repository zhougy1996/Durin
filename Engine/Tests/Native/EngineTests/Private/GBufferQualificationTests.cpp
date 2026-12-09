#include "QualificationViewPreparation.h"
#include "DObject/Package.h"
#include "AssetForge/Builtins/PBRMaterialParameters.h"
#include "Materials/StandardMaterialFunctionTestFixture.h"
#include "CoreGlobals.h"
#include "VulkanEngineTestSupport.h"
#include "DynamicRHI.h"
#include "Asset/AssetCompilingManager.h"
#include "AssetRegistry/Catalog.h"
#include "EngineTestSupport.h"
#include "LightSceneTestSupport.h"
#include "LightSceneTestSupport.h"
#include "Rendering/LightSceneProxy.h"
#include "Rendering/SplineMeshSceneProxy.h"
#include "Rendering/StaticMeshSceneProxy.h"
#include "HAL/PlatformLTS.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstance.h"
#include "Materials/MaterialRenderProxy.h"
#include "Math/Operations.h"
#include "Misc/Paths.h"
#include "Misc/MountPaths.h"
#include "Misc/MountPathTestSupport.h"
#include "Modules/ModuleManager.h"
#include "Modules/ModuleTestSupport.h"
#include "NativeTestSupport.h"
#include "RHI.h"
#include "RHICommandList.h"
#include "RHIGlobals.h"
#include "RendererModule.h"
#include "Renderers/ContactShadowRenderer.h"
#include "Renderers/DeferredDirectionalLightingRenderer.h"
#include "Renderers/DirectionalShadowRenderer.h"
#include "Renderers/GBufferRenderer.h"
#include "Renderers/GroundTruthAmbientOcclusionRenderer.h"
#include "Renderers/PostProcessRenderer.h"
#include "Renderers/SceneRendererProfiling.h"
#include "Renderers/SceneVisibility.h"
#include "RenderingThread.h"
#include "SceneTestAccess.h"
#include "SceneView.h"
#include "StaticMesh/StaticMeshResources.h"
#include <vulkan/vulkan.hpp>
#include "VulkanDynamicRHI.h"
#include "RDG/RDG.h"


#include <gtest/gtest.h>
namespace
{
	constexpr uint32 TimingWidth = 1920;
	constexpr uint32 TimingHeight = 1080;
	constexpr uint32 WarmupFrames = 30;
	constexpr uint32 MeasuredFrames = 120;
	std::vector<Durin::FGPUTimingQueryRHIRef>* GSceneTimingQueries = nullptr;
	std::vector<Durin::FGPUTimingQueryRHIRef>* GGBufferTimingQueries = nullptr;
	std::vector<Durin::FGPUTimingQueryRHIRef>* GGPUCullingTimingQueries = nullptr;
	std::vector<Durin::FGPUTimingQueryRHIRef>* GDeferredTimingQueries = nullptr;
	std::vector<Durin::FGPUTimingQueryRHIRef>*
		GVolumetricCloudTimingQueries = nullptr;
	std::vector<Durin::FGPUTimingQueryRHIRef>*
		GSortedTranslucencyTimingQueries = nullptr;
	std::vector<Durin::FGPUTimingQueryRHIRef>* GPostProcessTimingQueries = nullptr;
	std::vector<Durin::FGPUTimingQueryRHIRef>* GShadowTimingQueries = nullptr;
	std::vector<Durin::FGPUTimingQueryRHIRef>* GContactTimingQueries = nullptr;
	Durin::FContactShadowVisibilityRenderer::ERoute GExpectedContactRoute =
		Durin::FContactShadowVisibilityRenderer::ERoute::FactorOne;
	std::vector<Durin::FGPUTimingQueryRHIRef>*
		GGroundTruthAmbientOcclusionTimingQueries = nullptr;
	std::vector<Durin::FGPUTimingQueryRHIRef>*
		GGroundTruthAmbientOcclusionFilterTimingQueries = nullptr;
	std::vector<Durin::FGPUTimingQueryRHIRef>*
		GGroundTruthAmbientOcclusionResolveTimingQueries = nullptr;
	std::vector<Durin::FGPUTimingQueryRHIRef>*
		GGroundTruthAmbientOcclusionFeatureTimingQueries = nullptr;
	Durin::FByteBuffer* GGroundTruthAmbientOcclusionPixels = nullptr;
	Durin::FByteBuffer* GGroundTruthAmbientOcclusionFilteredPixels = nullptr;
	Durin::FByteBuffer* GSpecularAASurfacePixels = nullptr;
	std::array<Durin::FByteBuffer, 4>* GGPUCullingGBufferPixels = nullptr;
	Durin::FViewRenderTelemetry GLastTelemetry;
	std::vector<uint64>* GGraphAuthoringDurations = nullptr;
	std::vector<Durin::FRDGStatistics>* GGraphCPUStatistics = nullptr;
	std::vector<uint32>* GGraphBatchCounts = nullptr;
	auto CaptureGraphAuthoring(uint64 Nanoseconds) -> void
	{
		if (GGraphAuthoringDurations) GGraphAuthoringDurations->push_back(Nanoseconds);
	}
	auto CaptureGraphCPU(const Durin::FRDGStatistics& Statistics, uint32 SubmissionBatches) -> void
	{
		if (GGraphCPUStatistics) GGraphCPUStatistics->push_back(Statistics);
		if (GGraphBatchCounts) GGraphBatchCounts->push_back(SubmissionBatches);
	}

	class FGBufferQualificationEnvironment final : public testing::Environment
	{
	public:
		auto SetUp() -> void override
		{
			InitializeDObjectSystem();
			Durin::InitializeAssetCompilingManager();
			MountRegistry = std::make_unique<
				Durin::Testing::FScopedMountRegistryFixture>();
			ASSERT_TRUE(Durin::FMountPaths::InitDefaultMountPoints());
			ASSERT_TRUE(Durin::RefreshAssetRegistry());
		}

		auto TearDown() -> void override
		{
			Durin::ShutdownAssetCompilingManager();
			MountRegistry.reset();
		}

	private:
		std::unique_ptr<Durin::Testing::FScopedMountRegistryFixture>
			MountRegistry;
	};

	[[maybe_unused]] testing::Environment* GGBufferQualificationEnvironment =
		testing::AddGlobalTestEnvironment(new FGBufferQualificationEnvironment);

	auto MakeMaterial(
		const char* Name,
		Durin::EMaterialBlendMode BlendMode,
		Durin::EMaterialShadingModel ShadingModel,
		const Durin::FVector3& BaseColor,
		float Metallic = 0.0f,
		float Roughness = 0.5f,
		float Opacity = 1.0f,
		double EmissiveScale = 1.0) -> Durin::DMaterialInstance*
	{
		static Durin::FObjectKey RootHandle;
		auto* Root = Durin::Cast<Durin::DMaterial>(Durin::ResolveObjectKey(RootHandle));
		if (!Durin::IsValid(Root))
		{
			Root = Durin::NewObject<Durin::DMaterial>();
			if (!Root || !Durin::Testing::SetStandardMaterialExpressionsForTest(*Root))
			{
				ADD_FAILURE() << "Failed to create the shared variant graph.";
				return {};
			}
			RootHandle = Durin::FObjectKey(Root);
		}
		auto* Material = Durin::NewObject<Durin::DMaterialInstanceConstant>(Durin::GetTransientPackage(), Name);
		Durin::FMaterialPropertyOverrides Overrides;
		Overrides.bOverrideBlendMode = true;
		Overrides.bOverrideShadingModel = true;
		Overrides.bOverrideTwoSided = true;
		Overrides.bOverrideOpacityMaskThreshold = true;
		Overrides.Values.BlendMode = BlendMode;
		Overrides.Values.ShadingModel = ShadingModel;
		Overrides.Values.bTwoSided = true;
		Overrides.Values.OpacityMaskThreshold = 0.333f;
		EXPECT_TRUE(Material->SetParentAndPropertyOverrides(Root, Overrides));
		if (ShadingModel == Durin::EMaterialShadingModel::Unlit)
			EXPECT_TRUE(Material->SetVectorParameterValue(Durin::AssetForge::Builtins::MaterialParameters::EmissiveName(),
				Durin::FVector3(std::clamp(BaseColor.x, 0.0, 1.0), std::clamp(BaseColor.y, 0.0, 1.0), std::clamp(BaseColor.z, 0.0, 1.0)) * EmissiveScale));
		EXPECT_TRUE(Material->SetVectorParameterValue(
			Durin::AssetForge::Builtins::MaterialParameters::BaseColorName(), BaseColor));
		EXPECT_TRUE(Material->SetScalarParameterValue(
			Durin::AssetForge::Builtins::MaterialParameters::MetallicName(), Metallic));
		EXPECT_TRUE(Material->SetScalarParameterValue(
			Durin::AssetForge::Builtins::MaterialParameters::RoughnessName(), Roughness));
		if (BlendMode == Durin::EMaterialBlendMode::Translucent)
			EXPECT_TRUE(Material->SetScalarParameterValue(
				Durin::AssetForge::Builtins::MaterialParameters::OpacityName(), Opacity));
		if (Material->GetMaterialCompileStatus().State
			== Durin::EMaterialCompileState::NeverRequested)
			EXPECT_TRUE(Durin::RequestMaterialRecompile(*Material));
		Durin::DObject* Object = Material;
		Durin::FAssetCompilingManager::Get().FinishCompilationForObjects(
			std::span<Durin::DObject* const>(&Object, 1));
		if (!Material->GetMaterialCompileStatus().IsCurrent()
			|| !Material->GetGameThreadShaderMap())
		{
			ADD_FAILURE() << "GBuffer qualification material compilation failed: "
				<< Name;
			return nullptr;
		}
		return Material;
	}

	auto ReadColorTexture(
		Durin::FRHICommandListImmediate& CommandList,
		Durin::FRHITexture* Source,
		Durin::FByteBuffer& Pixels) -> void
	{
		const auto Desc = Durin::FRHITextureCreateDesc::Create2D(
			"GBufferQualificationColorReadback", Source->GetSizeX(),
			Source->GetSizeY(), Source->GetFormat())
			.SetFlags(Durin::ETextureCreateFlags::DestinationCopy
				| Durin::ETextureCreateFlags::CPUReadback
				| Durin::ETextureCreateFlags::ShaderResource);
		Durin::FTextureRHIRef Readback =
			Durin::GDynamicRHI->RHICreateTexture(CommandList, Desc);
		ASSERT_NE(Readback, nullptr);
		const Durin::FRHITextureSubresourceRange Whole{
			Durin::ERHITextureAspect::Color, 0, 1, 0, 1};
		CommandList.TransitionTextures(std::array{
			Durin::FRHITextureTransition{Source, Whole,
				Durin::ERHIAccess::GraphicsShaderRead,
				Durin::ERHIAccess::TransferRead},
			Durin::FRHITextureTransition{Readback, Whole,
				Durin::ERHIAccess::Discard,
				Durin::ERHIAccess::TransferWrite}});
		CommandList.CopyTexture(
			Source, Readback,
			std::array{Durin::FRHITextureCopyRegion{
				.Extent = {Source->GetSizeX(), Source->GetSizeY(), 1}}});
		CommandList.TransitionTextures(std::array{
			Durin::FRHITextureTransition{Source, Whole,
				Durin::ERHIAccess::TransferRead,
				Durin::ERHIAccess::GraphicsShaderRead},
			Durin::FRHITextureTransition{Readback, Whole,
				Durin::ERHIAccess::TransferWrite,
				Durin::ERHIAccess::GraphicsShaderRead}});
		ASSERT_TRUE(Durin::GDynamicRHI->RHIReadTexture2D(
			CommandList, Readback, 0, 0, Pixels));
	}


	auto CaptureGBufferTiming(const Durin::FGPUTimingQueryRHIRef& Query) -> void
	{
		if (GGBufferTimingQueries != nullptr)
			GGBufferTimingQueries->push_back(Query);
	}

	auto CaptureGPUCullingTiming(
		const Durin::FGPUTimingQueryRHIRef& Query) -> void
	{
		if (GGPUCullingTimingQueries != nullptr)
			GGPUCullingTimingQueries->push_back(Query);
	}

	auto CaptureSceneTiming(const Durin::FGPUTimingQueryRHIRef& Query) -> void
	{
		if (GSceneTimingQueries != nullptr)
			GSceneTimingQueries->push_back(Query);
	}

	auto CaptureDeferredTiming(const Durin::FGPUTimingQueryRHIRef& Query) -> void
	{
		if (GDeferredTimingQueries != nullptr)
			GDeferredTimingQueries->push_back(Query);
	}

	auto CaptureVolumetricCloudTiming(
		const Durin::FGPUTimingQueryRHIRef& Query) -> void
	{
		if (GVolumetricCloudTimingQueries != nullptr)
			GVolumetricCloudTimingQueries->push_back(Query);
	}

	auto CaptureSortedTranslucencyTiming(
		const Durin::FGPUTimingQueryRHIRef& Query) -> void
	{
		if (GSortedTranslucencyTimingQueries != nullptr)
			GSortedTranslucencyTimingQueries->push_back(Query);
	}

	auto CapturePostProcessTiming(const Durin::FGPUTimingQueryRHIRef& Query) -> void
	{
		if (GPostProcessTimingQueries != nullptr)
			GPostProcessTimingQueries->push_back(Query);
	}

	auto CaptureShadowTiming(const Durin::FGPUTimingQueryRHIRef& Query) -> void
	{
		if (GShadowTimingQueries != nullptr)
			GShadowTimingQueries->push_back(Query);
	}

	auto CaptureContactTiming(const Durin::FGPUTimingQueryRHIRef& Query,
		Durin::FContactShadowVisibilityRenderer::ERoute Route) -> void
	{
		if (GContactTimingQueries != nullptr && Route == GExpectedContactRoute)
			GContactTimingQueries->push_back(Query);
	}

	auto CaptureGroundTruthAmbientOcclusionTiming(
		const Durin::FGPUTimingQueryRHIRef& Query
	) -> void
	{
		if (GGroundTruthAmbientOcclusionTimingQueries != nullptr)
			GGroundTruthAmbientOcclusionTimingQueries->push_back(Query);
	}

	auto CaptureGroundTruthAmbientOcclusionFilterTiming(
		const Durin::FGPUTimingQueryRHIRef& Query
	) -> void
	{
		if (GGroundTruthAmbientOcclusionFilterTimingQueries != nullptr)
			GGroundTruthAmbientOcclusionFilterTimingQueries->push_back(Query);
	}

	auto CaptureGroundTruthAmbientOcclusionResolveTiming(
		const Durin::FGPUTimingQueryRHIRef& Query) -> void
	{
		if (GGroundTruthAmbientOcclusionResolveTimingQueries != nullptr)
			GGroundTruthAmbientOcclusionResolveTimingQueries->push_back(Query);
	}

	auto CaptureGroundTruthAmbientOcclusionFeatureTiming(
		const Durin::FGPUTimingQueryRHIRef& Query) -> void
	{
		if (GGroundTruthAmbientOcclusionFeatureTimingQueries != nullptr)
			GGroundTruthAmbientOcclusionFeatureTimingQueries->push_back(Query);
	}

	auto CaptureGroundTruthAmbientOcclusion(
		Durin::FRHICommandListImmediate& CommandList,
		Durin::FRHITexture* RawVisibility,
		bool bFiltered
	) -> void
	{
		auto* Pixels = bFiltered ? GGroundTruthAmbientOcclusionFilteredPixels : GGroundTruthAmbientOcclusionPixels;
		if (Pixels == nullptr) return;
		const auto Desc = Durin::FRHITextureCreateDesc::Create2D(
							  "GroundTruthAmbientOcclusionReadback",
							  RawVisibility->GetSizeX(), RawVisibility->GetSizeY(),
							  RawVisibility->GetFormat()
		)
							  .SetFlags(Durin::ETextureCreateFlags::DestinationCopy | Durin::ETextureCreateFlags::CPUReadback | Durin::ETextureCreateFlags::ShaderResource);
		Durin::FTextureRHIRef Readback =
			Durin::GDynamicRHI->RHICreateTexture(CommandList, Desc);
		ASSERT_NE(Readback, nullptr);
		const Durin::FRHITextureSubresourceRange Whole{
			Durin::ERHITextureAspect::Color, 0, 1, 0, 1
		};
		CommandList.TransitionTextures(std::array{
			Durin::FRHITextureTransition{RawVisibility, Whole, Durin::ERHIAccess::GraphicsShaderRead, Durin::ERHIAccess::TransferRead},
			Durin::FRHITextureTransition{Readback, Whole, Durin::ERHIAccess::Discard, Durin::ERHIAccess::TransferWrite}
		});
		CommandList.CopyTexture(RawVisibility, Readback, std::array{Durin::FRHITextureCopyRegion{.Extent = {RawVisibility->GetSizeX(), RawVisibility->GetSizeY(), 1}}});
		CommandList.TransitionTextures(std::array{
			Durin::FRHITextureTransition{RawVisibility, Whole, Durin::ERHIAccess::TransferRead, Durin::ERHIAccess::GraphicsShaderRead},
			Durin::FRHITextureTransition{Readback, Whole, Durin::ERHIAccess::TransferWrite, Durin::ERHIAccess::GraphicsShaderRead}
		});
		ASSERT_TRUE(Durin::GDynamicRHI->RHIReadTexture2D(
			CommandList, Readback, 0, 0,
			*Pixels
		));
	}

	auto CaptureTelemetry(const Durin::FViewRenderTelemetry& Telemetry) -> void
	{
		GLastTelemetry = Telemetry;
	}

	auto CaptureSpecularAAGBuffer(
		Durin::FRHICommandListImmediate& CommandList,
		Durin::FRHITexture*,
		Durin::FRHITexture*,
		Durin::FRHITexture* Surface,
		Durin::FRHITexture*,
		Durin::FRHITexture*) -> void
	{
		if (GSpecularAASurfacePixels == nullptr) return;
		const auto Desc = Durin::FRHITextureCreateDesc::Create2D(
			"SpecularAASurfaceReadback", Surface->GetSizeX(), Surface->GetSizeY(),
			Surface->GetFormat())
			.SetFlags(Durin::ETextureCreateFlags::DestinationCopy
				| Durin::ETextureCreateFlags::CPUReadback
				| Durin::ETextureCreateFlags::ShaderResource);
		Durin::FTextureRHIRef Readback =
			Durin::GDynamicRHI->RHICreateTexture(CommandList, Desc);
		ASSERT_NE(Readback, nullptr);
		const Durin::FRHITextureSubresourceRange Whole{
			Durin::ERHITextureAspect::Color, 0, 1, 0, 1};
		CommandList.TransitionTextures(std::array{
			Durin::FRHITextureTransition{Surface, Whole,
				Durin::ERHIAccess::GraphicsShaderRead,
				Durin::ERHIAccess::TransferRead},
			Durin::FRHITextureTransition{Readback, Whole,
				Durin::ERHIAccess::Discard,
				Durin::ERHIAccess::TransferWrite}});
		CommandList.CopyTexture(
			Surface, Readback,
			std::array{Durin::FRHITextureCopyRegion{
				.Extent = {Surface->GetSizeX(), Surface->GetSizeY(), 1}}});
		CommandList.TransitionTextures(std::array{
			Durin::FRHITextureTransition{Surface, Whole,
				Durin::ERHIAccess::TransferRead,
				Durin::ERHIAccess::GraphicsShaderRead},
			Durin::FRHITextureTransition{Readback, Whole,
				Durin::ERHIAccess::TransferWrite,
				Durin::ERHIAccess::GraphicsShaderRead}});
		ASSERT_TRUE(Durin::GDynamicRHI->RHIReadTexture2D(
			CommandList, Readback, 0, 0, *GSpecularAASurfacePixels));
	}

	auto CaptureGPUCullingGBuffer(
		Durin::FRHICommandListImmediate& CommandList,
		Durin::FRHITexture* Material,
		Durin::FRHITexture* Normals,
		Durin::FRHITexture* Surface,
		Durin::FRHITexture* Emissive,
		Durin::FRHITexture*) -> void
	{
		if (GGPUCullingGBufferPixels == nullptr) return;
		const std::array Textures{Material, Normals, Surface, Emissive};
		for (size_t Index = 0; Index < Textures.size(); ++Index)
			ReadColorTexture(CommandList, Textures[Index],
				(*GGPUCullingGBufferPixels)[Index]);
	}

	auto MakeStaticQuad() -> std::unique_ptr<Durin::FStaticMeshRenderData>
	{
		auto Data = std::make_unique<Durin::FStaticMeshRenderData>();
		Data->MaterialSlots = {{"Opaque", 0}};
		auto& LOD = Data->LODResources.emplace_back();
		LOD.VertexBuffers.PositionVertexBuffer.Init({{0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 0.0f}, {0.0f, 1.0f, 0.0f}});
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
		LOD.Sections.push_back({.Name = "Opaque", .FirstIndex = 0, .IndexCount = 6, .MinVertexIndex = 0, .MaxVertexIndex = 3, .MaterialSlotIndex = 0, .LocalBounds = Durin::FBox({0.0, 0.0, 0.0}, {1.0, 1.0, 0.0})});
		LOD.LocalBounds = LOD.Sections[0].LocalBounds;
		Data->LODVertexFactories.resize(1);
		Data->RecalculateBounds();
		return Data;
	}

	auto MakeSpecularAAQuad() -> std::unique_ptr<Durin::FStaticMeshRenderData>
	{
		constexpr uint32 QuadsPerAxis = 8;
		constexpr uint32 VerticesPerAxis = QuadsPerAxis + 1;
		constexpr float Extent = 0.25f;
		auto Data = std::make_unique<Durin::FStaticMeshRenderData>();
		Data->MaterialSlots = {{"Opaque", 0}};
		auto& LOD = Data->LODResources.emplace_back();
		std::vector<Durin::FVector3f> Positions;
		std::vector<Durin::FVector3f> Normals;
		std::vector<Durin::FVector4f> Tangents;
		std::array<std::vector<Durin::FVector2f>, Durin::MaxStaticMeshUVChannels>
			UVs;
		Positions.reserve(VerticesPerAxis * VerticesPerAxis);
		Normals.reserve(VerticesPerAxis * VerticesPerAxis);
		Tangents.reserve(VerticesPerAxis * VerticesPerAxis);
		UVs[0].reserve(VerticesPerAxis * VerticesPerAxis);
		for (uint32 Y = 0; Y < VerticesPerAxis; ++Y)
		{
			for (uint32 X = 0; X < VerticesPerAxis; ++X)
			{
				const float U = static_cast<float>(X) / QuadsPerAxis;
				const float V = static_cast<float>(Y) / QuadsPerAxis;
				Positions.push_back({
					-Extent + 2.0f * Extent * U,
					-Extent + 2.0f * Extent * V, 0.0f});
				const float NormalX = ((X + Y) & 1u) == 0u ? -0.8f : 0.8f;
				Normals.push_back({NormalX, 0.0f, 0.6f});
				Tangents.push_back({0.0f, 1.0f, 0.0f, 1.0f});
				UVs[0].push_back({U, V});
			}
		}
		std::vector<uint32> Indices;
		Indices.reserve(QuadsPerAxis * QuadsPerAxis * 6u);
		for (uint32 Y = 0; Y < QuadsPerAxis; ++Y)
		{
			for (uint32 X = 0; X < QuadsPerAxis; ++X)
			{
				const uint32 A = Y * VerticesPerAxis + X;
				const uint32 B = A + 1u;
				const uint32 C = A + VerticesPerAxis;
				const uint32 D = C + 1u;
				Indices.insert(Indices.end(), {A, B, D, A, D, C});
			}
		}
		LOD.VertexBuffers.PositionVertexBuffer.Init(Positions);
		LOD.VertexBuffers.StaticMeshVertexBuffer.TangentsVertexBuffer.Init(
			Normals, Tangents);
		LOD.VertexBuffers.StaticMeshVertexBuffer.TexCoordVertexBuffer.Init(
			std::move(UVs), static_cast<uint32>(Positions.size()), 1);
		LOD.VertexBuffers.ColorVertexBuffer.Init(
			std::vector<Durin::FVector4f>(Positions.size(), Durin::FVector4f(1.0f)),
			static_cast<uint32>(Positions.size()));
		LOD.IndexBuffer.Init(Indices);
		LOD.Sections.push_back({
			.Name = "Opaque", .FirstIndex = 0,
			.IndexCount = static_cast<uint32>(Indices.size()),
			.MinVertexIndex = 0,
			.MaxVertexIndex = static_cast<uint32>(Positions.size() - 1u),
			.MaterialSlotIndex = 0,
			.LocalBounds = Durin::FBox(
				{-Extent, -Extent, 0.0}, {Extent, Extent, 0.0})});
		LOD.LocalBounds = LOD.Sections[0].LocalBounds;
		LOD.NumTexCoords = 1;
		LOD.bHasColorVertexData = true;
		Data->LODVertexFactories.resize(1);
		Data->RecalculateBounds();
		return Data;
	}

} // namespace

TEST(FGBufferQualificationTests, StaticAndSplinePassMeetsFrozenRTX3090TimingAndMemoryGates)
{
	if (!Durin::GIsGameThreadIdInitialized)
	{
		Durin::GGameThreadId = Durin::FPlatformLTS::GetCurrentThreadId();
		Durin::GIsGameThreadIdInitialized = true;
	}
	ASSERT_EQ(Durin::GDynamicRHI, nullptr);
	Durin::FModuleManager::Get().LoadModule("RenderCore");
	Durin::RHIInit(Durin::Tests::GetVulkanEngineTestInitializationContext());
	ASSERT_NE(Durin::GDynamicRHI, nullptr);
	auto* Vulkan = static_cast<Durin::VulkanRHI::IVulkanDynamicRHI*>(
		Durin::GDynamicRHI);
	vk::PhysicalDeviceProperties DeviceProperties{};
	Vulkan->RHIExecuteCommandBufferForBackendIntegration(
		[&Vulkan, &DeviceProperties](vk::CommandBuffer) {
			DeviceProperties = Vulkan->RHIGetVkPhysicalDevice().getProperties();
		});
	const std::string DeviceName = DeviceProperties.deviceName.data();
	const bool bNamedAdapter = DeviceName == "NVIDIA GeForce RTX 3090"
		&& vk::apiVersionMajor(DeviceProperties.apiVersion) == 1u
		&& vk::apiVersionMinor(DeviceProperties.apiVersion) == 4u
		&& vk::apiVersionPatch(DeviceProperties.apiVersion) == 325u;
	Durin::InitRenderingThread();
	Durin::FRendererModule Renderer;
	Durin::FModuleTestHarness RendererLifecycle("GBufferQualificationTest");
	RendererLifecycle.Start(Renderer);
	Durin::SetViewRenderTelemetrySink(CaptureTelemetry);

	auto StaticQuad = MakeStaticQuad();
	auto SpecularAAQuad = MakeSpecularAAQuad();
	Durin::EnqueueRenderCommand("GBufferQualification",
		[&](Durin::FRHICommandListImmediate& CommandList) {
			ASSERT_TRUE(StaticQuad->InitResources(CommandList));
			ASSERT_TRUE(SpecularAAQuad->InitResources(CommandList));
		}
	);
	Durin::FlushRenderingCommands();

	auto* MaterialObject = MakeMaterial(
		"GBufferQualificationLit", Durin::EMaterialBlendMode::Opaque,
		Durin::EMaterialShadingModel::DefaultLit, {0.7, 0.4, 0.2});
	ASSERT_NE(MaterialObject, nullptr);
	auto Material = MaterialObject->GetRenderProxy();
	Durin::FlushRenderingCommands();

	Durin::FSceneTestOwner SceneOwner;

	Durin::FScene& Scene = *SceneOwner;
	auto Translate = [](double X, double Y) {
		return Durin::Math::TranslationMatrix(Durin::FVector3{X, Y, 0.0});
	};
	Durin::FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, Durin::FPrimitiveComponentId(1), std::make_unique<Durin::FStaticMeshSceneProxy>(StaticQuad.get(), std::vector<Durin::FMaterialRenderProxyRef>{Material}), Translate(-1.0, -1.0));
	Durin::FSplineMeshRenderDynamicData SplineData{
		.Params = {},
		.LocalBounds = Durin::FBox({0.0, 0.0, 0.0}, {1.0, 1.0, 0.0})
	};
	SplineData.Params.EndPosition = {1.0, 0.0, 0.0};
	SplineData.Params.StartTangent = {1.0, 0.0, 0.0};
	SplineData.Params.EndTangent = {1.0, 0.0, 0.0};
	SplineData.Params.SourceForwardMin = 0.0;
	SplineData.Params.SourceForwardMax = 1.0;
	Durin::FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, Durin::FPrimitiveComponentId(2), std::make_unique<Durin::FSplineMeshSceneProxy>(StaticQuad.get(), std::vector<Durin::FMaterialRenderProxyRef>{Material}, SplineData), Translate(0.0, -1.0));
	Durin::FDirectionalLightSceneData Directional;
	Directional.Direction = {0.35, 0.2, -1.0};
	Directional.Color = {1.0f, 1.0f, 1.0f};
	Directional.Intensity = 3.0f;
	Directional.bCastShadows = true;
	auto* DirectionalToken = PublishLightForTest<Durin::FDirectionalLightSceneProxy>(
		Scene, Durin::FLightComponentId(100), Directional);
	Durin::FPointLightSceneData PointA;
	PointA.Position = {-1.5, -0.75, 2.0};
	PointA.Color = {1.0f, 0.15f, 0.05f};
	PointA.Intensity = 5.0f;
	PointA.Range = 6.0f;
	PublishLightForTest<Durin::FPointLightSceneProxy>(
		Scene, Durin::FLightComponentId(20), PointA);
	Durin::FSpotLightSceneData SpotA;
	SpotA.Position = {1.5, -0.75, 3.0};
	SpotA.Direction = {-0.15, 0.1, -1.0};
	SpotA.Color = {0.05f, 0.2f, 1.0f};
	SpotA.Intensity = 8.0f;
	SpotA.Range = 8.0f;
	SpotA.InnerConeAngle = 25.0f;
	SpotA.OuterConeAngle = 40.0f;
	PublishLightForTest<Durin::FSpotLightSceneProxy>(
		Scene, Durin::FLightComponentId(21), SpotA);
	auto PointB = PointA;
	PointB.Position = {-0.5, 1.25, 1.5};
	PointB.Color = {0.1f, 1.0f, 0.2f};
	PointB.Intensity = 3.0f;
	PointB.Range = 4.0f;
	PublishLightForTest<Durin::FPointLightSceneProxy>(
		Scene, Durin::FLightComponentId(22), PointB);
	auto SpotB = SpotA;
	SpotB.Position = {1.25, 1.25, 2.5};
	SpotB.Direction = {0.1, -0.2, -1.0};
	SpotB.Color = {1.0f, 0.6f, 0.1f};
	SpotB.Intensity = 6.0f;
	SpotB.Range = 7.0f;
	SpotB.InnerConeAngle = 20.0f;
	SpotB.OuterConeAngle = 45.0f;
	PublishLightForTest<Durin::FSpotLightSceneProxy>(
		Scene, Durin::FLightComponentId(23), SpotB);
	Durin::FlushRenderingCommands();

	auto* SpecularAAMaterialObject = MakeMaterial(
		"GBufferQualificationSpecularAA", Durin::EMaterialBlendMode::Opaque,
		Durin::EMaterialShadingModel::DefaultLit, {0.7, 0.4, 0.2}, 0.8f, 0.045f);
	ASSERT_NE(SpecularAAMaterialObject, nullptr);
	auto SpecularAAMaterial =
		SpecularAAMaterialObject->GetRenderProxy();
	Durin::FlushRenderingCommands();

	Durin::FSceneTestOwner SpecularAASceneOwner;

	Durin::FScene& SpecularAAScene = *SpecularAASceneOwner;
	Durin::FSceneInterfaceTestAccess::ReplacePrimitiveProxy(SpecularAAScene,
		Durin::FPrimitiveComponentId(200),
		std::make_unique<Durin::FStaticMeshSceneProxy>(
			SpecularAAQuad.get(),
			std::vector<Durin::FMaterialRenderProxyRef>{SpecularAAMaterial}),
		Durin::FMatrix(1.0));
	Durin::FDirectionalLightSceneData SpecularAADirectional;
	SpecularAADirectional.Direction = {0.25, 0.0, -1.0};
	SpecularAADirectional.Color = {1.0f, 1.0f, 1.0f};
	SpecularAADirectional.Intensity = 6.0f;
	PublishLightForTest<Durin::FDirectionalLightSceneProxy>(
		SpecularAAScene, Durin::FLightComponentId(201), SpecularAADirectional);
	Durin::FlushRenderingCommands();
	auto CaptureSpecularAASurface = [&Renderer, &SpecularAAScene](
		bool bEnableSpecularAA, Durin::FByteBuffer& Pixels) {
		GSpecularAASurfacePixels = &Pixels;
		Durin::SetGBufferCaptureSink(CaptureSpecularAAGBuffer);
		Durin::EnqueueRenderCommand("GBufferQualification",
			[&Renderer, &SpecularAAScene, bEnableSpecularAA](
				Durin::FRHICommandListImmediate& CommandList) {
				constexpr uint32 Width = 32;
				constexpr uint32 Height = 32;
				const auto Desc = Durin::FRHITextureCreateDesc::Create2D(
					"SpecularAAQualification", Width, Height,
					Durin::EPixelFormat::SRGBA8_UNORM)
					.SetFlags(Durin::ETextureCreateFlags::RenderTargetable
						| Durin::ETextureCreateFlags::ShaderResource);
				Durin::FTextureRHIRef Target =
					Durin::GDynamicRHI->RHICreateTexture(CommandList, Desc);
				ASSERT_NE(Target, nullptr);
				Durin::FSceneViewInitOptions View;
				View.UnconstrainedViewRect.Width = Width;
				View.UnconstrainedViewRect.Height = Height;
				View.Settings.Mode.RenderMode = Durin::ERenderMode::Unlit;
				View.Settings.Mode.VisibilityMode =
					Durin::EViewVisibilityMode::FrustumCullingDisabled;
				View.Settings.Mode.bEnableSpecularAA = bEnableSpecularAA;
				Durin::FScopedRendererQualificationPolicy Qualification({
					.bEnableGBuffer = true});
				ASSERT_TRUE(Durin::Tests::PrepareQualificationView(Renderer, CommandList, Durin::FSceneViewFamily(&SpecularAAScene, View), Target));
				++Durin::GRenderFrameCounterRenderThread;
				CommandList.GetExecutor().SubmitBeginFrame();
				Renderer.BeginFrame_RenderThread(CommandList);
				EXPECT_EQ(
					Renderer.RenderViewFamily_RenderThread(CommandList, Durin::FSceneViewFamily(&SpecularAAScene, View), Target).Result,
					Durin::ERenderViewResult::Success);
				CommandList.GetExecutor().SubmitEndFrame();
			});
		Durin::FlushRenderingCommands();
		Durin::SetGBufferCaptureSink(nullptr);
		GSpecularAASurfacePixels = nullptr;
	};
	Durin::FByteBuffer SpecularAADisabledSurface;
	Durin::FByteBuffer SpecularAAEnabledSurface;
	CaptureSpecularAASurface(false, SpecularAADisabledSurface);
	CaptureSpecularAASurface(true, SpecularAAEnabledSurface);
	ASSERT_EQ(SpecularAADisabledSurface.size(), 32u * 32u * 4u);
	ASSERT_EQ(SpecularAAEnabledSurface.size(), SpecularAADisabledSurface.size());
	size_t ValidPixels = 0;
	size_t BroadenedPixels = 0;
	for (size_t Offset = 0; Offset < SpecularAADisabledSurface.size(); Offset += 4)
	{
		if (SpecularAADisabledSurface[Offset + 3] == std::byte{0}) continue;
		++ValidPixels;
		for (const size_t Channel : {0u, 1u, 3u})
			EXPECT_EQ(SpecularAAEnabledSurface[Offset + Channel], SpecularAADisabledSurface[Offset + Channel]);
		EXPECT_GE(std::to_integer<uint8>(SpecularAAEnabledSurface[Offset + 2]),
			std::to_integer<uint8>(SpecularAADisabledSurface[Offset + 2]));
		if (SpecularAAEnabledSurface[Offset + 2] > SpecularAADisabledSurface[Offset + 2]) ++BroadenedPixels;
	}
	EXPECT_GT(ValidPixels, 0u);
	EXPECT_GT(BroadenedPixels, 0u);

	// Measure the final display output so the spatial edge filter is part of the
	// matrix. A fixed center ROI excludes the moving silhouette and isolates the
	// varying-normal highlight while subpixel translations emulate camera motion.
	struct FSpecularAAStabilityResult
	{
		double MeanAdjacentDifference = 0.0;
		double MeanSignal = 0.0;
		double FrameMeanRange = 0.0;
		double FramePeakRange = 0.0;
	};
	auto MeasureSpecularAAStability = [&Renderer, &SpecularAAScene](
		bool bEnableSpecularAA, bool bEnableFXAA, double Scale) {
		constexpr uint32 Width = 192;
		constexpr uint32 Height = 192;
		constexpr std::array<double, 9> MotionPixels{
			-1.0, -0.75, -0.5, -0.25, 0.0, 0.25, 0.5, 0.75, 1.0};
		std::array<Durin::FByteBuffer, MotionPixels.size()> Frames;
		Durin::EnqueueRenderCommand("GBufferQualification",
			[&Renderer, &SpecularAAScene, bEnableSpecularAA, bEnableFXAA,
			 Scale, &Frames, &MotionPixels](
				Durin::FRHICommandListImmediate& CommandList) {
				for (size_t FrameIndex = 0; FrameIndex < MotionPixels.size();
					 ++FrameIndex)
				{
					const auto Desc = Durin::FRHITextureCreateDesc::Create2D(
						"SpecularAAStability", Width, Height,
						Durin::EPixelFormat::SRGBA8_UNORM)
						.SetFlags(Durin::ETextureCreateFlags::RenderTargetable
							| Durin::ETextureCreateFlags::ShaderResource
							| Durin::ETextureCreateFlags::SourceCopy);
					Durin::FTextureRHIRef Target =
						Durin::GDynamicRHI->RHICreateTexture(CommandList, Desc);
					ASSERT_NE(Target, nullptr);
					Durin::FSceneViewInitOptions View;
					const double Offset = 2.0 * MotionPixels[FrameIndex] / Width;
					View.ProjectionMatrix =
						Durin::Math::TranslationMatrix(
							Durin::FVector3{Offset, 0.0, 0.0})
						* Durin::Math::ScaleMatrix(
							Durin::FVector3{Scale, Scale, 1.0});
					View.ViewLocation = {0.0, 0.0, 1.0};
					View.UnconstrainedViewRect.Width = Width;
					View.UnconstrainedViewRect.Height = Height;
					View.Settings.Mode.RenderMode = Durin::ERenderMode::Lit;
					View.Settings.Mode.VisibilityMode =
						Durin::EViewVisibilityMode::FrustumCullingDisabled;
					View.Settings.Mode.bEnableSpecularAA = bEnableSpecularAA;
					View.Settings.PostProcess.bEnableFXAA = bEnableFXAA;
					ASSERT_TRUE(Durin::Tests::PrepareQualificationView(Renderer, CommandList, Durin::FSceneViewFamily(&SpecularAAScene, View, Durin::FSceneViewRenderOptions{}), Target));
					++Durin::GRenderFrameCounterRenderThread;
					CommandList.GetExecutor().SubmitBeginFrame();
					Renderer.BeginFrame_RenderThread(CommandList);
					EXPECT_EQ(
						Renderer.RenderViewFamily_RenderThread(CommandList, Durin::FSceneViewFamily(&SpecularAAScene, View, Durin::FSceneViewRenderOptions{}), Target).Result,
						Durin::ERenderViewResult::Success);
					ReadColorTexture(CommandList, Target, Frames[FrameIndex]);
					CommandList.GetExecutor().SubmitEndFrame();
				}
			});
		Durin::FlushRenderingCommands();
		{
			const std::string FileName = std::string("specular-aa-")
				+ (bEnableSpecularAA ? "enabled" : "disabled") + "-fxaa-"
				+ (bEnableFXAA ? "on" : "off") + "-scale-"
				+ std::to_string(static_cast<int>(Scale * 100.0)) + ".ppm";
			std::ofstream Capture(
				Durin::Testing::GetTestWorkDirectory() / FileName,
				std::ios::binary);
			Capture << "P6\n" << Width << ' ' << Height << "\n255\n";
			for (size_t Offset = 0; Offset < Frames[4].size(); Offset += 4)
			{
				Capture.put(static_cast<char>(Frames[4][Offset]));
				Capture.put(static_cast<char>(Frames[4][Offset + 1]));
				Capture.put(static_cast<char>(Frames[4][Offset + 2]));
			}
		}

		double AdjacentDifference = 0.0;
		double Signal = 0.0;
		size_t Samples = 0;
		std::array<double, MotionPixels.size()> FrameMeans{};
		std::array<double, MotionPixels.size()> FramePeaks{};
		const uint32 Radius = static_cast<uint32>(18.0 * Scale);
		for (size_t FrameIndex = 0; FrameIndex < Frames.size(); ++FrameIndex)
		{
			EXPECT_EQ(Frames[FrameIndex].size(), Width * Height * 4u);
			for (uint32 Y = Height / 2 - Radius;
				 Y < Height / 2 + Radius; ++Y)
			{
				for (uint32 X = Width / 2 - Radius;
					 X < Width / 2 + Radius; ++X)
				{
					const size_t Offset =
						(static_cast<size_t>(Y) * Width + X) * 4u;
					auto Luminance = [&Frames, Offset](size_t Index) {
						const auto Channel = [&Frames, Offset, Index](size_t C) {
							return std::to_integer<uint8>(
								Frames[Index][Offset + C]) / 255.0;
						};
						return 0.2126 * Channel(0) + 0.7152 * Channel(1)
							+ 0.0722 * Channel(2);
					};
					const double Current = Luminance(FrameIndex);
					Signal += Current;
					FrameMeans[FrameIndex] += Current;
					FramePeaks[FrameIndex] =
						std::max(FramePeaks[FrameIndex], Current);
					if (FrameIndex > 0)
						AdjacentDifference +=
							std::abs(Current - Luminance(FrameIndex - 1));
					++Samples;
				}
			}
		}
		const double PixelsPerFrame =
			static_cast<double>((Radius * 2u) * (Radius * 2u));
		for (double& Mean : FrameMeans) Mean /= PixelsPerFrame;
		return FSpecularAAStabilityResult{
			.MeanAdjacentDifference = AdjacentDifference
				/ static_cast<double>(Samples - Samples / Frames.size()),
			.MeanSignal = Signal / static_cast<double>(Samples),
			.FrameMeanRange = *std::ranges::max_element(FrameMeans)
				- *std::ranges::min_element(FrameMeans),
			.FramePeakRange = *std::ranges::max_element(FramePeaks)
				- *std::ranges::min_element(FramePeaks)};
	};

	for (const bool bEnableFXAA : {false, true})
	{
		for (const double Scale : {1.0, 0.875, 0.75})
		{
			const FSpecularAAStabilityResult Disabled =
				MeasureSpecularAAStability(false, bEnableFXAA, Scale);
			const FSpecularAAStabilityResult Enabled =
				MeasureSpecularAAStability(true, bEnableFXAA, Scale);
			std::cout << "Specular AA stability: fxaa=" << bEnableFXAA
				<< ",scale=" << Scale
				<< ",disabled_delta=" << Disabled.MeanAdjacentDifference
				<< ",enabled_delta=" << Enabled.MeanAdjacentDifference
				<< ",disabled_signal=" << Disabled.MeanSignal
				<< ",enabled_signal=" << Enabled.MeanSignal
				<< ",disabled_mean_range=" << Disabled.FrameMeanRange
				<< ",enabled_mean_range=" << Enabled.FrameMeanRange
				<< ",disabled_peak_range=" << Disabled.FramePeakRange
				<< ",enabled_peak_range=" << Enabled.FramePeakRange << '\n';
			EXPECT_GT(Disabled.MeanSignal, 0.01);
			EXPECT_GT(Enabled.MeanSignal, 0.01);
			// The production studio IBL remains active in this final-output matrix.
			// Require at least a 70% peak-range reduction across its combined
			// specular response and the optional FXAA pass.
			EXPECT_LT(
				Enabled.FramePeakRange,
				Disabled.FramePeakRange * 0.30);
		}
	}

	std::vector<Durin::FGPUTimingQueryRHIRef> GBufferQueries;
	std::vector<Durin::FGPUTimingQueryRHIRef> DeferredQueries;
	GGBufferTimingQueries = &GBufferQueries;
	GDeferredTimingQueries = &DeferredQueries;
	Durin::SetGBufferTimingQuerySink(CaptureGBufferTiming);
	Durin::SetDeferredDirectionalTimingQuerySink(CaptureDeferredTiming);
	Durin::EnqueueRenderCommand("GBufferQualification",
		[&Renderer, &Scene](Durin::FRHICommandListImmediate& CommandList) {
			const auto Desc = Durin::FRHITextureCreateDesc::Create2D(
								  "GBufferQualificationColor", TimingWidth, TimingHeight,
								  Durin::EPixelFormat::SRGBA8_UNORM
			)
								  .SetFlags(Durin::ETextureCreateFlags::RenderTargetable | Durin::ETextureCreateFlags::ShaderResource);
			Durin::FTextureRHIRef Target =
				Durin::GDynamicRHI->RHICreateTexture(CommandList, Desc);
			ASSERT_NE(Target, nullptr);
			Durin::FSceneViewInitOptions View;
			View.UnconstrainedViewRect.Width = TimingWidth;
			View.UnconstrainedViewRect.Height = TimingHeight;
			// Keep the qualification target isolated from the production deferred
			// interval while exercising the same Lit material records.
			View.Settings.Mode.RenderMode = Durin::ERenderMode::Unlit;
			View.Settings.Mode.VisibilityMode =
				Durin::EViewVisibilityMode::FrustumCullingDisabled;
			View.Settings.DirectionalShadow.Candidate =
				Durin::EDirectionalShadowCandidate::SingleMap;
			View.Settings.DirectionalShadow.FilterQuality =
				Durin::EDirectionalShadowFilterQuality::Medium;
			Durin::FScopedRendererQualificationPolicy Qualification({
				.bEnableGBuffer = true,
				.bEnableDeferredDirectional = true});
			for (uint32 Frame = 0;
				 Frame < WarmupFrames + MeasuredFrames; ++Frame)
			{
				if (Frame == 0) ASSERT_TRUE(Durin::Tests::PrepareQualificationView(Renderer, CommandList, Durin::FSceneViewFamily(&Scene, View), Target));
				++Durin::GRenderFrameCounterRenderThread;
				CommandList.GetExecutor().SubmitBeginFrame();
				Renderer.BeginFrame_RenderThread(CommandList);
				EXPECT_EQ(Renderer.RenderViewFamily_RenderThread(CommandList, Durin::FSceneViewFamily(&Scene, View), Target).Result, Durin::ERenderViewResult::Success);
				CommandList.GetExecutor().SubmitEndFrame();
			}
		}
	);
	Durin::FlushRenderingCommands();
	Durin::SetGBufferTimingQuerySink(nullptr);
	Durin::SetDeferredDirectionalTimingQuerySink(nullptr);
	GGBufferTimingQueries = nullptr;
	GDeferredTimingQueries = nullptr;
	for (uint32 Attempt = 0; Attempt < 100; ++Attempt)
	{
		auto AllReady = [](const auto& Queries) {
			return std::ranges::all_of(Queries, [](const auto& Query) {
				return Query->GetResult().State
					   == Durin::ERHIGPUTimingResultState::Ready;
			});
		};
		const bool bReady =
			GBufferQueries.size() == WarmupFrames + MeasuredFrames
			&& DeferredQueries.size() == WarmupFrames + MeasuredFrames
			&& AllReady(GBufferQueries) && AllReady(DeferredQueries);
		if (bReady) break;
		Durin::EnqueueRenderCommand("GBufferQualification",
			[](Durin::FRHICommandListImmediate& CommandList) {
				++Durin::GRenderFrameCounterRenderThread;
				CommandList.GetExecutor().SubmitBeginFrame();
				CommandList.GetExecutor().SubmitEndFrame();
			}
		);
		Durin::FlushRenderingCommands();
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
	ASSERT_EQ(GBufferQueries.size(), WarmupFrames + MeasuredFrames);
	ASSERT_EQ(DeferredQueries.size(), WarmupFrames + MeasuredFrames);
	std::vector<uint64> GBufferDurations;
	std::vector<uint64> DeferredDurations;
	std::vector<uint64> CombinedDurations;
	for (size_t Index = WarmupFrames; Index < GBufferQueries.size(); ++Index)
	{
		const Durin::FRHIGPUTimingResult GBufferResult =
			GBufferQueries[Index]->GetResult();
		const Durin::FRHIGPUTimingResult DeferredResult =
			DeferredQueries[Index]->GetResult();
		ASSERT_EQ(GBufferResult.State, Durin::ERHIGPUTimingResultState::Ready);
		ASSERT_EQ(DeferredResult.State, Durin::ERHIGPUTimingResultState::Ready);
		GBufferDurations.push_back(GBufferResult.DurationNanoseconds);
		DeferredDurations.push_back(DeferredResult.DurationNanoseconds);
		CombinedDurations.push_back(
			GBufferResult.DurationNanoseconds
			+ DeferredResult.DurationNanoseconds
		);
	}
	std::ranges::sort(GBufferDurations);
	std::ranges::sort(DeferredDurations);
	std::ranges::sort(CombinedDurations);
	ASSERT_EQ(GBufferDurations.size(), MeasuredFrames);
	auto Median = [](const std::vector<uint64>& Durations) {
		const size_t Upper = Durations.size() / 2;
		const size_t Lower = (Durations.size() - 1) / 2;
		return (Durations[Lower] + Durations[Upper]) / 2;
	};
	auto Percentile95 = [](const std::vector<uint64>& Durations) {
		return Durations[(Durations.size() * 95u + 99u) / 100u - 1u];
	};
	const uint64 GBufferMedian = Median(GBufferDurations);
	const uint64 GBufferP95 = Percentile95(GBufferDurations);
	const uint64 DeferredMedian = Median(DeferredDurations);
	const uint64 DeferredP95 = Percentile95(DeferredDurations);
	const uint64 CombinedMedian = Median(CombinedDurations);
	const uint64 CombinedP95 = Percentile95(CombinedDurations);
	if (bNamedAdapter)
	{
		EXPECT_LE(GBufferMedian, 350'000u);
		EXPECT_LE(GBufferP95, 500'000u);
		EXPECT_LE(DeferredMedian, 450'000u);
		EXPECT_LE(DeferredP95, 650'000u);
		EXPECT_LE(CombinedMedian, 800'000u);
		EXPECT_LE(CombinedP95, 1'000'000u);
	}
	EXPECT_EQ(GLastTelemetry.GBuffer.GBufferAttemptedDraws, 2u);
	EXPECT_EQ(GLastTelemetry.GBuffer.GBufferSuccessfulDraws, 2u);
	EXPECT_EQ(GLastTelemetry.GBuffer.GBufferRejectedDraws, 0u);
	EXPECT_EQ(GLastTelemetry.GBuffer.GBufferSkippedDraws, 0u);
	EXPECT_EQ(GLastTelemetry.GBuffer.GBufferStaticMeshSuccessfulDraws, 1u);
	EXPECT_EQ(GLastTelemetry.GBuffer.GBufferSplineMeshSuccessfulDraws, 1u);
	EXPECT_EQ(GLastTelemetry.Lighting.SelectedDirectionalLights, 1u);
	EXPECT_EQ(GLastTelemetry.Lighting.SelectedPointLights, 2u);
	EXPECT_EQ(GLastTelemetry.Lighting.SelectedSpotLights, 2u);
	EXPECT_EQ(GLastTelemetry.Lighting.OverflowPointLights, 0u);
	EXPECT_EQ(GLastTelemetry.Lighting.OverflowSpotLights, 0u);
	EXPECT_EQ(GLastTelemetry.Deferred.DeferredDirectionalEnabledViews, 1u);
	EXPECT_EQ(GLastTelemetry.Deferred.DeferredDirectionalUnavailableViews, 0u);
	EXPECT_EQ(GLastTelemetry.Deferred.DeferredDirectionalPassFailures, 0u);
	EXPECT_EQ(GLastTelemetry.Deferred.DeferredDirectionalOutputBytes, Durin::FDeferredDirectionalLightingRenderer::CalculateTargetBytes(TimingWidth, TimingHeight));
	const uint64 AttachmentBytes =
		Durin::FGBufferRenderer::CalculateTargetBytes(TimingWidth, TimingHeight);
	EXPECT_EQ(GLastTelemetry.GBuffer.GBufferAttachmentBytes, AttachmentBytes);
	EXPECT_LE(AttachmentBytes, Durin::FGBufferRenderer::MaximumRetainedBytes);
	std::cout << "Deferred lighting qualification: status="
			  << (bNamedAdapter ? "named_gate" : "observation")
			  << ", adapter=" << DeviceName
			  << ", vulkan=" << vk::apiVersionMajor(DeviceProperties.apiVersion)
			  << '.' << vk::apiVersionMinor(DeviceProperties.apiVersion)
			  << '.' << vk::apiVersionPatch(DeviceProperties.apiVersion)
			  << ", driver=" << DeviceProperties.driverVersion << ", "
			  << "resolution=1920x1080, warmup=" << WarmupFrames
			  << ", samples=" << MeasuredFrames
			  << ", gbuffer_median_ns=" << GBufferMedian
			  << ", gbuffer_p95_ns=" << GBufferP95
			  << ", deferred_median_ns=" << DeferredMedian
			  << ", deferred_p95_ns=" << DeferredP95
			  << ", combined_median_ns=" << CombinedMedian
			  << ", combined_p95_ns=" << CombinedP95
			  << ", gbuffer_bytes=" << AttachmentBytes
			  << ", deferred_bytes="
			  << GLastTelemetry.Deferred.DeferredDirectionalOutputBytes
			  << ", active_route_bytes="
			  << 107'827'200u << "\n";
	GBufferQueries.clear();
	DeferredQueries.clear();
	std::vector<Durin::FGPUTimingQueryRHIRef> AmbientOcclusionQueries;
	std::vector<Durin::FGPUTimingQueryRHIRef> AmbientOcclusionFilterQueries;
	GGroundTruthAmbientOcclusionTimingQueries = &AmbientOcclusionQueries;
	GGroundTruthAmbientOcclusionFilterTimingQueries =
		&AmbientOcclusionFilterQueries;
	Durin::SetGroundTruthAmbientOcclusionTimingQuerySink(
		CaptureGroundTruthAmbientOcclusionTiming
	);
	Durin::SetGroundTruthAmbientOcclusionFilterTimingQuerySink(
		CaptureGroundTruthAmbientOcclusionFilterTiming
	);
	Durin::EnqueueRenderCommand("GBufferQualification",
		[&Renderer, &Scene](Durin::FRHICommandListImmediate& CommandList) {
			const auto Desc = Durin::FRHITextureCreateDesc::Create2D(
								  "GroundTruthAmbientOcclusionQualification", TimingWidth, TimingHeight,
								  Durin::EPixelFormat::SRGBA8_UNORM
			)
								  .SetFlags(Durin::ETextureCreateFlags::RenderTargetable | Durin::ETextureCreateFlags::ShaderResource);
			Durin::FTextureRHIRef Target =
				Durin::GDynamicRHI->RHICreateTexture(CommandList, Desc);
			ASSERT_NE(Target, nullptr);
			Durin::FSceneViewInitOptions View;
			View.UnconstrainedViewRect.Width = TimingWidth;
			View.UnconstrainedViewRect.Height = TimingHeight;
			View.Settings.Mode.RenderMode = Durin::ERenderMode::Lit;
			View.Settings.Mode.VisibilityMode =
				Durin::EViewVisibilityMode::FrustumCullingDisabled;
			View.Settings.AmbientOcclusion.Quality =
				Durin::EGroundTruthAmbientOcclusionQuality::FullResolution;
			Durin::FScopedRendererQualificationPolicy Qualification({
				.bEnableGroundTruthAmbientOcclusion = true});
			for (uint32 Frame = 0;
				 Frame < WarmupFrames + MeasuredFrames; ++Frame)
			{
				if (Frame == 0) ASSERT_TRUE(Durin::Tests::PrepareQualificationView(Renderer, CommandList, Durin::FSceneViewFamily(&Scene, View), Target));
				++Durin::GRenderFrameCounterRenderThread;
				CommandList.GetExecutor().SubmitBeginFrame();
				Renderer.BeginFrame_RenderThread(CommandList);
				EXPECT_EQ(Renderer.RenderViewFamily_RenderThread(CommandList, Durin::FSceneViewFamily(&Scene, View), Target).Result, Durin::ERenderViewResult::Success);
				CommandList.GetExecutor().SubmitEndFrame();
			}
		}
	);
	Durin::FlushRenderingCommands();
	Durin::SetGroundTruthAmbientOcclusionTimingQuerySink(nullptr);
	Durin::SetGroundTruthAmbientOcclusionFilterTimingQuerySink(nullptr);
	GGroundTruthAmbientOcclusionTimingQueries = nullptr;
	GGroundTruthAmbientOcclusionFilterTimingQueries = nullptr;
	for (uint32 Attempt = 0; Attempt < 100; ++Attempt)
	{
		const bool bReady =
			AmbientOcclusionQueries.size() == WarmupFrames + MeasuredFrames
			&& AmbientOcclusionFilterQueries.size()
				   == WarmupFrames + MeasuredFrames
			&& std::ranges::all_of(AmbientOcclusionQueries, [](const auto& Query) {
				   return Query->GetResult().State
						  == Durin::ERHIGPUTimingResultState::Ready;
			   })
			&& std::ranges::all_of(AmbientOcclusionFilterQueries, [](const auto& Query) {
				   return Query->GetResult().State
						  == Durin::ERHIGPUTimingResultState::Ready;
			   });
		if (bReady) break;
		Durin::EnqueueRenderCommand("GBufferQualification",
			[](Durin::FRHICommandListImmediate& CommandList) {
				++Durin::GRenderFrameCounterRenderThread;
				CommandList.GetExecutor().SubmitBeginFrame();
				CommandList.GetExecutor().SubmitEndFrame();
			}
		);
		Durin::FlushRenderingCommands();
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
	ASSERT_EQ(AmbientOcclusionQueries.size(), WarmupFrames + MeasuredFrames);
	ASSERT_EQ(AmbientOcclusionFilterQueries.size(), WarmupFrames + MeasuredFrames);
	std::vector<uint64> AmbientOcclusionDurations;
	std::vector<uint64> AmbientOcclusionFilterDurations;
	std::vector<uint64> AmbientOcclusionCombinedDurations;
	for (size_t Index = WarmupFrames; Index < AmbientOcclusionQueries.size(); ++Index)
	{
		const auto Result = AmbientOcclusionQueries[Index]->GetResult();
		ASSERT_EQ(Result.State, Durin::ERHIGPUTimingResultState::Ready);
		AmbientOcclusionDurations.push_back(Result.DurationNanoseconds);
		const auto FilterResult =
			AmbientOcclusionFilterQueries[Index]->GetResult();
		ASSERT_EQ(FilterResult.State, Durin::ERHIGPUTimingResultState::Ready);
		AmbientOcclusionFilterDurations.push_back(
			FilterResult.DurationNanoseconds
		);
		AmbientOcclusionCombinedDurations.push_back(
			Result.DurationNanoseconds + FilterResult.DurationNanoseconds
		);
	}
	std::ranges::sort(AmbientOcclusionDurations);
	std::ranges::sort(AmbientOcclusionFilterDurations);
	std::ranges::sort(AmbientOcclusionCombinedDurations);
	const uint64 AmbientOcclusionMedian = Median(AmbientOcclusionDurations);
	const uint64 AmbientOcclusionP95 =
		Percentile95(AmbientOcclusionDurations);
	const uint64 AmbientOcclusionFilterMedian =
		Median(AmbientOcclusionFilterDurations);
	const uint64 AmbientOcclusionFilterP95 =
		Percentile95(AmbientOcclusionFilterDurations);
	const uint64 AmbientOcclusionCombinedMedian =
		Median(AmbientOcclusionCombinedDurations);
	const uint64 AmbientOcclusionCombinedP95 =
		Percentile95(AmbientOcclusionCombinedDurations);
	EXPECT_GT(AmbientOcclusionMedian, 0u);
	EXPECT_GT(AmbientOcclusionFilterMedian, 0u);
	if (bNamedAdapter)
	{
		EXPECT_LE(AmbientOcclusionMedian, 600'000u);
		EXPECT_LE(AmbientOcclusionFilterMedian, 250'000u);
		EXPECT_LE(AmbientOcclusionCombinedMedian, 850'000u);
	}
	EXPECT_EQ(GLastTelemetry.AmbientOcclusion.GroundTruthAmbientOcclusionAttemptedViews, 1u);
	EXPECT_EQ(GLastTelemetry.AmbientOcclusion.GroundTruthAmbientOcclusionEnabledViews, 1u);
	EXPECT_EQ(GLastTelemetry.AmbientOcclusion.GroundTruthAmbientOcclusionUnavailableViews, 0u);
	EXPECT_EQ(GLastTelemetry.AmbientOcclusion.GroundTruthAmbientOcclusionRawPassFailures, 0u);
	EXPECT_EQ(GLastTelemetry.AmbientOcclusion.GroundTruthAmbientOcclusionFilterPassFailures, 0u);
	EXPECT_EQ(GLastTelemetry.AmbientOcclusion.GroundTruthAmbientOcclusionResolvePassFailures, 0u);
	EXPECT_EQ(GLastTelemetry.AmbientOcclusion.GroundTruthAmbientOcclusionFullResolutionViews, 1u);
	EXPECT_EQ(GLastTelemetry.AmbientOcclusion.GroundTruthAmbientOcclusionActiveBytes, 4'147'200u);
	std::cout << "GTAO_RAW_QUALIFICATION status="
			  << (bNamedAdapter ? "named_gate" : "observation")
			  << ",gpu=\"" << DeviceName << "\""
			  << ",driver=" << DeviceProperties.driverVersion
			  << ",vulkan=" << vk::apiVersionMajor(DeviceProperties.apiVersion)
			  << '.' << vk::apiVersionMinor(DeviceProperties.apiVersion)
			  << '.' << vk::apiVersionPatch(DeviceProperties.apiVersion)
			  << ",configuration=" << DURIN_BUILD_CONFIGURATION
			  << ",resolution=1920x1080,warmup_frames=" << WarmupFrames
			  << ",measured_frames=" << MeasuredFrames
			  << ",median_ns=" << AmbientOcclusionMedian
			  << ",p95_ns=" << AmbientOcclusionP95
			  << ",filter_median_ns=" << AmbientOcclusionFilterMedian
			  << ",filter_p95_ns=" << AmbientOcclusionFilterP95
			  << ",combined_median_ns=" << AmbientOcclusionCombinedMedian
			  << ",combined_p95_ns=" << AmbientOcclusionCombinedP95
			  << ",active_bytes="
			  << GLastTelemetry.AmbientOcclusion.GroundTruthAmbientOcclusionActiveBytes << '\n';
	AmbientOcclusionQueries.clear();
	AmbientOcclusionFilterQueries.clear();

	constexpr uint32 CaptureWidth = 320;
	constexpr uint32 CaptureHeight = 180;
	auto CaptureAmbientOcclusionFrame = [&Renderer, &Scene](
											uint32 Width, uint32 Height,
											Durin::FByteBuffer& Pixels,
											Durin::FByteBuffer& FilteredPixels
										) {
		GGroundTruthAmbientOcclusionPixels = &Pixels;
		GGroundTruthAmbientOcclusionFilteredPixels = &FilteredPixels;
		Durin::SetGroundTruthAmbientOcclusionCaptureSink(
			CaptureGroundTruthAmbientOcclusion
		);
		Durin::EnqueueRenderCommand("GBufferQualification",
			[&Renderer, &Scene, Width, Height](
				Durin::FRHICommandListImmediate& CommandList
			) {
				const auto Desc = Durin::FRHITextureCreateDesc::Create2D(
									  "GroundTruthAmbientOcclusionCapture", Width, Height,
									  Durin::EPixelFormat::SRGBA8_UNORM
				)
									  .SetFlags(Durin::ETextureCreateFlags::RenderTargetable | Durin::ETextureCreateFlags::ShaderResource);
				Durin::FTextureRHIRef Target =
					Durin::GDynamicRHI->RHICreateTexture(CommandList, Desc);
				ASSERT_NE(Target, nullptr);
				Durin::FSceneViewInitOptions View;
				// Look down world -Z using Durin's X-forward view convention.
				View.ViewLocation = {0.0, 0.0, 1.0};
				View.ViewMatrix = Durin::FMatrix(0.0);
				View.ViewMatrix[2][0] = -1.0;
				View.ViewMatrix[3][0] = 1.0;
				View.ViewMatrix[0][1] = 1.0;
				View.ViewMatrix[1][2] = -1.0;
				View.ViewMatrix[3][3] = 1.0;
				constexpr double NearClip = 0.1;
				constexpr double FarClip = 10.0;
				const double YScale = 1.0 / std::tan(Durin::Math::DegreesToRadians(60.0) * 0.5);
				View.ProjectionMatrix = Durin::FMatrix(0.0);
				View.ProjectionMatrix[1][0] = YScale;
				View.ProjectionMatrix[2][1] = -YScale;
				View.ProjectionMatrix[0][2] =
					FarClip / (FarClip - NearClip);
				View.ProjectionMatrix[3][2] =
					-NearClip * FarClip / (FarClip - NearClip);
				View.ProjectionMatrix[0][3] = 1.0;
				View.UnconstrainedViewRect.Width = Width;
				View.UnconstrainedViewRect.Height = Height;
				View.Settings.Mode.RenderMode = Durin::ERenderMode::Lit;
				View.Settings.Mode.VisibilityMode =
					Durin::EViewVisibilityMode::FrustumCullingDisabled;
				View.Settings.AmbientOcclusion.Quality =
					Durin::EGroundTruthAmbientOcclusionQuality::FullResolution;
				Durin::FScopedRendererQualificationPolicy Qualification({
					.bEnableGroundTruthAmbientOcclusion = true});
				ASSERT_TRUE(Durin::Tests::PrepareQualificationView(Renderer, CommandList, Durin::FSceneViewFamily(&Scene, View), Target));
				++Durin::GRenderFrameCounterRenderThread;
				CommandList.GetExecutor().SubmitBeginFrame();
				Renderer.BeginFrame_RenderThread(CommandList);
				EXPECT_EQ(Renderer.RenderViewFamily_RenderThread(CommandList, Durin::FSceneViewFamily(&Scene, View), Target).Result, Durin::ERenderViewResult::Success);
				CommandList.GetExecutor().SubmitEndFrame();
			}
		);
		Durin::FlushRenderingCommands();
		Durin::SetGroundTruthAmbientOcclusionCaptureSink(nullptr);
		GGroundTruthAmbientOcclusionPixels = nullptr;
		GGroundTruthAmbientOcclusionFilteredPixels = nullptr;
	};
	Durin::FByteBuffer FirstRawVisibility;
	Durin::FByteBuffer FirstFilteredVisibility;
	Durin::FByteBuffer ResizedRawVisibility;
	Durin::FByteBuffer ResizedFilteredVisibility;
	Durin::FByteBuffer RepeatedRawVisibility;
	Durin::FByteBuffer RepeatedFilteredVisibility;
	CaptureAmbientOcclusionFrame(
		CaptureWidth, CaptureHeight,
		FirstRawVisibility, FirstFilteredVisibility
	);
	CaptureAmbientOcclusionFrame(
		384, 216, ResizedRawVisibility, ResizedFilteredVisibility
	);
	CaptureAmbientOcclusionFrame(
		CaptureWidth, CaptureHeight,
		RepeatedRawVisibility, RepeatedFilteredVisibility
	);
	ASSERT_EQ(FirstRawVisibility.size(), CaptureWidth * CaptureHeight);
	ASSERT_EQ(FirstFilteredVisibility.size(), CaptureWidth * CaptureHeight);
	ASSERT_EQ(ResizedRawVisibility.size(), 384u * 216u);
	ASSERT_EQ(ResizedFilteredVisibility.size(), 384u * 216u);
	EXPECT_EQ(RepeatedRawVisibility, FirstRawVisibility);
	EXPECT_EQ(RepeatedFilteredVisibility, FirstFilteredVisibility);
	auto PixelAt = [&FirstRawVisibility](uint32 X, uint32 Y) {
		return std::to_integer<uint32>(
			FirstRawVisibility[Y * CaptureWidth + X]);
	};
	EXPECT_GE(PixelAt(80, 45), 250u);
	EXPECT_GE(PixelAt(240, 45), 250u);
	EXPECT_GE(PixelAt(80, 135), 250u);
	EXPECT_GE(PixelAt(240, 135), 250u);
	auto FilteredPixelAt = [&FirstFilteredVisibility](
							   uint32 X, uint32 Y
						   ) {
		return std::to_integer<uint32>(
			FirstFilteredVisibility[Y * CaptureWidth + X]);
	};
	EXPECT_GE(FilteredPixelAt(80, 45), 250u);
	EXPECT_GE(FilteredPixelAt(240, 45), 250u);
	EXPECT_GE(FilteredPixelAt(80, 135), 250u);
	EXPECT_GE(FilteredPixelAt(240, 135), 250u);
	EXPECT_EQ(GLastTelemetry.AmbientOcclusion.GroundTruthAmbientOcclusionActiveBytes, 2u * CaptureWidth * CaptureHeight);

	Durin::FMatrix RaisedTransform = Durin::Math::TranslationMatrix(
		Durin::FVector3{-0.25, -0.25, 0.25}
	);
	RaisedTransform = Durin::Math::Scale(
		RaisedTransform, Durin::FVector3{0.5, 0.5, 1.0});
	Durin::FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, Durin::FPrimitiveComponentId(7), std::make_unique<Durin::FStaticMeshSceneProxy>(StaticQuad.get(), std::vector<Durin::FMaterialRenderProxyRef>{Material}), RaisedTransform);
	Durin::FlushRenderingCommands();
	Durin::FByteBuffer RaisedContactVisibility;
	Durin::FByteBuffer RaisedContactFilteredVisibility;
	CaptureAmbientOcclusionFrame(
		CaptureWidth, CaptureHeight,
		RaisedContactVisibility, RaisedContactFilteredVisibility
	);
	ASSERT_EQ(RaisedContactVisibility.size(), FirstRawVisibility.size());
	ASSERT_EQ(RaisedContactFilteredVisibility.size(), FirstFilteredVisibility.size());
	size_t OccludedPixels = 0;
	for (size_t Index = 0; Index < RaisedContactVisibility.size(); ++Index)
	{
		if (std::to_integer<uint32>(RaisedContactVisibility[Index]) + 2u
			< std::to_integer<uint32>(FirstRawVisibility[Index]))
			++OccludedPixels;
	}
	EXPECT_GT(OccludedPixels, 0u);
	EXPECT_LT(OccludedPixels, CaptureWidth * CaptureHeight);
	size_t FilteredOccludedPixels = 0;
	for (size_t Index = 0; Index < RaisedContactFilteredVisibility.size(); ++Index)
	{
		if (std::to_integer<uint32>(RaisedContactFilteredVisibility[Index])
				+ 2u
			< std::to_integer<uint32>(FirstFilteredVisibility[Index]))
			++FilteredOccludedPixels;
	}
	EXPECT_GT(FilteredOccludedPixels, 0u);
	EXPECT_LT(FilteredOccludedPixels, CaptureWidth * CaptureHeight);
	Durin::FSceneInterfaceTestAccess::RemovePrimitiveProxy(Scene, Durin::FPrimitiveComponentId(7));
	Durin::FlushRenderingCommands();

	auto* UnlitMaterialObject = MakeMaterial(
		"GBufferQualificationUnlit", Durin::EMaterialBlendMode::Opaque,
		Durin::EMaterialShadingModel::Unlit, {0.1, 0.8, 0.3});
	ASSERT_NE(UnlitMaterialObject, nullptr);
	auto UnlitMaterial = UnlitMaterialObject->GetRenderProxy();
	auto* TranslucentMaterialObject = MakeMaterial(
		"GBufferQualificationTranslucent",
		Durin::EMaterialBlendMode::Translucent,
		Durin::EMaterialShadingModel::Unlit, {0.8, 0.2, 0.5}, 0.0f, 0.5f,
		0.45f);
	ASSERT_NE(TranslucentMaterialObject, nullptr);
	auto TranslucentMaterial =
		TranslucentMaterialObject->GetRenderProxy();
	Durin::FlushRenderingCommands();
	Durin::FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, Durin::FPrimitiveComponentId(5), std::make_unique<Durin::FStaticMeshSceneProxy>(StaticQuad.get(), std::vector<Durin::FMaterialRenderProxyRef>{UnlitMaterial}), Translate(-0.55, -0.45));
	Durin::FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, Durin::FPrimitiveComponentId(6), std::make_unique<Durin::FStaticMeshSceneProxy>(StaticQuad.get(), std::vector<Durin::FMaterialRenderProxyRef>{TranslucentMaterial}), Translate(-0.35, -0.25));
	Durin::FlushRenderingCommands();

	std::vector<Durin::FGPUTimingQueryRHIRef> ProductionGBufferQueries;
	std::vector<Durin::FGPUTimingQueryRHIRef> ProductionSceneQueries;
	std::vector<Durin::FGPUTimingQueryRHIRef> ProductionDeferredQueries;
	std::vector<Durin::FGPUTimingQueryRHIRef> ProductionVolumetricCloudQueries;
	std::vector<Durin::FGPUTimingQueryRHIRef>
		ProductionSortedTranslucencyQueries;
	std::vector<Durin::FGPUTimingQueryRHIRef> ProductionPostProcessQueries;
	std::vector<Durin::FGPUTimingQueryRHIRef> ProductionShadowQueries;
	std::vector<Durin::FGPUTimingQueryRHIRef> ProductionContactQueries;
	std::vector<uint64> ProductionGBufferDurations;
	std::vector<uint64> ProductionSceneDurations;
	std::vector<uint64> ProductionDeferredDurations;
	std::vector<uint64> ProductionDeferredWithoutAODurations;
	std::vector<uint64> ProductionSortedTranslucencyDurations;
	std::vector<uint64> ProductionPostProcessDurations;
	std::vector<uint64> ProductionShadowDurations;
	std::vector<uint64> ProductionComputeContactDurations;
	std::vector<uint64> ProductionFragmentContactDurations;
	std::vector<uint64> ConstrainedComputeContactDurations;
	std::vector<uint64> ConstrainedFragmentContactDurations;
	bool bEnableProductionAmbientOcclusion = true;
	bool bEnableProductionContactShadows = false;
	bool bForceProductionFragmentContact = false;
	bool bEnableProductionAsyncCompute = false;
	uint32 ProductionWidth = TimingWidth;
	uint32 ProductionHeight = TimingHeight;
	uint32 ProductionViewportX = 0;
	uint32 ProductionViewportY = 0;
	uint32 ProductionViewportWidth = TimingWidth;
	uint32 ProductionViewportHeight = TimingHeight;
	Durin::EGroundTruthAmbientOcclusionQuality ProductionAmbientOcclusionQuality =
		Durin::EGroundTruthAmbientOcclusionQuality::HalfResolution;
	auto RenderProductionFrames = [&Renderer, &Scene,
								   &bEnableProductionAmbientOcclusion,
								   &bEnableProductionContactShadows,
								   &bForceProductionFragmentContact,
								   &bEnableProductionAsyncCompute,
								   &ProductionWidth, &ProductionHeight,
								   &ProductionViewportX, &ProductionViewportY,
								   &ProductionViewportWidth,
								   &ProductionViewportHeight,
								   &ProductionAmbientOcclusionQuality](
			uint32 FrameCount, Durin::FByteBuffer* OutputPixels = nullptr) {
		Durin::EnqueueRenderCommand("GBufferQualification",
			[&Renderer, &Scene, bEnableProductionAmbientOcclusion,
			 bEnableProductionContactShadows, bForceProductionFragmentContact,
			 bEnableProductionAsyncCompute,
			 ProductionWidth, ProductionHeight, ProductionViewportX,
				 ProductionViewportY, ProductionViewportWidth,
				 ProductionViewportHeight,
				 ProductionAmbientOcclusionQuality, FrameCount, OutputPixels](
				Durin::FRHICommandListImmediate& CommandList
			) {
				const auto Desc = Durin::FRHITextureCreateDesc::Create2D(
									  "HybridProductionQualification", ProductionWidth, ProductionHeight,
									  Durin::EPixelFormat::SRGBA8_UNORM
				)
									  .SetFlags(Durin::ETextureCreateFlags::RenderTargetable
										  | Durin::ETextureCreateFlags::ShaderResource
										  | Durin::ETextureCreateFlags::SourceCopy);
				Durin::FTextureRHIRef Target =
					Durin::GDynamicRHI->RHICreateTexture(CommandList, Desc);
				ASSERT_NE(Target, nullptr);
				Durin::FSceneViewInitOptions View;
				View.UnconstrainedViewRect.X = ProductionViewportX;
				View.UnconstrainedViewRect.Y = ProductionViewportY;
				View.UnconstrainedViewRect.Width = ProductionViewportWidth;
				View.UnconstrainedViewRect.Height = ProductionViewportHeight;
				View.Settings.Mode.RenderMode = Durin::ERenderMode::Lit;
				View.Settings.Mode.VisibilityMode =
					Durin::EViewVisibilityMode::FrustumCullingDisabled;
				View.Settings.DirectionalShadow.Candidate =
					Durin::EDirectionalShadowCandidate::SingleMap;
				View.Settings.DirectionalShadow.FilterQuality =
					Durin::EDirectionalShadowFilterQuality::Medium;
				View.Settings.PostProcess.bEnableFXAA = true;
				View.Settings.AmbientOcclusion.bEnabled =
					bEnableProductionAmbientOcclusion;
				View.Settings.DirectionalShadow.bEnableContactShadows =
					bEnableProductionContactShadows;
				View.Settings.AmbientOcclusion.Quality =
					ProductionAmbientOcclusionQuality;
				Durin::FScopedRendererQualificationPolicy Qualification({
					.bForceFragmentContactVisibility =
						bForceProductionFragmentContact});
				for (uint32 Frame = 0; Frame < FrameCount; ++Frame)
				{
					Durin::FSceneViewRenderOptions RenderOptions;
					RenderOptions.bEnableAsyncCompute =
						bEnableProductionAsyncCompute;
					if (Frame == 0) ASSERT_TRUE(Durin::Tests::PrepareQualificationView(Renderer, CommandList, Durin::FSceneViewFamily(&Scene, View, RenderOptions), Target));
					++Durin::GRenderFrameCounterRenderThread;
					CommandList.GetExecutor().SubmitBeginFrame();
					Renderer.BeginFrame_RenderThread(CommandList);
					EXPECT_EQ(Renderer.RenderViewFamily_RenderThread(CommandList, Durin::FSceneViewFamily(&Scene, View, RenderOptions), Target).Result, Durin::ERenderViewResult::Success);
					CommandList.GetExecutor().SubmitEndFrame();
				}
				if (OutputPixels != nullptr)
					ReadColorTexture(CommandList, Target, *OutputPixels);
			}
		);
		Durin::FlushRenderingCommands();
	};
	auto WaitForProductionQueries = [](const auto& Queries,
			uint32 ExpectedCount) {
		for (uint32 Attempt = 0; Attempt < 100; ++Attempt)
		{
			const bool bReady = Queries.size() == ExpectedCount
								&& std::ranges::all_of(Queries, [](const auto& Query) {
									   return Query->GetResult().State
											  == Durin::ERHIGPUTimingResultState::Ready;
								   });
			if (bReady) break;
			Durin::EnqueueRenderCommand("GBufferQualification",
				[](Durin::FRHICommandListImmediate& CommandList) {
					++Durin::GRenderFrameCounterRenderThread;
					CommandList.GetExecutor().SubmitBeginFrame();
					CommandList.GetExecutor().SubmitEndFrame();
				}
			);
			Durin::FlushRenderingCommands();
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
	};
	auto CollectProductionDurations = [&WaitForProductionQueries](
			auto& Queries, auto& Durations, uint32 WarmupCount,
			uint32 MeasuredCount) {
		const uint32 ExpectedCount = WarmupCount + MeasuredCount;
		WaitForProductionQueries(Queries, ExpectedCount);
		EXPECT_EQ(Queries.size(), ExpectedCount);
		if (Queries.size() == ExpectedCount)
		{
			for (size_t Index = WarmupCount; Index < Queries.size(); ++Index)
			{
				const auto Result = Queries[Index]->GetResult();
				EXPECT_EQ(Result.State,
					Durin::ERHIGPUTimingResultState::Ready);
				Durations.push_back(Result.DurationNanoseconds);
			}
		}
		Queries.clear();
	};
	auto ProfileProductionInterval = [&RenderProductionFrames,
									  &CollectProductionDurations](
			auto& Queries, auto& Durations, auto& QuerySlot,
			auto SetSink, auto CaptureSink) {
		QuerySlot = &Queries;
		SetSink(CaptureSink);
		RenderProductionFrames(WarmupFrames + MeasuredFrames);
		SetSink(nullptr);
		QuerySlot = nullptr;
		CollectProductionDurations(
			Queries, Durations, WarmupFrames, MeasuredFrames);
	};
	auto ProfileProductionRoute = [&RenderProductionFrames,
								 &CollectProductionDurations,
								 &ProductionGBufferQueries,
								 &ProductionGBufferDurations,
								 &ProductionSceneQueries,
								 &ProductionSceneDurations,
								 &ProductionDeferredQueries,
								 &ProductionDeferredDurations,
								 &ProductionVolumetricCloudQueries,
								 &ProductionSortedTranslucencyQueries,
								 &ProductionSortedTranslucencyDurations,
								 &ProductionPostProcessQueries,
								 &ProductionPostProcessDurations,
								 &ProductionShadowQueries,
								 &ProductionShadowDurations]() {
		GGBufferTimingQueries = &ProductionGBufferQueries;
		GSceneTimingQueries = &ProductionSceneQueries;
		GDeferredTimingQueries = &ProductionDeferredQueries;
		GVolumetricCloudTimingQueries = &ProductionVolumetricCloudQueries;
		GSortedTranslucencyTimingQueries =
			&ProductionSortedTranslucencyQueries;
		GPostProcessTimingQueries = &ProductionPostProcessQueries;
		GShadowTimingQueries = &ProductionShadowQueries;
		Durin::SetGBufferTimingQuerySink(CaptureGBufferTiming);
		Durin::SetSceneColorTimingQuerySink(CaptureSceneTiming);
		Durin::SetDeferredDirectionalTimingQuerySink(CaptureDeferredTiming);
		Durin::SetVolumetricCloudTimingQuerySink(CaptureVolumetricCloudTiming);
		Durin::SetSortedTranslucencyTimingQuerySink(
			CaptureSortedTranslucencyTiming);
		Durin::SetPostProcessTimingQuerySink(CapturePostProcessTiming);
		Durin::SetShadowDepthTimingQuerySink(CaptureShadowTiming);
		RenderProductionFrames(WarmupFrames + MeasuredFrames);
		Durin::SetShadowDepthTimingQuerySink(nullptr);
		Durin::SetPostProcessTimingQuerySink(nullptr);
		Durin::SetSortedTranslucencyTimingQuerySink(nullptr);
		Durin::SetVolumetricCloudTimingQuerySink(nullptr);
		Durin::SetDeferredDirectionalTimingQuerySink(nullptr);
		Durin::SetSceneColorTimingQuerySink(nullptr);
		Durin::SetGBufferTimingQuerySink(nullptr);
		GShadowTimingQueries = nullptr;
		GPostProcessTimingQueries = nullptr;
		GSortedTranslucencyTimingQueries = nullptr;
		GVolumetricCloudTimingQueries = nullptr;
		GDeferredTimingQueries = nullptr;
		GSceneTimingQueries = nullptr;
		GGBufferTimingQueries = nullptr;
		CollectProductionDurations(
			ProductionGBufferQueries, ProductionGBufferDurations,
			WarmupFrames, MeasuredFrames);
		CollectProductionDurations(
			ProductionSceneQueries, ProductionSceneDurations,
			WarmupFrames, MeasuredFrames);
		CollectProductionDurations(
			ProductionDeferredQueries, ProductionDeferredDurations,
			WarmupFrames, MeasuredFrames);
		// This fixture has no cloud proxy; the disabled route emits no timing query.
		EXPECT_TRUE(ProductionVolumetricCloudQueries.empty());
		CollectProductionDurations(
			ProductionSortedTranslucencyQueries,
			ProductionSortedTranslucencyDurations,
			WarmupFrames, MeasuredFrames);
		CollectProductionDurations(
			ProductionPostProcessQueries, ProductionPostProcessDurations,
			WarmupFrames, MeasuredFrames);
		CollectProductionDurations(
			ProductionShadowQueries, ProductionShadowDurations,
			WarmupFrames, MeasuredFrames);
	};

	// Capture nested production intervals from the same frames before the
	// feature-isolation sweeps change GPU clock and thermal state.
	ProfileProductionRoute();
	const Durin::FViewRenderTelemetry ProductionRouteTelemetry = GLastTelemetry;
	bEnableProductionAmbientOcclusion = false;
	ProfileProductionInterval(
		ProductionDeferredQueries, ProductionDeferredWithoutAODurations,
		GDeferredTimingQueries,
		Durin::SetDeferredDirectionalTimingQuerySink,
		CaptureDeferredTiming);
	bEnableProductionAmbientOcclusion = true;
	std::vector<Durin::FGPUTimingQueryRHIRef> GTAOFeatureQueries;
	std::vector<Durin::FGPUTimingQueryRHIRef> GTAOResolveQueries;
	std::vector<uint64> FullGTAOFeatureDurations;
	std::vector<uint64> HalfGTAOFeatureDurations;
	std::vector<uint64> HalfGTAOResolveDurations;
	ProductionAmbientOcclusionQuality =
		Durin::EGroundTruthAmbientOcclusionQuality::FullResolution;
	ProfileProductionInterval(GTAOFeatureQueries, FullGTAOFeatureDurations,
		GGroundTruthAmbientOcclusionFeatureTimingQueries,
		Durin::SetGroundTruthAmbientOcclusionFeatureTimingQuerySink,
		CaptureGroundTruthAmbientOcclusionFeatureTiming);
	ProductionAmbientOcclusionQuality =
		Durin::EGroundTruthAmbientOcclusionQuality::HalfResolution;
	GGroundTruthAmbientOcclusionFeatureTimingQueries = &GTAOFeatureQueries;
	GGroundTruthAmbientOcclusionResolveTimingQueries = &GTAOResolveQueries;
	Durin::SetGroundTruthAmbientOcclusionFeatureTimingQuerySink(
		CaptureGroundTruthAmbientOcclusionFeatureTiming);
	Durin::SetGroundTruthAmbientOcclusionResolveTimingQuerySink(
		CaptureGroundTruthAmbientOcclusionResolveTiming);
	RenderProductionFrames(WarmupFrames + MeasuredFrames);
	Durin::SetGroundTruthAmbientOcclusionResolveTimingQuerySink(nullptr);
	Durin::SetGroundTruthAmbientOcclusionFeatureTimingQuerySink(nullptr);
	GGroundTruthAmbientOcclusionResolveTimingQueries = nullptr;
	GGroundTruthAmbientOcclusionFeatureTimingQueries = nullptr;
	CollectProductionDurations(GTAOFeatureQueries,
		HalfGTAOFeatureDurations, WarmupFrames, MeasuredFrames);
	CollectProductionDurations(GTAOResolveQueries,
		HalfGTAOResolveDurations, WarmupFrames, MeasuredFrames);
	bEnableProductionContactShadows = true;
	bForceProductionFragmentContact = false;
	Durin::FByteBuffer SingleQueueContactOutput;
	Durin::FByteBuffer AsyncPolicyContactOutput;
	bEnableProductionAsyncCompute = false;
	RenderProductionFrames(1, &SingleQueueContactOutput);
	bEnableProductionAsyncCompute = true;
	RenderProductionFrames(1, &AsyncPolicyContactOutput);
	EXPECT_EQ(AsyncPolicyContactOutput, SingleQueueContactOutput);
	GExpectedContactRoute =
		Durin::FContactShadowVisibilityRenderer::ERoute::Compute;
	ProfileProductionInterval(ProductionContactQueries,
		ProductionComputeContactDurations, GContactTimingQueries,
		Durin::FContactShadowVisibilityRenderer::SetTimingQuerySink,
		CaptureContactTiming);
	const Durin::FViewRenderTelemetry ProductionComputeContactTelemetry =
		GLastTelemetry;
	bForceProductionFragmentContact = true;
	bEnableProductionAsyncCompute = false;
	GExpectedContactRoute =
		Durin::FContactShadowVisibilityRenderer::ERoute::Fragment;
	ProfileProductionInterval(ProductionContactQueries,
		ProductionFragmentContactDurations, GContactTimingQueries,
		Durin::FContactShadowVisibilityRenderer::SetTimingQuerySink,
		CaptureContactTiming);
	const Durin::FViewRenderTelemetry ProductionFragmentContactTelemetry =
		GLastTelemetry;
	ProductionWidth = 1919;
	ProductionHeight = 1079;
	ProductionViewportX = 137;
	ProductionViewportY = 89;
	ProductionViewportWidth = 1601;
	ProductionViewportHeight = 901;
	bForceProductionFragmentContact = false;
	bEnableProductionAsyncCompute = true;
	GExpectedContactRoute =
		Durin::FContactShadowVisibilityRenderer::ERoute::Compute;
	ProfileProductionInterval(ProductionContactQueries,
		ConstrainedComputeContactDurations, GContactTimingQueries,
		Durin::FContactShadowVisibilityRenderer::SetTimingQuerySink,
		CaptureContactTiming);
	const Durin::FViewRenderTelemetry ConstrainedComputeContactTelemetry =
		GLastTelemetry;
	bForceProductionFragmentContact = true;
	bEnableProductionAsyncCompute = false;
	GExpectedContactRoute =
		Durin::FContactShadowVisibilityRenderer::ERoute::Fragment;
	ProfileProductionInterval(ProductionContactQueries,
		ConstrainedFragmentContactDurations, GContactTimingQueries,
		Durin::FContactShadowVisibilityRenderer::SetTimingQuerySink,
		CaptureContactTiming);
	const Durin::FViewRenderTelemetry ConstrainedFragmentContactTelemetry =
		GLastTelemetry;
	ProductionWidth = TimingWidth;
	ProductionHeight = TimingHeight;
	ProductionViewportX = 0;
	ProductionViewportY = 0;
	ProductionViewportWidth = TimingWidth;
	ProductionViewportHeight = TimingHeight;
	bEnableProductionContactShadows = false;
	bForceProductionFragmentContact = false;
	bEnableProductionAsyncCompute = false;
	// Measure CPU phases separately so capture generation does not perturb the
	// existing GPU timing population. Both reference and candidate use this probe.
	std::vector<uint64> AuthoringDurations;
	std::vector<Durin::FRDGStatistics> CPUStatistics;
	std::vector<uint32> BatchCounts;
	GGraphAuthoringDurations = &AuthoringDurations;
	GGraphCPUStatistics = &CPUStatistics;
	GGraphBatchCounts = &BatchCounts;
	Durin::SetSceneGraphAuthoringTimingSink(CaptureGraphAuthoring);
	Durin::SetSceneGraphStatisticsSink(CaptureGraphCPU);
	bEnableProductionAmbientOcclusion = true;
	ProductionAmbientOcclusionQuality = Durin::EGroundTruthAmbientOcclusionQuality::HalfResolution;
	RenderProductionFrames(WarmupFrames + MeasuredFrames);
	Durin::SetSceneGraphStatisticsSink(nullptr);
	Durin::SetSceneGraphAuthoringTimingSink(nullptr);
	GGraphAuthoringDurations = nullptr;
	GGraphCPUStatistics = nullptr;
	GGraphBatchCounts = nullptr;
	ASSERT_EQ(AuthoringDurations.size(), WarmupFrames + MeasuredFrames);
	ASSERT_EQ(CPUStatistics.size(), AuthoringDurations.size());
	ASSERT_EQ(BatchCounts.size(), AuthoringDurations.size());
	std::vector<uint64> AuthoringSamples, CompileSamples, RecordSamples, PassStorageSamples;
	for (uint32 Index = WarmupFrames; Index < AuthoringDurations.size(); ++Index)
	{
		AuthoringSamples.push_back(AuthoringDurations[Index]);
		PassStorageSamples.push_back(CPUStatistics[Index].PassStorageAllocations);
		EXPECT_GT(CPUStatistics[Index].PassStorageAllocations, 0u);
		CompileSamples.push_back(CPUStatistics[Index].CompileMicroseconds);
		RecordSamples.push_back(CPUStatistics[Index].Phases.RecordingMicroseconds);
		EXPECT_EQ(BatchCounts[Index], BatchCounts[WarmupFrames]);
	}
	std::ranges::sort(AuthoringSamples);
	std::ranges::sort(PassStorageSamples);
	std::ranges::sort(CompileSamples);
	std::ranges::sort(RecordSamples);
	std::cout << "RDG_SCENE_CPU_QUALIFICATION authority=observation,resolution=1920x1080,warmup_frames=" << WarmupFrames
		<< ",measured_frames=" << MeasuredFrames
		<< ",pass_storage_allocations_median=" << Median(PassStorageSamples)
		<< ",pass_storage_allocations_p95=" << Percentile95(PassStorageSamples)
		<< ",author_median_ns=" << Median(AuthoringSamples) << ",author_p95_ns=" << Percentile95(AuthoringSamples)
		<< ",compile_median_us=" << Median(CompileSamples) << ",compile_p95_us=" << Percentile95(CompileSamples)
		<< ",record_median_us=" << Median(RecordSamples) << ",record_p95_us=" << Percentile95(RecordSamples)
		<< ",submission_batches=" << BatchCounts[WarmupFrames] << '\n';
	RecordProperty("scene_pass_storage_allocations_p95", std::to_string(Percentile95(PassStorageSamples)));
	RecordProperty("scene_author_median_ns", std::to_string(Median(AuthoringSamples)));
	RecordProperty("scene_author_p95_ns", std::to_string(Percentile95(AuthoringSamples)));
	RecordProperty("scene_compile_median_us", std::to_string(Median(CompileSamples)));
	RecordProperty("scene_compile_p95_us", std::to_string(Percentile95(CompileSamples)));
	RecordProperty("scene_record_median_us", std::to_string(Median(RecordSamples)));
	RecordProperty("scene_record_p95_us", std::to_string(Percentile95(RecordSamples)));
	// Keep the diagnostic replay outside the CPU timing sample. Both counts
	// use one retained graph and the same subresource range compaction.
	struct FBarrierSample
	{
		Durin::FRDGBarrierCounts Before, After, Executable;
		uint32 SharedShaderReads = 0;
		uint32 SharedReadFinals = 0;
	};
	static std::optional<FBarrierSample> BarrierSample;
	for (const bool bContact : {false, true})
	{
		BarrierSample.reset();
		bEnableProductionContactShadows = bContact;
		Durin::SetSceneRenderGraphCaptureSink([](const Durin::FRDGCapture& Capture) {
			if (!Capture.bCompiled) return;
			BarrierSample = FBarrierSample{Capture.BeforeAccessMerge, Capture.AfterAccessMerge,
				{Capture.Statistics.BufferTransitions, Capture.Statistics.TextureTransitions}};
			const auto ShaderReads = Durin::ERHIAccess::GraphicsShaderRead | Durin::ERHIAccess::ComputeShaderRead;
			for (const auto& Event : Capture.Transitions)
			{
				if (Event.Kind != Durin::ERDGTransitionKind::RHIBarrier) continue;
				if (Event.After == ShaderReads) ++BarrierSample->SharedShaderReads;
				if (Event.bFinal && Event.Before == ShaderReads) ++BarrierSample->SharedReadFinals;
			}
		});
		RenderProductionFrames(1);
		Durin::SetSceneRenderGraphCaptureSink(nullptr);
		ASSERT_TRUE(BarrierSample);
		const auto& [Before, After, Executable, SharedReads, SharedFinals] = *BarrierSample;
		EXPECT_GT(After.Textures, 0u);
		EXPECT_GE(After.Textures, Executable.Textures);
		EXPECT_EQ(After.Buffers, Executable.Buffers);
		std::cout << "RDG_SCENE_BARRIERS scope=range_compacted_before_raster"
			<< ",contact_shadows=" << bContact
			<< ",texture_before=" << Before.Textures << ",texture_after=" << After.Textures
			<< ",buffer_before=" << Before.Buffers << ",buffer_after=" << After.Buffers
			<< ",total_before=" << Before.Textures + Before.Buffers
			<< ",total_after=" << After.Textures + After.Buffers
			<< ",executable_textures=" << Executable.Textures << ",executable_buffers=" << Executable.Buffers
			<< ",shared_read_cells=" << SharedReads << ",shared_read_final_cells=" << SharedFinals << '\n';
		const std::string Prefix = bContact ? "scene_contact_barriers_" : "scene_barriers_";
		RecordProperty(Prefix + "before_merge", std::to_string(Before.Textures + Before.Buffers));
		RecordProperty(Prefix + "after_merge", std::to_string(After.Textures + After.Buffers));
	}
	bEnableProductionContactShadows = false;
	std::vector<uint64> ProductionTotalDurations;
	ASSERT_EQ(
		ProductionGBufferDurations.size(), MeasuredFrames);
	ASSERT_EQ(ProductionSceneDurations.size(), MeasuredFrames);
	ASSERT_EQ(
		ProductionDeferredDurations.size(), MeasuredFrames);
	ASSERT_EQ(ProductionDeferredWithoutAODurations.size(), MeasuredFrames);
	ASSERT_EQ(ProductionSortedTranslucencyDurations.size(), MeasuredFrames);
	ASSERT_EQ(
		ProductionPostProcessDurations.size(), MeasuredFrames);
	ASSERT_EQ(
		ProductionShadowDurations.size(), MeasuredFrames);
	ASSERT_EQ(FullGTAOFeatureDurations.size(), MeasuredFrames);
	ASSERT_EQ(HalfGTAOFeatureDurations.size(), MeasuredFrames);
	ASSERT_EQ(HalfGTAOResolveDurations.size(), MeasuredFrames);
	ASSERT_EQ(ProductionComputeContactDurations.size(), MeasuredFrames);
	ASSERT_EQ(ProductionFragmentContactDurations.size(), MeasuredFrames);
	ASSERT_EQ(ConstrainedComputeContactDurations.size(), MeasuredFrames);
	ASSERT_EQ(ConstrainedFragmentContactDurations.size(), MeasuredFrames);
	for (size_t Index = 0; Index < MeasuredFrames; ++Index)
	{
		ProductionTotalDurations.push_back(
			ProductionShadowDurations[Index]
			+ ProductionGBufferDurations[Index]
			+ ProductionSceneDurations[Index]
			+ ProductionPostProcessDurations[Index]
		);
	}
	std::ranges::sort(ProductionGBufferDurations);
	std::ranges::sort(ProductionSceneDurations);
	std::ranges::sort(ProductionDeferredDurations);
	std::ranges::sort(ProductionDeferredWithoutAODurations);
	std::ranges::sort(ProductionSortedTranslucencyDurations);
	std::ranges::sort(ProductionPostProcessDurations);
	std::ranges::sort(ProductionShadowDurations);
	std::ranges::sort(ProductionTotalDurations);
	std::ranges::sort(FullGTAOFeatureDurations);
	std::ranges::sort(HalfGTAOFeatureDurations);
	std::ranges::sort(HalfGTAOResolveDurations);
	std::ranges::sort(ProductionComputeContactDurations);
	std::ranges::sort(ProductionFragmentContactDurations);
	std::ranges::sort(ConstrainedComputeContactDurations);
	std::ranges::sort(ConstrainedFragmentContactDurations);
	const uint64 ProductionGBufferMedian = Median(ProductionGBufferDurations);
	const uint64 ProductionSceneMedian = Median(ProductionSceneDurations);
	const uint64 ProductionDeferredMedian = Median(ProductionDeferredDurations);
	const uint64 ProductionDeferredWithoutAOMedian =
		Median(ProductionDeferredWithoutAODurations);
	const uint64 ProductionAmbientOcclusionCompositionIncrement =
		ProductionDeferredMedian > ProductionDeferredWithoutAOMedian ? ProductionDeferredMedian - ProductionDeferredWithoutAOMedian : 0u;
	const uint64 ProductionSortedTranslucencyMedian =
		Median(ProductionSortedTranslucencyDurations);
	const uint64 ProductionRetainedMedian = ProductionSortedTranslucencyMedian;
	// Both intervals are nested in the scene interval. Their independently
	// sampled medians are each bounded by the parent median, but their sum is
	// not: median is not distributive across correlated samples.
	EXPECT_GE(ProductionSceneMedian, ProductionDeferredMedian);
	EXPECT_GE(ProductionSceneMedian, ProductionRetainedMedian);
	const uint64 ProductionPostProcessMedian = Median(ProductionPostProcessDurations);
	const uint64 ProductionShadowMedian = Median(ProductionShadowDurations);
	const uint64 ProductionTotalMedian = Median(ProductionTotalDurations);
	const uint64 FullGTAOFeatureMedian =
		Median(FullGTAOFeatureDurations);
	const uint64 HalfGTAOFeatureMedian =
		Median(HalfGTAOFeatureDurations);
	const uint64 HalfGTAOResolveMedian =
		Median(HalfGTAOResolveDurations);
	const uint64 ProductionComputeContactMedian =
		Median(ProductionComputeContactDurations);
	const uint64 ProductionFragmentContactMedian =
		Median(ProductionFragmentContactDurations);
	const uint64 ConstrainedComputeContactMedian =
		Median(ConstrainedComputeContactDurations);
	const uint64 ConstrainedFragmentContactMedian =
		Median(ConstrainedFragmentContactDurations);
	const uint64 ProductionGBufferP95 =
		Percentile95(ProductionGBufferDurations);
	const uint64 ProductionSceneP95 =
		Percentile95(ProductionSceneDurations);
	const uint64 ProductionDeferredP95 =
		Percentile95(ProductionDeferredDurations);
	const uint64 ProductionSortedTranslucencyP95 =
		Percentile95(ProductionSortedTranslucencyDurations);
	const uint64 ProductionRetainedP95 =
		ProductionSortedTranslucencyP95;
	const uint64 ProductionPostProcessP95 =
		Percentile95(ProductionPostProcessDurations);
	const uint64 ProductionShadowP95 =
		Percentile95(ProductionShadowDurations);
	const uint64 ProductionTotalP95 =
		Percentile95(ProductionTotalDurations);
	const uint64 FullGTAOFeatureP95 =
		Percentile95(FullGTAOFeatureDurations);
	const uint64 HalfGTAOFeatureP95 =
		Percentile95(HalfGTAOFeatureDurations);
	const uint64 HalfGTAOResolveP95 =
		Percentile95(HalfGTAOResolveDurations);
	const uint64 ProductionComputeContactP95 =
		Percentile95(ProductionComputeContactDurations);
	const uint64 ProductionFragmentContactP95 =
		Percentile95(ProductionFragmentContactDurations);
	const uint64 ConstrainedComputeContactP95 =
		Percentile95(ConstrainedComputeContactDurations);
	const uint64 ConstrainedFragmentContactP95 =
		Percentile95(ConstrainedFragmentContactDurations);
	EXPECT_GT(ProductionComputeContactMedian, 0u);
	EXPECT_GT(ProductionFragmentContactMedian, 0u);
	EXPECT_LE(ProductionComputeContactMedian,
		ProductionFragmentContactMedian + 300'000u);
	EXPECT_GT(ConstrainedComputeContactMedian, 0u);
	EXPECT_GT(ConstrainedFragmentContactMedian, 0u);
	EXPECT_LE(ConstrainedComputeContactMedian,
		ConstrainedFragmentContactMedian + 300'000u);
	EXPECT_EQ(ProductionComputeContactTelemetry.ContactShadow.ContactShadowDispatches, 1u);
	EXPECT_EQ(ProductionComputeContactTelemetry.ContactShadow.ContactShadowDraws, 0u);
	EXPECT_EQ(ProductionFragmentContactTelemetry.ContactShadow.ContactShadowDispatches, 0u);
	EXPECT_EQ(ProductionFragmentContactTelemetry.ContactShadow.ContactShadowDraws, 1u);
	EXPECT_EQ(ConstrainedComputeContactTelemetry.ContactShadow.ContactShadowDispatches, 1u);
	EXPECT_EQ(ConstrainedComputeContactTelemetry.ContactShadow.ContactShadowDraws, 0u);
	EXPECT_EQ(ConstrainedFragmentContactTelemetry.ContactShadow.ContactShadowDispatches, 0u);
	EXPECT_EQ(ConstrainedFragmentContactTelemetry.ContactShadow.ContactShadowDraws, 1u);
	// Isolated feature sweeps retain absolute timing as characterization output.
	// Their batches run under validation and do not share a frame-level GPU
	// clock or scheduling reference, so cross-batch absolute cost and tight
	// route ratios are not regression evidence. Relative feature benefits and
	// the synchronized production route below retain the hard timing gates.
	EXPECT_GT(FullGTAOFeatureMedian, 0u);
	EXPECT_GT(HalfGTAOFeatureMedian, 0u);
	EXPECT_GT(HalfGTAOResolveMedian, 0u);
	EXPECT_LE(HalfGTAOFeatureMedian * 100u, FullGTAOFeatureMedian * 65u);
	EXPECT_GT(ProductionGBufferMedian, 0u);
	EXPECT_GT(ProductionDeferredMedian, 0u);
	EXPECT_GT(ProductionSortedTranslucencyMedian, 0u);
	EXPECT_GT(ProductionRetainedMedian, 0u);
	EXPECT_GT(ProductionPostProcessMedian, 0u);
	EXPECT_GT(ProductionShadowMedian, 0u);
	EXPECT_GT(ProductionTotalMedian, 0u);
	if (bNamedAdapter)
	{
		EXPECT_LE(ProductionGBufferMedian, 350'000u);
		EXPECT_LE(ProductionGBufferP95, 500'000u);
		EXPECT_LE(ProductionDeferredMedian, 450'000u);
		EXPECT_LE(ProductionDeferredP95, 650'000u);
		EXPECT_LE(ProductionAmbientOcclusionCompositionIncrement, 75'000u);
		EXPECT_LE(ProductionRetainedMedian, 300'000u);
		EXPECT_LE(ProductionRetainedP95, 500'000u);
		EXPECT_LE(ProductionPostProcessMedian, 100'000u);
		EXPECT_LE(ProductionPostProcessP95, 120'000u);
		EXPECT_LE(ProductionTotalMedian, 1'350'000u);
		EXPECT_LE(ProductionTotalP95, 3'000'000u);
		EXPECT_LE(ProductionTotalP95 * 100u, ProductionTotalMedian * 125u)
			<< "Qualification samples are unstable; rerun without competing GPU "
				"work before treating this as a renderer regression.";
	}
	constexpr uint64 ProductionActiveBytes =
		Durin::FPostProcessRenderer::CalculateSceneTargetBytes(
			TimingWidth, TimingHeight
		)
		+ Durin::FGBufferRenderer::CalculateTargetBytes(TimingWidth, TimingHeight)
		+ Durin::FGroundTruthAmbientOcclusionRenderer::CalculateTargetBytes(
			TimingWidth, TimingHeight,
			Durin::EGroundTruthAmbientOcclusionQuality::HalfResolution
		)
		+ static_cast<uint64>(TimingWidth) * TimingHeight * 4u;
	constexpr uint64 ShadowBytes = 50'331'648u;
	constexpr uint64 ProductionRetainedCeiling =
		Durin::FPostProcessRenderer::MaximumRetainedSceneTargetBytes
		+ Durin::FGBufferRenderer::MaximumRetainedBytes
		+ Durin::FGroundTruthAmbientOcclusionRenderer::MaximumRetainedBytes;
	EXPECT_EQ(ProductionActiveBytes, 61'689'600u);
	EXPECT_EQ(ProductionActiveBytes + ShadowBytes, 112'021'248u);
	EXPECT_EQ(ProductionRetainedCeiling, 256u * 1024u * 1024u);
	EXPECT_EQ(ProductionRouteTelemetry.Deferred.DeferredDirectionalOutputBytes, 0u);
	EXPECT_EQ(
		ProductionRouteTelemetry.AmbientOcclusion.GroundTruthAmbientOcclusionAttemptedViews, 1u);
	EXPECT_EQ(
		ProductionRouteTelemetry.AmbientOcclusion.GroundTruthAmbientOcclusionEnabledViews, 1u);
	EXPECT_EQ(
		ProductionRouteTelemetry.AmbientOcclusion.GroundTruthAmbientOcclusionHalfResolutionViews,
		1u);
	EXPECT_EQ(
		ProductionRouteTelemetry.AmbientOcclusion.GroundTruthAmbientOcclusionUnavailableViews, 0u);
	EXPECT_EQ(ProductionRouteTelemetry.AmbientOcclusion.GroundTruthAmbientOcclusionActiveBytes,
		Durin::FGroundTruthAmbientOcclusionRenderer::CalculateTargetBytes(
			TimingWidth, TimingHeight,
			Durin::EGroundTruthAmbientOcclusionQuality::HalfResolution));
	EXPECT_GE(
		ProductionRouteTelemetry.AmbientOcclusion.GroundTruthAmbientOcclusionRetainedBytes,
		ProductionRouteTelemetry.AmbientOcclusion.GroundTruthAmbientOcclusionActiveBytes);
	EXPECT_LE(
		ProductionRouteTelemetry.AmbientOcclusion.GroundTruthAmbientOcclusionRetainedBytes,
		Durin::FGroundTruthAmbientOcclusionRenderer::MaximumRetainedBytes);
	EXPECT_EQ(ProductionRouteTelemetry.VolumetricCloud.VolumetricCloudEnabledViews, 0u);
	EXPECT_EQ(ProductionRouteTelemetry.VolumetricCloud.VolumetricCloudDisabledViews, 1u);
	std::cout << "HYBRID_PRODUCTION_QUALIFICATION status="
			  << (bNamedAdapter ? "named_gate" : "observation")
			  << ",gpu=\"" << DeviceName << "\""
			  << ",driver=" << DeviceProperties.driverVersion
			  << ",vulkan=" << vk::apiVersionMajor(DeviceProperties.apiVersion)
			  << '.' << vk::apiVersionMinor(DeviceProperties.apiVersion)
			  << '.' << vk::apiVersionPatch(DeviceProperties.apiVersion)
			  << ",configuration=" << DURIN_BUILD_CONFIGURATION
			  << ",resolution=1920x1080,warmup_frames=" << WarmupFrames
			  << ",measured_frames=" << MeasuredFrames
			  << ",gbuffer_median_ns=" << ProductionGBufferMedian
			  << ",gbuffer_p95_ns=" << ProductionGBufferP95
			  << ",scene_median_ns=" << ProductionSceneMedian
			  << ",scene_p95_ns=" << ProductionSceneP95
			  << ",deferred_median_ns=" << ProductionDeferredMedian
			  << ",deferred_p95_ns=" << ProductionDeferredP95
			  << ",deferred_without_ao_median_ns="
			  << ProductionDeferredWithoutAOMedian
			  << ",ao_composition_increment_median_ns="
			  << ProductionAmbientOcclusionCompositionIncrement
			  << ",volumetric_cloud_enabled_views="
			  << ProductionRouteTelemetry.VolumetricCloud.VolumetricCloudEnabledViews
			  << ",sorted_translucency_median_ns="
			  << ProductionSortedTranslucencyMedian
			  << ",sorted_translucency_p95_ns="
			  << ProductionSortedTranslucencyP95
			  << ",retained_median_ns=" << ProductionRetainedMedian
			  << ",retained_p95_ns=" << ProductionRetainedP95
			  << ",fxaa_median_ns=" << ProductionPostProcessMedian
			  << ",fxaa_p95_ns=" << ProductionPostProcessP95
			  << ",shadow_median_ns=" << ProductionShadowMedian
			  << ",shadow_p95_ns=" << ProductionShadowP95
			  << ",contact_compute_median_ns="
			  << ProductionComputeContactMedian
			  << ",contact_compute_p95_ns="
			  << ProductionComputeContactP95
			  << ",contact_fragment_median_ns="
			  << ProductionFragmentContactMedian
			  << ",contact_fragment_p95_ns="
			  << ProductionFragmentContactP95
			  << ",contact_constrained_compute_median_ns="
			  << ConstrainedComputeContactMedian
			  << ",contact_constrained_compute_p95_ns="
			  << ConstrainedComputeContactP95
			  << ",contact_constrained_fragment_median_ns="
			  << ConstrainedFragmentContactMedian
			  << ",contact_constrained_fragment_p95_ns="
			  << ConstrainedFragmentContactP95
			  << ",total_median_ns=" << ProductionTotalMedian
			  << ",total_p95_ns=" << ProductionTotalP95
			  << ",full_gtao_feature_median_ns=" << FullGTAOFeatureMedian
			  << ",full_gtao_feature_p95_ns="
			  << FullGTAOFeatureP95
			  << ",half_gtao_feature_median_ns=" << HalfGTAOFeatureMedian
			  << ",half_gtao_feature_p95_ns="
			  << HalfGTAOFeatureP95
			  << ",half_gtao_resolve_median_ns=" << HalfGTAOResolveMedian
			  << ",half_gtao_resolve_p95_ns="
			  << HalfGTAOResolveP95
			  << ",active_bytes=" << ProductionActiveBytes
			  << ",active_with_shadow_bytes=" << ProductionActiveBytes + ShadowBytes
			  << ",retained_ceiling_bytes=" << ProductionRetainedCeiling << '\n';
	Durin::EnqueueRenderCommand("GBufferQualification",
		[&Renderer, &Scene](Durin::FRHICommandListImmediate& CommandList) {
			const auto Desc = Durin::FRHITextureCreateDesc::Create2D(
								  "HybridFourFamilyProduction", 320, 180,
								  Durin::EPixelFormat::SRGBA8_UNORM
			)
								  .SetFlags(Durin::ETextureCreateFlags::RenderTargetable | Durin::ETextureCreateFlags::ShaderResource);
			Durin::FTextureRHIRef Target =
				Durin::GDynamicRHI->RHICreateTexture(CommandList, Desc);
			ASSERT_NE(Target, nullptr);
			Durin::FSceneViewInitOptions View;
			View.UnconstrainedViewRect.Width = 320;
			View.UnconstrainedViewRect.Height = 180;
			View.Settings.Mode.RenderMode = Durin::ERenderMode::Lit;
			View.Settings.Mode.VisibilityMode =
				Durin::EViewVisibilityMode::FrustumCullingDisabled;
			View.Settings.DirectionalShadow.Candidate =
				Durin::EDirectionalShadowCandidate::SingleMap;
			Durin::FSceneViewRenderOptions Options;
			for (uint32 Frame = 0; Frame < 2; ++Frame)
			{
				if (Frame == 0) ASSERT_TRUE(Durin::Tests::PrepareQualificationView(Renderer, CommandList, Durin::FSceneViewFamily(&Scene, View, Options), Target));
				++Durin::GRenderFrameCounterRenderThread;
				CommandList.GetExecutor().SubmitBeginFrame();
				Renderer.BeginFrame_RenderThread(CommandList);
				EXPECT_EQ(Renderer.RenderViewFamily_RenderThread(CommandList, Durin::FSceneViewFamily(&Scene, View, Options), Target).Result, Durin::ERenderViewResult::Success);
				CommandList.GetExecutor().SubmitEndFrame();
			}
		}
	);
	Durin::FlushRenderingCommands();
	EXPECT_EQ(GLastTelemetry.Deferred.HybridDeferredEnabledViews, 1u);
	EXPECT_EQ(GLastTelemetry.GBuffer.GBufferStaticMeshSuccessfulDraws, 2u);
	EXPECT_EQ(GLastTelemetry.GBuffer.GBufferSplineMeshSuccessfulDraws, 1u);
	EXPECT_EQ(GLastTelemetry.AmbientOcclusion.GroundTruthAmbientOcclusionAttemptedViews, 1u);
	EXPECT_EQ(GLastTelemetry.AmbientOcclusion.GroundTruthAmbientOcclusionEnabledViews, 1u);
	EXPECT_EQ(GLastTelemetry.AmbientOcclusion.GroundTruthAmbientOcclusionActiveBytes,
		Durin::FGroundTruthAmbientOcclusionRenderer::CalculateTargetBytes(
			320, 180,
			Durin::EGroundTruthAmbientOcclusionQuality::HalfResolution));
	Durin::EnqueueRenderCommand("GBufferQualification",
		[&Renderer, &Scene](Durin::FRHICommandListImmediate& CommandList) {
			const auto Desc = Durin::FRHITextureCreateDesc::Create2D(
								  "GroundTruthAmbientOcclusionViewMatrix", 384, 216,
								  Durin::EPixelFormat::SRGBA8_UNORM
			)
								  .SetFlags(Durin::ETextureCreateFlags::RenderTargetable | Durin::ETextureCreateFlags::ShaderResource);
			Durin::FTextureRHIRef Target =
				Durin::GDynamicRHI->RHICreateTexture(CommandList, Desc);
			ASSERT_NE(Target, nullptr);
			Durin::FSceneViewInitOptions View;
			View.UnconstrainedViewRect.X = 32;
			View.UnconstrainedViewRect.Y = 18;
			View.UnconstrainedViewRect.Width = 320;
			View.UnconstrainedViewRect.Height = 180;
			View.Settings.Mode.RenderMode = Durin::ERenderMode::Lit;
			View.Settings.Mode.VisibilityMode =
				Durin::EViewVisibilityMode::FrustumCullingDisabled;
			View.Settings.AmbientOcclusion.bEnabled = false;
			Durin::FSceneViewRenderOptions Options;
			ASSERT_TRUE(Durin::Tests::PrepareQualificationView(Renderer, CommandList, Durin::FSceneViewFamily(&Scene, View, Options), Target));
			++Durin::GRenderFrameCounterRenderThread;
			CommandList.GetExecutor().SubmitBeginFrame();
			Renderer.BeginFrame_RenderThread(CommandList);
			EXPECT_EQ(Renderer.RenderViewFamily_RenderThread(CommandList, Durin::FSceneViewFamily(&Scene, View, Options), Target).Result, Durin::ERenderViewResult::Success);
			CommandList.GetExecutor().SubmitEndFrame();
			EXPECT_EQ(
				GLastTelemetry.AmbientOcclusion.GroundTruthAmbientOcclusionAttemptedViews, 0u
			);
			EXPECT_EQ(
				GLastTelemetry.AmbientOcclusion.GroundTruthAmbientOcclusionActiveBytes, 0u
			);

			View.Settings.AmbientOcclusion.bEnabled = true;
			for (const auto Mode : {
					 Durin::EGroundTruthAmbientOcclusionDebugMode::Raw,
					 Durin::EGroundTruthAmbientOcclusionDebugMode::Confidence,
					 Durin::EGroundTruthAmbientOcclusionDebugMode::Filtered,
					 Durin::EGroundTruthAmbientOcclusionDebugMode::FinalFactor
				 })
			{
				Options.GroundTruthAmbientOcclusionDebugMode = Mode;
				ASSERT_TRUE(Durin::Tests::PrepareQualificationView(Renderer, CommandList, Durin::FSceneViewFamily(&Scene, View, Options), Target));
				++Durin::GRenderFrameCounterRenderThread;
				CommandList.GetExecutor().SubmitBeginFrame();
				Renderer.BeginFrame_RenderThread(CommandList);
				EXPECT_EQ(Renderer.RenderViewFamily_RenderThread(CommandList, Durin::FSceneViewFamily(&Scene, View, Options), Target).Result, Durin::ERenderViewResult::Success);
				CommandList.GetExecutor().SubmitEndFrame();
			}
		}
	);
	Durin::FlushRenderingCommands();
	EXPECT_EQ(GLastTelemetry.AmbientOcclusion.GroundTruthAmbientOcclusionAttemptedViews, 1u);
	EXPECT_EQ(GLastTelemetry.AmbientOcclusion.GroundTruthAmbientOcclusionEnabledViews, 1u);
	EXPECT_EQ(GLastTelemetry.AmbientOcclusion.GroundTruthAmbientOcclusionDebugViews, 1u);
	EXPECT_EQ(GLastTelemetry.Deferred.DeferredDirectionalDebugViews, 0u);
	EXPECT_EQ(GLastTelemetry.AmbientOcclusion.GroundTruthAmbientOcclusionActiveBytes,
		Durin::FGroundTruthAmbientOcclusionRenderer::CalculateTargetBytes(
			384, 216,
			Durin::EGroundTruthAmbientOcclusionQuality::HalfResolution));
	Scene.UpdatePrimitiveTransform(Durin::FPrimitiveComponentId(1), Translate(-0.9, -0.8));
	Scene.UpdatePrimitiveTransform(Durin::FPrimitiveComponentId(2), Translate(0.1, -0.9));
	Scene.UpdatePrimitiveTransform(Durin::FPrimitiveComponentId(4), Translate(0.1, 0.1));
	Directional.Intensity = 4.0f;
	Durin::FSceneInterfaceTestAccess::TryRemoveLightProxy(Scene, DirectionalToken);
	DirectionalToken = PublishLightForTest<Durin::FDirectionalLightSceneProxy>(
		Scene, Durin::FLightComponentId(100), Directional);
	ASSERT_TRUE(MaterialObject->SetVectorParameterValue(
		Durin::AssetForge::Builtins::MaterialParameters::BaseColorName(), {0.2, 0.55, 0.8}));
	Durin::FlushRenderingCommands();
	Durin::EnqueueRenderCommand("GBufferQualification",
		[&Renderer, &Scene](Durin::FRHICommandListImmediate& CommandList) {
			const auto Desc = Durin::FRHITextureCreateDesc::Create2D(
								  "HybridFourFamilyMutation", 384, 216,
								  Durin::EPixelFormat::SRGBA8_UNORM
			)
								  .SetFlags(Durin::ETextureCreateFlags::RenderTargetable | Durin::ETextureCreateFlags::ShaderResource);
			Durin::FTextureRHIRef Target =
				Durin::GDynamicRHI->RHICreateTexture(CommandList, Desc);
			ASSERT_NE(Target, nullptr);
			Durin::FSceneViewInitOptions View;
			View.UnconstrainedViewRect.Width = 384;
			View.UnconstrainedViewRect.Height = 216;
			View.Settings.Mode.RenderMode = Durin::ERenderMode::Lit;
			View.Settings.Mode.VisibilityMode =
				Durin::EViewVisibilityMode::FrustumCullingDisabled;
			Durin::FSceneViewRenderOptions Options;
			ASSERT_TRUE(Durin::Tests::PrepareQualificationView(Renderer, CommandList, Durin::FSceneViewFamily(&Scene, View, Options), Target));
			++Durin::GRenderFrameCounterRenderThread;
			CommandList.GetExecutor().SubmitBeginFrame();
			Renderer.BeginFrame_RenderThread(CommandList);
			EXPECT_EQ(Renderer.RenderViewFamily_RenderThread(CommandList, Durin::FSceneViewFamily(&Scene, View, Options), Target).Result, Durin::ERenderViewResult::Success);
			CommandList.GetExecutor().SubmitEndFrame();
		}
	);
	Durin::FlushRenderingCommands();
	EXPECT_EQ(GLastTelemetry.Deferred.HybridDeferredEnabledViews, 1u);
	EXPECT_EQ(GLastTelemetry.GBuffer.GBufferSuccessfulDraws, 3u);

	Durin::FSceneTestOwner GPUCullingSceneOwner;
	Durin::FScene& GPUCullingScene = *GPUCullingSceneOwner;
	for (uint32 Index = 0; Index < 64; ++Index)
	{
		const bool bVisible = Index < 32;
		Durin::FSceneInterfaceTestAccess::ReplacePrimitiveProxy(GPUCullingScene,
			Durin::FPrimitiveComponentId(3'000 + Index),
			std::make_unique<Durin::FStaticMeshSceneProxy>(StaticQuad.get(),
				std::vector<Durin::FMaterialRenderProxyRef>{Material}),
			Translate(bVisible ? -0.5 : 4.0, -0.5));
	}
	Durin::FlushRenderingCommands();
	std::array<Durin::FByteBuffer, 4> DirectGBufferPixels;
	std::array<Durin::FByteBuffer, 4> IndirectGBufferPixels;
	Durin::FViewRenderTelemetry DirectGPUCullingTelemetry;
	Durin::FViewRenderTelemetry IndirectGPUCullingTelemetry;
	std::vector<Durin::FGPUTimingQueryRHIRef> GPUCullingQueries;
	GGPUCullingTimingQueries = &GPUCullingQueries;
	Durin::SetGPUCullingTimingQuerySink(CaptureGPUCullingTiming);
	Durin::SetGBufferCaptureSink(CaptureGPUCullingGBuffer);
	Durin::EnqueueRenderCommand("GBufferQualification",
		[&](Durin::FRHICommandListImmediate& CommandList) {
			const auto Desc = Durin::FRHITextureCreateDesc::Create2D(
				"GPUCullingQualificationColor", 128, 128,
				Durin::EPixelFormat::SRGBA8_UNORM)
				.SetFlags(Durin::ETextureCreateFlags::RenderTargetable
					| Durin::ETextureCreateFlags::ShaderResource);
			Durin::FTextureRHIRef Target =
				Durin::GDynamicRHI->RHICreateTexture(CommandList, Desc);
			ASSERT_NE(Target, nullptr);
			Durin::FSceneViewInitOptions View;
			View.UnconstrainedViewRect.Width = 128;
			View.UnconstrainedViewRect.Height = 128;
			View.Settings.Mode.RenderMode = Durin::ERenderMode::Unlit;
			View.Settings.Mode.VisibilityMode =
				Durin::EViewVisibilityMode::FrustumCullingDisabled;
			Durin::FScopedRendererQualificationPolicy Qualification({
				.bEnableGBuffer = true});
			for (bool bEnableGPUCulling : {false, true})
			{
				GGPUCullingGBufferPixels = bEnableGPUCulling
					? &IndirectGBufferPixels : &DirectGBufferPixels;
				Durin::FSceneViewRenderOptions Options;
				Options.bEnableGPUCulling = bEnableGPUCulling;
				ASSERT_TRUE(Durin::Tests::PrepareQualificationView(Renderer, CommandList, Durin::FSceneViewFamily(&GPUCullingScene, View, Options), Target));
				++Durin::GRenderFrameCounterRenderThread;
				CommandList.GetExecutor().SubmitBeginFrame();
				Renderer.BeginFrame_RenderThread(CommandList);
				EXPECT_EQ(Renderer.RenderViewFamily_RenderThread(CommandList, Durin::FSceneViewFamily(&GPUCullingScene, View, Options), Target).Result,
					Durin::ERenderViewResult::Success);
				CommandList.GetExecutor().SubmitEndFrame();
				(bEnableGPUCulling ? IndirectGPUCullingTelemetry
					: DirectGPUCullingTelemetry) = GLastTelemetry;
			}
		});
	Durin::FlushRenderingCommands();
	Durin::SetGBufferCaptureSink(nullptr);
	Durin::SetGPUCullingTimingQuerySink(nullptr);
	GGPUCullingGBufferPixels = nullptr;
	GGPUCullingTimingQueries = nullptr;
	for (size_t Index = 0; Index < DirectGBufferPixels.size(); ++Index)
	{
		EXPECT_FALSE(DirectGBufferPixels[Index].empty());
		EXPECT_EQ(DirectGBufferPixels[Index], IndirectGBufferPixels[Index])
			<< "GBuffer attachment " << Index << " differs";
	}
	EXPECT_EQ(DirectGPUCullingTelemetry.GBuffer.GPUCullingRequestedViews, 0u);
	EXPECT_EQ(IndirectGPUCullingTelemetry.GBuffer.GPUCullingRequestedViews, 1u);
	EXPECT_EQ(IndirectGPUCullingTelemetry.GBuffer.GPUCullingDispatchedViews, 1u);
	EXPECT_EQ(IndirectGPUCullingTelemetry.GBuffer.GPUCullingDispatchFailureViews, 0u);
	EXPECT_EQ(IndirectGPUCullingTelemetry.GBuffer.GPUCullingCandidates, 64u);
	EXPECT_EQ(IndirectGPUCullingTelemetry.GBuffer.GPUCullingGroups, 1u);
	EXPECT_EQ(IndirectGPUCullingTelemetry.GBuffer.GPUCullingCommands, 1u);
	EXPECT_EQ(IndirectGPUCullingTelemetry.GBuffer.GPUCullingIndirectDraws, 1u);
	EXPECT_EQ(GPUCullingQueries.size(), 1u);
	GPUCullingQueries.clear();
	for (uint32 Index = 0; Index < 64; ++Index)
		Durin::FSceneInterfaceTestAccess::RemovePrimitiveProxy(GPUCullingScene,
			Durin::FPrimitiveComponentId(3'000 + Index));
	Durin::FlushRenderingCommands();
	GPUCullingSceneOwner.Reset();
	GBufferQueries.clear();
	DeferredQueries.clear();

	Durin::FSceneInterfaceTestAccess::RemovePrimitiveProxy(Scene, Durin::FPrimitiveComponentId(1));
	Durin::FSceneInterfaceTestAccess::RemovePrimitiveProxy(Scene, Durin::FPrimitiveComponentId(2));
	Durin::FSceneInterfaceTestAccess::RemovePrimitiveProxy(Scene, Durin::FPrimitiveComponentId(4));
	Durin::FSceneInterfaceTestAccess::RemovePrimitiveProxy(Scene, Durin::FPrimitiveComponentId(5));
	Durin::FSceneInterfaceTestAccess::RemovePrimitiveProxy(Scene, Durin::FPrimitiveComponentId(6));
	Durin::FSceneInterfaceTestAccess::RemovePrimitiveProxy(SpecularAAScene, Durin::FPrimitiveComponentId(200));
	Durin::FlushRenderingCommands();
	Durin::EnqueueRenderCommand("GBufferQualification",
		[&](Durin::FRHICommandListImmediate&) {
			StaticQuad->ReleaseResources();
			SpecularAAQuad->ReleaseResources();
		}
	);
	Durin::FlushRenderingCommands();
	SpecularAASceneOwner.Reset();
	SceneOwner.Reset();
	RendererLifecycle.Shutdown();
	Durin::SetViewRenderTelemetrySink(nullptr);
	Durin::ShutdownRenderingThread();
	Durin::RHIExit();
}

TEST(FGBufferQualificationTests, ProfilesBloomAlongSubpixelCameraTrack)
{
	using namespace Durin;
	GGameThreadId = FPlatformLTS::GetCurrentThreadId();
	GIsGameThreadIdInitialized = true;
	FModuleManager::Get().LoadModule("RenderCore");
	RHIInit(Tests::GetVulkanEngineTestInitializationContext());
	ASSERT_NE(GDynamicRHI, nullptr);
	InitRenderingThread();
	FRendererModule Renderer;
	FModuleTestHarness Lifecycle("BloomCameraTrack");
	Lifecycle.Start(Renderer);

	auto Quad = MakeStaticQuad();
	FSceneTestOwner Scene;
	struct FCleanup
	{
		FSceneTestOwner& Scene;
		FStaticMeshRenderData& Quad;
		FModuleTestHarness& Lifecycle;
		~FCleanup()
		{
			Scene.Reset();
			EnqueueRenderCommand("GBufferQualification", [this](FRHICommandListImmediate&) {
				Quad.ReleaseResources();
			});
			FlushRenderingCommands();
			Lifecycle.Shutdown();
			ShutdownRenderingThread();
			FRHICommandListImmediate::Get().SwitchPipeline(ERHIPipeline::None);
			RHIExit();
		}
	} Cleanup{Scene, *Quad, Lifecycle};
	EnqueueRenderCommand("GBufferQualification", [&](FRHICommandListImmediate& Commands) {
		ASSERT_TRUE(Quad->InitResources(Commands));
	});
	FlushRenderingCommands();

	auto* Emissive = MakeMaterial("BloomCameraTrackEmissive", EMaterialBlendMode::Opaque,
		EMaterialShadingModel::Unlit, {1.0, 0.72, 0.38}, 0.0f, 0.5f, 1.0f, 12.0);
	auto* DimEdge = MakeMaterial("BloomCameraTrackDimEdge", EMaterialBlendMode::Opaque,
		EMaterialShadingModel::Unlit, {0.048, 0.048, 0.048});
	ASSERT_NE(Emissive, nullptr);
	ASSERT_NE(DimEdge, nullptr);
	const auto AddQuad = [&](uint64 Id, DMaterialInstance& Material, double X, double Y, double Size) {
		const auto Transform = Math::TranslationMatrix(FVector3{2.0 * X / TimingWidth, 2.0 * Y / TimingHeight, 0.0})
			* Math::ScaleMatrix(FVector3{2.0 * Size / TimingWidth, 2.0 * Size / TimingHeight, 1.0});
		FSceneInterfaceTestAccess::ReplacePrimitiveProxy(*Scene, FPrimitiveComponentId(Id),
			std::make_unique<FStaticMeshSceneProxy>(Quad.get(),
				std::vector<FMaterialRenderProxyRef>{Material.GetRenderProxy()}), Transform);
	};
	AddQuad(1, *Emissive, -28.0, -2.0, 3.0);
	AddQuad(2, *Emissive, 20.0, -2.0, 6.0);
	AddQuad(3, *DimEdge, -12.0, 16.0, 24.0);
	FlushRenderingCommands();

	constexpr uint32 CaptureFrames = 17;
	constexpr uint32 CropSize = 128;
	const char* EvidenceDirectory = std::getenv("DURIN_BLOOM_EVIDENCE_DIR");
	const auto OutputDirectory = EvidenceDirectory
		? std::filesystem::path(EvidenceDirectory) : Testing::GetTestWorkDirectory();
	std::filesystem::create_directories(OutputDirectory);

	struct FRoute { const char* Name; bool bBloom; EBloomResolution Resolution; };
	constexpr FRoute Routes[]{
		{"off", false, EBloomResolution::Half},
		{"half", true, EBloomResolution::Half},
		{"quarter", true, EBloomResolution::Quarter}
	};
	for (const FRoute& Route : Routes)
	{
		SCOPED_TRACE(Route.Name);
		std::vector<FGPUTimingQueryRHIRef> ViewQueries, DisplayQueries;
		std::array<FByteBuffer, CaptureFrames> Frames;
		EnqueueRenderCommand("GBufferQualification", [&](FRHICommandListImmediate& Commands) {
			const auto Desc = FRHITextureCreateDesc::Create2D(
				"BloomCameraTrack", TimingWidth, TimingHeight, EPixelFormat::SRGBA8_UNORM)
				.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource
					| ETextureCreateFlags::SourceCopy);
			const auto Target = GDynamicRHI->RHICreateTexture(Commands, Desc);
			ASSERT_TRUE(Target);
			FSceneViewInitOptions View;
			View.UnconstrainedViewRect.Width = TimingWidth;
			View.UnconstrainedViewRect.Height = TimingHeight;
			View.ClearColor = {0.04f, 0.04f, 0.04f, 1.0f};
			View.Settings.Mode.VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled;
			View.Settings.PostProcess.bEnableBloom = Route.bBloom;
			View.Settings.PostProcess.BloomResolution = Route.Resolution;
			ASSERT_TRUE(Tests::PrepareQualificationView(Renderer, Commands, Durin::FSceneViewFamily(Scene.Get(), View), Target));
			const auto RenderFrame = [&](uint32 Pose, FByteBuffer* Pixels) {
				const double Offset = double(Pose) / 4.0 - 2.0;
				View.ViewMatrix = Math::TranslationMatrix(FVector3{2.0 * Offset / TimingWidth, Offset / TimingHeight, 0.0});
				++GRenderFrameCounterRenderThread;
				Commands.GetExecutor().SubmitBeginFrame();
				Renderer.BeginFrame_RenderThread(Commands);
				EXPECT_EQ(Renderer.RenderViewFamily_RenderThread(Commands, Durin::FSceneViewFamily(Scene.Get(), View), Target).Result, ERenderViewResult::Success);
				if (Pixels) ReadColorTexture(Commands, Target, *Pixels);
				Commands.GetExecutor().SubmitEndFrame();
			};
			for (uint32 Frame = 0; Frame < WarmupFrames; ++Frame)
				RenderFrame(Frame % CaptureFrames, nullptr);
			Renderer.SetViewGPUTimingSink_RenderThread([&](FGPUTimingQueryRHIRef Query) {
				ViewQueries.push_back(std::move(Query));
			});
			GPostProcessTimingQueries = &DisplayQueries;
			SetPostProcessTimingQuerySink(CapturePostProcessTiming);
			for (uint32 Frame = 0; Frame < MeasuredFrames; ++Frame)
				RenderFrame(Frame % CaptureFrames, nullptr);
			SetPostProcessTimingQuerySink(nullptr);
			GPostProcessTimingQueries = nullptr;
			Renderer.SetViewGPUTimingSink_RenderThread({});
			for (uint32 Frame = 0; Frame < CaptureFrames; ++Frame)
				RenderFrame(Frame, &Frames[Frame]);
		});
		FlushRenderingCommands();
		const auto Summarize = [&](const auto& Queries, const char* Region) {
			ASSERT_EQ(Queries.size(), MeasuredFrames);
			std::vector<uint64> Durations;
			for (const auto& Query : Queries)
			{
				const auto Timing = Query->GetResult();
				ASSERT_EQ(Timing.State, ERHIGPUTimingResultState::Ready);
				Durations.push_back(Timing.DurationNanoseconds);
			}
			std::ofstream Samples(OutputDirectory / std::format("bloom-{}-{}.csv", Route.Name, Region));
			Samples << "gpu_ns\n";
			for (uint64 Duration : Durations)
				Samples << Duration << '\n';
			ASSERT_TRUE(Samples);
			std::ranges::sort(Durations);
			std::cout << "BLOOM_CAMERA_TRACK route=" << Route.Name << " region=" << Region
				<< " median_ns=" << Durations[MeasuredFrames / 2]
				<< " p95_ns=" << Durations[MeasuredFrames * 95 / 100 - 1] << '\n';
		};
		Summarize(ViewQueries, "view");
		Summarize(DisplayQueries, "display");
		for (uint32 Frame = 0; Frame < CaptureFrames; ++Frame)
		{
			const auto& Pixels = Frames[Frame];
			ASSERT_EQ(Pixels.size(), TimingWidth * TimingHeight * 4u);
			std::ofstream Capture(OutputDirectory / std::format("bloom-{}-{:02}.ppm", Route.Name, Frame), std::ios::binary);
			Capture << "P6\n" << CropSize << ' ' << CropSize << "\n255\n";
			for (uint32 Row = (TimingHeight - CropSize) / 2; Row < (TimingHeight + CropSize) / 2; ++Row)
			{
				for (uint32 Column = (TimingWidth - CropSize) / 2; Column < (TimingWidth + CropSize) / 2; ++Column)
				{
					const size_t Offset = (size_t(Row) * TimingWidth + Column) * 4;
					Capture.write(reinterpret_cast<const char*>(Pixels.data() + Offset), 3);
				}
			}
			ASSERT_TRUE(Capture);
		}
	}
}
