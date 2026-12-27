#include "../../TestShaderCode.h"
#include "ShaderCore.h"
#include "RenderingThreadTest.h"
#include "BufferVisualizationData.h"
#include "Backend/RHICreation.h"
#include "Materials/MaterialInterface.h"
#include "RHIResources.h"
#include "Tasks/TaskScheduler.h"
#include "../../RDGTestAccess.h"
#include "../../RDGTestParameters.h"
#include "Backend/RHICompletionBackend.h"
#include "RDG/RDG.h"
#include "RDG/RDGShaderParameters.h"
#include "RDG/RDGParameterStruct.h"
#include "Renderers/MeshPassTypes.h"
#include "Renderers/MeshPassProcessor.h"
#include "HitProxy.h"
#include "Materials/MaterialCompiledLayout.h"
#include "Materials/MaterialBindingSchema.h"
#include "RHICapabilities.h"
#include "PipelineStateCache.h"
#include "Threading/ThreadEvent.h"
#include "Rendering/StaticMeshBatchBinding.h"
#include "Rendering/SplineMeshSceneProxy.h"
#include "Rendering/MeshBatch.h"
#include "Rendering/StaticMeshSceneProxy.h"
#include "Rendering/LightSceneProxy.h"
#include "Actors/DirectionalLightActor.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/ObjectLifecycle.h"
#include "LightSceneTestSupport.h"
#include "CoreGlobals.h"
#include "Client/SceneViewport.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "HAL/PlatformLTS.h"
#include "NativeTestSupport.h"
#include "Modules/ModuleTestSupport.h"
#include "Math/Operations.h"
#include "RenderingThread.h"
#include "Renderers/SceneVisibility.h"
#include "Renderers/ViewRenderTelemetry.h"
#include "Renderers/MeshRendererShared.h"
#include "SceneRendererTestAccess.h"
#include "Renderers/ViewInfo.h"
#include "Renderers/SceneViewPreparation.h"
#include "Resources/RendererResources.h"
#include "Renderers/AmbientOcclusionRendering.h"
#include "Renderers/BaseSceneRendering.h"
#include "Renderers/ContactShadowVisibilityRendering.h"
#include "Renderers/SceneRenderGraphTypes.h"
#include "Renderers/DeferredDirectionalLightingRendering.h"
#include "Renderers/DirectionalShadowRendering.h"
#include "Renderers/EditorAssistanceRendering.h"
#include "Renderers/GBufferRendering.h"
#include "GBufferContract.h"
#include "Renderers/PostProcessRendering.h"
#include "Renderers/SceneColorRendering.h"
#include "Renderers/VolumetricCloudRendering.h"
#include "Renderers/VolumetricCloudRenderer.h"
#include "DynamicRHI.h"
#include "RDGAllocationTestRHI.h"
#include "Resources/FullscreenGeometryResources.h"
#include "Resources/EnvironmentLightingResources.h"
#include "Renderers/SceneRenderTelemetry.h"
#include "Renderers/SceneRendererProfiling.h"
#include "Renderers/SceneRenderPlan.h"
#include "SceneViewExtension.h"
#include "SceneInfo.h"
#include "Rendering/ParallelMeshBatchProvider.h"
#include "Renderers/ForwardLighting.h"
#include "Renderers/ViewPreparationMath.h"
#include "Renderers/SceneViewState.h"
#include "Renderers/SurfaceMaterial.h"
#include "Renderers/DirectionalShadowView.h"
#include "RendererModule.h"
#include "SceneTestAccess.h"
#include "RHITransition.h"
#include "RHICommandList.h"
#include "MeshReadbackTestSupport.h"
#include "StaticMesh/StaticMeshResources.h"
#include "ViewRenderStatistics.h"

#include <gtest/gtest.h>

namespace
{
	static_assert(!std::is_convertible_v<Durin::FPrimitiveComponentId, Durin::FLightComponentId>);
	static_assert(!std::is_convertible_v<Durin::FLightComponentId, Durin::FPrimitiveComponentId>);
	static_assert(!Durin::FPrimitiveComponentId{}.IsValid());
	static_assert(!Durin::FLightComponentId{}.IsValid());

	struct FInspectionOutputParameters final
	{
		Durin::FRDGBufferParameter Output;

		static auto GetRDGParametersMetadata()
			-> const Durin::FRDGParametersMetadata*
		{
			static const std::array Members{
				Durin::MakeRDGResourceParameterMemberMetadata<
					FInspectionOutputParameters, decltype(Output),
					Durin::FRDGBufferParameter>("Output", offsetof(FInspectionOutputParameters, Output), Durin::ERDGParameterMemberKind::Buffer, Durin::ERDGResourceKind::Buffer, Durin::ERDGParameterRangeKind::BufferBytes, Durin::ERDGUse::Read, Durin::ERHIAccess::GraphicsShaderRead, false),
			};
			static const auto Metadata =
				Durin::MakeInlineRDGParametersMetadata<
					FInspectionOutputParameters>(
					"FInspectionOutputParameters", Members
				);
			return &Metadata;
		}
	};

} // namespace

using FRendererSceneContractTests = Durin::Testing::FRenderingThreadTest;

TEST_F(FRendererSceneContractTests, BufferVisualizationPreservesSelectionAndOverviewGaps)
{
	using namespace Durin;
	FBufferVisualizationData Data;
	FSceneViewSettings Settings;
	Settings.CurrentBufferVisualizationMode = "Previous";
	EXPECT_FALSE(Data.SetVisualizationTarget(Settings, "Missing"));
	EXPECT_FALSE(Settings.bVisualizeBuffer);
	EXPECT_EQ(Settings.CurrentBufferVisualizationMode, FName("Previous"));
	for (const auto* Name : {"", "  None ", "Overview"})
	{
		EXPECT_TRUE(Data.SetVisualizationTarget(Settings, Name));
		EXPECT_TRUE(Settings.bVisualizeBuffer);
		EXPECT_TRUE(Settings.CurrentBufferVisualizationMode.IsNone());
	}
	Data.SetCurrentOverviewMaterialNames(" , Missing, ,");
	EXPECT_FALSE(Data.IsDifferentToCurrentOverviewMaterialNames(" , Missing, ,"));
	ASSERT_EQ(Data.GetOverviewMaterials().size(), 4u);
	for (auto Slot : Data.GetOverviewMaterials()) EXPECT_TRUE(Slot.IsNone());
	Data.SetCurrentOverviewMaterialNames(",,,,,,,,,,,,,,,,,");
	EXPECT_EQ(Data.GetOverviewMaterials().size(), 16u);
	Data.Shutdown();
	EXPECT_TRUE(Data.GetOverviewMaterials().empty());
}

// View-state ownership must remain unique while movable across viewport owners.
static_assert(!std::is_copy_constructible_v<Durin::FSceneViewStateReference>);
static_assert(!std::is_copy_assignable_v<Durin::FSceneViewStateReference>);
static_assert(std::is_move_constructible_v<Durin::FSceneViewStateReference>);
static_assert(std::is_move_assignable_v<Durin::FSceneViewStateReference>);

TEST_F(FRendererSceneContractTests, DeferredCompositionResolvesAliasesAndOptionalInputs)
{
	using namespace Durin;
	for (const auto [bPartialCube, bOptionalProducers] : {std::pair{false, false}, std::pair{false, true},
		std::pair{true, false}, std::pair{true, true}})
	{
		FRHICommandListExecutor Executor;
		FRDGBuilder Graph;
		Graph.BeginCapture();
		Graph.Configure({.bEnablePassCulling = true});
		std::vector<FTextureRHIRef> Textures;
		const auto Import = [&](const char* Name, bool bDepth = false) {
			const auto Format = bDepth ? EPixelFormat::D32 : EPixelFormat::RGBA8_UNORM;
			auto Desc = FRHITextureCreateDesc::Create2D(Name, 8, 8, Format);
			auto Texture = MakeRefCount<FRHITexture>(Desc.SetFlags(ETextureCreateFlags::ShaderResource));
			Textures.push_back(Texture);
			return Graph.RegisterExternalTexture(Texture, Name, ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
		};
		auto Parameters = Graph.AllocParameters<FDeferredCompositionShaderParameters::FParameters>();
		FGBufferTextures Attachments{};
		for (size_t Index = 0; Index < Attachments.Colors.size(); ++Index)
		{
			const auto Name = "GBuffer" + std::to_string(Index);
			Attachments.Colors[Index] = Import(Name.c_str());
		}
		const auto Depth = Import("Depth", true);
		const auto White = Import("White");
		const auto ImportCube = [&](const char* Name) {
			auto Cube = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::CreateCube(Name).SetExtent(8).SetNumMips(3)
				.SetFormat(EPixelFormat::RGBA8_UNORM).SetFlags(ETextureCreateFlags::ShaderResource));
			Textures.push_back(Cube);
			return Graph.RegisterExternalTexture(Cube, Name, ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
		};
		const auto SH = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("SkySH", sizeof(FSkyIrradianceSH),
			sizeof(FVector4f), EBufferUsageFlags::StructuredBuffer));
		const auto ImportedSH = Graph.RegisterExternalBuffer(SH, "SkySH", ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
		const auto Prefiltered = ImportCube("Prefiltered");
		const auto Black = Import("Black");
		const FRHITextureSubresourceRange ColorRange{ERHITextureAspect::Color, 0, 1, 0, 1};
		const FRHITextureSubresourceRange CubeRange{ERHITextureAspect::Color, 0, 3, 0, 6};
		const auto PrefilteredRange = bPartialCube ? FRHITextureSubresourceRange{ERHITextureAspect::Color, 1, 2, 0, 6} : CubeRange;
		Parameters->Environment = CreateDeferredEnvironmentParameters(Graph, {
			.IrradianceSH = Graph.CreateSRV(ImportedSH), .Prefiltered = {Prefiltered, PrefilteredRange}, .BrdfLut = {Black, ColorRange}});
		Attachments.ModelData = Import("ModelData");
		Parameters->GBuffer = CreateDeferredGBufferSRVs(Graph, Attachments, Depth);
		Parameters->GroundTruthAmbientOcclusionResolved = Graph.CreateSRV(bOptionalProducers ? Import("ResolvedAO") : White, ColorRange);
		const auto Consumer = Graph.AddPass("Lighting", ERDGPassType::Graphics, Parameters,
			[&](FRHICommandListImmediate&, const FDeferredCompositionShaderParameters::FParameters& Pass) {
				ASSERT_TRUE(Pass.GBuffer.IsComplete());
				ASSERT_TRUE(Pass.GroundTruthAmbientOcclusionResolved->GetRHI());
				EXPECT_EQ(Pass.GroundTruthAmbientOcclusionResolved->GetRHI()->GetDesc().Texture.Range, ColorRange);
				const auto& Views = Pass.GBuffer;
				const std::array ColorViews{Views.GBufferMaterial, Views.GBufferNormals, Views.GBufferSurface, Views.GBufferModelData};
				for (size_t Index = 0; Index < ColorViews.size(); ++Index)
				{
					const auto* Native = ColorViews[Index]->GetRHI();
					ASSERT_TRUE(Native);
					EXPECT_EQ(Native->GetDesc().Texture.Range, ColorRange);
					EXPECT_EQ(Native->GetTexture(), Index < 3 ? Textures[Index].GetReference() :
						Pass.GBuffer.GBufferModelData->GetParentRHI());
				}
				EXPECT_EQ(Views.GBufferModelData->Texture, Attachments.ModelData);
				EXPECT_NE(Views.GBufferModelData, Views.GBufferMaterial);
				ASSERT_TRUE(Views.SceneDepth->GetRHI());
				EXPECT_EQ(Views.SceneDepth->GetRHI()->GetTexture(), Textures[3].GetReference());
				EXPECT_EQ(Views.SceneDepth->GetRHI()->GetDesc().Texture.Range, (FRHITextureSubresourceRange{ERHITextureAspect::Depth, 0, 1, 0, 1}));
				const auto& Environment = Pass.Environment;
				const auto* IrradianceView = Environment.SkyIrradianceSH->GetRHI();
				const auto* PrefilteredView = Environment.EnvironmentPrefiltered->GetRHI();
				const auto* BrdfView = Environment.EnvironmentBrdfLut->GetRHI();
				ASSERT_TRUE(IrradianceView);
				ASSERT_TRUE(PrefilteredView);
				ASSERT_TRUE(BrdfView);
				EXPECT_EQ(IrradianceView->GetBuffer(), SH.GetReference());
				EXPECT_EQ(IrradianceView->GetDesc().Buffer.Size, sizeof(FSkyIrradianceSH));
				EXPECT_EQ(PrefilteredView->GetTexture(), Textures[5].GetReference());
				EXPECT_EQ(PrefilteredView->GetDesc().Texture.Dimension, ERHITextureViewDimension::TextureCube);
				EXPECT_EQ(PrefilteredView->GetDesc().Texture.Range, PrefilteredRange);
				EXPECT_EQ(BrdfView->GetTexture(), Textures[6].GetReference());
				EXPECT_EQ(BrdfView->GetDesc().Texture.Dimension, ERHITextureViewDimension::Texture2D);
				EXPECT_EQ(BrdfView->GetDesc().Texture.Range, ColorRange);
				for (const auto Member : {&FDeferredGBufferParameters::GBufferMaterial, &FDeferredGBufferParameters::GBufferNormals,
					&FDeferredGBufferParameters::GBufferSurface, &FDeferredGBufferParameters::GBufferModelData, &FDeferredGBufferParameters::SceneDepth})
				{
					auto Incomplete = Views;
					Incomplete.*Member = nullptr;
					EXPECT_FALSE(Incomplete.IsComplete());
				}
			});
		Graph.MarkPassRoot(Consumer);
		Graph.Execute(Executor.GetImmediateCommandList());

		const auto Capture = Graph.Capture();
		for (std::string_view Name : {"GBufferMaterial", "GBufferNormals", "GBufferSurface", "GBufferModelData", "SceneDepth"})
		{
			const auto Field = std::ranges::find(Capture.Parameters, Name, &FRDGParameterCapture::ShaderBindingName);
			ASSERT_NE(Field, Capture.Parameters.end()) << Name;
			EXPECT_EQ(Field->Kind, ERDGParameterMemberKind::TextureSRV);
			EXPECT_EQ(Field->ShaderBindingType, ERHIBindingType::Texture);
			EXPECT_EQ(Field->Access, ERHIAccess::GraphicsShaderRead);
			EXPECT_EQ(Field->TextureRange, (FRHITextureSubresourceRange{
				Name == "SceneDepth" ? ERHITextureAspect::Depth : ERHITextureAspect::Color, 0, 1, 0, 1}));
		}
	}
}

TEST_F(FRendererSceneContractTests, DeferredFullscreenBindingsAddressTheExecutingPass)
{
	using namespace Durin;
	FShaderParameterMap Map;
	ASSERT_TRUE(Map.AddParameterAllocation("Deferred", {0, 0, 1, ERHIBindingType::UniformBuffer}));
	ASSERT_TRUE(Map.AddParameterAllocation("Lighting", {0, 1, 1, ERHIBindingType::UniformBuffer}));
	ASSERT_TRUE(Map.AddParameterAllocation("EnvironmentSampler", {0, 2, 1, ERHIBindingType::Sampler}));

	const auto CheckPass = [&]<typename Owner>() {
		typename Owner::FParameters Pass{};
		FShaderParameterBindings Bindings;
		ASSERT_TRUE(Bindings.Bind(GetShaderParametersMetadataOrNull<Owner>(), Map));
		const void* Fields[] = {&Pass.Deferred, &Pass.Inputs.Lighting, &Pass.Inputs.Environment.EnvironmentSampler};
		ASSERT_EQ(Bindings.GetResources().size(), std::size(Fields));
		for (const auto& Binding : Bindings.GetResources())
		{
			ASSERT_LT(Binding.BindingIndex, std::size(Fields));
			EXPECT_EQ(reinterpret_cast<const std::byte*>(&Pass) + Binding.Offset, Fields[Binding.BindingIndex]) << Binding.Name;
		}
	};
	CheckPass.operator()<FDeferredProductionFragmentShader>();

	FShaderParameterMap LightMap;
	ASSERT_TRUE(LightMap.AddParameterAllocation("Directional", {0, 0, 1, ERHIBindingType::UniformBuffer}));
	ASSERT_TRUE(LightMap.AddParameterAllocation("Lighting", {0, 1, 1, ERHIBindingType::UniformBuffer}));
	ASSERT_TRUE(LightMap.AddParameterAllocation("DirectionalShadowSampler", {0, 2, 1, ERHIBindingType::Sampler}));
	FShaderParameterBindings LightBindings;
	ASSERT_TRUE(LightBindings.Bind(GetShaderParametersMetadataOrNull<FDeferredDirectionalLightPS>(), LightMap));
	FDeferredDirectionalLightPS::FParameters Light{};
	const void* Fields[] = {&Light.Directional, &Light.Lighting, &Light.Shadow.DirectionalShadowSampler};
	ASSERT_EQ(LightBindings.GetResources().size(), std::size(Fields));
	for (const auto& Binding : LightBindings.GetResources())
	{
		ASSERT_LT(Binding.BindingIndex, std::size(Fields));
		EXPECT_EQ(reinterpret_cast<const std::byte*>(&Light) + Binding.Offset, Fields[Binding.BindingIndex]);
	}
}

static auto MakeLocalLightsShader()
{
	using namespace Durin;
	FShaderReflectionData Reflection;
	const auto ShaderFrequency = EShaderFrequency::Fragment;
	Reflection.ResourceBindings.push_back({"LocalLights", EShaderStageFlags::Fragment, 0, 19, ERHIBindingType::BufferSRV});
	return MakeRefCount<FRHIShader>(Durin::Testing::MakeTestShaderCode(ShaderFrequency, {}, std::move(Reflection)));
}

TEST_F(FRendererSceneContractTests, DeferredLocalLightsBindOnlyTheDeclaredRecordRange)
{
	using namespace Durin;
	constexpr uint32 Stride = sizeof(FForwardLocalLightUniform);
	constexpr uint32 Offset = 4 * Stride;
	constexpr uint32 Size = 2 * Stride;
	const auto Buffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("Lights", 8 * Stride, Stride,
		EBufferUsageFlags::StructuredBuffer));
	Testing::FVisibilityReadbackContext Context;
	FRHICommandListExecutor Executor(Context);
	FRDGBuilder Graph;
	Graph.BeginCapture();
	Executor.GetImmediateCommandList().SwitchPipeline(ERHIPipeline::Graphics);
	Executor.GetImmediateCommandList().Transition({Buffer.GetReference(), ERHIAccess::None, ERHIAccess::GraphicsShaderRead});
	const auto Imported = Graph.RegisterExternalBuffer(Buffer, "Lights", ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
	auto Pass = Graph.AllocParameters<FDeferredLocalLightParameters::FParameters>();
	Pass->LocalLights = Graph.CreateSRV({Imported, Offset, Size});
	const auto Consumer = Graph.AddPass("DeferredLights", ERDGPassType::Graphics, Pass,
		[&](FRHICommandListImmediate& Commands, const FDeferredLocalLightParameters::FParameters& P) {
			FShaderParameterMap Map;
			ASSERT_TRUE(Map.AddParameterAllocation("LocalLights", {0, 19, 1, ERHIBindingType::BufferSRV}));
			FShaderParameterBindings Bindings;
			ASSERT_TRUE(Bindings.Bind(GetShaderParametersMetadataOrNull<FDeferredLocalLightParameters>(), Map));
			Bindings.BindGraphParameters(*GetRDGParameterLayout<FDeferredLocalLightParameters::FParameters>());
			const auto Shader = MakeLocalLightsShader();
			Commands.SwitchPipeline(ERHIPipeline::Graphics);
			Commands.SetGraphicsPipelineState(*MakeRefCount<FRHIGraphicsPipelineState>(nullptr, Shader.GetReference()));
			SetRDGShaderParametersImpl(Commands, Shader.GetReference(), "DeferredLights", EShaderFrequency::Fragment,
				Bindings, P.GetRDGParametersMetadata(), nullptr, &P);
		});
	Graph.MarkPassRoot(Consumer);
	Graph.Execute(Executor.GetImmediateCommandList());
	Executor.Submit(ERHISubmitFlags::None);
	ASSERT_EQ(Context.ShaderResources.size(), 1u);
	const auto& Bound = Context.ShaderResources.front();
	EXPECT_EQ(Bound.BindingIndex, 19u);
	EXPECT_EQ(Bound.Type, ERHIBindingType::BufferSRV);
	ASSERT_TRUE(MatchesShaderView(Bound.Resource, Bound.Type));
	const auto* View = static_cast<FRHIView*>(Bound.Resource);
	EXPECT_EQ(View->GetBuffer(), Buffer.GetReference());
	EXPECT_EQ(View->GetDesc().Buffer.Offset, Offset);
	EXPECT_EQ(View->GetDesc().Buffer.Size, Size);
	const auto Capture = Graph.Capture();
	const auto Slot = std::ranges::find(Capture.Parameters, "LocalLights", &FRDGParameterCapture::ShaderBindingName);
	ASSERT_NE(Slot, Capture.Parameters.end());
	EXPECT_EQ(Slot->Kind, ERDGParameterMemberKind::BufferSRV);
	EXPECT_EQ(Slot->BufferOffset, Offset);
	EXPECT_EQ(Slot->BufferSize, Size);
}

namespace Durin
{
	namespace
	{
		struct FDrawLocalLightsFixture
		{
			BEGIN_SHADER_PARAMETERS(FDrawLocalLightsFixture)
				SHADER_PARAMETER_BUFFER_SRV(LocalLights);
			END_SHADER_PARAMETERS()
		};
	}
}

TEST_F(FRendererSceneContractTests, OrdinaryDrawResourceWinsOverSameNamedPassSRV)
{
	using namespace Durin;
	const auto MakeBuffer = [](const char* Name) {
		return MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create(Name, 512, 16, EBufferUsageFlags::StructuredBuffer));
	};
	const auto GraphBuffer = MakeBuffer("GraphLights");
	const auto DrawBuffer = MakeBuffer("DrawLights");
	Testing::FVisibilityReadbackContext Context;
	FRHICommandListExecutor Executor(Context);
	FRDGBuilder Graph;
	Executor.GetImmediateCommandList().SwitchPipeline(ERHIPipeline::Graphics);
	Executor.GetImmediateCommandList().Transition({GraphBuffer.GetReference(), ERHIAccess::None, ERHIAccess::GraphicsShaderRead});
	const auto Imported = Graph.RegisterExternalBuffer(GraphBuffer, "GraphLights", ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
	auto Pass = Graph.AllocParameters<FDeferredLocalLightParameters::FParameters>();
	Pass->LocalLights = Graph.CreateSRV({Imported, 256, 128});
	const auto Consumer = Graph.AddPass("DrawLights", ERDGPassType::Graphics, Pass,
		[&](FRHICommandListImmediate& Commands, const FDeferredLocalLightParameters::FParameters& P) {
			const auto* Metadata = GetShaderParametersMetadataOrNull<FDrawLocalLightsFixture>();
			FShaderParameterMap Map;
			ASSERT_TRUE(Map.AddParameterAllocation("LocalLights", {0, 19, 1, ERHIBindingType::BufferSRV}));
			FShaderParameterBindings Bindings;
			ASSERT_TRUE(Bindings.Bind(Metadata, Map));
			const auto Shader = MakeLocalLightsShader();
			auto View = MakeRefCount<FRHIShaderResourceView>(DrawBuffer, FRHIViewDesc::CreateBufferSRV().SetOffsetInBytes(64).SetNumElements(2));
			const FDrawLocalLightsFixture::FParameters Draw{.LocalLights = View.GetReference()};
			Commands.SwitchPipeline(ERHIPipeline::Graphics);
			Commands.SetGraphicsPipelineState(*MakeRefCount<FRHIGraphicsPipelineState>(nullptr, Shader.GetReference()));
			SetRDGShaderParametersImpl(Commands, Shader.GetReference(), "DrawLights", EShaderFrequency::Fragment,
				Bindings, P.GetRDGParametersMetadata(), Metadata, &P, &Draw);
		});
	Graph.MarkPassRoot(Consumer);
	Graph.Execute(Executor.GetImmediateCommandList());
	Executor.Submit(ERHISubmitFlags::None);
	ASSERT_EQ(Context.ShaderResources.size(), 1u);
	const auto& Bound = Context.ShaderResources.front();
	EXPECT_EQ(Bound.BindingIndex, 19u);
	ASSERT_TRUE(MatchesShaderView(Bound.Resource, Bound.Type));
	const auto* View = static_cast<FRHIView*>(Bound.Resource);
	EXPECT_EQ(View->GetBuffer(), DrawBuffer.GetReference());
	EXPECT_EQ(View->GetDesc().Buffer.Offset, 64u);
	EXPECT_EQ(View->GetDesc().Buffer.Size, 32u);
}

TEST_F(FRendererSceneContractTests, ContactShadowPilotsComposeExactGraphicsAndComputeShaderAuthority)
{
	using ERoute = Durin::ContactShadow::ERoute;
	const auto* Graphics = Durin::GetContactShadowRDGParametersMetadata(ERoute::Fragment);
	const auto* Compute = Durin::GetContactShadowRDGParametersMetadata(ERoute::Compute);
	ASSERT_NE(Graphics, nullptr);
	ASSERT_NE(Compute, nullptr);
	ASSERT_EQ(Graphics->Members.size(), 6u);
	ASSERT_EQ(Compute->Members.size(), 6u);
	for (const auto* Metadata : {Graphics, Compute})
	{
		EXPECT_STREQ(Metadata->Members[4].Name, "Params");
		EXPECT_EQ(Metadata->Members[4].Kind, Durin::ERDGParameterMemberKind::Opaque);
		EXPECT_FALSE(Metadata->Members[4].bShaderBinding);
	}
	for (size_t Index = 0; Index < 4; ++Index)
	{
		EXPECT_TRUE(Graphics->Members[Index].bShaderBinding);
		EXPECT_TRUE(Compute->Members[Index].bShaderBinding);
		EXPECT_EQ(Graphics->Members[Index].ShaderBindingType, Durin::ERHIBindingType::Texture);
		EXPECT_EQ(Compute->Members[Index].ShaderBindingType, Durin::ERHIBindingType::Texture);
		EXPECT_EQ(Graphics->Members[Index].Kind, Durin::ERDGParameterMemberKind::TextureSRV);
		EXPECT_EQ(Compute->Members[Index].Kind, Durin::ERDGParameterMemberKind::TextureSRV);
		EXPECT_EQ(Graphics->Members[Index].Access, Durin::ERHIAccess::GraphicsShaderRead);
		EXPECT_EQ(Compute->Members[Index].Access, Durin::ERHIAccess::ComputeShaderRead);
	}
	EXPECT_FALSE(Graphics->Members.back().bShaderBinding);
	EXPECT_EQ(Graphics->Members.back().Kind, Durin::ERDGParameterMemberKind::Nested);
	EXPECT_STREQ(Graphics->Members.back().Name, "RenderTargets");
	EXPECT_EQ(Graphics->Members.back().NestedParameters, Durin::FRenderTargetBindingSlots::GetRDGParametersMetadata());
	EXPECT_TRUE(Compute->Members.back().bShaderBinding);
	EXPECT_EQ(Compute->Members.back().Kind, Durin::ERDGParameterMemberKind::TextureUAV);
	EXPECT_STREQ(Compute->Members.back().ShaderBindingName, "ContactVisibilityOutput");
	EXPECT_EQ(Compute->Members.back().ShaderBindingType, Durin::ERHIBindingType::StorageImage);
	EXPECT_EQ(Compute->Members.back().Use, Durin::ERDGUse::Write);
}

TEST_F(FRendererSceneContractTests, AmbientOcclusionRequestCarriesQualityAndRequiresDeferredInputs)
{
	using namespace Durin;
	FSceneView View;
	View.Settings.AmbientOcclusion.bEnabled = true;
	View.Settings.AmbientOcclusion.Quality = EGroundTruthAmbientOcclusionQuality::HalfResolution;
	EXPECT_FALSE(AnalyzeAmbientOcclusionRequest(View, false));

	const auto Production = AnalyzeAmbientOcclusionRequest(View, true);
	ASSERT_TRUE(Production);
	EXPECT_EQ(*Production, EGroundTruthAmbientOcclusionQuality::HalfResolution);

	View.Settings.AmbientOcclusion.bEnabled = false;
	EXPECT_FALSE(AnalyzeAmbientOcclusionRequest(View, true));
}

TEST_F(FRendererSceneContractTests, GBufferRequiresFiveColorAttachments)
{
	using namespace Durin;
	EXPECT_FALSE(GBufferContract::IsSupported(4));
	EXPECT_TRUE(GBufferContract::IsSupported(5));
	EXPECT_TRUE(GBufferContract::IsSupported(8));
}


TEST_F(FRendererSceneContractTests, FeatureScheduleOrderIsStableAndUnique)
{
	const std::array<std::string_view, 12> Names{
		Durin::DirectionalShadowPassName,
		Durin::GBufferPassName,
		Durin::AmbientOcclusionPassName,
		Durin::ContactShadowVisibilityPassName,
		Durin::VolumetricCloudShadowPassName,
		"Scene.ProductionDeferred",
		Durin::BaseScenePassName,
		Durin::VolumetricCloudSpatialPassName,
		Durin::VolumetricCloudCompositePassName,
		Durin::SceneColorPassName,
		Durin::PostProcessPassName,
		Durin::EditorAssistancePassName
	};
	EXPECT_EQ(Names.front(), "Scene.DirectionalShadow");
	EXPECT_EQ(Names.back(), "Scene.EditorAssistance");
	for (size_t Index = 0; Index < Names.size(); ++Index)
		for (size_t Other = Index + 1; Other < Names.size(); ++Other)
			EXPECT_NE(Names[Index], Names[Other]);
}

TEST_F(FRendererSceneContractTests, DirectionalShadowPassAcceptsSharedGPUSceneReads)
{
	using namespace Durin;
	FRDGBuilder Graph;
	Graph.BeginCapture();
	std::array<FRDGBufferRef, 6> Buffers{};
	for (size_t Index = 0; Index < Buffers.size(); ++Index)
	{
		const auto Buffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("ShadowRead", 64, 4,
			EBufferUsageFlags::StructuredBuffer | EBufferUsageFlags::ShaderResource | EBufferUsageFlags::VertexBuffer));
		Buffers[Index] = Graph.RegisterExternalBuffer(Buffer, std::format("ShadowRead{}", Index),
			ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
	}
	std::array<FDirectionalShadowPassResources, MaxDirectionalShadowCascades> Resources;
	for (size_t Index = 0; Index < Resources.size(); ++Index)
	{
		auto& Cascade = Resources[Index].InstanceCulling;
		FGPUSceneResourceParameters Scene;
		Scene.GPUScenePrimitiveSceneData = Graph.CreateSRV({Buffers[0], 0, 64});
		Scene.GPUSceneInstanceSceneData = Graph.CreateSRV({Buffers[1], 0, 64});
		Scene.GPUSceneInstancePayloadData = Graph.CreateSRV({Buffers[2], 0, 64});
		Scene.GPUSceneNumAllocatedPrimitives = 10 + uint32(Index);
		Cascade.Scene = Graph.CreateUniformBuffer(Scene);
		Cascade.InstanceIds = Buffers[3 + Index];
	}
	EXPECT_TRUE(Resources[1].InstanceCulling.Scene->GPUScenePrimitiveSceneData);
	EXPECT_TRUE(Resources[2].InstanceCulling.InstanceIds.GetBuffer());
	for (size_t Index = 0; Index < Resources.size(); ++Index)
		EXPECT_EQ(Resources[Index].InstanceCulling.Scene->GPUSceneNumAllocatedPrimitives, 10u + Index);
	// The same resource must still be declared by every consuming logical pass.
	for (uint32 Cascade = 0; Cascade < Resources.size(); ++Cascade)
	{
		auto Parameters = Graph.AllocParameters<FDirectionalShadowPassResources>();
		*Parameters = Resources[Cascade];
		const auto Pass = Graph.AddPass(std::format("Shadow.Cascade{}", Cascade), ERDGPassType::Graphics, Parameters,
			[](FRHICommandListImmediate&, const FDirectionalShadowPassResources&) {});
		Graph.MarkPassRoot(Pass);
	}
	const auto Compiled = FRDGBuilderTestAccessor::Compile(Graph);
	ASSERT_TRUE(Compiled) << Compiled.error();
	const auto Capture = Graph.Capture();
	auto Fields = Capture.Parameters | std::views::filter(&FRDGParameterCapture::bPresent);
	ASSERT_EQ(std::ranges::distance(Fields), 12);
	for (const auto& Use : Fields)
	{
		EXPECT_EQ(Use.Use, ERDGUse::Read);
		EXPECT_EQ(Use.Access, Use.ResourceId < 3 ? ERHIAccess::GraphicsShaderRead : ERHIAccess::VertexBufferRead);
		EXPECT_EQ(Use.BufferSize, 64u);
		EXPECT_EQ(Use.BufferOffset, 0u);
		if (Use.ResourceId < 3)
		{
			constexpr std::array Names{"GPUScenePrimitiveSceneData", "GPUSceneInstanceSceneData", "GPUSceneInstancePayloadData"};
			EXPECT_EQ(Use.ShaderBindingName, Names[Use.ResourceId]);
			EXPECT_EQ(Use.ShaderBindingType, ERHIBindingType::BufferSRV);
		}
	}
}

TEST_F(FRendererSceneContractTests, ErrorMaterialUsesCompiledBindingWithoutRoleResources)
{
	const Durin::FMaterialRenderRepresentation Error;
	EXPECT_TRUE(Error.GetLayout().Identity.Id.IsValid());
	EXPECT_EQ(Error.GetLayout().Identity.Version, Durin::CompiledMaterialRenderLayoutVersion);
	EXPECT_TRUE(Error.GetResources().empty());
	EXPECT_EQ(Error.GetUniformPayload().size(), Durin::MaterialUniformHeaderBytes);
}

namespace
{
	class FTestViewStateRenderer final : public Durin::IRendererModule
	{
	public:
		auto StartupModule() -> void override {}
		auto ShutdownModule() -> void override {}
		auto CreateScene() -> Durin::FScenePtr override { return {}; }
		auto AllocateViewState() -> Durin::FSceneViewStateReference override
		{
			struct FTestState final : Durin::FSceneViewStateInterface
			{
				explicit FTestState(uint32& Count) : Releases(Count) {}
				uint32& Releases;
				void Destroy() override { DetachOwner(); ++Releases; delete this; }
				auto GetConcreteViewState() -> Durin::FSceneViewState* override { return nullptr; }
				void OnStartPostProcessing(const Durin::DWorld*) override {}
				auto GetReusableMID(Durin::DMaterialInterface&) -> Durin::DMaterialInstanceDynamic* override { return nullptr; }
				void ClearMIDPool() override {}
			};
			++CreateCount;
			auto* State = new FTestState(ReleaseCount);
			return Durin::FSceneViewStateReference(*State);
		}
		auto InvalidateViewState(Durin::FSceneViewStateInterface*) -> void override {}
		auto InvalidateAllViewStates() -> void override {}
		auto RenderViewFamily_RenderThread(Durin::FRHICommandListImmediate&, const Durin::FSceneViewFamily& Family, Durin::FRHITexture*) -> Durin::FSceneViewFamilyResult override
		{
			return {.Result = Durin::ERenderViewResult::Success};
		}

		uint32 ReleaseCount = 0;
		uint32 CreateCount = 0;
	};

	std::vector<Durin::FViewRenderTelemetry>* GObservedViewTelemetrySnapshots = nullptr;

	auto ObserveViewTelemetrySnapshot(
		const Durin::FViewRenderTelemetry& Telemetry
	) -> void
	{
		if (GObservedViewTelemetrySnapshots != nullptr)
		{
			GObservedViewTelemetrySnapshots->push_back(Telemetry);
		}
	}

} // namespace

TEST_F(FRendererSceneContractTests, CloudInitializationSeparatesShadowAndSpatialNeeds)
{
	using namespace Durin;
	EnqueueRenderCommand("CheckCloudInitialization", [](FRHICommandListImmediate& Commands) {
		FFullscreenGeometryResources Geometry;
		FVolumetricCloudRenderer Renderer(Geometry);
		FVolumetricCloudShadowRenderer ShadowRenderer(Geometry);
		FSceneView View;
		View.Settings.VolumetricCloud.Quality = EVolumetricCloudQuality::Reference;
		bool bHasCloudShadowLight = true;
		FPreparedVolumetricCloud Cloud;
		const auto Initialize = [&](bool bDeferred) {
			return PrepareVolumetricCloudResources_RenderThread(Commands,
				{.View = View, .Cloud = &Cloud, .bHasCloudShadowLight = bHasCloudShadowLight,
				 .OutputExtent = {16, 8}, .bProductionDeferred = bDeferred},
				Renderer, ShadowRenderer);
		};

		const auto ShadowOnly = Initialize(true);
		ASSERT_TRUE(ShadowOnly.Shadow);
		EXPECT_EQ(ShadowOnly.Shadow->Route, FVolumetricCloudShadowRenderer::ERoute::FactorOne);
		EXPECT_FALSE(ShadowOnly.Spatial);

		const auto Density = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2D(
			"CloudInitializationDensity", 1, 1, EPixelFormat::RGBA8_UNORM));
		Cloud.Textures.BaseDensity = Density.GetReference();
		EXPECT_FALSE(Initialize(true).Spatial);

		Cloud.Textures.DetailDensity = Density.GetReference();
		const auto Forward = Initialize(false);
		EXPECT_FALSE(Forward.Shadow);
		EXPECT_FALSE(Forward.Spatial);
	});
	FlushRenderingCommands();
}

TEST_F(FRendererSceneContractTests, OcclusionRequiresStrictDepthOnEveryCoveredTile)
{
	using namespace Durin;
	FSceneView View;
	View.ViewRect.Width = View.ViewRect.Height = 64;
	const FBox Bounds({-0.25, -0.25, 0.6}, {0.25, 0.25, 0.7});
	std::array<float, 16> Tiles;
	Tiles.fill(0.7f);
	EXPECT_FALSE(IsOccludedByDepthTiles(View, Bounds, 64, 64, Tiles));
	Tiles.fill(0.8f);
	EXPECT_TRUE(IsOccludedByDepthTiles(View, Bounds, 64, 64, Tiles));
	Tiles[10] = 0.f;
	EXPECT_FALSE(IsOccludedByDepthTiles(View, Bounds, 64, 64, Tiles));
	Tiles.fill(0.8f);
	EXPECT_FALSE(IsOccludedByDepthTiles(View, FBox({0.0, 0.0, -0.1}, {0.2, 0.2, 0.1}), 64, 64, Tiles));
	EXPECT_FALSE(IsOccludedByDepthTiles(View, Bounds, 64, 64, {}));
}

TEST_F(FRendererSceneContractTests, PerspectiveOcclusionKeepsThinExposedAndNearClippedBounds)
{
	using namespace Durin;
	FSceneView View;
	View.ViewRect.Width = View.ViewRect.Height = 64;
	// Positive-Z perspective with near=1, far=10. The thin box straddles a tile edge.
	{
		View.ProjectionMatrix = FMatrix(1.0);
		View.ProjectionMatrix[2][2] = -1.0 / 9;
		View.ProjectionMatrix[3][2] = 10.0 / 9;
		View.ProjectionMatrix[2][3] = 1;
		View.ProjectionMatrix[3][3] = 0;
		View.ViewProjectionMatrix = View.ProjectionMatrix;
		std::array<float, 16> Tiles;
		Tiles.fill(0.5f);
		const FBox Thin({-0.001, -0.2, 4.0}, {0.001, 0.2, 4.0});
		EXPECT_TRUE(IsOccludedByDepthTiles(View, Thin, 64, 64, Tiles));
		EXPECT_FALSE(IsOccludedByDepthTiles(View, FBox({-0.2, -0.2, 0.9}, {0.2, 0.2, 4}), 64, 64, Tiles));
		EXPECT_FALSE(IsOccludedByDepthTiles(View, FBox({-0.2, -0.2, -1}, {0.2, 0.2, 4}), 64, 64, Tiles));
		Tiles[5] = 0.f;
		EXPECT_FALSE(IsOccludedByDepthTiles(View, Thin, 64, 64, Tiles));
	}
}

TEST_F(FRendererSceneContractTests, ViewStateMoveReleasesEachAllocationOnce)
{
	FTestViewStateRenderer Renderer;
	auto First = Renderer.AllocateViewState();
	auto Second = Renderer.AllocateViewState();
	auto* Borrow = First.GetReference();
	EXPECT_NE(Borrow, Second.GetReference());
	auto Moved = std::move(First);
	EXPECT_FALSE(First.GetReference());
	Second = std::move(Moved);
	EXPECT_FALSE(Moved.GetReference());
	EXPECT_EQ(Second.GetReference(), Borrow);
	EXPECT_EQ(Renderer.ReleaseCount, 1u);
	Second.Destroy();
	Second.Destroy();
	EXPECT_EQ(Renderer.ReleaseCount, 2u);
}

TEST_F(FRendererSceneContractTests, ViewStateRetirementOrdersAcceptedWorkBeforeDeletion)
{
	using namespace Durin;
	FRendererModule Renderer;
	FSceneViewStateReference Owner;
	Owner.Allocate(Renderer);
	EXPECT_FALSE(Owner.GetReference());
	FModuleTestHarness Lifecycle("ViewStateRetirement");
	Lifecycle.Start(Renderer);
	for (int Cycle = 0; Cycle < 3; ++Cycle)
	{
		Owner.Allocate(Renderer);
		auto* Borrow = Owner.GetReference();
		ASSERT_TRUE(Borrow);
		FSceneViewInitOptions Options;
		Options.State = Borrow;
		bool Finished = false;
		Renderer.InvalidateViewState(Borrow);
		EnqueueRenderCommand("AcceptedView", [Family = FSceneViewFamily(nullptr, Options), &Finished](FRHICommandListImmediate&) {
			auto* Borrow = Family.GetViews().front().State;
			Finished = true;
			auto* View = Borrow->GetConcreteViewState();
			ASSERT_TRUE(View);
			auto& History = View->GetVolumetricCloudHistory();
			const auto Candidate = History.Begin({}, 1, false);
			EXPECT_TRUE(HasAnyViewDiscontinuity(Candidate.Discontinuities, ESceneViewDiscontinuity::ManualInvalidation));
			History.Abort();
			ASSERT_TRUE(View->TryBeginSubmission());
			EXPECT_FALSE(View->TryBeginSubmission());
			View->EndSubmission();
		});
		Owner = Renderer.AllocateViewState();
		ASSERT_TRUE(Owner.GetReference());
		Owner.Destroy();
		Owner.Destroy();
		EXPECT_FALSE(Owner.GetReference());
		FlushRenderingCommands();
		EXPECT_TRUE(Finished);
	}
	Lifecycle.Shutdown();
}

TEST_F(FRendererSceneContractTests, ViewStateInvalidationRespectsRendererAndQueueOrder)
{
	using namespace Durin;
	FRendererModule Renderer;
	FModuleTestHarness Lifecycle("ViewStateInvalidation");
	Lifecycle.Start(Renderer);
	auto First = Renderer.AllocateViewState();
	auto Second = Renderer.AllocateViewState();
	auto* A = First.GetReference();
	auto* B = Second.GetReference();
	ASSERT_TRUE(A && B);
	Renderer.InvalidateViewState(A);
	EnqueueRenderCommand("CheckIsolatedHistory", [A, B](FRHICommandListImmediate&) {
		auto Foreign = std::make_unique<FRendererResources>();
		EXPECT_FALSE(FSceneViewState::Resolve_RenderThread(A, *Foreign));
		for (auto* Borrow : {A, B})
		{
			auto& History = Borrow->GetConcreteViewState()->GetVolumetricCloudHistory();
			const auto Candidate = History.Begin({}, 1, false);
			EXPECT_EQ(HasAnyViewDiscontinuity(Candidate.Discontinuities,
				ESceneViewDiscontinuity::ManualInvalidation), Borrow == A);
			History.Abort();
		}
	});
	First.Destroy();
	Renderer.InvalidateAllViewStates();
	EnqueueRenderCommand("CheckRemainingHistory", [B](FRHICommandListImmediate&) {
		auto* View = B->GetConcreteViewState();
		auto& History = View->GetVolumetricCloudHistory();
		const auto Candidate = History.Begin({}, 2, false);
		EXPECT_TRUE(HasAnyViewDiscontinuity(Candidate.Discontinuities, ESceneViewDiscontinuity::ManualInvalidation));
		History.Abort();
	});
	Second.Destroy();
	Lifecycle.Shutdown();
}

TEST_F(FRendererSceneContractTests, ViewStateOwnerCanBeReleasedAfterRendererShutdown)
{
	using namespace Durin;
	FSceneViewStateReference Late;
	for (int Cycle = 0; Cycle < 2; ++Cycle)
	{
		FRendererModule Renderer;
		FModuleTestHarness Lifecycle("ViewStateRestart");
		Lifecycle.Start(Renderer);
		Late.Allocate(Renderer);
		ASSERT_TRUE(Late.GetReference());
		Lifecycle.Shutdown();
		EXPECT_FALSE(Late.GetReference());
	}
	Late.Destroy();
}

TEST_F(FRendererSceneContractTests, ViewStateTransactionsPreserveLastSuccessfulFittedMetadata)
{
	auto Result = std::make_shared<std::vector<Durin::FSceneViewTemporalContext>>();
	auto HistoryPolicies = std::make_shared<std::vector<uint64>>();
	Durin::EnqueueRenderCommand("ExerciseViewStateTransactions",
		[Result, HistoryPolicies](Durin::FRHICommandListImmediate&) {
			Durin::FSceneViewState LocalState;
			auto* State = &LocalState;
			Durin::FSceneView View;
			View.ViewRect.Width = 640;
			View.ViewRect.Height = 360;
			Durin::FSceneViewTemporalMetadata First =
				Durin::BuildSceneViewTemporalMetadata(
					View, nullptr, 640, 360
				);
			Result->push_back(State->GetVolumetricCloudHistory().Begin(First, 1, false));
			State->GetVolumetricCloudHistory().Publish(nullptr, 11, 1);
			HistoryPolicies->push_back(
				State->GetVolumetricCloudHistory().CommittedPolicyKey
			);

			Durin::FSceneViewTemporalMetadata Moved = First;
			Moved.ViewProjectionMatrix[3][0] = 5.0;
			Result->push_back(State->GetVolumetricCloudHistory().Begin(Moved, 2, false));
			State->GetVolumetricCloudHistory().Abort();
			HistoryPolicies->push_back(
				State->GetVolumetricCloudHistory().CommittedPolicyKey
			);

			Result->push_back(State->GetVolumetricCloudHistory().Begin(Moved, 3, false));
			State->GetVolumetricCloudHistory().Publish(nullptr, 33, 1);
			HistoryPolicies->push_back(
				State->GetVolumetricCloudHistory().CommittedPolicyKey
			);

			(void)State->GetVolumetricCloudHistory().Begin(Moved, 4, false);
			State->GetVolumetricCloudHistory().Abort();
			HistoryPolicies->push_back(
				State->GetVolumetricCloudHistory().CommittedPolicyKey
			);

			Durin::FSceneViewTemporalMetadata ProjectionChanged = Moved;
			ProjectionChanged.ProjectionMatrix[0][0] = 2.0;
			Result->push_back(State->GetVolumetricCloudHistory().Begin(ProjectionChanged, 5, false));
			State->GetVolumetricCloudHistory().Abort();

			State->Invalidate(
				Durin::ESceneViewDiscontinuity::ManualInvalidation
			);
			Result->push_back(State->GetVolumetricCloudHistory().Begin(Moved, 6, false));
			State->GetVolumetricCloudHistory().Abort();

			Result->push_back(State->GetVolumetricCloudHistory().Begin(Moved, 200, true));
			State->GetVolumetricCloudHistory().Abort();

		}
	);
	Durin::FlushRenderingCommands();

	ASSERT_EQ(Result->size(), 6u);
	EXPECT_TRUE(Durin::HasAnyViewDiscontinuity(
		(*Result)[0].Discontinuities,
		Durin::ESceneViewDiscontinuity::FirstUse
	));
	EXPECT_FALSE((*Result)[0].bHistoryValid);
	EXPECT_TRUE((*Result)[1].bHistoryValid);
	EXPECT_EQ((*Result)[1].SuccessfulSequence, 1u);
	EXPECT_EQ((*Result)[1].PreviousRenderFrame, 1u);
	EXPECT_EQ((*Result)[1].PreviousViewProjectionMatrix, Durin::FMatrix(1.0));
	EXPECT_TRUE((*Result)[2].bHistoryValid);
	EXPECT_EQ((*Result)[2].PreviousRenderFrame, 1u);
	EXPECT_TRUE(Durin::HasAnyViewDiscontinuity(
		(*Result)[3].Discontinuities,
		Durin::ESceneViewDiscontinuity::ProjectionChange
	));
	EXPECT_FALSE((*Result)[3].bHistoryValid);
	EXPECT_TRUE(Durin::HasAnyViewDiscontinuity(
		(*Result)[4].Discontinuities,
		Durin::ESceneViewDiscontinuity::ManualInvalidation
	));
	EXPECT_TRUE(Durin::HasAnyViewDiscontinuity(
		(*Result)[5].Discontinuities,
		Durin::ESceneViewDiscontinuity::ExplicitCameraCut
	));
	EXPECT_TRUE(Durin::HasAnyViewDiscontinuity(
		(*Result)[5].Discontinuities,
		Durin::ESceneViewDiscontinuity::InactiveGapExpiry
	));
	ASSERT_EQ(HistoryPolicies->size(), 4u);
	EXPECT_EQ((*HistoryPolicies)[0], 11u);
	EXPECT_EQ((*HistoryPolicies)[1], 11u);
	EXPECT_EQ((*HistoryPolicies)[2], 33u);
	EXPECT_EQ((*HistoryPolicies)[3], 33u);
}

TEST_F(FRendererSceneContractTests, VolumetricCloudHistoryPublishesIndependentlyAndAbortsOnlyUnfinishedCandidates)
{
	auto Observed = std::make_shared<std::vector<uint64>>();
	Durin::EnqueueRenderCommand("ExerciseCloudHistoryTransactions",
		[Observed](Durin::FRHICommandListImmediate&) {
			Durin::FSceneViewState State;
			Durin::FSceneView View;
			View.ViewRect.Width = 640;
			View.ViewRect.Height = 360;
			const auto Metadata = Durin::BuildSceneViewTemporalMetadata(
				View, nullptr, 640, 360
			);
			(void)State.GetVolumetricCloudHistory().Begin(Metadata, 1, false);
			State.GetVolumetricCloudHistory().Publish(nullptr, 11, 101);
			Observed->push_back(State.GetVolumetricCloudHistory().CommittedPolicyKey);

			(void)State.GetVolumetricCloudHistory().Begin(Metadata, 2, false);
			State.GetVolumetricCloudHistory().Abort();
			Observed->push_back(State.GetVolumetricCloudHistory().CommittedPolicyKey);
			Observed->push_back(State.GetVolumetricCloudHistory().CommittedCloudKey);

			(void)State.GetVolumetricCloudHistory().Begin(Metadata, 3, false);
			State.GetVolumetricCloudHistory().Publish(nullptr, 33, 303);
			Observed->push_back(State.GetVolumetricCloudHistory().CommittedPolicyKey);
			Observed->push_back(State.GetVolumetricCloudHistory().CommittedCloudKey);

			Durin::FSceneViewTemporalMetadata Resized = Metadata;
			Resized.OutputWidth = 1280;
			const auto ResizedContext = State.GetVolumetricCloudHistory().Begin(Resized, 4, false);
			EXPECT_FALSE(ResizedContext.bHistoryValid);
			State.GetVolumetricCloudHistory().Abort();
			Observed->push_back(State.GetVolumetricCloudHistory().CommittedPolicyKey);
			Observed->push_back(State.GetVolumetricCloudHistory().CommittedCloudKey);

			(void)State.GetVolumetricCloudHistory().Begin(Resized, 5, false);
			State.GetVolumetricCloudHistory().Publish(nullptr, 0, 0);
			Observed->push_back(State.GetVolumetricCloudHistory().CommittedPolicyKey);
			Observed->push_back(State.GetVolumetricCloudHistory().CommittedCloudKey);

			State.Invalidate(Durin::ESceneViewDiscontinuity::ManualInvalidation);
			Observed->push_back(State.GetVolumetricCloudHistory().CommittedPolicyKey);
			EXPECT_EQ(State.GetVolumetricCloudHistory().GetRetainedBytes(), 0u);
		}
	);
	Durin::FlushRenderingCommands();

	EXPECT_EQ(*Observed, (std::vector<uint64>{11, 11, 101, 33, 303, 33, 303, 0, 0, 0}));
}

TEST_F(FRendererSceneContractTests, CloudHistoryKeepsPublishedCameraAfterOuterFailureAndUsesRenderFrameAge)
{
	Durin::EnqueueRenderCommand("ExerciseCloudHistoryAge",
		[](Durin::FRHICommandListImmediate&) {
			Durin::FVolumetricCloudViewHistory History;
			Durin::FSceneViewTemporalMetadata First;
			First.OutputWidth = 640;
			First.OutputHeight = 360;
			(void)History.Begin(First, 10, false);
			History.Publish(nullptr, 11, 101);

			auto Moved = First;
			Moved.ViewProjectionMatrix[3][0] = 5.0;
			(void)History.Begin(Moved, 11, false);
			History.Publish(nullptr, 22, 202);
			// The outer view fails after cloud publication; scope cleanup must
			// preserve both the published camera and its matching cloud policy.
			History.Abort();
			for (uint32 OtherView = 0; OtherView < 256; ++OtherView)
			{
				const auto Context = History.Begin(First, 11, false);
				EXPECT_TRUE(Context.bHistoryValid);
				EXPECT_EQ(Context.FrameGap, 0u);
				EXPECT_EQ(Context.PreviousViewProjectionMatrix, Moved.ViewProjectionMatrix);
				EXPECT_EQ(History.CommittedPolicyKey, 22u);
				History.Abort();
			}
			// Recording no cloud output cannot advance the camera alone.
			(void)History.Begin(First, 12, false);
			History.Abort();
			const auto Boundary = History.Begin(First, 131, false);
			EXPECT_EQ(Boundary.OutputWidth, First.OutputWidth);
			EXPECT_EQ(Boundary.OutputHeight, First.OutputHeight);
			EXPECT_TRUE(Boundary.bHistoryValid);
			EXPECT_EQ(Boundary.PreviousRenderFrame, 11u);
			EXPECT_EQ(Boundary.SuccessfulSequence, 2u);
			History.Abort();
			const auto Expired = History.Begin(First, 132, false);
			EXPECT_FALSE(Expired.bHistoryValid);
			EXPECT_TRUE(Durin::HasAnyViewDiscontinuity(Expired.Discontinuities,
				Durin::ESceneViewDiscontinuity::InactiveGapExpiry));
			History.Abort();
		});
	Durin::FlushRenderingCommands();
}

TEST_F(FRendererSceneContractTests, ViewExtensionsSelectOnceAndRetainOnlySubmittedFamilies)
{
	using namespace Durin;
	auto Viewport = FSceneViewport::CreateOffscreen(nullptr);
	struct FProbe final : ISceneViewExtension
	{
		int32 Priority = 0;
		const FSceneViewport* Target = nullptr;
		mutable int32 Checks = 0;
		int32 Families = 0;
		int32 Views = 0;
		auto GetPriority() const -> int32 override { return Priority; }
		auto IsActiveThisFrame(const FSceneViewExtensionContext& Context) const -> bool override
		{
			++Checks;
			return Context.Viewport == Target;
		}
		void SetupViewFamily(FSceneViewRenderOptions& Options) override
		{
			++Families;
			Options.bEnableAsyncCompute = true;
		}
		void SetupView(const FSceneViewFamily& Family, FSceneView&) override
		{
			EXPECT_TRUE(Family.Options.bEnableAsyncCompute);
			++Views;
		}
	};

	auto First = FSceneViewExtensions::NewExtension<FProbe>();
	auto Second = FSceneViewExtensions::NewExtension<FProbe>();
	auto High = FSceneViewExtensions::NewExtension<FProbe>();
	High->Priority = 5;
	First->Target = Second->Target = High->Target = Viewport.get();
	FSceneViewExtensions::RegisterExtension(First);
	std::weak_ptr<FProbe> Expired = FSceneViewExtensions::NewExtension<FProbe>();
	EXPECT_TRUE(Expired.expired());
	std::weak_ptr<FProbe> Pending = First;
	{
		FSceneViewFamily Family;
		AddSceneView(FSceneViewInitOptions(Family));
		AddSceneView(FSceneViewInitOptions(Family));
		Family.AddViewExtension(First);
		FSceneViewExtensions::SetupViewExtensions(Family, Viewport.get());
		const auto Active = Family.GetViewExtensions();
		ASSERT_EQ(Active.size(), 3u);
		EXPECT_EQ(Active[0], High);
		EXPECT_EQ(Active[1], First);
		EXPECT_EQ(Active[2], Second);
		EXPECT_EQ(First->Checks, 1);
		EXPECT_EQ(First->Families, 1);
		EXPECT_EQ(First->Views, 2);
		FSceneViewExtensions::UnregisterExtension(First);
		First.reset();
		EXPECT_FALSE(Pending.expired());
		FSceneViewFamily Next;
		FSceneViewExtensions::SetupViewExtensions(Next, Viewport.get());
		EXPECT_EQ(Next.GetViewExtensions().size(), 2u);
		FSceneViewFamily Capture;
		FSceneViewExtensions::SetupViewExtensions(Capture);
		EXPECT_TRUE(Capture.GetViewExtensions().empty());
		EXPECT_FALSE(Capture.Options.bEnableAsyncCompute);
	}
	EXPECT_TRUE(Pending.expired());
}

TEST_F(FRendererSceneContractTests, SceneViewportsOwnIsolatedOptInStateAndConsumeCutsOnce)
{
	FTestViewStateRenderer Renderer;
	{
		auto Main = Durin::FSceneViewport::CreateOffscreen(nullptr);
		auto Auxiliary = Durin::FSceneViewport::CreateOffscreen(nullptr);
		Main->InitializeViewState(&Renderer);
		Main->InitializeViewState(&Renderer);
		Auxiliary->InitializeViewState(&Renderer);
		EXPECT_EQ(Renderer.CreateCount, 2u);
		EXPECT_TRUE(Main->GetViewState());
		EXPECT_TRUE(Auxiliary->GetViewState());
		EXPECT_NE(Main->GetViewState(), Auxiliary->GetViewState());
		Durin::FSceneViewInitOptions Options;
		Options.State = Main->GetViewState();
		EXPECT_EQ(Durin::FSceneView(Options).State, Main->GetViewState());
		Options.State = Auxiliary->GetViewState();
		EXPECT_EQ(Durin::FSceneView(Options).State, Auxiliary->GetViewState());
		EXPECT_TRUE(Main->ConsumeHistoryReset());
		EXPECT_FALSE(Main->ConsumeHistoryReset());
		Main->RequestHistoryReset();
		EXPECT_TRUE(Main->ConsumeHistoryReset());
		EXPECT_TRUE(Auxiliary->ConsumeHistoryReset());
	}
	EXPECT_EQ(Renderer.ReleaseCount, 2u);
}

TEST_F(FRendererSceneContractTests, ViewStateReportsDiscontinuitiesAndPreservesCameraCutsAcrossAborts)
{
	auto Contexts = std::make_shared<
		std::vector<Durin::FSceneViewTemporalContext>>();
	Durin::EnqueueRenderCommand("ExerciseViewStateDiscontinuities",
		[Contexts](Durin::FRHICommandListImmediate&) {
			Durin::FSceneViewState State;
			Durin::FSceneView View;
			View.ViewRect.Width = 320;
			View.ViewRect.Height = 180;
			const Durin::FSceneViewTemporalMetadata Baseline =
				Durin::BuildSceneViewTemporalMetadata(
					View, nullptr, 320, 180
				);
			(void)State.GetVolumetricCloudHistory().Begin(Baseline, 1, false);
			State.GetVolumetricCloudHistory().Publish(nullptr, 0, 0);

			auto ObserveAbort = [&](Durin::FSceneViewTemporalMetadata Candidate,
									uint64 Serial) {
				Contexts->push_back(State.GetVolumetricCloudHistory().Begin(Candidate, Serial, false));
				State.GetVolumetricCloudHistory().Abort();
			};

			Durin::FSceneViewTemporalMetadata Candidate = Baseline;
			Candidate.Scene = reinterpret_cast<const Durin::FScene*>(1);
			ObserveAbort(Candidate, 2);
			Candidate = Baseline;
			Candidate.OutputWidth = 640;
			ObserveAbort(Candidate, 3);
			Candidate = Baseline;
			Candidate.ViewRect.X = 1;
			ObserveAbort(Candidate, 4);
			Candidate = Baseline;
			Candidate.ProjectionMatrix[0][0] += 1.0;
			ObserveAbort(Candidate, 5);
			State.Invalidate(
				Durin::ESceneViewDiscontinuity::ExplicitCameraCut
			);
			ObserveAbort(Baseline, 6);
			// Abort must not consume a hard invalidation.
			ObserveAbort(Baseline, 7);
			// Non-monotonic serial input is treated as an expired gap, never wrapped.
			ObserveAbort(Baseline, 0);
		}
	);
	Durin::FlushRenderingCommands();

	ASSERT_EQ(Contexts->size(), 7u);
	const std::array Causes{
		Durin::ESceneViewDiscontinuity::SceneChange,
		Durin::ESceneViewDiscontinuity::OutputExtentChange,
		Durin::ESceneViewDiscontinuity::ViewportRectChange,
		Durin::ESceneViewDiscontinuity::ProjectionChange,
		Durin::ESceneViewDiscontinuity::ExplicitCameraCut,
		Durin::ESceneViewDiscontinuity::ExplicitCameraCut,
		Durin::ESceneViewDiscontinuity::InactiveGapExpiry,
	};
	for (size_t Index = 0; Index < Causes.size(); ++Index)
	{
		EXPECT_TRUE(Durin::HasAnyViewDiscontinuity(
			(*Contexts)[Index].Discontinuities, Causes[Index]
		));
		EXPECT_FALSE((*Contexts)[Index].bHistoryValid);
	}
}

TEST_F(FRendererSceneContractTests, GPUVisibilityQueryRetainsCompletedCountsForMultipleObservers)
{
	using namespace Durin;
	const std::array Expected{FRHIDrawIndexedIndirectArguments{6, 0, 3, -2, 0},
		FRHIDrawIndexedIndirectArguments{6, 0, 3, -2, 64}};
	FGPUCullingVisibilityQuery Query(128, Expected);
	EXPECT_EQ(Query.GetState(), ERHIGPUReadbackState::Pending);
	EXPECT_FALSE(Query.GetCounts());
	auto Actual = Expected;
	Actual[1].InstanceCount = 64;
	const auto Bytes = std::as_bytes(std::span(Actual));
	Testing::PublishVisibilityReadback(Query, FByteBuffer(Bytes.begin(), Bytes.end()));
	for (int Observer = 0; Observer < 2; ++Observer)
	{
		const auto Counts = Query.GetCounts();
		ASSERT_TRUE(Counts);
		EXPECT_EQ(Query.GetState(), ERHIGPUReadbackState::Ready);
		EXPECT_EQ(Counts->Candidates, 128u);
		EXPECT_EQ(Counts->Visible, 64u);
		EXPECT_EQ(Counts->Culled, 64u);
	}
	FGPUCullingVisibilityQuery Zero(128, Expected);
	const auto ZeroBytes = std::as_bytes(std::span(Expected));
	Testing::PublishVisibilityReadback(Zero, FByteBuffer(ZeroBytes.begin(), ZeroBytes.end()));
	ASSERT_TRUE(Zero.GetCounts());
	EXPECT_EQ(Zero.GetCounts()->Visible, 0u);
	EXPECT_EQ(Zero.GetCounts()->Culled, 128u);
}

TEST_F(FRendererSceneContractTests, GPUVisibilityQueryRejectsMalformedCapacityAndIdentityWithoutPublishingCounts)
{
	using namespace Durin;
	const std::array Expected{FRHIDrawIndexedIndirectArguments{6, 0, 3, -2, 0}};
	for (int Fault = 0; Fault < 4; ++Fault)
	{
		SCOPED_TRACE(Fault);
		FGPUCullingVisibilityQuery Query(64, Expected);
		auto Actual = Expected;
		if (Fault == 0) Actual[0].InstanceCount = 65;
		if (Fault == 1) Actual[0].FirstIndex = 0;
		if (Fault == 2) Actual[0].FirstInstance = 1;
		const auto Bytes = std::as_bytes(std::span(Actual));
		FByteBuffer Payload(Bytes.begin(), Bytes.end());
		if (Fault == 3) Payload.pop_back();
		Testing::PublishVisibilityReadback(Query, std::move(Payload));
		EXPECT_FALSE(Query.GetCounts());
		EXPECT_EQ(Query.GetState(), ERHIGPUReadbackState::Failed);
	}
	FGPUCullingVisibilityQuery Canceled(64, Expected);
	Testing::PublishVisibilityReadback(Canceled, {}, true);
	EXPECT_EQ(Canceled.GetState(), ERHIGPUReadbackState::Canceled);
	EXPECT_FALSE(Canceled.GetCounts());
}

TEST_F(FRendererSceneContractTests, StaticMeshTelemetryFollowsRequestedOutputs)
{
	using namespace Durin;
	FSceneRenderPlan Prepared;
	FViewInfo RenderView;
	auto& Resolved = RenderView.Resolved.Scene;
	Resolved.Receiver.Observations.PreparedLocalPrimitives = 3;
	Resolved.Receiver.Observations.PreparedSplinePrimitives = 1;
	Resolved.Receiver.Observations.SelectedTriangles = 17;
	Resolved.Receiver.Observations.PreparedSplineTriangles = 5;
	Resolved.Receiver.Observations.NativeDrawSubmissions = 4;
	Resolved.Receiver.Observations.RejectedDraws = 2;

	for (const bool bStatistics : {false, true})
		for (const bool bDetailed : {false, true})
		{
			SCOPED_TRACE(::testing::Message() << "statistics=" << bStatistics << " detailed=" << bDetailed);
			FSceneRenderTelemetry Telemetry;
			FSceneViewStatistics Statistics;
			std::vector<FViewRenderTelemetry> Snapshots;
			GObservedViewTelemetrySnapshots = &Snapshots;
			SetViewRenderTelemetrySink(bDetailed ? ObserveViewTelemetrySnapshot : nullptr);
			Telemetry.Publish(Prepared, RenderView, {}, bStatistics ? &Statistics : nullptr);
			SetViewRenderTelemetrySink(nullptr);
			GObservedViewTelemetrySnapshots = nullptr;

			EXPECT_EQ(Telemetry.View.StaticMesh.NativeDrawSubmissions, bDetailed ? 4u : 0u);
			EXPECT_EQ(Telemetry.View.StaticMesh.StaticMeshRejectedDraws, bDetailed ? 2u : 0u);
			ASSERT_EQ(Snapshots.size(), bDetailed ? 1u : 0u);
			if (bDetailed)
			{
				Telemetry.View.StaticMesh.NativeDrawSubmissions = 0;
				EXPECT_EQ(Snapshots.front().StaticMesh.NativeDrawSubmissions, 4u);
			}
			if (bStatistics)
			{
				EXPECT_EQ(Statistics.StaticMesh.Primitives, 3u);
				EXPECT_EQ(Statistics.SplineMesh.Primitives, 1u);
				EXPECT_EQ(Statistics.StaticMesh.Triangles, 12u);
				EXPECT_EQ(Statistics.SplineMesh.Triangles, 5u);
				EXPECT_EQ(Statistics.Summary.Triangles, 17u);
				EXPECT_EQ(Statistics.StaticMesh.DrawCalls, 4u);
			}
		}
}

TEST_F(FRendererSceneContractTests, SceneRenderGraphInspectionPublishesOwningSnapshot)
{
	Durin::FRDGCapture Snapshot;
	{
		Durin::FRDGBuilder Builder;
		Builder.BeginCapture();
		Builder.Configure({.bEnablePassCulling = true});
		const auto Backing = MakeRefCount<Durin::FRHIBuffer>(Durin::FRHIBufferCreateDesc::Create(
			"Scene.Output", 4, 4, Durin::EBufferUsageFlags::ShaderResource));
		const auto Output = Builder.RegisterExternalBuffer(Backing, "Scene.Output",
			Durin::ERHIAccess::GraphicsShaderRead, Durin::ERHIAccess::GraphicsShaderRead);
		auto Parameters = Builder.AllocParameters<FInspectionOutputParameters>();
		Parameters->Output = {Output, 0, 4};
		const auto Final = Builder.AddPass("Scene.FinalOutput", Durin::ERDGPassType::Graphics, Parameters, Durin::RDGTest::Noop);
		Builder.MarkPassRoot(Final, "offscreen-output");
		Durin::FRHICommandListExecutor Executor;
		Builder.Execute(Executor.GetImmediateCommandList());

		Durin::PublishSceneRenderGraphDiagnostics(Builder, &Snapshot);
	}
	ASSERT_EQ(Snapshot.Passes.size(), 1u);
	EXPECT_EQ(Snapshot.Passes[0].Name, "Scene.FinalOutput");
	EXPECT_EQ(Snapshot.Passes[0].ParameterStructName, "FInspectionOutputParameters");
	ASSERT_EQ(Snapshot.Parameters.size(), 1u);
	EXPECT_EQ(Snapshot.Parameters[0].FieldPath, "FInspectionOutputParameters.Output");
	ASSERT_EQ(Snapshot.CullingDecisions.size(), 1u);
	EXPECT_EQ(Snapshot.CullingDecisions[0].Reason, "offscreen-output");
}

TEST_F(FRendererSceneContractTests, ViewSettingsDefaultToProductionVisibilityAndLOD)
{
	const Durin::FSceneViewSettings Settings;
	EXPECT_EQ(Settings.Mode.VisibilityMode, Durin::EViewVisibilityMode::Normal);
	EXPECT_EQ(Settings.Mode.LODMode, Durin::EViewLODMode::Automatic);
	EXPECT_EQ(Settings.DirectionalShadow.FilterQuality, Durin::EDirectionalShadowFilterQuality::Medium);
	EXPECT_EQ(Settings.DirectionalShadow.ContactRoutePreference, Durin::EContactShadowRoutePreference::Auto);
	EXPECT_TRUE(Settings.AmbientOcclusion.bEnabled);
	EXPECT_EQ(Settings.AmbientOcclusion.Quality, Durin::EGroundTruthAmbientOcclusionQuality::HalfResolution);
	EXPECT_EQ(Settings.VolumetricCloud.Quality, Durin::EVolumetricCloudQuality::High);
	EXPECT_EQ(Settings.VolumetricCloud.DebugMode, Durin::EVolumetricCloudDebugMode::Lit);
}

TEST_F(FRendererSceneContractTests, ViewRenderOptionsDefaultToSafeProductionScheduling)
{
	const Durin::FSceneViewRenderOptions Options;
	EXPECT_FALSE(Options.bEnableAsyncCompute);
}

static auto AddAlternatingLocalLights(Durin::FSortedLightSetSceneInfo& Lights, uint32 Count)
{
	using namespace Durin;
	std::vector<std::unique_ptr<FLightSceneInfo>> Owners;
	for (uint32 Id = 1; Id <= Count; ++Id)
	{
		std::shared_ptr<FLightSceneProxy> Proxy;
		if (Id % 2)
			Proxy = std::make_shared<FPointLightSceneProxy>(FLightComponentId(Id), FPointLightSceneData{.Intensity = static_cast<float>(Id)});
		else
			Proxy = std::make_shared<FSpotLightSceneProxy>(FLightComponentId(Id), FSpotLightSceneData{.Intensity = static_cast<float>(Id)});
		auto& Info = Owners.emplace_back(std::make_unique<FLightSceneInfo>(std::move(Proxy), Id));
		Lights.SortedLights.emplace_back(Info.get());
	}
	Lights.SortLights();
	return Owners;
}

TEST_F(FRendererSceneContractTests, ViewStatisticsPreserveStableMetricSemantics)
{
	Durin::FSceneRenderTelemetry SceneTelemetry;
	auto& Telemetry = SceneTelemetry.View;
	Durin::FSceneRenderPlan Prepared;
	Durin::FViewInfo RenderView;
	auto& Resolved = RenderView.Resolved.Scene;
	Telemetry.Visibility.SubmittedPrimitives = 13;
	Telemetry.Visibility.FrustumVisiblePrimitives = 11;
	Telemetry.Visibility.OcclusionCulledPrimitives = 3;
	Telemetry.Visibility.DrawRelevantPrimitives = 7;
	Telemetry.Visibility.VisiblePrimitives = 8;
	Resolved.Receiver.Observations.PreparedLocalPrimitives = 4;
	Resolved.Receiver.Observations.PreparedSplinePrimitives = 1;
	Resolved.Receiver.Observations.SelectedTriangles = 120;
	Resolved.Receiver.Observations.PreparedSplineTriangles = 20;
	Telemetry.DirectionalShadow.ShadowPreparedTriangles = 500;
	Telemetry.StaticMesh.StaticMeshSuccessfulDraws = 64;
	Resolved.Receiver.Observations.NativeDrawSubmissions = 2;
	Telemetry.GBuffer.GBufferStaticMeshSuccessfulDraws = 3;
	Telemetry.GBuffer.GBufferSplineMeshSuccessfulDraws = 1;
	Telemetry.DirectionalShadow.ShadowSuccessfulDraws = 192;
	Telemetry.DirectionalShadow.ShadowNativeDrawSubmissions = 3;
	Durin::FSortedLightSetSceneInfo Lights;
	const Durin::FLightSceneInfo Sun(std::make_shared<Durin::FDirectionalLightSceneProxy>(Durin::FLightComponentId(1), Durin::FDirectionalLightSceneData{}), 0);
	Lights.SortedLights.emplace_back(&Sun);
	const auto LocalOwners = AddAlternatingLocalLights(Lights, 6);
	RenderView.VisibleDirectionalLights.push_back(&Sun.GetDirectionalProxy());
	RenderView.VisibleLightInfos.resize(Lights.SortedLights.size(), {true});
	Telemetry.DirectionalShadow.ShadowValidReceiverViews = 1;
	Telemetry.DirectionalShadow.MainLightCascadeCount = 3;
	Telemetry.DirectionalShadow.TotalShadowProjections = 3;
	Telemetry.ContactShadow.ContactShadowDispatches = 1;
	Telemetry.VolumetricCloud.VolumetricCloudQuality = Durin::EVolumetricCloudQuality::Epic;
	Telemetry.VolumetricCloud.VolumetricCloudDebugMode = Durin::EVolumetricCloudDebugMode::Transmittance;
	Telemetry.VolumetricCloud.VolumetricCloudDispatches = 1;
	Telemetry.VolumetricCloud.VolumetricCloudCompositeDraws = 1;
	Telemetry.VolumetricCloud.VolumetricCloudShadowDraws = 1;
	Telemetry.VolumetricCloud.VolumetricCloudTargetWidth = 960;
	Telemetry.VolumetricCloud.VolumetricCloudTargetHeight = 540;
	Telemetry.VolumetricCloud.VolumetricCloudOutputWidth = 1920;
	Telemetry.VolumetricCloud.VolumetricCloudOutputHeight = 1080;
	Telemetry.VolumetricCloud.VolumetricCloudPrimarySamples = 1000;
	Telemetry.VolumetricCloud.VolumetricCloudLightSamples = 2000;
	Telemetry.VolumetricCloud.VolumetricCloudHistoryAccepted = 1;
	Telemetry.VolumetricCloud.VolumetricCloudTemporalDraws = 1;
	Telemetry.VolumetricCloud.VolumetricCloudRetainedBytes = 4096;
	Telemetry.VolumetricCloud.VolumetricCloudRouteReasons[static_cast<size_t>(Durin::FVolumetricCloudSpatialRenderer::ERouteReason::Compute)] = 1;

	Durin::FSceneViewStatistics Statistics;
	SceneTelemetry.Publish(Prepared, RenderView, Lights, &Statistics);
	EXPECT_EQ(Statistics.Visibility.SubmittedPrimitives, 13u);
	EXPECT_EQ(Statistics.Visibility.VisiblePrimitives, 8u);
	EXPECT_EQ(Statistics.Visibility, Telemetry.Visibility);
	EXPECT_EQ(Statistics.StaticMesh.Primitives, 4u);
	EXPECT_EQ(Statistics.SplineMesh.Primitives, 1u);
	EXPECT_EQ(Statistics.StaticMesh.Triangles, 100u);
	EXPECT_EQ(Statistics.SplineMesh.Triangles, 20u);
	EXPECT_EQ(Statistics.Summary.Triangles, 120u);
	EXPECT_EQ(Statistics.Shadow.Triangles, 500u);
	EXPECT_EQ(Statistics.StaticMesh.DrawCalls, 2u);
	EXPECT_EQ(Statistics.Shadow.DrawCalls, 3u);
	EXPECT_TRUE(Statistics.Shadow.bEnabled);
	EXPECT_EQ(Statistics.Shadow.MainLightCascades, 3u);
	EXPECT_EQ(Statistics.Shadow.Projections, 3u);
	EXPECT_EQ(Statistics.Shadow.ShadowedLights, 1u);
	EXPECT_TRUE(Statistics.Shadow.bContactEnabled);
	EXPECT_EQ(Statistics.Shadow.ContactRoute, Durin::EContactShadowExecutionRoute::Compute);
	EXPECT_EQ(Statistics.Lights.Directional, 1u);
	EXPECT_EQ(Statistics.Lights.Point, 3u);
	EXPECT_EQ(Statistics.Lights.Spot, 3u);
	EXPECT_EQ(Statistics.VolumetricCloud.Quality, Durin::EVolumetricCloudQuality::Epic);
	EXPECT_EQ(Statistics.VolumetricCloud.DebugMode, Durin::EVolumetricCloudDebugMode::Transmittance);
	EXPECT_EQ(Statistics.VolumetricCloud.Route, Durin::EVolumetricCloudExecutionRoute::Compute);
	EXPECT_EQ(Statistics.VolumetricCloud.Reason, Durin::EVolumetricCloudRouteReason::Compute);
	EXPECT_EQ(Statistics.VolumetricCloud.ShadowRoute, Durin::EVolumetricCloudExecutionRoute::Fragment);
	EXPECT_TRUE(Statistics.VolumetricCloud.bEnabled);
	EXPECT_EQ(Statistics.VolumetricCloud.TargetWidth, 960u);
	EXPECT_EQ(Statistics.VolumetricCloud.PrimarySamples, 1000u);
	EXPECT_EQ(Statistics.VolumetricCloud.RetainedBytes, 4096u);
	EXPECT_TRUE(Statistics.VolumetricCloud.bHistoryAvailable);
	EXPECT_TRUE(Statistics.VolumetricCloud.bHistoryAccepted);
	EXPECT_FALSE(Statistics.VolumetricCloud.bGPUTimingAvailable);

	Telemetry.ContactShadow.ContactShadowDispatches = 0;
	Telemetry.ContactShadow.ContactShadowDraws = 1;
	Durin::FSceneViewStatistics FragmentStatistics;
	SceneTelemetry.Publish(Prepared, RenderView, Lights, &FragmentStatistics);
	EXPECT_EQ(FragmentStatistics.Shadow.ContactRoute, Durin::EContactShadowExecutionRoute::Fragment);
}

TEST_F(FRendererSceneContractTests, SceneViewportStatisticsAreCoherentAndIsolated)
{
	const std::shared_ptr<Durin::FSceneViewport> Main =
		Durin::FSceneViewport::CreateOffscreen(nullptr);
	const std::shared_ptr<Durin::FSceneViewport> Auxiliary =
		Durin::FSceneViewport::CreateOffscreen(nullptr);

	EXPECT_FALSE(Main->ConsumePrimaryViewStatisticsRequest());
	Main->RequestRenderStatisticsSnapshot();
	Main->RequestRenderStatisticsSnapshot();
	EXPECT_FALSE(Auxiliary->ConsumePrimaryViewStatisticsRequest());
	EXPECT_FALSE(Main->ConsumeRenderGraphCaptureRequest());
	EXPECT_TRUE(Main->ConsumePrimaryViewStatisticsRequest());
	EXPECT_FALSE(Main->ConsumePrimaryViewStatisticsRequest());

	Durin::FSceneViewStatistics MainStatistics;
	MainStatistics.Visibility.VisiblePrimitives = 4;
	MainStatistics.Summary.Triangles = 120;
	MainStatistics.Summary.DrawCalls = 7;
	Durin::FSceneViewStatistics AuxiliaryStatistics;
	AuxiliaryStatistics.Visibility.VisiblePrimitives = 1;
	AuxiliaryStatistics.Summary.Triangles = 12;
	AuxiliaryStatistics.Summary.DrawCalls = 3;

	Durin::EnqueueRenderCommand("PublishViewportStatistics",
		[Main, Auxiliary, MainStatistics, AuxiliaryStatistics](
			Durin::FRHICommandListImmediate&
		) {
			Main->PublishRenderStatistics_RenderThread(MainStatistics, true);
			Auxiliary->PublishRenderStatistics_RenderThread(
				AuxiliaryStatistics, true
			);
		}
	);
	Durin::FlushRenderingCommands();

	Durin::FSceneViewportStatisticsSnapshot MainSnapshot =
		Main->GetRenderStatisticsSnapshot();
	const Durin::FSceneViewportStatisticsSnapshot AuxiliarySnapshot =
		Auxiliary->GetRenderStatisticsSnapshot();
	EXPECT_TRUE(MainSnapshot.bAvailable);
	EXPECT_EQ(MainSnapshot.Revision, 1u);
	EXPECT_EQ(MainSnapshot.Statistics, MainStatistics);
	EXPECT_TRUE(AuxiliarySnapshot.bAvailable);
	EXPECT_EQ(AuxiliarySnapshot.Revision, 1u);
	EXPECT_EQ(AuxiliarySnapshot.Statistics, AuxiliaryStatistics);

	Durin::EnqueueRenderCommand("PublishViewportStatistics",
		[Main](Durin::FRHICommandListImmediate&) {
			Main->PublishRenderStatistics_RenderThread({}, false);
		}
	);
	Durin::FlushRenderingCommands();
	MainSnapshot = Main->GetRenderStatisticsSnapshot();
	EXPECT_FALSE(MainSnapshot.bAvailable);
	EXPECT_EQ(MainSnapshot.Revision, 2u);
	EXPECT_EQ(MainSnapshot.Statistics, Durin::FSceneViewStatistics{});
	EXPECT_EQ(Auxiliary->GetRenderStatisticsSnapshot(), AuxiliarySnapshot);
}

TEST_F(FRendererSceneContractTests, SceneViewportStatisticsPublishDuringConcurrentReads)
{
	auto Viewport = Durin::FSceneViewport::CreateOffscreen(nullptr);
	std::atomic<bool> bReaderReady = false;
	std::atomic<bool> bStopReader = false;
	std::atomic<bool> bObservedMixedSnapshot = false;
	std::atomic<uint64> ReadCount = 0;
	std::jthread Reader([&] {
		bReaderReady.store(true, std::memory_order_release);
		while (!bStopReader.load(std::memory_order_acquire))
		{
			const auto Snapshot = Viewport->GetRenderStatisticsSnapshot();
			if (Snapshot.bAvailable
				&& Snapshot.Statistics.Summary.Triangles != Snapshot.Statistics.Summary.DrawCalls)
				bObservedMixedSnapshot.store(true, std::memory_order_relaxed);
			ReadCount.fetch_add(1, std::memory_order_relaxed);
		}
	});
	while (!bReaderReady.load(std::memory_order_acquire))
		std::this_thread::yield();

	Durin::EnqueueRenderCommand("PublishConcurrentViewportStatistics",
		[Viewport](Durin::FRHICommandListImmediate&) {
			for (uint64 Value = 1; Value <= 1000; ++Value)
			{
				Durin::FSceneViewStatistics Statistics;
				Statistics.Summary.Triangles = Value;
				Statistics.Summary.DrawCalls = Value;
				Viewport->PublishRenderStatistics_RenderThread(Statistics, true);
			}
		}
	);
	Durin::FlushRenderingCommands();
	bStopReader.store(true, std::memory_order_release);
	Reader.join();

	EXPECT_GT(ReadCount.load(std::memory_order_relaxed), 0u);
	EXPECT_FALSE(bObservedMixedSnapshot.load(std::memory_order_relaxed));
	const auto Snapshot = Viewport->GetRenderStatisticsSnapshot();
	EXPECT_EQ(Snapshot.Revision, 1000u);
	EXPECT_EQ(Snapshot.Statistics.Summary.Triangles, 1000u);
	EXPECT_EQ(Snapshot.Statistics.Summary.DrawCalls, 1000u);

	std::weak_ptr<Durin::FSceneViewport> WeakViewport = Viewport;
	Durin::EnqueueRenderCommand("PublishConcurrentViewportStatistics",
		[Viewport](Durin::FRHICommandListImmediate&) {
			Viewport->PublishRenderStatistics_RenderThread({}, false);
		}
	);
	Viewport.reset();
	Durin::FlushRenderingCommands();
	EXPECT_TRUE(WeakViewport.expired());
}

TEST_F(FRendererSceneContractTests, SceneViewportRenderGraphCaptureIsExplicitAndIsolated)
{
	const std::shared_ptr<Durin::FSceneViewport> Main =
		Durin::FSceneViewport::CreateOffscreen(nullptr);
	const std::shared_ptr<Durin::FSceneViewport> Auxiliary =
		Durin::FSceneViewport::CreateOffscreen(nullptr);

	EXPECT_FALSE(Main->ConsumeRenderGraphCaptureRequest());
	Main->RequestRenderGraphCapture();
	EXPECT_TRUE(Main->ConsumeRenderGraphCaptureRequest());
	EXPECT_FALSE(Main->ConsumeRenderGraphCaptureRequest());
	EXPECT_FALSE(Auxiliary->ConsumeRenderGraphCaptureRequest());

	auto Capture = std::make_shared<Durin::FRDGCapture>();
	Capture->Statistics.DeclaredPasses = 7;
	Durin::EnqueueRenderCommand("PublishViewportRenderGraph",
		[Main, Capture](Durin::FRHICommandListImmediate&) {
			Main->PublishRenderGraphCapture_RenderThread(Capture, true);
		}
	);
	Durin::FlushRenderingCommands();

	const Durin::FSceneViewportRenderGraphSnapshot MainSnapshot =
		Main->GetRenderGraphSnapshot();
	EXPECT_TRUE(MainSnapshot.bAvailable);
	ASSERT_NE(MainSnapshot.Capture, nullptr);
	EXPECT_EQ(MainSnapshot.Revision, 1u);
	EXPECT_EQ(MainSnapshot.Capture, Capture);
	EXPECT_EQ(MainSnapshot.Capture->Statistics.DeclaredPasses, 7u);
	EXPECT_FALSE(Auxiliary->GetRenderGraphSnapshot().bAvailable);

	Durin::EnqueueRenderCommand("PublishViewportRenderGraph",
		[Main](Durin::FRHICommandListImmediate&) {
			Main->PublishRenderGraphCapture_RenderThread(nullptr, false);
		}
	);
	Durin::FlushRenderingCommands();
	const Durin::FSceneViewportRenderGraphSnapshot Failed =
		Main->GetRenderGraphSnapshot();
	EXPECT_FALSE(Failed.bAvailable);
	EXPECT_EQ(Failed.Revision, 2u);
	EXPECT_EQ(Failed.Capture, nullptr);
	EXPECT_EQ(MainSnapshot.Capture, Capture);
}

TEST_F(FRendererSceneContractTests, ClusteredDeferredBoundaryFollowsVisibleRecords)
{
	using namespace Durin;
	FSortedLightSetSceneInfo Lights;
	const FLightSceneInfo Sun(std::make_shared<FDirectionalLightSceneProxy>(FLightComponentId(10), FDirectionalLightSceneData{}), 0);
	Lights.SortedLights.emplace_back(&Sun);
	const auto Owners = AddAlternatingLocalLights(Lights, 4);
	// Force a mixed capability set without restricting either supported light type.
	for (auto& Light : Lights.SortedLights)
		if (Light.LightSceneInfo->GetId().Value == 1) Light.bClusteredDeferredNotSupported = true;
	const FLightSceneInfo OtherChannel(std::make_shared<FPointLightSceneProxy>(
		FLightSceneProxyDesc{FLightComponentId(5), 2}, FPointLightSceneData{.Intensity = 5.0f}), 5);
	Lights.SortedLights.emplace_back(&OtherChannel);
	Lights.SortLights();
	EXPECT_EQ(Lights.ClusteredSupportedEnd, 4u);
	EXPECT_EQ(Lights.LocalLightsEnd, 5u);
	ASSERT_EQ(Lights.GetDirectionalLights().size(), 1u);
	EXPECT_EQ(Lights.GetDirectionalLights().front().LightSceneInfo, &Sun);

	const std::array<const FLightSceneInfo*, 6> SceneLights{
		&Sun, Owners[0].get(), Owners[1].get(), Owners[2].get(), Owners[3].get(), &OtherChannel};
	FViewInfo Mixed;
	Mixed.Settings.Mode.RenderMode = ERenderMode::Lit;
	Mixed.ViewLightingChannelMask = 1;
	Mixed.ComputeLightVisibility(SceneLights);
	Mixed.UpdateLocalLightCounts(Lights);
	// Pass setup must read the supplied set even if its storage moved after counting.
	Lights.SortedLights.reserve(Lights.SortedLights.capacity() + 1);
	ASSERT_EQ(Mixed.NumVisibleLocalLights, 4u);
	EXPECT_EQ(Mixed.StandardDeferredStart, 3u);
	ASSERT_EQ(Mixed.NumStandardDeferredLights(), 1u);
	EXPECT_EQ(Mixed.GetStandardDeferredLights(Lights).front().LightSceneInfo, Owners.front().get());
	const std::array ExpectedIds{3u, 2u, 4u, 1u};
	EXPECT_TRUE(std::ranges::equal(Mixed.GetVisibleLocalLights(Lights), ExpectedIds, {},
		[](const FSortedLightSceneInfo& Entry) { return Entry.LightSceneInfo->GetId().Value; }));

	FViewInfo Clustered;
	Clustered.Settings.Mode.RenderMode = ERenderMode::Lit;
	Clustered.ViewLightingChannelMask = 2;
	Clustered.ComputeLightVisibility(SceneLights);
	Clustered.UpdateLocalLightCounts(Lights);
	EXPECT_EQ(Clustered.NumVisibleLocalLights, 1u);
	EXPECT_EQ(Clustered.StandardDeferredStart, 1u);
	EXPECT_TRUE(Clustered.GetStandardDeferredLights(Lights).empty());
	EXPECT_EQ(Clustered.GetVisibleLocalLights(Lights).front().LightSceneInfo, &OtherChannel);
	FSceneRenderTelemetry Telemetry;
	FSceneRenderPlan Prepared;
	FSceneViewStatistics Statistics;
	Telemetry.Publish(Prepared, Mixed, Lights, &Statistics);
	EXPECT_EQ(Statistics.Lights.Point, 2u);
	EXPECT_EQ(Statistics.Lights.Spot, 2u);
	Telemetry.Publish(Prepared, Clustered, Lights, &Statistics);
	EXPECT_EQ(Statistics.Lights.Point, 1u);
	EXPECT_EQ(Statistics.Lights.Spot, 0u);

	// A sibling view must not change the first view's compact grid order.
	const auto Grid = BuildLocalLightGrid(Mixed, Lights, UINT32_MAX);
	ASSERT_GE(Grid.Upload.size(), 80 + Mixed.NumVisibleLocalLights * sizeof(FForwardLocalLightUniform));
	for (size_t Index = 0; Index < ExpectedIds.size(); ++Index)
	{
		FForwardLocalLightUniform Record;
		std::memcpy(&Record, Grid.Upload.data() + 80 + Index * sizeof(Record), sizeof(Record));
		EXPECT_EQ(Record.ColorIntensity.w, float(ExpectedIds[Index]));
	}
}

TEST_F(FRendererSceneContractTests, ForwardDirectionalSelectionPrefersPriorityThenBrightnessAndFiltersHiddenLights)
{
	using namespace Durin;
	FViewInfo View;
	View.VisibleLightInfos.resize(3, {true});
	FSortedLightSetSceneInfo Lights;
	std::vector<std::unique_ptr<FLightSceneInfo>> Owners;
	for (uint32 Index = 0; Index < 3; ++Index)
	{
		FDirectionalLightSceneData Data;
		Data.ForwardShadingPriority = Index == 0 ? 0 : 1;
		Data.Intensity = Index == 0 ? 10.0f : float(Index);
		Data.AtmosphereSunLightIndex = Index == 1 ? 1 : 0;
		Data.bCastCloudShadows = Index != 0;
		auto& Owner = Owners.emplace_back(std::make_unique<FLightSceneInfo>(
			std::make_shared<FDirectionalLightSceneProxy>(FLightComponentId(Index + 1), Data), Index));
		Lights.SortedLights.emplace_back(Owner.get());
	}
	Lights.SortLights();
	for (uint32 Remaining = 3; Remaining > 0; --Remaining)
	{
		View.SelectDirectionalLights(Lights);
		ASSERT_EQ(View.VisibleDirectionalLights.size(), Remaining);
		EXPECT_EQ(View.GetMainDirectionalLight(), View.VisibleDirectionalLights.back());
		EXPECT_EQ(View.AtmosphereLights[0], View.VisibleDirectionalLights.front());
		EXPECT_FALSE(FViewInfo::CastsCloudShadow(View.AtmosphereLights[0]));
		EXPECT_EQ(FViewInfo::CastsCloudShadow(View.AtmosphereLights[1]), Remaining >= 2);
		const auto* Main = View.GetMainDirectionalLight();
		ASSERT_NE(Main, nullptr);
		EXPECT_EQ(Main->GetDesc().Id.Value, Remaining);
		EXPECT_EQ(BuildViewLightingUniform(Main, View).HasDirectionalLight, 1u);
		View.VisibleLightInfos[Remaining - 1].bVisible = false;
	}
	View.SelectDirectionalLights(Lights);
	EXPECT_TRUE(View.VisibleDirectionalLights.empty());
	EXPECT_EQ(View.AtmosphereLights[0], nullptr);
	EXPECT_EQ(View.AtmosphereLights[1], nullptr);
	EXPECT_EQ(View.GetMainDirectionalLight(), nullptr);
	EXPECT_EQ(BuildViewLightingUniform(View.GetMainDirectionalLight(), View).HasDirectionalLight, 0u);
}

TEST_F(FRendererSceneContractTests, LocalLightGridSeparatesScreenAndDepthAndHonorsDeviceCapacity)
{
	using namespace Durin;
	FViewInfo View;
	View.ViewRect = {16, 8, 128, 64};
	View.Settings.Mode.RenderMode = ERenderMode::Lit;
	FSortedLightSetSceneInfo Family;
	std::vector<std::unique_ptr<FLightSceneInfo>> Points;
	std::vector<const FLightSceneInfo*> SceneLights;
	for (uint32 Index = 0; Index < 32; ++Index)
	{
		const auto Position = FVector3(Index == 31 ? 100.0 : -0.5, 0, 0.5);
		auto& Point = Points.emplace_back(std::make_unique<FLightSceneInfo>(std::make_shared<FPointLightSceneProxy>(
			FLightComponentId(Index + 1), FPointLightSceneData{.Position = Position, .Range = 0.01f}), Index));
		SceneLights.push_back(Point.get());
		Family.SortedLights.emplace_back(Point.get());
	}
	// This spot points away from the tile boundary. Only its attenuation sphere overlaps the left tile.
	FSpotLightSceneData Spot{.Position = {0.3, 0, 0.5}, .Direction = {1, 0, 0}, .Range = 0.8f,
		.InnerConeAngle = 10, .OuterConeAngle = 20};
	FLightSceneInfo SpotInfo(std::make_shared<FSpotLightSceneProxy>(FLightComponentId(99), Spot), 32);
	SceneLights.push_back(&SpotInfo);
	Family.SortedLights.emplace_back(&SpotInfo);
	Family.SortLights();
	View.ComputeLightVisibility(SceneLights);
	View.UpdateLocalLightCounts(Family);
	auto Grid = BuildLocalLightGrid(View, Family, UINT32_MAX);
	ASSERT_GE(Grid.Upload.size(), 80u + View.NumVisibleLocalLights * 88u);
	const auto Word = [&](size_t Offset) {
		uint32 Value;
		std::memcpy(&Value, Grid.Upload.data() + Offset, sizeof(Value));
		return Value;
	};
	EXPECT_EQ(Word(0), 16u);
	EXPECT_EQ(Word(4), 8u);
	EXPECT_EQ(Word(8), 2u);
	EXPECT_EQ(Word(16), 6u);
	EXPECT_EQ(Word(20), 32u);
	const size_t Bounds = Word(72);
	ASSERT_LE(Bounds + 33 * 24, Grid.Upload.size());
	EXPECT_EQ(Word(Bounds), 0u);
	EXPECT_EQ(Word(Bounds + 32 * 24), 1u); // First X tile of the spot.
	EXPECT_EQ(Word(Bounds + 31 * 24), 1u);
	EXPECT_LT(Word(Bounds + 20), Word(Bounds + 31 * 24 + 8));

	const uint32 Minimum = uint32(Grid.Upload.size()) + 8 + uint32(View.NumVisibleLocalLights) * 4;
	EXPECT_EQ(BuildLocalLightGrid(View, Family, Minimum).BufferBytes, Minimum);
	EXPECT_EQ(BuildLocalLightGrid(View, Family, Minimum - 1).BufferBytes, 0u);

	// Visible directionals do not consume local grid capacity or change cell offsets.
	FDirectionalLightSceneProxy Sun(FLightComponentId(100), FDirectionalLightSceneData{.Intensity = 1});
	View.VisibleDirectionalLights.push_back(&Sun);
	EXPECT_EQ(BuildLocalLightGrid(View, Family, Minimum).BufferBytes, Minimum);
	EXPECT_EQ(BuildLocalLightGrid(View, Family, UINT32_MAX).Upload, Grid.Upload);

	auto& Frustum = View.Logical.MainViewCulling.Frustum.emplace();
	Frustum.Planes.fill(FVector4(0, 0, 0, 1));
	Frustum.Planes[0] = FVector4(-1, 0, 0, 10);
	View.ComputeLightVisibility(SceneLights);
	View.UpdateLocalLightCounts(Family);
	EXPECT_EQ(View.NumVisibleLocalLights, 32u);
	EXPECT_EQ(View.StandardDeferredStart, 32u);
	EXPECT_FALSE(Points.back()->ShouldRenderLight(View));
	EXPECT_TRUE(SpotInfo.ShouldRenderLight(View));
}

namespace
{
	class FPublicationTestDeclaration final : public Durin::FRHIVertexDeclaration
	{
	public:
		Durin::FVertexDeclarationElementList Elements{};
		auto GetElements() const -> const Durin::FVertexDeclarationElementList& override { return Elements; }
	};
}

TEST_F(FRendererSceneContractTests, CollectsIndependentGeometrySnapshotsTransactionally)
{
	using namespace Durin;
	class alignas(64) FTestBinding final : public FVertexFactoryInputBinding
	{
	public:
		FTestBinding(int& InDestructions, FVertexDeclarationRHIRef Declaration)
			: FVertexFactoryInputBinding(Declaration, {{0, new FRHIBuffer(
				FRHIBufferCreateDesc::CreateVertex("CollectionContract", 36)), 0, 12}}), Destructions(InDestructions) {}
		~FTestBinding() override { ++Destructions; }
		auto GetType() const -> const FVertexFactoryType& override { return *FStaticMeshBatchBinding::StaticType(); }
	private:
		int& Destructions;
	};
	int Destructions = 0;
	{
		auto* Declaration = new FPublicationTestDeclaration;
		Declaration->Elements[0] = FVertexElement(0, 0, EVertexElementType::Float3, 0, 12);
		auto Binding = std::make_shared<const FTestBinding>(Destructions, Declaration);
		FDynamicMeshBatch Batch{{
			.PrimitiveId = FPrimitiveComponentId(77),
			.BatchId = 5,
			.WorldBounds = FBox({-1.0, -1.0, -1.0}, {1.0, 1.0, 1.0}),
			.Binding = Binding}};
		FMeshBatchCollector Collector(EMeshCollectionPurpose::Receiver);
		Collector.Add(Batch);
		FMeshBatchElement Element{
			.ElementId = 8,
			.Draw = {.bIndexed = false, .ElementCount = 3}};
		Batch.Elements.push_back(Element);
		Batch.Elements.push_back(Element);
		Batch.Elements.back().ElementId = 9;
		Batch.WorldBounds.Min.x = 2.0;
		Collector.Add(Batch);
		Batch.WorldBounds.Min.x = -1.0;
		for (auto* Data : {&Batch.CustomPrimitiveData, &Batch.CustomInstanceData})
		{
			Data->Values.back() = std::numeric_limits<float>::quiet_NaN();
			Collector.Add(Batch);
			Data->Values.back() = 0.f;
		}
		EXPECT_TRUE(Collector.GetBatches().empty());
		Batch.Elements.insert(Batch.Elements.begin() + 1, FMeshBatchElement{.ElementId = 10});
		Collector.Add(Batch);
		ASSERT_EQ(Collector.GetBatches().size(), 1u);
		const auto& Accepted = Collector.GetBatches().front().Elements;
		ASSERT_EQ(Accepted.size(), 2u);
		EXPECT_EQ(Accepted[0].ElementId, 8u);
		EXPECT_EQ(Accepted[1].ElementId, 9u);
		Collector.Add(Batch);
		Batch.BatchId = 6;
		Batch.Elements.back().Draw.ElementCount = 6;
		Collector.Add(Batch);
		EXPECT_EQ(Collector.GetBatches().size(), 1u);
		EXPECT_EQ(Collector.GetNumDynamicPrimitives(), 1u);
		Batch.Elements.back().Draw.ElementCount = 3;
		Batch.bUseForMaterial = false;
		Collector.Add(Batch);
		Batch.bUseForMaterial = true;
		Batch.LocalToWorld = FMatrix(0.0);
		Collector.Add(Batch);
		Batch.LocalToWorld = FMatrix(1.0);
		ASSERT_EQ(Collector.GetBatches().size(), 1u);
		Collector.Add(Batch);
		Batch.WorldBounds = {};
		Batch.BatchId = 7;
		Collector.Add(Batch);
		Batch = {};
		Binding.reset();
		EXPECT_EQ(Destructions, 0);
		ASSERT_EQ(Collector.GetBatches().size(), 2u);
		EXPECT_EQ(Collector.GetBatches()[0].Elements.size(), 2u);
		EXPECT_EQ(Collector.GetBatches()[0].WorldBounds.Min, FVector3(-1.0));
	}
	EXPECT_EQ(Destructions, 1);
	std::vector<FRHIResource*> Resources;
	FRHIResource::GatherResourcesToDelete(Resources);
	FRHIResource::DeleteResources(Resources);
}

namespace
{
	struct FGeometryPublicationFixture
	{
		Durin::FMeshBatchElement Element;
		FGeometryPublicationFixture()
		{
			using namespace Durin;
			Element.ElementId = 13;
			Element.Draw = {.bIndexed = false, .ElementCount = 3};
		}
		auto MakeBinding(bool bInstanced = false, uint16 Stride = 12, int32 PrimitiveId = -1) const -> std::unique_ptr<Durin::FStaticMeshBatchBinding>
		{
			using namespace Durin;
			auto* Declaration = new FPublicationTestDeclaration;
			Declaration->Elements[0] = FVertexElement(0, 0, EVertexElementType::Float3, 0, 12);
			std::vector<FVertexInputStream> Streams{{0, new FRHIBuffer(
				FRHIBufferCreateDesc::CreateVertex("PublishedGeometry", 36)), 0, Stride}};
			if (bInstanced)
			{
				constexpr auto Rate = FRHIVertexElementIdentity::EInputRate::Instance;
				Declaration->Elements[1] = FVertexElement(1, 0, EVertexElementType::Float3, 1, 12, Rate);
				Streams.push_back({1, Streams.front().VertexBuffer, 0, 12, Rate});
			}
			return std::make_unique<FStaticMeshBatchBinding>(Declaration, std::move(Streams), PrimitiveId);
		}
		~FGeometryPublicationFixture()
		{
			Element = {};
			std::vector<Durin::FRHIResource*> Resources;
			Durin::FRHIResource::GatherResourcesToDelete(Resources);
			Durin::FRHIResource::DeleteResources(Resources);
		}
	};
}

TEST_F(FRendererSceneContractTests, GeometryPublicationRejectsInvalidRangesInputsAndDuplicateIds)
{
	using namespace Durin;
	FGeometryPublicationFixture Fixture;
	EXPECT_FALSE(FMeshGeometryRecord::Publish({}, {Fixture.Element}));
	EXPECT_FALSE(FMeshGeometryRecord::Publish(Fixture.MakeBinding(), {}));
	EXPECT_FALSE(FMeshGeometryRecord::Publish(Fixture.MakeBinding(), {Fixture.Element, Fixture.Element}));
	auto Invalid = Fixture.Element;
	Invalid.Draw.ElementCount = 6;
	EXPECT_FALSE(FMeshGeometryRecord::Publish(Fixture.MakeBinding(), {Invalid}));
	EXPECT_FALSE(FMeshGeometryRecord::Publish(Fixture.MakeBinding(false, 16), {Fixture.Element}));
	EXPECT_FALSE(FMeshGeometryRecord::Publish(Fixture.MakeBinding(false, 12, 0), {Fixture.Element}));
	auto* Declaration = new FPublicationTestDeclaration;
	Declaration->Elements[0] = FVertexElement(0, 0, EVertexElementType::Float3, 0, 12);
	Declaration->Elements[1] = FVertexElement(1, 0, EVertexElementType::Float3, 1, 12);
	FBufferRHIRef Buffer = new FRHIBuffer(FRHIBufferCreateDesc::CreateVertex("AuxiliaryInput", 72));
	std::vector<FVertexInputStream> Streams{{0, Buffer, 0, 12}, {1, Buffer, 36, 12}};
	// Only two complete vertices fit within the auxiliary stream's logical end.
	Streams.back().BufferBytes = 71;
	EXPECT_FALSE(FMeshGeometryRecord::Publish(std::make_unique<FStaticMeshBatchBinding>(Declaration,
		std::move(Streams)), {Fixture.Element}));
	auto Instanced = Fixture.Element;
	Instanced.Draw.FirstInstance = 2;
	auto Record = FMeshGeometryRecord::Publish(Fixture.MakeBinding(true), {Instanced});
	ASSERT_TRUE(Record);
	EXPECT_TRUE(Record->GetBinding()->GetInput().HasInstanceData());
	++Instanced.Draw.FirstInstance;
	EXPECT_FALSE(FMeshGeometryRecord::Publish(Fixture.MakeBinding(true), {Instanced}));
	Invalid = Fixture.Element;
	Invalid.ElementId = 99;
	Invalid.Draw.ElementCount = 0;
	auto Published = FMeshGeometryRecord::Publish(Fixture.MakeBinding(), {Invalid, Fixture.Element});
	ASSERT_TRUE(Published);
	ASSERT_EQ(Published->GetElements().size(), 1u);
	EXPECT_EQ(Published->GetElements()[0].ElementId, Fixture.Element.ElementId);
}

TEST_F(FRendererSceneContractTests, DynamicAndPublishedGeometryUseTheSameBatchTopology)
{
	using namespace Durin;
	FGeometryPublicationFixture Fixture;
	FDynamicMeshBatch Batch;
	Batch.PrimitiveId = FPrimitiveComponentId(82);
	Batch.WorldBounds = FBox(FVector3(-1.0), FVector3(1.0));
	Batch.Binding = Fixture.MakeBinding();
	Batch.Elements = {Fixture.Element};
	FMeshBatchCollector Collector(EMeshCollectionPurpose::Receiver);
	Batch.Elements.front().Draw.InstanceCount = 0;
	Collector.Add(Batch);
	Batch.Elements.front().Draw.InstanceCount = 1;
	Batch.Elements.front().Draw.ElementCount = 2;
	Collector.Add(Batch);
	EXPECT_TRUE(Collector.GetBatches().empty());
	Batch.TransientTopology = EGeometryTopology::LineList;
	Collector.Add(Batch);
	auto Record = FMeshGeometryRecord::Publish(Fixture.MakeBinding(), Batch.Elements, Batch.GetTopology());
	ASSERT_TRUE(Record);
	FDynamicMeshBatch Published;
	Published.PrimitiveId = Batch.PrimitiveId;
	Published.BatchId = 1;
	Published.WorldBounds = Batch.WorldBounds;
	Published.GeometryRecord = Record;
	Published.Binding = Record->GetBinding();
	Collector.Add(Published);
	ASSERT_EQ(Collector.GetBatches().size(), 2u);
	for (const auto& Mesh : Collector.GetBatches())
		EXPECT_EQ(Mesh.GetTopology(), EGeometryTopology::LineList);
}

TEST_F(FRendererSceneContractTests, MeshBatchMaskLimitsDrawsAndCountsOnlyAdmittedDynamicPrimitives)
{
	using namespace Durin;
	FGeometryPublicationFixture Fixture;
	FDynamicMeshBatch Batch;
	Batch.PrimitiveId = FPrimitiveComponentId(83);
	Batch.WorldBounds = FBox(FVector3(-1.0), FVector3(1.0));
	Batch.Binding = Fixture.MakeBinding();
	Batch.Elements.assign(65, Fixture.Element);
	for (size_t Index = 0; Index < Batch.Elements.size(); ++Index) Batch.Elements[Index].ElementId = Index;
	auto Record = FMeshGeometryRecord::Publish(Fixture.MakeBinding(), Batch.Elements);
	ASSERT_TRUE(Record);

	FMeshBatchCollector Collector(EMeshCollectionPurpose::Receiver);
	Collector.Add(Batch);
	FDynamicMeshBatch Published;
	Published.PrimitiveId = Batch.PrimitiveId;
	Published.WorldBounds = Batch.WorldBounds;
	Published.GeometryRecord = Record;
	Published.Binding = Record->GetBinding();
	Collector.Add(Published);
	EXPECT_TRUE(Collector.GetBatches().empty());
	EXPECT_EQ(Collector.GetNumDynamicPrimitives(), 0u);

	// Empty elements consume no mask bits. A record can still hold more than one mask.
	Batch.Elements.back().Draw.ElementCount = 0;
	Collector.Add(std::move(Batch));
	Published.BatchId = 1;
	Published.SegmentIndex = 64;
	Collector.Add(std::move(Published));
	ASSERT_EQ(Collector.GetBatches().size(), 2u);
	EXPECT_EQ(Collector.GetNumDynamicPrimitives(), 2u);
	EXPECT_EQ(Collector.GetBatches()[0].GetNumElements(), 64u);
	EXPECT_EQ(Collector.GetBatches()[1].GetNumElements(), 1u);
	EXPECT_EQ(Collector.GetBatches()[1].GetElement(0).ElementId, 64u);
}

TEST_F(FRendererSceneContractTests, PublishedGeometryAdmissionRejectsMixedOrMismatchedSnapshots)
{
	using namespace Durin;
	FGeometryPublicationFixture Fixture;
	auto Published = FMeshGeometryRecord::Publish(Fixture.MakeBinding(), {Fixture.Element});
	ASSERT_TRUE(Published);
	FDynamicMeshBatch Batch;
	Batch.PrimitiveId = FPrimitiveComponentId(81);
	Batch.WorldBounds = FBox(FVector3(-1.0), FVector3(1.0));
	Batch.GeometryRecord = Published;
	Batch.Binding = Published->GetBinding();
	FMeshBatchCollector Collector(EMeshCollectionPurpose::Receiver);
	Batch.SegmentIndex = 1;
	Collector.Add(Batch);
	Batch.SegmentIndex = 0;
	Batch.Elements.emplace_back();
	Collector.Add(Batch);
	Batch.Elements.clear();
	Batch.Binding = Fixture.MakeBinding();
	Collector.Add(Batch);
	Batch.Binding = Published->GetBinding();
	Batch.LocalToWorld = FMatrix(0.0);
	Collector.Add(Batch);
	Batch.LocalToWorld = FMatrix(1.0);
	EXPECT_TRUE(Collector.GetBatches().empty());
	Collector.Add(Batch);
	ASSERT_EQ(Collector.GetBatches().size(), 1u);
	EXPECT_TRUE(Collector.GetBatches()[0].Elements.empty());
	const auto& View = Collector.GetBatches()[0].GetElement(0);
	EXPECT_EQ(&View.Draw, &Published->GetElements()[0].Draw);
	Fixture.Element.Draw.ElementCount = 300;
	EXPECT_EQ(View.Draw.ElementCount, 3u);
	Collector.Add(Batch);
	EXPECT_EQ(Collector.GetBatches().size(), 1u);
}

TEST_F(FRendererSceneContractTests, PrimitiveCollectionHasAnEmptyDefault)
{
	using namespace Durin;
	class FEmptyProxy final : public FPrimitiveSceneProxy
	{
	public:
		auto GetKind() const -> EPrimitiveSceneProxyKind override
		{
			return EPrimitiveSceneProxyKind::StaticMesh;
		}
		auto GetLocalBounds() const -> FBox override { return {}; }
	};
	FEmptyProxy Proxy;
	FMeshBatchCollector Collector(EMeshCollectionPurpose::Receiver);
	Proxy.CollectMeshBatches(FMeshCollectionContext{}, Collector);
	EXPECT_TRUE(Collector.GetBatches().empty());
}

TEST_F(FRendererSceneContractTests, CompiledSurfaceLayoutsRejectUnsupportedContracts)
{
	using namespace Durin;
	using namespace Durin::RendererPrivate;
	FShaderReflectionData Reflection;
	Reflection.ResourceBindings = {
		{.Name = "MaterialView", .SetIndex = 3, .BindingIndex = 9, .Type = ERHIBindingType::UniformBuffer},
		{.Name = "Material", .SetIndex = 2, .BindingIndex = 11, .Type = ERHIBindingType::UniformBuffer},
	};
	auto Schema = BuildShaderParameterSchema(*FSurfaceFragmentShader::GetParametersMetadata());
    ASSERT_TRUE(Schema);
    std::erase_if(Schema->Fields, [](const auto& F) { return F.ShaderName != "MaterialView" && F.ShaderName != "Material"; });
    Schema = CanonicalizeShaderParameterSchema(std::move(*Schema));
    ASSERT_TRUE(Schema);
    const auto Accepted = DescribeMaterialShaderBindings(Reflection, *Schema);
    ASSERT_TRUE(Accepted);
	for (uint32 Mutation = 0; Mutation < 5; ++Mutation)
	{
		auto Invalid = Reflection;
		switch (Mutation)
		{
		case 0: Invalid.ResourceBindings[0].Name = "Undeclared"; break;
		case 1: Invalid.ResourceBindings[0].Type = ERHIBindingType::Texture; break;
		case 2: Invalid.ResourceBindings[0].ArraySize = 2; break;
		case 3: Invalid.ResourceBindings.push_back(Invalid.ResourceBindings[0]); break;
		case 4: Invalid.ResourceBindings[0].SetIndex = 2; Invalid.ResourceBindings[0].BindingIndex = 11; break;
		}
		EXPECT_FALSE(DescribeMaterialShaderBindings(Invalid, *Schema)) << Mutation;
	}
}




TEST_F(FRendererSceneContractTests, UsesDistinctLocalAndSplineVertexShaders)
{
	using namespace Durin;
	using namespace Durin::RendererPrivate;
	const auto* Local = FStaticMeshBatchBinding::StaticType();
	const auto* Spline = FSplineMeshBatchBinding::StaticType();
	EXPECT_NE(Local, Spline);
	const auto* LocalShader = Local->GetVertexShader();
	const auto* SplineShader = Spline->GetVertexShader();
	ASSERT_TRUE(LocalShader && SplineShader);
	EXPECT_NE(LocalShader, SplineShader);
	FShaderCompileOptions Options(VulkanShaderTarget);
	SplineShader->ModifyCompilationEnvironment({SplineShader, SplineShader->GetVirtualShaderPath(), SplineShader->GetEntryPoint(), SplineShader->GetFrequency()}, Options);
	EXPECT_TRUE(std::ranges::any_of(Options.Macros, [](const auto& Macro) {
		return Macro.Name == "DURIN_SPLINE_MESH" && Macro.Value == "1";
	}));
}

namespace Durin
{

	TEST_F(FRendererSceneContractTests, FamilyPipelineStateCapturesOutputLayoutAndGraphPolicy)
	{
		EnqueueRenderCommand("FamilyPipelineStateTest", [](FRHICommandListImmediate&) {
			ASSERT_EQ(GDynamicRHI, nullptr);
			FRendererResources SharedResources;
			auto Output = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2D(
				"FamilyOutput", 32, 32, EPixelFormat::RGBA16_FLOAT));
			const auto CheckFamily = [&](std::initializer_list<FSceneViewRect> Rects, bool bFamilyOutput, bool bPresent,
				ERenderMode FirstMode, ERenderMode OtherMode, std::optional<ESceneColorRoute> ExpectedRoute) {
				FSceneViewFamily Family;
				Family.bPresentOutput = bPresent;
				Family.Options.bEnableAsyncCompute = bPresent;
				Family.Options.bEnableTransientAliasing = !bPresent;
				for (const auto& Rect : Rects)
				{
					FSceneViewInitOptions Options(Family);
					Options.UnconstrainedViewRect = Rect;
					Options.Settings.Mode.RenderMode = Family.GetViews().empty() ? FirstMode : OtherMode;
					AddSceneView(std::move(Options));
				}
				FSceneRenderer Renderer(SharedResources, Family, *Output);
				const auto& State = FSceneRendererTestAccess::GetFamilyPipelineState(Renderer);
				EXPECT_EQ(State.bFamilyOutput, bFamilyOutput);
				EXPECT_EQ(State.bPresentOutput, bPresent);
				EXPECT_EQ(State.bEnableAsyncCompute, bPresent);
				EXPECT_EQ(State.bEnableTransientAliasing, !bPresent);
				EXPECT_EQ(State.SceneColorRoute, ExpectedRoute);
			};
			constexpr auto Lit = ERenderMode::Lit;
			constexpr auto Unlit = ERenderMode::Unlit;
			CheckFamily({{}}, false, false, Unlit, Unlit, ESceneColorRoute::Forward);
			CheckFamily({{0, 0, 32, 32}}, false, true, Lit, Lit, ESceneColorRoute::Deferred);
			CheckFamily({{4, 0, 28, 32}}, true, false, Lit, Lit, ESceneColorRoute::Deferred);
			CheckFamily({{0, 0, 16, 32}, {16, 0, 16, 32}}, true, true, Lit, Lit, ESceneColorRoute::Deferred);
			CheckFamily({{0, 0, 16, 32}, {16, 0, 16, 32}}, true, true, Unlit, Lit, std::nullopt);
		});
		FlushRenderingCommands();
	}

	TEST_F(FRendererSceneContractTests, ViewSubmissionGuardsOcclusionBeforeAndAfterCloudPublication)
	{
		EnqueueRenderCommand("ViewSubmissionGuard", [](FRHICommandListImmediate&) {
			FSceneViewState State;
			auto& Cloud = State.GetVolumetricCloudHistory();
			ASSERT_TRUE(State.TryBeginSubmission());
			EXPECT_FALSE(Cloud.IsSubmissionActive());
			EXPECT_FALSE(State.TryBeginSubmission());
			State.EndSubmission();

			ASSERT_TRUE(State.TryBeginSubmission());
			(void)Cloud.Begin({}, 1, false);
			Cloud.Publish(nullptr, 1, 1);
			EXPECT_FALSE(State.TryBeginSubmission());
			State.EndSubmission();

			ASSERT_TRUE(State.TryBeginSubmission());
			(void)Cloud.Begin({}, 2, false);
			State.EndSubmission();
			EXPECT_FALSE(Cloud.IsSubmissionActive());
			EXPECT_EQ(Cloud.GetSuccessfulSequence(), 1u);
			ASSERT_TRUE(State.TryBeginSubmission());
			State.EndSubmission();
		});
		FlushRenderingCommands();
	}

	TEST_F(FRendererSceneContractTests, CloudSamplingSequenceAdvancesOnlyOnPublication)
	{
		EnqueueRenderCommand("RDGAllocatorTest", [](FRHICommandListImmediate&) {
			FSceneViewState State;
			EXPECT_EQ(State.GetVolumetricCloudHistory().GetSuccessfulSequence(), 0u);
			EXPECT_FALSE(State.GetVolumetricCloudHistory().IsSubmissionActive());
			FSceneViewTemporalMetadata Metadata;
			auto First = State.GetVolumetricCloudHistory().Begin(Metadata, 1, false);
			EXPECT_EQ(First.SuccessfulSequence, State.GetVolumetricCloudHistory().GetSuccessfulSequence());
			State.GetVolumetricCloudHistory().Publish(nullptr, 0, 0);
			const auto PreparedSequence = State.GetVolumetricCloudHistory().GetSuccessfulSequence();
			EXPECT_EQ(PreparedSequence, 1u);
			EXPECT_FALSE(State.GetVolumetricCloudHistory().IsSubmissionActive());
			auto Next = State.GetVolumetricCloudHistory().Begin(Metadata, 2, false);
			EXPECT_EQ(Next.SuccessfulSequence, PreparedSequence);
			State.GetVolumetricCloudHistory().Abort();
			EXPECT_EQ(State.GetVolumetricCloudHistory().GetSuccessfulSequence(), PreparedSequence);
			EXPECT_FALSE(State.GetVolumetricCloudHistory().IsSubmissionActive());
		});
		FlushRenderingCommands();
	}

	TEST_F(FRendererSceneContractTests, InitOptionsAssignCameraToFamilyAndLeaveViewRectForInitViews)
	{
		FSceneViewFamily Left, Right;
		FSceneViewInitOptions Options(Right);
		FTestViewStateRenderer Renderer;
		auto Owner = Renderer.AllocateViewState();
		Options.State = Owner.GetReference();
		Options.UnconstrainedViewRect = {17, 0, 17, 17};
		Options.AspectRatioConstraint = 0.5f;
		Options.ViewLocation = {4.0, 7.0, 2.0};
		Options.ViewMatrix = Math::TranslationMatrix(-Options.ViewLocation);
		Options.ProjectionMatrix[0][0] = 2.0;
		AddSceneView(Options);
		AddSceneView(FSceneViewInitOptions(Left));
		const auto Moved = std::move(Right);
		ASSERT_EQ(Left.GetViews().size(), 1u);
		ASSERT_EQ(Moved.GetViews().size(), 1u);
		const auto& Submitted = Moved.GetViews().front();
		EXPECT_EQ(Submitted.State, Options.State);
		EXPECT_EQ(Submitted.ViewLocation, Options.ViewLocation);
		EXPECT_EQ(Submitted.ViewMatrix, Options.ViewMatrix);
		EXPECT_EQ(Submitted.ProjectionMatrix, Options.ProjectionMatrix);
		EXPECT_EQ(Submitted.ViewProjectionMatrix, Options.ProjectionMatrix * Options.ViewMatrix);
		EXPECT_EQ(Submitted.UnconstrainedViewRect, Options.UnconstrainedViewRect);
		EXPECT_EQ(Submitted.ViewRect, FSceneViewRect{});
		EXPECT_EQ(Submitted.AspectRatioConstraint, Options.AspectRatioConstraint);
		EXPECT_FALSE(Left.GetViews().front().State);
		EXPECT_EQ(Left.GetViews().front().UnconstrainedViewRect, FSceneViewRect{});
		Options.ViewProjectionMatrixOverride = Options.ViewMatrix;
		const FSceneView Capture(Options);
		EXPECT_EQ(Capture.ViewProjectionMatrix, Options.ViewMatrix);
		EXPECT_EQ(Capture.ViewRect, FSceneViewRect{});
	}

	TEST_F(FRendererSceneContractTests, SceneRenderAuthorsIntoCallerGraphBeforeAllocation)
	{
		EnqueueRenderCommand("RDGAllocatorTest", [](FRHICommandListImmediate& Commands) {
			Tests::FRDGAllocationTestRHI RHI;
			FRendererResources SharedResources;
			auto Output = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2D(
				"CallerOutput", 32, 32, EPixelFormat::RGBA16_FLOAT)
				.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource));
			FSceneViewFamily Family;
			FSceneViewInitOptions Options(Family);
			Options.UnconstrainedViewRect = {0, 0, 32, 32};
			Options.Settings.Mode.RenderMode = ERenderMode::Unlit;
			AddSceneView(std::move(Options));
			FSceneRenderer Submission(SharedResources, Family, *Output);
			auto& Prepared = FSceneRendererTestAccess::FirstView(Submission);
			Prepared.SetViewRectangle(Prepared.UnconstrainedViewRect);
			Prepared.Logical.PreparedView.emplace();
			FRDGBuilder Graph;
			Graph.BeginCapture();
			auto& CullingResources = *Graph.AllocObject<FInstanceCullingResources>();
			auto& InstanceCullingManager = *Graph.AllocObject<FInstanceCullingManager>(Graph, Submission.GetSceneUniforms(), CullingResources);
			ASSERT_TRUE(Submission.Render(Graph, Commands, InstanceCullingManager));
			ASSERT_EQ(Prepared.SceneResult, ERenderViewResult::Success);
			EXPECT_FALSE(Graph.HasCompiledPlan());
			EXPECT_EQ(RHI.Creates, 0u);
			const auto Consumer = RDGTest::AddPass(Graph, "Caller.ReadScene", ERDGPassType::Graphics,
				RDGTest::FTexture{{Submission.GetOutputTexture(), {ERHITextureAspect::Color, 0, 1, 0, 1}, ERDGUse::Read, ERHIAccess::GraphicsShaderRead}});
			Graph.MarkPassRoot(Consumer);
			ASSERT_TRUE(FRDGBuilderTestAccessor::Compile(Graph));
			ASSERT_TRUE(Graph.HasCompiledPlan());
			EXPECT_EQ(Graph.GetPasses().back().Name, "Caller.ReadScene");
			const auto Capture = Graph.Capture();
			EXPECT_EQ(std::ranges::find(Capture.Passes, SceneColorPassName, &FRDGPassCapture::Name), Capture.Passes.end());
			EXPECT_EQ(std::ranges::find(Capture.Resources, "Scene.ColorValue", &FRDGResourceCapture::Name), Capture.Resources.end());
			EXPECT_FALSE(std::ranges::any_of(Capture.Resources, [](const auto& Resource) {
				return Resource.Name == "Scene.ProductionDeferredParameters";
			}));
			const auto Base = std::ranges::find_if(Graph.GetPasses(), [](const auto& Pass) { return Pass.Name == BaseScenePassName; });
			ASSERT_NE(Base, Graph.GetPasses().end());
			for (const auto& Parameter : Capture.Parameters)
				if (Parameter.PassDeclarationIndex == Base->DeclarationIndex)
					EXPECT_FALSE(Parameter.bPassManagedTransition) << Parameter.FieldPath;
			EXPECT_EQ(Graph.GetState(), ERDGBuilderState::Preparing);
		});
		FlushRenderingCommands();
	}
}

TEST_F(FRendererSceneContractTests, SkyLightingDependencyPollingDoesNotDelayFirstOrFinalCapture)
{
    using namespace Durin;
    FSkyLightingCaptureSchedule Schedule;
    FSkyLightingRequestKey Request{1, 1, 1};
    // Shader and PSO become ready on successive frames. A 60-second automatic
    // interval must not turn those two Pending results into minute-long waits.
    EXPECT_TRUE(Schedule.CanAttempt(Request, 0.0, true, 60.0));
    EXPECT_TRUE(Schedule.CanAttempt(Request, 0.016, true, 60.0));
    EXPECT_TRUE(Schedule.CanAttempt(Request, 0.032, true, 60.0));
    Schedule.Submit(0.032);
    EXPECT_FALSE(Schedule.CanAttempt(Request, 0.048, false, 60.0));
    // Registration completion or a manual recapture can request a final capture
    // immediately after an early one; ordinary sky animation remains throttled.
    ++Request.Request;
    EXPECT_TRUE(Schedule.CanAttempt(Request, 0.048, true, 60.0));
    Schedule.Submit(0.048);
    EXPECT_FALSE(Schedule.CanAttempt(Request, 60.032, false, 60.0));
    EXPECT_TRUE(Schedule.CanAttempt(Request, 60.048, false, 60.0));
}

TEST_F(FRendererSceneContractTests, SkyLightingFailureBackoffDoesNotBlockNewCaptureRequests)
{
    using namespace Durin;
    FSkyLightingCaptureSchedule Schedule;
    const FSkyLightingRequestKey Failed{1, 1, 1};
    Schedule.Fail(Failed, 10.0, 1.0);
    EXPECT_FALSE(Schedule.CanAttempt(Failed, 10.016, true, 1.0));
    EXPECT_TRUE(Schedule.CanAttempt(Failed, 11.0, true, 1.0));
    for (const FSkyLightingRequestKey NewRequest : {
        FSkyLightingRequestKey{2, 1, 1}, FSkyLightingRequestKey{1, 2, 1},
        FSkyLightingRequestKey{1, 1, 2}})
        EXPECT_TRUE(Schedule.CanAttempt(NewRequest, 10.016, true, 1.0));
    Schedule.Submit(11.0);
    // A subsequent Pending dependency poll carries no stale failure deadline.
    EXPECT_TRUE(Schedule.CanAttempt(Failed, 11.016, true, 1.0));
    EXPECT_FALSE(Schedule.CanAttempt(Failed, 11.016, false, 1.0));
}

TEST_F(FRendererSceneContractTests, SkyLightingPublishesOnlyCompletedJobs)
{
    using namespace Durin;

    FRHIGPUQueueTimeline Timeline(FRHIQueueId{0});
    FSkyLightingSceneState Scene;
    auto Previous = std::make_shared<FSkyLightingGeneration>();
    Previous->Revision = 7;
    Scene.Published = Previous;
    auto Candidate = std::make_shared<FSkyLightingGeneration>();
    Candidate->Revision = 8;
    auto Completion = Timeline.CreateSyncPoint();
    Scene.Job = FSkyLightingJob{Candidate, Completion, {}};
    auto Status = std::make_shared<FSkyLightUpdateStatus>();
    EXPECT_FALSE(Scene.PollJob(true, Status, 1));
    EXPECT_EQ(Scene.Published, Previous);
    ASSERT_TRUE(Timeline.MarkSubmitted(Completion));
    EXPECT_FALSE(Scene.PollJob(true, Status, 1));
    EXPECT_EQ(Scene.Published, Previous);
    ASSERT_TRUE(Timeline.ObserveCompleted(Completion));
    auto Finished = Scene.PollJob(true, Status, 2.5);
    ASSERT_TRUE(Finished);
    EXPECT_FALSE(Scene.Job);
    EXPECT_TRUE(Finished->Completion.IsRetirementEligible());
    EXPECT_EQ(Scene.Published, Candidate);
    EXPECT_EQ(Status->PublishedRevision.load(), 8u);
    EXPECT_EQ(Status->CompletedUpdates.load(), 1u);
    EXPECT_EQ(Status->UpdateMilliseconds.load(), 2.5);
    EXPECT_EQ(Status->State.load(), ESkyLightUpdateState::Ready);
    EXPECT_FALSE(Scene.PollJob(true, Status, 0));
    EXPECT_EQ(Status->CompletedUpdates.load(), 1u);
}

TEST_F(FRendererSceneContractTests, SkyLightingUntimedUpdateClearsPreviousMeasurementAndStillPublishes)
{
    using namespace Durin;
    FRHIGPUQueueTimeline Timeline(FRHIQueueId{0});
    FSkyLightingSceneState Scene;
    auto Status = std::make_shared<FSkyLightUpdateStatus>();
    Status->UpdateMilliseconds = 2.5;
    const auto Completion = Timeline.CreateSyncPoint();
    auto Candidate = std::make_shared<FSkyLightingGeneration>();
    Scene.Job = FSkyLightingJob{Candidate, Completion, {}};
    ASSERT_TRUE(Timeline.MarkSubmitted(Completion));
    EXPECT_FALSE(Scene.PollJob(true, Status, -1));
    ASSERT_TRUE(Timeline.ObserveCompleted(Completion));
    ASSERT_TRUE(Scene.PollJob(true, Status, -1));
    EXPECT_EQ(Scene.Published, Candidate);
    EXPECT_EQ(Status->State.load(), ESkyLightUpdateState::Ready);
    EXPECT_EQ(Status->CompletedUpdates.load(), 1u);
    EXPECT_LT(Status->UpdateMilliseconds.load(), 0);
}

TEST_F(FRendererSceneContractTests, SkyLightingFailuresReleaseSchedulingButPreserveResultAndRetirementLease)
{
    using namespace Durin;
    for (const auto Failure : {ERHIGPUSubmissionState::Canceled, ERHIGPUSubmissionState::Failed, ERHIGPUSubmissionState::DeviceLost})
    {
        FRHIGPUQueueTimeline Timeline(FRHIQueueId{0});
        FSkyLightingSceneState Scene;
        auto Previous = std::make_shared<FSkyLightingGeneration>();
        Previous->Revision = 7;
        Scene.Published = Previous;
        auto Candidate = std::make_shared<FSkyLightingGeneration>();
        const std::weak_ptr<const FSkyLightingGeneration> Lease = Candidate;
        auto Completion = Timeline.CreateSyncPoint();
        Scene.Job = FSkyLightingJob{std::move(Candidate), Completion, {}};
        auto Status = std::make_shared<FSkyLightUpdateStatus>();
        Status->PublishedRevision = 7;
        if (Failure == ERHIGPUSubmissionState::Canceled) ASSERT_TRUE(Timeline.Cancel(Completion));
        else Timeline.Fail(Failure == ERHIGPUSubmissionState::DeviceLost);
        auto Finished = Scene.PollJob(true, Status, 0);
        ASSERT_TRUE(Finished);
        EXPECT_FALSE(Scene.Job);
        EXPECT_EQ(Scene.Published, Previous);
        EXPECT_EQ(Status->PublishedRevision.load(), 7u);
        EXPECT_EQ(Status->State.load(), ESkyLightUpdateState::Failed);
        EXPECT_EQ(Status->CompletedUpdates.load(), 0u);
        EXPECT_FALSE(Lease.expired());
        EXPECT_EQ(Finished->Completion.IsRetirementEligible(), Failure == ERHIGPUSubmissionState::Canceled);
        Finished.reset();
        EXPECT_TRUE(Lease.expired());
    }
}

TEST_F(FRendererSceneContractTests, SkyLightingChangedAuthorityNeverPublishesCompletedOldJob)
{
    using namespace Durin;
    FRHIGPUQueueTimeline Timeline(FRHIQueueId{0});
    FSkyLightingSceneState Scene;
    const auto Completion = Timeline.CreateSyncPoint();
    Scene.Job = FSkyLightingJob{std::make_shared<FSkyLightingGeneration>(), Completion, {}};
    ASSERT_TRUE(Timeline.MarkSubmitted(Completion));
    ASSERT_TRUE(Timeline.ObserveCompleted(Completion));
    auto Status = std::make_shared<FSkyLightUpdateStatus>();
    Status->State = ESkyLightUpdateState::Pending;
    EXPECT_TRUE(Scene.PollJob(false, Status, 0));
    EXPECT_FALSE(Scene.Job);
    EXPECT_FALSE(Scene.Published);
    EXPECT_EQ(Status->CompletedUpdates.load(), 0u);
    EXPECT_EQ(Status->State.load(), ESkyLightUpdateState::Pending);
}

TEST_F(FRendererSceneContractTests, RetirementReleasesCompletedWorkDuringCollection)
{
    using namespace Durin;
    FRHIGPUQueueTimeline Timeline(FRHIQueueId{0});
    FRendererResourceRetirementQueue Retirement;
    auto Resource = std::make_shared<int>(7);
    const std::weak_ptr<int> Lease = Resource;
    const auto Completion = Timeline.CreateSyncPoint();
    Retirement.Retire(std::move(Resource), Completion);
    ASSERT_TRUE(Timeline.MarkSubmitted(Completion));
    Retirement.Collect();
    EXPECT_FALSE(Lease.expired());
    ASSERT_TRUE(Timeline.ObserveCompleted(Completion));
    Retirement.Collect();
    EXPECT_TRUE(Lease.expired());
}

TEST_F(FRendererSceneContractTests, RetirementShutdownDrainsDeviceBeforeReleasingFailedLeases)
{
    using namespace Durin;
    Testing::FVisibilityReadbackContext Context;
    FRHICommandListExecutor Executor(Context);
    FRHIGPUQueueTimeline Timeline(FRHIQueueId{0});
    FRendererResourceRetirementQueue Retirement;
    const auto Completion = Timeline.CreateSyncPoint();
    std::shared_ptr<int> Resource(new int(7), [&](int* Value) {
        EXPECT_EQ(Context.GPUIdleWaits, 1u);
        delete Value;
    });
    const std::weak_ptr<int> Lease = Resource;
    Retirement.Retire(std::move(Resource), Completion);
    Timeline.Fail(true);
    Retirement.Collect();
    EXPECT_FALSE(Lease.expired());
    Retirement.Shutdown(Executor.GetImmediateCommandList());
    EXPECT_TRUE(Lease.expired());
    Retirement.Shutdown(Executor.GetImmediateCommandList());
    EXPECT_EQ(Context.GPUIdleWaits, 1u);
}

TEST_F(FRendererSceneContractTests, DiscardReleasesOnlyItsOwnUseWithoutNewWork)
{
    using namespace Durin;
    FRHIGPUQueueTimeline Timeline(FRHIQueueId{0});
    FRendererResourceRetirementQueue Retirement;
    const auto Prior = Timeline.CreateSyncPoint();
    const auto Canceled = Timeline.CreateSyncPoint();
    ASSERT_TRUE(Timeline.MarkSubmitted(Prior));
    ASSERT_TRUE(Timeline.Cancel(Canceled));
    std::weak_ptr<int> Lease;
    {
        auto SceneOwned = std::make_shared<int>(42);
        Lease = SceneOwned;
        Retirement.Retire(SceneOwned, Prior);
        Retirement.Retire(SceneOwned, Canceled);
    }
    Retirement.Collect();
    EXPECT_EQ(Lease.use_count(), 1);
    ASSERT_TRUE(Timeline.ObserveCompleted(Prior));
    Retirement.Collect();
    EXPECT_TRUE(Lease.expired());
}
