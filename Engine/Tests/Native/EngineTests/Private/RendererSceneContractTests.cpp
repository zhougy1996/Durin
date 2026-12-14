#include "Backend/RHICreation.h"
#include "RHIResources.h"
#include "Tasks/TaskScheduler.h"
#include "../../RDGTestAccess.h"
#include "../../RDGTestParameters.h"
#include "Backend/RHICompletionBackend.h"
#include "RDG/RDG.h"
#include "RDG/RDGShaderParameters.h"
#include "RDG/RDGParameterStruct.h"
#include "Renderers/MeshVertexFactory.h"
#include "Renderers/MeshPipelineDescription.h"
#include "HitProxy.h"
#include "RenderResourceCreation.h"
#include "RenderPipelineCreation.h"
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
#include "EngineTestSupport.h"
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
#include "Renderers/PostProcessRendering.h"
#include "Renderers/SceneColorRendering.h"
#include "Renderers/VolumetricCloudRendering.h"
#include "Renderers/VolumetricCloudRenderer.h"
#include "Renderers/RendererRDGAllocator.h"
#include "Resources/FullscreenGeometryResources.h"
#include "Resources/RendererResourceCoordinator.h"
#include "Resources/EnvironmentLightingResources.h"
#include "Renderers/SceneRenderTelemetry.h"
#include "Renderers/SceneRendererProfiling.h"
#include "Renderers/SceneRenderPlan.h"
#include "SceneViewExtension.h"
#include "SceneInfo.h"
#include "Renderers/ForwardLighting.h"
#include "Renderers/ViewPreparationMath.h"
#include "Renderers/SceneViewState.h"
#include "Renderers/SurfaceMaterial.h"
#include "Renderers/DirectionalShadowView.h"
#include "RendererModule.h"
#include "SceneTestAccess.h"
#include "MeshReadbackTestSupport.h"
#include "StaticMesh/StaticMeshResources.h"
#include "ViewRenderStatistics.h"

#include <gtest/gtest.h>

#if !defined(DURIN_RENDERER_RDG_ALLOCATOR_TESTS)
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

TEST(FRendererSceneContractTests, MeshPipelineDescriptionsCollectAllMaterialPassStatesWithoutNativeResources)
{
	using namespace Durin;
	using namespace Durin::RendererPrivate;
	constexpr auto Topology = FGraphicsPipelineStateInitializer::EPrimitiveTopology::LineList;
	for (const auto Blend : {EMaterialBlendMode::Opaque, EMaterialBlendMode::Masked, EMaterialBlendMode::Translucent})
		for (const auto Policy : {EMaterialDepthWritePolicy::Automatic, EMaterialDepthWritePolicy::Enabled, EMaterialDepthWritePolicy::Disabled})
		{
			FMaterialPlanningPassIdentity Material;
			Material.ShaderMap.BlendMode = Blend;
			Material.DepthWritePolicy = Policy;
			const auto State = MakeMeshPipelineState(Material, {.bWireframe = true, .bReverseCulling = true, .bReversedZ = true});
			EXPECT_EQ(State.Rasterizer.PolygonMode, ERHIPolygonMode::Line);
			EXPECT_EQ(State.Rasterizer.CullMode, ERHICullMode::Back);
			EXPECT_EQ(State.Rasterizer.FrontFace, ERHIFrontFace::CounterClockwise);
			EXPECT_EQ(State.Depth.CompareOp, ERHIDepthCompareOp::GreaterOrEqual);
			EXPECT_EQ(State.Depth.bEnableWrite, Policy == EMaterialDepthWritePolicy::Enabled
				|| (Policy == EMaterialDepthWritePolicy::Automatic && Blend != EMaterialBlendMode::Translucent));
			for (const auto Pass : {EMeshPipelinePass::Forward,
				EMeshPipelinePass::SortedTranslucency, EMeshPipelinePass::ShadowDepth, EMeshPipelinePass::GBuffer, EMeshPipelinePass::HitProxy})
			{
				SCOPED_TRACE(std::format("blend={},policy={},pass={}", uint8(Blend), uint8(Policy), uint8(Pass)));
				const auto Description = DescribeMeshPipeline(Pass, State, Topology, Blend, true);
				const auto Initializer = Description.MakeInitializer(nullptr, nullptr, nullptr, {});
				EXPECT_EQ(Initializer.BoundShaders.VertexShader, nullptr);
				EXPECT_EQ(Initializer.VertexDeclaration, nullptr);
				EXPECT_EQ(Initializer.PrimitiveTopology, Topology);
				EXPECT_TRUE(Initializer.RenderTargetLayout.bHasDepthStencil);
				if (Pass == EMeshPipelinePass::ShadowDepth)
				{
					EXPECT_EQ(Initializer.RenderTargetLayout.NumColorRenderTargets, 0u);
					EXPECT_EQ(Initializer.RenderTargetLayout.DepthStencilAttachment.Format, EPixelFormat::D32);
					EXPECT_EQ(Initializer.RasterizerState->GetInitializer().PolygonMode, ERHIPolygonMode::Fill);
					EXPECT_TRUE(Initializer.RasterizerState->GetInitializer().bEnableDepthBias);
					EXPECT_TRUE(Initializer.DepthStencilState->GetInitializer().bEnableWrite);
					EXPECT_EQ(Initializer.DepthStencilState->GetInitializer().CompareOp, ERHIDepthCompareOp::Less);
				}
				else if (Pass == EMeshPipelinePass::HitProxy)
				{
					EXPECT_EQ(Initializer.RenderTargetLayout.ColorAttachments[0].RenderTarget.Format, FHitProxyPixel::Format);
					EXPECT_EQ(Initializer.RasterizerState->GetInitializer().PolygonMode, ERHIPolygonMode::Fill);
					EXPECT_TRUE(Initializer.DepthStencilState->GetInitializer().bEnableWrite);
					EXPECT_FALSE(Initializer.BlendState->GetInitializer()[0].bEnable);
				}
				else
				{
					auto ExpectedDepth = State.Depth;
					if (Pass == EMeshPipelinePass::GBuffer) ExpectedDepth.bEnableWrite = true;
					EXPECT_EQ(Initializer.DepthStencilState->GetInitializer(), ExpectedDepth);
					EXPECT_EQ(Initializer.RasterizerState->GetInitializer(), State.Rasterizer);
					EXPECT_EQ(Initializer.RenderTargetLayout.NumColorRenderTargets, Pass == EMeshPipelinePass::GBuffer ? 4u : 1u);
					EXPECT_EQ(Initializer.BlendState->GetInitializer()[0].bEnable, Pass != EMeshPipelinePass::GBuffer && Blend == EMaterialBlendMode::Translucent);
					if (Pass == EMeshPipelinePass::SortedTranslucency)
						EXPECT_EQ(Initializer.RenderTargetLayout.ColorAttachments[0].RenderTarget.LoadAction, ERHIRenderTargetLoadAction::Load);
				}
			}
		}
}

TEST(FRendererSceneContractTests, MeshPipelineDescriptionsNormalizeShadowIdentityAndPreserveMirroredCulling)
{
	using namespace Durin;
	using namespace Durin::RendererPrivate;
	FMaterialPlanningPassIdentity Material;
	Material.bTwoSided = true;
	EXPECT_EQ(MakeMeshPipelineState(Material, {}).Rasterizer.CullMode, ERHICullMode::None);
	Material.bTwoSided = false;
	EXPECT_EQ(MakeMeshPipelineState(Material, {.bOrientationChanging = true}).Rasterizer.CullMode, ERHICullMode::None);
	FEffectiveMeshPipelineKey Source;
	Source.Rasterizer = MakeMeshPipelineState(Material, {.bReverseCulling = true}).Rasterizer;
	Source.Rasterizer.bEnableDepthBias = true;
	Source.Rasterizer.DepthBiasConstantFactor = 7.f;
	Source.Rasterizer.DepthBiasSlopeFactor = 3.f;
	Source.Rasterizer.DepthBiasClamp = 2.f;
	const auto Key = MakeShadowMeshPipelineState({Source.Rasterizer, Source.Depth, Source.ColorBlend});
	const auto Description = DescribeMeshPipeline(EMeshPipelinePass::ShadowDepth,
		{Source.Rasterizer, Source.Depth, Source.ColorBlend}, Source.Topology);
	EXPECT_EQ(Description.Rasterizer, Key.Rasterizer);
	EXPECT_EQ(Description.Depth, Key.Depth);
	EXPECT_EQ(Description.Rasterizer.FrontFace, ERHIFrontFace::CounterClockwise);
	EXPECT_EQ(Description.Rasterizer.DepthBiasConstantFactor, 0.f);
	EXPECT_EQ(Description.Rasterizer.DepthBiasSlopeFactor, 0.f);
	EXPECT_EQ(Description.Rasterizer.DepthBiasClamp, 0.f);
	const auto HitProxy = DescribeMeshPipeline(EMeshPipelinePass::HitProxy, {}, Source.Topology);
	EXPECT_EQ(HitProxy.Depth.CompareOp, ERHIDepthCompareOp::LessOrEqual);
}

TEST(FRendererSceneContractTests, MaterialProgramIdentityParticipatesInRendererKeys)
{
	Durin::FEffectiveMeshPipelineKey FirstPipeline;
	FirstPipeline.Material.ShaderMap.RenderLayout =
		Durin::MakeErrorMaterialRenderLayout().Identity;
	FirstPipeline.Material.ShaderMap.ProgramIdentity.Digest.HashLow =
		0x0123456789abcdefull;
	FirstPipeline.Material.ShaderMap.ProgramIdentity.Digest.HashHigh =
		0xfedcba9876543210ull;
	auto SecondPipeline = FirstPipeline;
	SecondPipeline.Material.ShaderMap.ProgramIdentity.Digest.HashLow =
		0x1123456789abcdefull;
	const Durin::FMaterialRenderRepresentation Representation =
		Durin::FMaterialRenderRepresentation{};
	const Durin::FVertexDeclarationElementList Elements{};
	const std::array<uint32, 6> Geometry{};
	const auto First = Durin::RendererPrivate::MakeMeshDrawSortKey(
		Durin::EMeshBasePass::Opaque, FirstPipeline, Representation,
		0, Elements, Geometry, 1, 0, 0
	);
	const auto Second = Durin::RendererPrivate::MakeMeshDrawSortKey(
		Durin::EMeshBasePass::Opaque, SecondPipeline, Representation,
		0, Elements, Geometry, 1, 0, 0
	);
	EXPECT_NE(First.Pipeline, Second.Pipeline);
}

// View-state ownership must remain unique while movable across viewport owners.
static_assert(!std::is_copy_constructible_v<Durin::FSceneViewStateOwner>);
static_assert(!std::is_copy_assignable_v<Durin::FSceneViewStateOwner>);
static_assert(std::is_move_constructible_v<Durin::FSceneViewStateOwner>);
static_assert(std::is_move_assignable_v<Durin::FSceneViewStateOwner>);

TEST(FRendererSceneContractTests, DeferredLightingResolvesDeclaredAliasesAndFailedOptionalProducersLocally)
{
	using namespace Durin;
	for (const auto [bContact, bOptionalProducers] : {std::pair{false, false}, std::pair{false, true},
		std::pair{true, false}, std::pair{true, true}})
	{
		FRHICommandListExecutor Executor;
		FRDGBuilder Graph;
		Graph.BeginCapture();
		Graph.Configure({.bEnablePassCulling = true});
		std::vector<FTextureRHIRef> Textures;
		const auto Import = [&](const char* Name, bool bDepth = false, uint16 Layers = 1) {
			const auto Format = bDepth ? EPixelFormat::D32 : EPixelFormat::RGBA8_UNORM;
			auto Desc = Layers > 1 ? FRHITextureCreateDesc::Create2DArray(Name).SetExtent(8).SetArraySize(Layers).SetFormat(Format)
				: FRHITextureCreateDesc::Create2D(Name, 8, 8, Format);
			auto Texture = MakeRefCount<FRHITexture>(Desc.SetFlags(ETextureCreateFlags::ShaderResource));
			Textures.push_back(Texture);
			return Graph.RegisterExternalTexture(Texture, Name, ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
		};
		auto Parameters = Graph.AllocParameters<FDeferredDirectionalLightingPassResources>();
		FGBufferTextures Attachments{};
		for (size_t Index = 0; Index < Attachments.Colors.size(); ++Index)
		{
			const auto Name = "GBuffer" + std::to_string(Index);
			Attachments.Colors[Index] = Import(Name.c_str());
		}
		const auto Depth = Import("Depth", true);
		const auto White = Import("White");
		const auto ShadowArray = Import("ShadowArray", true, 3);
		const auto ImportCube = [&](const char* Name) {
			auto Cube = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::CreateCube(Name).SetExtent(8).SetNumMips(3)
				.SetFormat(EPixelFormat::RGBA8_UNORM).SetFlags(ETextureCreateFlags::ShaderResource));
			Textures.push_back(Cube);
			return Graph.RegisterExternalTexture(Cube, Name, ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
		};
		const auto Cube = ImportCube("Irradiance");
		const auto Black = Import("Black");
		FAmbientOcclusionGraphOutput AO;
		const FRHITextureSubresourceRange ColorRange{ERHITextureAspect::Color, 0, 1, 0, 1};
		const auto WhiteView = Graph.CreateSRV(White, ColorRange);
		const auto Contact = bContact ? Import("ContactVisibility") : nullptr;
		const auto Cloud = bOptionalProducers ? Import("CloudShadowVisibility") : nullptr;
		Parameters->Visibility = CreateDeferredVisibilityParameters(Graph, Contact, Cloud, WhiteView);
		AO.Filtered = Graph.CreateSRV(Import("FilteredAO"), ColorRange);
		if (bOptionalProducers)
		{
			AO.RawDiagnostic = Graph.CreateSRV(Import("RawDiagnosticAO"), ColorRange);
			AO.Selector = Graph.CreateSRV(Import("AOSelector"), ColorRange);
			AO.Resolved = Graph.CreateSRV(Import("ResolvedAO"), ColorRange);
		}
		const auto Prefiltered = bOptionalProducers ? ImportCube("Prefiltered") : Cube;
		const FRHITextureSubresourceRange CubeRange{ERHITextureAspect::Color, 0, 3, 0, 6};
		const auto PrefilteredRange = bContact ? FRHITextureSubresourceRange{ERHITextureAspect::Color, 1, 2, 0, 6} : CubeRange;
		Parameters->Composition.Environment = CreateDeferredEnvironmentParameters(Graph, {
			.Irradiance = {Cube, CubeRange}, .Prefiltered = {Prefiltered, PrefilteredRange}, .BrdfLut = {Black, ColorRange}});
		if (bOptionalProducers) Attachments.ModelData = Import("ModelData");
		Parameters->Composition.GBuffer = CreateDeferredGBufferSRVs(Graph, Attachments, Depth);
		const auto Cascades = bOptionalProducers ? Import("Cascades", true, 4) : nullptr;
		const auto ShadowSampler = MakeRefCount<FRHISampler>();
		const auto FallbackSampler = MakeRefCount<FRHISampler>();
		Parameters->Shadow = CreateDeferredShadowParameters(Graph, Cascades, ShadowArray,
			ShadowSampler.GetReference(), FallbackSampler.GetReference());
		Parameters->Composition.AmbientOcclusion = CreateDeferredAOParameters(AO, WhiteView);
		auto Disabled = Graph.AllocParameters<FDeferredAOParameters>();
		Disabled.Get() = CreateDeferredAOParameters({}, WhiteView);
		const auto DisabledPass = Graph.AddPass("Lighting.WithoutAO", ERDGPassType::Graphics, Disabled,
			[&](FRHICommandListImmediate&, const FDeferredAOParameters& P) {
				EXPECT_FALSE(P.bEnabled);
				EXPECT_FALSE(P.bHalfResolution);
				ASSERT_TRUE(P.GroundTruthAmbientOcclusionRaw);
				EXPECT_EQ(P.GroundTruthAmbientOcclusionRaw->Texture, White);
				EXPECT_TRUE(P.GroundTruthAmbientOcclusionRaw->GetRHI());
				EXPECT_EQ(P.GroundTruthAmbientOcclusionFiltered, P.GroundTruthAmbientOcclusionRaw);
				EXPECT_EQ(P.GroundTruthAmbientOcclusionResolved, P.GroundTruthAmbientOcclusionRaw);
				EXPECT_EQ(P.GroundTruthAmbientOcclusionSelector, P.GroundTruthAmbientOcclusionRaw);
			});
		Graph.MarkPassRoot(DisabledPass);
		const auto Consumer = Graph.AddPass("Lighting", ERDGPassType::Graphics, Parameters,
			[&](FRHICommandListImmediate&, const FDeferredDirectionalLightingPassResources& Pass) {
				ASSERT_TRUE(Pass.Composition.GBuffer.IsComplete());
				const auto& Views = Pass.Composition.GBuffer;
				const std::array ColorViews{Views.GBufferMaterial, Views.GBufferNormals, Views.GBufferSurface, Views.GBufferModelData};
				for (size_t Index = 0; Index < ColorViews.size(); ++Index)
				{
					const auto* Native = ColorViews[Index]->GetRHI();
					ASSERT_TRUE(Native);
					EXPECT_EQ(Native->GetDesc().Range, ColorRange);
					EXPECT_EQ(Native->GetTexture(), Index < 3 ? Textures[Index].GetReference() :
						Pass.Composition.GBuffer.GBufferModelData->GetParentRHI());
				}
				EXPECT_EQ(Views.GBufferModelData->Texture, Attachments.ModelData ? Attachments.ModelData : Attachments.Colors[0]);
				EXPECT_EQ(Views.GBufferModelData == Views.GBufferMaterial, !bOptionalProducers);
				ASSERT_TRUE(Views.SceneDepth->GetRHI());
				EXPECT_EQ(Views.SceneDepth->GetRHI()->GetTexture(), Textures[3].GetReference());
				EXPECT_EQ(Views.SceneDepth->GetRHI()->GetDesc().Range, (FRHITextureSubresourceRange{ERHITextureAspect::Depth, 0, 1, 0, 1}));
				const auto& Environment = Pass.Composition.Environment;
				const auto* IrradianceView = Environment.EnvironmentIrradiance->GetRHI();
				const auto* PrefilteredView = Environment.EnvironmentPrefiltered->GetRHI();
				const auto* BrdfView = Environment.EnvironmentBrdfLut->GetRHI();
				ASSERT_TRUE(IrradianceView);
				ASSERT_TRUE(PrefilteredView);
				ASSERT_TRUE(BrdfView);
				EXPECT_EQ(IrradianceView->GetTexture(), Textures[6].GetReference());
				EXPECT_EQ(Environment.EnvironmentPrefiltered->Texture, Prefiltered);
				EXPECT_EQ(PrefilteredView->GetTexture() == IrradianceView->GetTexture(), !bOptionalProducers);
				EXPECT_EQ(IrradianceView->GetDesc().Dimension, ERHITextureViewDimension::TextureCube);
				EXPECT_EQ(IrradianceView->GetDesc().Range, CubeRange);
				EXPECT_EQ(PrefilteredView->GetDesc().Dimension, ERHITextureViewDimension::TextureCube);
				EXPECT_EQ(PrefilteredView->GetDesc().Range, PrefilteredRange);
				EXPECT_EQ(BrdfView->GetTexture(), Textures[7].GetReference());
				EXPECT_EQ(BrdfView->GetDesc().Dimension, ERHITextureViewDimension::Texture2D);
				EXPECT_EQ(BrdfView->GetDesc().Range, ColorRange);
				const auto& Shadow = Pass.Shadow;
				EXPECT_EQ(Shadow.bEnabled, bOptionalProducers);
				EXPECT_EQ(Shadow.DirectionalShadowSampler, bOptionalProducers ? ShadowSampler.GetReference() : FallbackSampler.GetReference());
				ASSERT_TRUE(Shadow.DirectionalShadowTexture);
				EXPECT_EQ(Shadow.DirectionalShadowTexture->Texture, Cascades ? Cascades : ShadowArray);
				const auto* ShadowView = Shadow.DirectionalShadowTexture->GetRHI();
				ASSERT_TRUE(ShadowView);
				EXPECT_EQ(ShadowView->GetDesc().Range, (FRHITextureSubresourceRange{ERHITextureAspect::Depth, 0, 1, 0,
					bOptionalProducers ? 4u : 3u}));
				const auto& Visibility = Pass.Visibility;
				ASSERT_TRUE(Visibility.ContactVisibility);
				ASSERT_TRUE(Visibility.VolumetricCloudVisibility);
				EXPECT_EQ(Visibility.ContactVisibility->Texture, Contact ? Contact : White);
				EXPECT_EQ(Visibility.VolumetricCloudVisibility->Texture, Cloud ? Cloud : White);
				EXPECT_EQ(Visibility.ContactVisibility == WhiteView, !bContact);
				EXPECT_EQ(Visibility.VolumetricCloudVisibility == WhiteView, !bOptionalProducers);
				for (const auto* SRV : {Visibility.ContactVisibility, Visibility.VolumetricCloudVisibility})
				{
					ASSERT_TRUE(SRV->GetRHI());
					EXPECT_EQ(SRV->GetRHI()->GetDesc().Range, ColorRange);
				}
				const auto& Fields = Pass.Composition.AmbientOcclusion;
				EXPECT_TRUE(Fields.bEnabled);
				EXPECT_EQ(Fields.bHalfResolution, bOptionalProducers);
				EXPECT_EQ(Fields.GroundTruthAmbientOcclusionFiltered, AO.Filtered);
				EXPECT_EQ(Fields.GroundTruthAmbientOcclusionRaw, AO.RawDiagnostic ? AO.RawDiagnostic : AO.Filtered);
				EXPECT_EQ(Fields.GroundTruthAmbientOcclusionResolved, AO.Resolved ? AO.Resolved : AO.Filtered);
				ASSERT_TRUE(Fields.GroundTruthAmbientOcclusionSelector);
				EXPECT_EQ(Fields.GroundTruthAmbientOcclusionSelector->Texture, AO.Selector ? AO.Selector->Texture : White);
				for (const auto* View : {Fields.GroundTruthAmbientOcclusionRaw, Fields.GroundTruthAmbientOcclusionFiltered,
					Fields.GroundTruthAmbientOcclusionResolved, Fields.GroundTruthAmbientOcclusionSelector})
				{
					ASSERT_TRUE(View->GetRHI());
					EXPECT_EQ(View->GetRHI()->GetDesc().Range, ColorRange);
				}
				EXPECT_EQ(Visibility.bContactEnabled, bContact);
				EXPECT_EQ(Visibility.bCloudEnabled, bOptionalProducers);
				for (const auto Member : {&FDeferredGBufferParameters::GBufferMaterial, &FDeferredGBufferParameters::GBufferNormals,
					&FDeferredGBufferParameters::GBufferSurface, &FDeferredGBufferParameters::SceneDepth})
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

TEST(FRendererSceneContractTests, DeferredFullscreenBindingsAddressTheExecutingPass)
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
	CheckPass.operator()<FDeferredIsolatedCompositionPS>();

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

TEST(FRendererSceneContractTests, DeferredLocalLightsBindOnlyTheDeclaredRecordRange)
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
	const auto Imported = Graph.RegisterExternalBuffer(Buffer, "Lights", ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
	auto Pass = Graph.AllocParameters<FDeferredDirectionalLightingPassResources>();
	Pass->Composition.LocalLighting.LocalLights = Graph.CreateSRV(Imported, Offset, Size);
	const auto Consumer = Graph.AddPass("DeferredLights", ERDGPassType::Graphics, Pass,
		[&](FRHICommandListImmediate& Commands, const FDeferredDirectionalLightingPassResources& P) {
			FShaderParameterMap Map;
			ASSERT_TRUE(Map.AddParameterAllocation("LocalLights", {0, 19, 1, ERHIBindingType::StorageBuffer}));
			FShaderParameterBindings Bindings;
			ASSERT_TRUE(Bindings.Bind(GetShaderParametersMetadataOrNull<FDeferredLocalLightParameters>(), Map));
			const auto Shader = MakeRefCount<FRHIShader>(FRHIShaderDesc(EShaderFrequency::Fragment, FXxHash128{}));
			Commands.SwitchPipeline(ERHIPipeline::Graphics);
			SetRDGShaderParametersImpl(Commands, Shader.GetReference(), "DeferredLights", EShaderFrequency::Fragment,
				Bindings, P.GetRDGParametersMetadata(), nullptr, &P);
		});
	Graph.MarkPassRoot(Consumer);
	Graph.Execute(Executor.GetImmediateCommandList());
	Executor.Submit({}, ERHISubmitFlags::None);
	ASSERT_EQ(Context.ShaderResources.size(), 1u);
	const auto& Bound = Context.ShaderResources.front();
	EXPECT_EQ(Bound.BindingIndex, 19u);
	EXPECT_EQ(Bound.Type, ERHIBindingType::StorageBuffer);
	EXPECT_EQ(Bound.Resource, Buffer.GetReference());
	EXPECT_EQ(Bound.Offset, Offset);
	EXPECT_EQ(Bound.Size, Size);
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
				SHADER_PARAMETER_STORAGE_BUFFER(LocalLights);
			END_SHADER_PARAMETERS()
		};
	}
}

TEST(FRendererSceneContractTests, OrdinaryDrawResourceWinsOverSameNamedPassSRV)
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
	const auto Imported = Graph.RegisterExternalBuffer(GraphBuffer, "GraphLights", ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
	auto Pass = Graph.AllocParameters<FDeferredDirectionalLightingPassResources>();
	Pass->Composition.LocalLighting.LocalLights = Graph.CreateSRV(Imported, 256, 128);
	const auto Consumer = Graph.AddPass("DrawLights", ERDGPassType::Graphics, Pass,
		[&](FRHICommandListImmediate& Commands, const FDeferredDirectionalLightingPassResources& P) {
			const auto* Metadata = GetShaderParametersMetadataOrNull<FDrawLocalLightsFixture>();
			FShaderParameterMap Map;
			ASSERT_TRUE(Map.AddParameterAllocation("LocalLights", {0, 19, 1, ERHIBindingType::StorageBuffer}));
			FShaderParameterBindings Bindings;
			ASSERT_TRUE(Bindings.Bind(Metadata, Map));
			const auto Shader = MakeRefCount<FRHIShader>(FRHIShaderDesc(EShaderFrequency::Fragment, FXxHash128{}));
			const FDrawLocalLightsFixture::FParameters Draw{.LocalLights = {DrawBuffer.GetReference(), 64, 32}};
			Commands.SwitchPipeline(ERHIPipeline::Graphics);
			SetRDGShaderParametersImpl(Commands, Shader.GetReference(), "DrawLights", EShaderFrequency::Fragment,
				Bindings, P.GetRDGParametersMetadata(), Metadata, &P, &Draw);
		});
	Graph.MarkPassRoot(Consumer);
	Graph.Execute(Executor.GetImmediateCommandList());
	Executor.Submit({}, ERHISubmitFlags::None);
	ASSERT_EQ(Context.ShaderResources.size(), 1u);
	const auto& Bound = Context.ShaderResources.front();
	EXPECT_EQ(Bound.BindingIndex, 19u);
	EXPECT_EQ(Bound.Resource, DrawBuffer.GetReference());
	EXPECT_EQ(Bound.Offset, 64u);
	EXPECT_EQ(Bound.Size, 32u);
}

TEST(FRendererSceneContractTests, ContactShadowPilotsComposeExactGraphicsAndComputeShaderAuthority)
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

TEST(FRendererSceneContractTests, AmbientOcclusionRequestCarriesQualityAndRequiresDeferredInputs)
{
	using namespace Durin;
	FSceneView View;
	View.Settings.AmbientOcclusion.bEnabled = true;
	View.Settings.AmbientOcclusion.Quality = EGroundTruthAmbientOcclusionQuality::HalfResolution;
	FSceneViewRenderOptions Options;
	EXPECT_FALSE(AnalyzeAmbientOcclusionRequest(View, Options, false));

	const auto Production = AnalyzeAmbientOcclusionRequest(View, Options, true);
	ASSERT_TRUE(Production);
	EXPECT_EQ(Production->Quality, EGroundTruthAmbientOcclusionQuality::HalfResolution);
	EXPECT_EQ(Production->DebugMode, EGroundTruthAmbientOcclusionDebugMode::Disabled);

	View.Settings.AmbientOcclusion.bEnabled = false;
	EXPECT_FALSE(AnalyzeAmbientOcclusionRequest(View, Options, true));

	Options.GroundTruthAmbientOcclusionDebugMode = EGroundTruthAmbientOcclusionDebugMode::Raw;
	FPerViewPipelineState Plan;
	Plan.AmbientOcclusionRequest = AnalyzeAmbientOcclusionRequest(View, Options, false);
	ASSERT_TRUE(Plan.AmbientOcclusionRequest);
	EXPECT_EQ(Plan.AmbientOcclusionRequest->Quality, EGroundTruthAmbientOcclusionQuality::HalfResolution);
	EXPECT_EQ(Plan.AmbientOcclusionRequest->DebugMode, EGroundTruthAmbientOcclusionDebugMode::Raw);
	EXPECT_TRUE(BuildSceneViewRequirements(View, Options).bIsolatedDeferred);
}

TEST(FRendererSceneContractTests, FamilyGBufferLayoutTracksFirstWritersPerAttachment)
{
	using namespace Durin;
	FGBufferFamilyLayout Layout;
	EXPECT_FALSE(Layout.GetLayout());
	Layout.AddView(1, EGBufferLayout::Default);
	EXPECT_EQ(Layout.GetLayout(), EGBufferLayout::Default);
	Layout.AddView(2, EGBufferLayout::WithModelData);
	Layout.AddView(3, EGBufferLayout::Default);
	Layout.AddView(4, EGBufferLayout::WithModelData);
	EXPECT_EQ(Layout.GetLayout(), EGBufferLayout::WithModelData);

	FRDGBuilder Graph;
	const auto ModelData = Graph.CreateTexture({.Texture = FRHITextureCreateDesc::Create2D(
		"ModelData", 1, 1, EPixelFormat::RGBA8_UNORM).SetFlags(ETextureCreateFlags::RenderTargetable)}, "ModelData");
	const FGBufferTextures Textures{.ModelData = ModelData};
	const auto FirstColor = Layout.BindView(1, EGBufferLayout::Default, Textures);
	EXPECT_FALSE(FirstColor.bLoadColors);
	EXPECT_FALSE(FirstColor.Textures.ModelData);

	const auto FirstModelData = Layout.BindView(2, EGBufferLayout::WithModelData, Textures);
	EXPECT_TRUE(FirstModelData.bLoadColors);
	EXPECT_FALSE(FirstModelData.bLoadModelData);
	EXPECT_EQ(FirstModelData.Textures.ModelData, ModelData);

	const auto LaterColor = Layout.BindView(3, EGBufferLayout::Default, Textures);
	EXPECT_TRUE(LaterColor.bLoadColors);
	EXPECT_FALSE(LaterColor.Textures.ModelData);

	const auto LaterModelData = Layout.BindView(4, EGBufferLayout::WithModelData, Textures);
	EXPECT_TRUE(LaterModelData.bLoadColors);
	EXPECT_TRUE(LaterModelData.bLoadModelData);
	EXPECT_EQ(LaterModelData.Textures.ModelData, ModelData);
}

TEST(FRendererSceneContractTests, IsolatedDeferredOutputIsIndependentOfSceneColorRoute)
{
	Durin::FSceneView View;
	View.Settings.Mode.RasterMode = Durin::ERasterMode::Solid;
	Durin::FSceneViewRenderOptions Options;
	for (const bool bLit : {false, true})
	{
		View.Settings.Mode.RenderMode = bLit ? Durin::ERenderMode::Lit : Durin::ERenderMode::Unlit;
		for (const bool bDebug : {false, true})
		{
			Options.DeferredDirectionalDebugMode = bDebug ? Durin::EDeferredDirectionalDebugMode::Final
				: Durin::EDeferredDirectionalDebugMode::Disabled;
			EXPECT_EQ(Durin::BuildSceneViewRequirements(View, Options).bIsolatedDeferred, bDebug);
		}
	}
}

TEST(FRendererSceneContractTests, MissingContactVisibilityBindsWhite)
{
	using namespace Durin;
	class FTargetAllocator final : public FRDGResourceAllocator
	{
	public:
		void Acquire(const FRDGAllocationRequest& Request, const FRDGResourceBacking*,
			std::shared_ptr<const FRDGAllocationRetirement>, FRDGResourceBacking& Backing, FRDGAllocationStatistics&) override
		{
			auto Desc = FRHITextureCreateDesc::Create("ContactVisibility", Request.TextureDesc.Dimension);
			static_cast<FRHITextureDesc&>(Desc) = Request.TextureDesc;
			Backing.Texture = MakeRefCount<FRHITexture>(Desc);
		}
	} Targets;
	Testing::FVisibilityReadbackContext Backend;
	FRHICommandListExecutor Executor(Backend);
	auto& Commands = Executor.GetImmediateCommandList();
	FRDGBuilder Graph;
	auto Consumer = Graph.AllocParameters<FDeferredDirectionalLightingPassResources>();
	auto White = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2D("White", 1, 1, EPixelFormat::RGBA8_UNORM)
		.SetFlags(ETextureCreateFlags::ShaderResource));
	const auto WhiteRef = Graph.RegisterExternalTexture(White, "White", ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
	const FRDGTextureParameter ReadWhite{WhiteRef, {ERHITextureAspect::Color, 0, 1, 0, 1}};
	const auto WhiteView = Graph.CreateSRV(WhiteRef, ReadWhite.Range);
	Consumer->Visibility = CreateDeferredVisibilityParameters(Graph, nullptr, nullptr, WhiteView);
	Consumer->Composition.AmbientOcclusion = CreateDeferredAOParameters({}, WhiteView);
	auto DepthTexture = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2D("LightingDepth", 1, 1, EPixelFormat::D32)
		.SetFlags(ETextureCreateFlags::ShaderResource));
	const auto Depth = Graph.RegisterExternalTexture(DepthTexture, "LightingDepth", ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
	Consumer->Composition.GBuffer = CreateDeferredGBufferSRVs(Graph, {.Colors = {WhiteRef, WhiteRef, WhiteRef}}, Depth);
	const auto Lighting = Graph.AddPass("Lighting", ERDGPassType::Graphics, Consumer,
		[&](FRHICommandListImmediate&, const auto& P) {
			EXPECT_FALSE(P.Visibility.bContactEnabled);
			ASSERT_EQ(P.Visibility.ContactVisibility, WhiteView);
			ASSERT_TRUE(WhiteView->GetRHI());
			EXPECT_EQ(WhiteView->GetRHI()->GetTexture(), White.GetReference());
		});
	Graph.MarkPassRoot(Lighting);
	Graph.Execute(Commands, &Targets);
	Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
	EXPECT_EQ(Backend.RenderPassBegins, 0u);
}

TEST(FRendererSceneContractTests, ContactShadowRequestRequiresAnEnabledDirectionalShadow)
{
	using namespace Durin;
	FSceneView View;
	FPreparedDirectionalShadow Shadow;
	View.Settings.DirectionalShadow.bEnableContactShadows = true;
	Shadow.View.bEnabled = false;
	EXPECT_FALSE(AnalyzeContactShadowRequest(View, &Shadow, true));
	Shadow.View.bEnabled = true;
	Shadow.View.LightDirection = {0.0, -1.0, 0.0};
	EXPECT_FALSE(AnalyzeContactShadowRequest(View, nullptr, true));
	EXPECT_FALSE(AnalyzeContactShadowRequest(View, &Shadow, false));
	const auto Request = AnalyzeContactShadowRequest(View, &Shadow, true);
	ASSERT_TRUE(Request);
	EXPECT_EQ(Request->LightDirection, Shadow.View.LightDirection);
	View.Settings.DirectionalShadow.bEnableContactShadows = false;
	EXPECT_FALSE(AnalyzeContactShadowRequest(View, &Shadow, true));
}

TEST(FRendererSceneContractTests, FeatureScheduleOrderIsStableAndUnique)
{
	const std::array<std::string_view, 12> Names{
		Durin::DirectionalShadowPassName,
		Durin::GBufferPassName,
		Durin::AmbientOcclusionPassName,
		Durin::ContactShadowVisibilityPassName,
		Durin::VolumetricCloudShadowPassName,
		Durin::DeferredDirectionalLightingPassName,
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

TEST(FRendererSceneContractTests, DirectionalShadowPassAcceptsSharedGPUSceneReads)
{
	using namespace Durin;
	FRDGBuilder Graph;
	Graph.BeginCapture();
	std::array<FRDGBufferRef, 6> Buffers{};
	for (size_t Index = 0; Index < Buffers.size(); ++Index)
	{
		const auto Buffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("ShadowRead", 64, 4,
			EBufferUsageFlags::StructuredBuffer | EBufferUsageFlags::ShaderResource));
		Buffers[Index] = Graph.RegisterExternalBuffer(Buffer, std::format("ShadowRead{}", Index),
			ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
	}
	std::array<FDirectionalShadowPassResources, DirectionalShadowCascadeCount> Resources;
	for (size_t Index = 0; Index < Resources.size(); ++Index)
	{
		auto& Cascade = Resources[Index].InstanceCulling;
		FGPUSceneResourceParameters Scene;
		Scene.GPUScenePrimitiveSceneData = Graph.CreateSRV(Buffers[0], 0, 64);
		Scene.GPUSceneInstanceSceneData = Graph.CreateSRV(Buffers[1], 0, 64);
		Scene.GPUSceneInstancePayloadData = Graph.CreateSRV(Buffers[2], 0, 64);
		Scene.GPUSceneNumAllocatedPrimitives = 10 + uint32(Index);
		Cascade.Scene = Graph.CreateUniformBuffer(Scene);
		Cascade.InstanceIds[Cascade.Direct] = Graph.CreateUniformBuffer(FInstanceIdShaderParameters{Graph.CreateSRV(Buffers[3], 0, 64)});
		// Two distinct dynamic runs remain; the third aliases the direct IDs.
		Cascade.InstanceIds[Cascade.Dynamic] = Graph.CreateUniformBuffer(FInstanceIdShaderParameters{Graph.CreateSRV(Buffers[Index < 2 ? 4 + Index : 3], 0, 64)});
	}
	EXPECT_TRUE(Resources[1].InstanceCulling.Scene->GPUScenePrimitiveSceneData);
	EXPECT_TRUE(Resources[2].InstanceCulling.InstanceIds[FInstanceCullingDrawParams::Dynamic]->GPUSceneInstanceIds);
	for (size_t Index = 0; Index < Resources.size(); ++Index)
		EXPECT_EQ(Resources[Index].InstanceCulling.Scene->GPUSceneNumAllocatedPrimitives, 10u + Index);
	// The same resource must still be declared by every consuming logical pass.
	for (uint32 Cascade = 0; Cascade < Resources.size(); ++Cascade)
	{
		auto Parameters = Graph.AllocParameters<FDirectionalShadowPassResources>();
		Parameters.Get() = Resources[Cascade];
		const auto Pass = Graph.AddPass(std::format("Shadow.Cascade{}", Cascade), ERDGPassType::Graphics, Parameters,
			[](FRHICommandListImmediate&, const FDirectionalShadowPassResources&) {});
		Graph.MarkPassRoot(Pass);
	}
	const auto Compiled = FRDGBuilderTestAccessor::Compile(Graph);
	ASSERT_TRUE(Compiled) << Compiled.error();
	const auto Capture = Graph.Capture();
	auto Fields = Capture.Parameters | std::views::filter(&FRDGParameterCapture::bPresent);
	ASSERT_EQ(std::ranges::distance(Fields), 15);
	for (const auto& Use : Fields)
	{
		EXPECT_EQ(Use.Use, ERDGUse::Read);
		EXPECT_EQ(Use.Access, ERHIAccess::GraphicsShaderRead);
		EXPECT_EQ(Use.BufferSize, 64u);
		EXPECT_EQ(Use.BufferOffset, 0u);
		if (Use.ResourceId < 3)
		{
			constexpr std::array Names{"GPUScenePrimitiveSceneData", "GPUSceneInstanceSceneData", "GPUSceneInstancePayloadData"};
			EXPECT_EQ(Use.ShaderBindingName, Names[Use.ResourceId]);
			EXPECT_EQ(Use.ShaderBindingType, ERHIBindingType::StorageBuffer);
		}
	}
}

TEST(FRendererSceneContractTests, ErrorMaterialUsesCompiledBindingWithoutRoleResources)
{
	const auto& Error = Durin::GetErrorMaterialRenderData();
	ASSERT_TRUE(Error.IsReadyForRendering());
	EXPECT_TRUE(Error.IsError());
	EXPECT_EQ(Error.Representation.GetLayout().Identity, Error.PlanningPassIdentity.ShaderMap.RenderLayout);
	EXPECT_EQ(Error.Representation.GetLayout().Identity.Version, Durin::CompiledMaterialRenderLayoutVersion);
	EXPECT_TRUE(Error.Representation.GetResources().empty());
	EXPECT_TRUE(Error.Representation.GetSamplers().empty());
	EXPECT_EQ(Error.Representation.GetUniformPayload().size(), Durin::MaterialUniformHeaderBytes);
}

namespace
{
	std::vector<Durin::FSceneViewStateId>* GReleasedViewStateIds = nullptr;

	auto ObserveReleasedViewState(Durin::FSceneViewStateId Id) -> void
	{
		if (GReleasedViewStateIds != nullptr)
			GReleasedViewStateIds->push_back(Id);
	}

	class FTestViewStateRenderer final : public Durin::IRendererModule
	{
	public:
		auto StartupModule() -> void override {}
		auto ShutdownModule() -> void override {}
		auto CreateScene() -> Durin::FScenePtr override { return {}; }
		auto CreateViewState() -> Durin::FSceneViewStateOwner override
		{
			++CreateCount;
			return Durin::FSceneViewStateOwnerTestAccess::Make(
				Durin::FSceneViewStateIdAccess::Make(NextId++),
				ObserveReleasedViewState
			);
		}
		auto InvalidateViewState(Durin::FSceneViewStateId) -> void override {}
		auto InvalidateAllViewStates() -> void override {}
		Durin::FMatrix PreparedClip{1.0};
		Durin::FMatrix RenderedClip{1.0};
		uint32 PrepareCount = 0;
		uint32 RenderCount = 0;
		auto RenderViewFamily_RenderThread(Durin::FRHICommandListImmediate&, const Durin::FSceneViewFamily& Family, Durin::FRHITexture*) -> Durin::FSceneViewFamilyResult override
		{
			const auto& View = Family.GetViews().front();
			if (Family.GetViewPreparations)
			{
				Durin::FViewPreparationRequest Request{View, {}};
				Family.GetViewPreparations(std::span(&Request, 1));
				const auto& Preparation = Request.Handle;
				if (Preparation.NeedsPreparation())
				{
					++PrepareCount;
					PreparedClip = View.ViewProjectionMatrix;
					Preparation.Complete_RenderThread(View.UnconstrainedViewRect.Width == 64 ? Durin::ERenderResourcePreparationState::Ready
						: Durin::ERenderResourcePreparationState::Pending);
				}
			}
			++RenderCount;
			RenderedClip = Family.GetViews().front().ViewProjectionMatrix;
			return {.Result = Durin::ERenderViewResult::Success};
		}

		uint64 NextId = 1000;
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

	struct FObservedLight
	{
		bool bPresent = false;
		Durin::FDirectionalLightSceneData Data;
	};

	auto ObserveLight(Durin::FScene& Scene) -> FObservedLight
	{
		auto Result = std::make_shared<FObservedLight>();
		Durin::EnqueueRenderCommand("ObserveLight",
			[&Scene, Result](Durin::FRHICommandListImmediate&) {
				const auto Lights = Scene.GetLightSceneInfos();
				const auto It = std::ranges::find(Lights, Durin::ELightSceneProxyKind::Directional, &Durin::FLightSceneInfo::GetKind);
				Result->bPresent = It != Lights.end();
				if (Result->bPresent)
					Result->Data = (*It)->GetDirectionalProxy().GetData();
			}
		);
		Durin::FlushRenderingCommands();
		return *Result;
	}

	class FRenderingThreadScope final
	{
	public:
		FRenderingThreadScope()
		{
			if (!Durin::GIsGameThreadIdInitialized)
			{
				Durin::GGameThreadId = Durin::FPlatformLTS::GetCurrentThreadId();
				Durin::GIsGameThreadIdInitialized = true;
			}
			if (!Durin::IsTaskSchedulerRunning()) require(Durin::InitializeTaskScheduler(2));
			Durin::InitRenderingThread();
		}
		~FRenderingThreadScope()
		{
			// Scene destruction may enqueue resource cleanup; finish it before closing admission.
			Durin::FlushRenderingCommands();
			Durin::ShutdownRenderingThread();
		}
	};

	class FTrackedStaticMeshSceneProxy final
		: public Durin::FStaticMeshSceneProxy
	{
	public:
		FTrackedStaticMeshSceneProxy(
			const Durin::FStaticMeshRenderData* RenderData,
			std::shared_ptr<std::atomic<bool>> InDestroyed,
			std::shared_ptr<std::atomic<bool>> InDestroyedOnRenderingThread
		)
			: FStaticMeshSceneProxy(RenderData, {})
			, Destroyed(std::move(InDestroyed))
			, DestroyedOnRenderingThread(
				  std::move(InDestroyedOnRenderingThread)
			  )
		{
		}

		~FTrackedStaticMeshSceneProxy() override
		{
			DestroyedOnRenderingThread->store(
				Durin::IsInRenderingThread(), std::memory_order_release
			);
			Destroyed->store(true, std::memory_order_release);
		}

	private:
		std::shared_ptr<std::atomic<bool>> Destroyed;
		std::shared_ptr<std::atomic<bool>> DestroyedOnRenderingThread;
	};

	auto MakePerspectiveProjection() -> Durin::FMatrix
	{
		Durin::FMatrix Projection(0.0);
		Projection[1][0] = 0.5;
		Projection[2][1] = -1.0;
		Projection[0][2] = 11.0 / 10.0;
		Projection[3][2] = -11.0 / 10.0;
		Projection[0][3] = 1.0;
		return Projection;
	}
} // namespace

TEST(FRendererSceneContractTests, CloudInitializationSeparatesShadowAndSpatialNeeds)
{
	using namespace Durin;
	FRenderingThreadScope RenderingThread;
	EnqueueRenderCommand("CheckCloudInitialization", [](FRHICommandListImmediate& Commands) {
		FFullscreenGeometryResources Geometry;
		FVolumetricCloudRenderer Renderer(Geometry);
		FVolumetricCloudShadowRenderer ShadowRenderer(Geometry);
		FSceneView View;
		View.Settings.VolumetricCloud.Quality = EVolumetricCloudQuality::Reference;
		bool bHasMainDirectionalLight = true;
		FPreparedVolumetricCloud Cloud;
		const auto Initialize = [&](bool bDeferred, FViewResourcePreparation& Demand) {
			return PrepareVolumetricCloudResources_RenderThread(Commands,
				{.View = View, .Cloud = &Cloud, .bHasMainDirectionalLight = bHasMainDirectionalLight,
				 .OutputExtent = {16, 8}, .bProductionDeferred = bDeferred},
				Demand, Renderer, ShadowRenderer);
		};

		FViewResourcePreparation Demand;
		const auto ShadowOnly = Initialize(true, Demand);
		ASSERT_TRUE(ShadowOnly.Shadow);
		EXPECT_EQ(ShadowOnly.Shadow->Route, FVolumetricCloudShadowRenderer::ERoute::FactorOne);
		EXPECT_FALSE(ShadowOnly.Spatial);

		const auto Density = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2D(
			"CloudInitializationDensity", 1, 1, EPixelFormat::RGBA8_UNORM));
		Cloud.Textures.BaseDensity = Density.GetReference();
		EXPECT_FALSE(Initialize(true, Demand).Spatial);
		EXPECT_EQ(Demand.Descriptions, ERenderResourcePreparationState::Ready);

		Cloud.Textures.DetailDensity = Density.GetReference();
		FViewResourcePreparation ForwardDemand;
		const auto Forward = Initialize(false, ForwardDemand);
		EXPECT_FALSE(Forward.Shadow);
		EXPECT_FALSE(Forward.Spatial);
		EXPECT_EQ(ForwardDemand.Descriptions, ERenderResourcePreparationState::Ready);
	});
	FlushRenderingCommands();
}

TEST(FRendererSceneContractTests, OwningScenePointerDefersDeletionBehindQueuedCommands)
{
	FRenderingThreadScope RenderingThread;
	struct FBlockedRenderCommandState
	{
		std::mutex Mutex;
		std::condition_variable CV;
		bool bStarted = false;
		bool bContinue = false;
	};
	auto BlockedRenderCommand =
		std::make_shared<FBlockedRenderCommandState>();
	Durin::EnqueueRenderCommand("BlockRenderThread",
		[BlockedRenderCommand](Durin::FRHICommandListImmediate&) {
			std::unique_lock Lock(BlockedRenderCommand->Mutex);
			BlockedRenderCommand->bStarted = true;
			BlockedRenderCommand->CV.notify_all();
			BlockedRenderCommand->CV.wait(Lock, [&] {
				return BlockedRenderCommand->bContinue;
			});
		}
	);
	{
		std::unique_lock Lock(BlockedRenderCommand->Mutex);
		BlockedRenderCommand->CV.wait(Lock, [&] {
			return BlockedRenderCommand->bStarted;
		});
	}

	Durin::FRendererModule RendererModule;
	Durin::FStaticMeshRenderData RenderData;
	RenderData.LocalBounds = Durin::FBox(
		Durin::FVector3(-1.0), Durin::FVector3(1.0)
	);
	auto Destroyed = std::make_shared<std::atomic<bool>>(false);
	auto DestroyedOnRenderingThread =
		std::make_shared<std::atomic<bool>>(false);
	auto ObservedQueuedMutation = std::make_shared<std::atomic<bool>>(false);

	Durin::FScenePtr Scene = RendererModule.CreateScene();
	auto* ConcreteScene = static_cast<Durin::FScene*>(Scene.get());
	Durin::FSceneInterfaceTestAccess::ReplacePrimitiveProxy(*ConcreteScene, Durin::FPrimitiveComponentId(1), std::make_unique<FTrackedStaticMeshSceneProxy>(&RenderData, Destroyed, DestroyedOnRenderingThread), Durin::FMatrix(1.0));
	Durin::EnqueueRenderCommand("ObserveQueuedSceneMutation",
		[ConcreteScene, ObservedQueuedMutation](
			Durin::FRHICommandListImmediate&
		) {
			ObservedQueuedMutation->store(
				ConcreteScene->GetPrimitiveSceneInfos().size() == 1,
				std::memory_order_release
			);
		}
	);

	Durin::FSceneInterfaceTestAccess::ReleaseScene(Scene);
	Durin::FRenderCommandFence Fence;
	Fence.BeginFence();
	{
		std::lock_guard Lock(BlockedRenderCommand->Mutex);
		BlockedRenderCommand->bContinue = true;
	}
	BlockedRenderCommand->CV.notify_all();
	Fence.Wait();

	EXPECT_TRUE(ObservedQueuedMutation->load(std::memory_order_acquire));
	EXPECT_TRUE(Destroyed->load(std::memory_order_acquire));
	EXPECT_TRUE(
		DestroyedOnRenderingThread->load(std::memory_order_acquire)
	);
}

TEST(FRendererSceneContractTests, SceneReleaseRejectsMutationAndSecondRelease)
{
	FRenderingThreadScope RenderingThread;
	EXPECT_DEATH_IF_SUPPORTED({
		auto Scene = Durin::FSceneInterfaceTestAccess::CreateScene();
		Scene->Release();
		Scene->UpdatePrimitiveVisibility(Durin::FPrimitiveComponentId(1), true); }, "");
	EXPECT_DEATH_IF_SUPPORTED({
		auto Scene = Durin::FSceneInterfaceTestAccess::CreateScene();
		Scene->Release();
		Scene->Release(); }, "");
}

TEST(FRendererSceneContractTests, SceneOwnerRequiresExplicitRelease)
{
	FRenderingThreadScope RenderingThread;
	EXPECT_DEATH_IF_SUPPORTED({
		auto Scene = Durin::FSceneInterfaceTestAccess::CreateScene();
		Scene.reset(); }, "");
}

TEST(FRendererSceneContractTests, RendererShutdownRejectsAnActiveScene)
{
	FRenderingThreadScope RenderingThread;
	Durin::FRendererModule Renderer;
	auto Scene = Renderer.CreateScene();
	EXPECT_DEATH_IF_SUPPORTED(Renderer.ShutdownModule(), "");
	Durin::FSceneInterfaceTestAccess::ReleaseScene(Scene);
}

TEST(FRendererSceneContractTests, OcclusionRequiresStrictDepthOnEveryCoveredTile)
{
	using namespace Durin;
	FSceneView View;
	View.ViewRect.Width = View.ViewRect.Height = 64;
	const FBox Bounds({-0.25, -0.25, 0.6}, {0.25, 0.25, 0.7});
	std::array<FVector2f, 16> Tiles;
	Tiles.fill(FVector2f(0.2f));
	EXPECT_TRUE(IsOccludedByDepthTiles(View, Bounds, 64, 64, Tiles));
	Tiles[5].y = 1.f;
	EXPECT_FALSE(IsOccludedByDepthTiles(View, Bounds, 64, 64, Tiles));
	Tiles.fill(FVector2f(0.6f));
	EXPECT_FALSE(IsOccludedByDepthTiles(View, Bounds, 64, 64, Tiles));
	View.DepthConvention = ESceneDepthConvention::ReversedZ;
	Tiles.fill(FVector2f(0.8f));
	EXPECT_TRUE(IsOccludedByDepthTiles(View, Bounds, 64, 64, Tiles));
	Tiles[10].x = 0.f;
	EXPECT_FALSE(IsOccludedByDepthTiles(View, Bounds, 64, 64, Tiles));
	Tiles.fill(FVector2f(0.8f));
	EXPECT_FALSE(IsOccludedByDepthTiles(View, FBox({0.0, 0.0, -0.1}, {0.2, 0.2, 0.1}), 64, 64, Tiles));
	EXPECT_FALSE(IsOccludedByDepthTiles(View, Bounds, 64, 64, {}));
}

TEST(FRendererSceneContractTests, PerspectiveOcclusionKeepsThinExposedAndNearClippedBounds)
{
	using namespace Durin;
	FSceneView View;
	View.ViewRect.Width = View.ViewRect.Height = 64;
	// Positive-Z perspective with near=1, far=10. The thin box straddles a tile edge.
	for (const bool Reversed : {false, true})
	{
		SCOPED_TRACE(Reversed);
		View.DepthConvention = Reversed ? ESceneDepthConvention::ReversedZ : ESceneDepthConvention::ForwardZ;
		View.ProjectionMatrix = FMatrix(1);
		View.ProjectionMatrix[2][2] = Reversed ? -1.0 / 9 : 10.0 / 9;
		View.ProjectionMatrix[3][2] = Reversed ? 10.0 / 9 : -10.0 / 9;
		View.ProjectionMatrix[2][3] = 1;
		View.ProjectionMatrix[3][3] = 0;
		View.ViewProjectionMatrix = View.ProjectionMatrix;
		std::array<FVector2f, 16> Tiles;
		Tiles.fill(FVector2f(0.5f));
		const FBox Thin({-0.001, -0.2, 4.0}, {0.001, 0.2, 4.0});
		EXPECT_TRUE(IsOccludedByDepthTiles(View, Thin, 64, 64, Tiles));
		EXPECT_FALSE(IsOccludedByDepthTiles(View, FBox({-0.2, -0.2, 0.9}, {0.2, 0.2, 4}), 64, 64, Tiles));
		EXPECT_FALSE(IsOccludedByDepthTiles(View, FBox({-0.2, -0.2, -1}, {0.2, 0.2, 4}), 64, 64, Tiles));
		Tiles[5] = FVector2f(Reversed ? 0.f : 1.f);
		EXPECT_FALSE(IsOccludedByDepthTiles(View, Thin, 64, 64, Tiles));
	}
}

TEST(FRendererSceneContractTests, ViewStateIdentityIsOpaqueUniqueAndMoveOwned)
{
	std::vector<Durin::FSceneViewStateId> Released;
	GReleasedViewStateIds = &Released;
	const Durin::FSceneViewStateId FirstId =
		Durin::FSceneViewStateIdAccess::Make(1);
	const Durin::FSceneViewStateId SecondId =
		Durin::FSceneViewStateIdAccess::Make(2);
	Durin::FSceneViewStateOwner First =
		Durin::FSceneViewStateOwnerTestAccess::Make(
			FirstId, ObserveReleasedViewState
		);
	Durin::FSceneViewStateOwner Second =
		Durin::FSceneViewStateOwnerTestAccess::Make(
			SecondId, ObserveReleasedViewState
		);
	ASSERT_TRUE(First);
	ASSERT_TRUE(Second);
	EXPECT_NE(First.GetId(), Second.GetId());
	Durin::FSceneViewStateOwner Moved = std::move(First);
	EXPECT_FALSE(First);
	EXPECT_EQ(Moved.GetId(), FirstId);
	Moved.Reset();
	Second.Reset();
	GReleasedViewStateIds = nullptr;
	ASSERT_EQ(Released.size(), 2u);
	EXPECT_EQ(Released[0], FirstId);
	EXPECT_EQ(Released[1], SecondId);
}

TEST(FRendererSceneContractTests, ViewStateIdsSurviveRendererRestartWithoutReuseAndLeakedOwnersBecomeInert)
{
	FRenderingThreadScope RenderingThread;
	Durin::FSceneViewStateOwner LeakedOwner;
	Durin::FSceneViewStateId FirstId;
	{
		Durin::FRendererModule FirstRenderer;
		Durin::FModuleTestHarness FirstLifecycle("ViewStateRestartFirst");
		FirstLifecycle.Start(FirstRenderer);
		LeakedOwner = FirstRenderer.CreateViewState();
		ASSERT_TRUE(LeakedOwner);
		FirstId = LeakedOwner.GetId();
		Durin::FlushRenderingCommands();
		FirstLifecycle.Shutdown();
	}
	// The shutdown audit removed the private route, so late public release is safe.
	LeakedOwner.Reset();
	Durin::FlushRenderingCommands();

	Durin::FRendererModule SecondRenderer;
	Durin::FModuleTestHarness SecondLifecycle("ViewStateRestartSecond");
	SecondLifecycle.Start(SecondRenderer);
	Durin::FSceneViewStateOwner SecondOwner =
		SecondRenderer.CreateViewState();
	ASSERT_TRUE(SecondOwner);
	EXPECT_NE(SecondOwner.GetId(), FirstId);
	SecondOwner.Reset();
	Durin::FlushRenderingCommands();
	SecondLifecycle.Shutdown();
}

TEST(FRendererSceneContractTests, ViewStateTransactionsPreserveLastSuccessfulFittedMetadata)
{
	FRenderingThreadScope RenderingThread;
	auto Result = std::make_shared<std::vector<Durin::FSceneViewTemporalContext>>();
	auto HistoryPolicies = std::make_shared<std::vector<uint64>>();
	Durin::EnqueueRenderCommand("ExerciseViewStateTransactions",
		[Result, HistoryPolicies](Durin::FRHICommandListImmediate&) {
			Durin::FSceneViewStateRegistry Registry;
			const Durin::FSceneViewStateId FirstId =
				Durin::FSceneViewStateIdAccess::Make(101);
			const Durin::FSceneViewStateId SecondId =
				Durin::FSceneViewStateIdAccess::Make(102);
			EXPECT_TRUE(Registry.Add(FirstId));
			EXPECT_FALSE(Registry.Add(FirstId));
			EXPECT_TRUE(Registry.Add(SecondId));
			Durin::FSceneViewState* State = Registry.Find(FirstId);
			ASSERT_NE(State, nullptr);

			Durin::FSceneView View;
			View.ViewRect.Width = 640;
			View.ViewRect.Height = 360;
			Durin::FSceneViewTemporalMetadata First =
				Durin::BuildSceneViewTemporalMetadata(
					View, nullptr, 640, 360
				);
			Result->push_back(State->GetVolumetricCloudHistory().Begin(First, 1, false));
			State->GetVolumetricCloudHistory().SetPendingClear(11, 1);
			State->GetVolumetricCloudHistory().Commit();
			HistoryPolicies->push_back(
				State->GetVolumetricCloudHistory().CommittedPolicyKey
			);

			Durin::FSceneViewTemporalMetadata Moved = First;
			Moved.ViewProjectionMatrix[3][0] = 5.0;
			Result->push_back(State->GetVolumetricCloudHistory().Begin(Moved, 2, false));
			State->GetVolumetricCloudHistory().SetPendingClear(22, 1);
			State->GetVolumetricCloudHistory().Abort();
			HistoryPolicies->push_back(
				State->GetVolumetricCloudHistory().CommittedPolicyKey
			);

			Result->push_back(State->GetVolumetricCloudHistory().Begin(Moved, 3, false));
			State->GetVolumetricCloudHistory().SetPendingClear(33, 1);
			State->GetVolumetricCloudHistory().Commit();
			HistoryPolicies->push_back(
				State->GetVolumetricCloudHistory().CommittedPolicyKey
			);

			(void)State->GetVolumetricCloudHistory().Begin(Moved, 4, false);
			State->GetVolumetricCloudHistory().Commit();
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

			EXPECT_TRUE(Registry.Remove(SecondId));
			EXPECT_FALSE(Registry.Remove(SecondId));
			EXPECT_EQ(Registry.ReleaseAll(), 1u);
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

TEST(FRendererSceneContractTests, VolumetricCloudHistoryPublishesIndependentlyAndAbortsOnlyUnfinishedCandidates)
{
	FRenderingThreadScope RenderingThread;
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
			State.GetVolumetricCloudHistory().SetPendingClear(11, 101);
			State.GetVolumetricCloudHistory().Commit();
			Observed->push_back(State.GetVolumetricCloudHistory().CommittedPolicyKey);

			(void)State.GetVolumetricCloudHistory().Begin(Metadata, 2, false);
			State.GetVolumetricCloudHistory().SetPendingClear(22, 202);
			State.GetVolumetricCloudHistory().Abort();
			Observed->push_back(State.GetVolumetricCloudHistory().CommittedPolicyKey);
			Observed->push_back(State.GetVolumetricCloudHistory().CommittedCloudKey);

			(void)State.GetVolumetricCloudHistory().Begin(Metadata, 3, false);
			State.GetVolumetricCloudHistory().SetPendingClear(33, 303);
			State.GetVolumetricCloudHistory().Commit();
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
			State.GetVolumetricCloudHistory().Commit();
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

TEST(FRendererSceneContractTests, CloudHistoryKeepsPublishedCameraAfterOuterFailureAndUsesRenderFrameAge)
{
	FRenderingThreadScope RenderingThread;
	Durin::EnqueueRenderCommand("ExerciseCloudHistoryAge",
		[](Durin::FRHICommandListImmediate&) {
			Durin::FVolumetricCloudViewHistory History;
			Durin::FSceneViewTemporalMetadata First;
			First.OutputWidth = 640;
			First.OutputHeight = 360;
			(void)History.Begin(First, 10, false);
			History.SetPendingClear(11, 101);
			History.Commit();

			auto Moved = First;
			Moved.ViewProjectionMatrix[3][0] = 5.0;
			(void)History.Begin(Moved, 11, false);
			History.SetPendingClear(22, 202);
			History.Commit();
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
			History.Commit();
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

TEST(FRendererSceneContractTests, ViewExtensionsSelectOnceAndRetainOnlySubmittedFamilies)
{
	using namespace Durin;
	FRenderingThreadScope Threads;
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

TEST(FRendererSceneContractTests, SceneViewportsOwnIsolatedOptInStateAndConsumeCutsOnce)
{
	std::vector<Durin::FSceneViewStateId> Released;
	GReleasedViewStateIds = &Released;
	FTestViewStateRenderer Renderer;
	{
		auto Main = Durin::FSceneViewport::CreateOffscreen(nullptr);
		auto Auxiliary = Durin::FSceneViewport::CreateOffscreen(nullptr);
		Main->InitializeViewState(&Renderer);
		Main->InitializeViewState(&Renderer);
		Auxiliary->InitializeViewState(&Renderer);
		EXPECT_EQ(Renderer.CreateCount, 2u);
		EXPECT_TRUE(Main->GetViewStateId().IsValid());
		EXPECT_TRUE(Auxiliary->GetViewStateId().IsValid());
		EXPECT_NE(Main->GetViewStateId(), Auxiliary->GetViewStateId());
		EXPECT_TRUE(Main->ConsumeHistoryReset());
		EXPECT_FALSE(Main->ConsumeHistoryReset());
		Main->RequestHistoryReset();
		EXPECT_TRUE(Main->ConsumeHistoryReset());
		EXPECT_TRUE(Auxiliary->ConsumeHistoryReset());
	}
	GReleasedViewStateIds = nullptr;
	EXPECT_EQ(Released.size(), 2u);
}

TEST(FRendererSceneContractTests, ViewStateReportsEveryFrozenDiscontinuityCause)
{
	FRenderingThreadScope RenderingThread;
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
			State.GetVolumetricCloudHistory().SetPendingClear(0, 0);
			State.GetVolumetricCloudHistory().Commit();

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
			Candidate.DepthConvention =
				Durin::ESceneDepthConvention::ReversedZ;
			ObserveAbort(Candidate, 5);
			State.Invalidate(
				Durin::ESceneViewDiscontinuity::DeviceInvalidation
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
		Durin::ESceneViewDiscontinuity::DepthConventionChange,
		Durin::ESceneViewDiscontinuity::DeviceInvalidation,
		Durin::ESceneViewDiscontinuity::DeviceInvalidation,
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

TEST(FRendererSceneContractTests, GPUVisibilityQueryRetainsCompletedCountsForMultipleObservers)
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

TEST(FRendererSceneContractTests, GPUVisibilityQueryRejectsMalformedCapacityAndIdentityWithoutPublishingCounts)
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
	Testing::PublishVisibilityReadback(Canceled, {}, false, true);
	EXPECT_EQ(Canceled.GetState(), ERHIGPUReadbackState::Canceled);
	EXPECT_FALSE(Canceled.GetCounts());
	FGPUCullingVisibilityQuery Failed(64, Expected);
	Testing::PublishVisibilityReadback(Failed, {}, true);
	EXPECT_EQ(Failed.GetState(), ERHIGPUReadbackState::Failed);
	EXPECT_FALSE(Failed.GetCounts());
}

TEST(FRendererSceneContractTests, StaticMeshTelemetryFollowsRequestedOutputs)
{
	using namespace Durin;
	FSceneRenderPlan Prepared;
	Prepared.Receiver.StaticMeshes.PreparedLocalPrimitives = 3;
	Prepared.Receiver.StaticMeshes.PreparedSplinePrimitives = 1;
	Prepared.Receiver.StaticMeshes.SelectedTriangles = 17;
	Prepared.Receiver.StaticMeshes.PreparedSplineTriangles = 5;
	FViewInfo RenderView;
	auto& Resolved = RenderView.Resolved.Scene;
	Resolved.Receiver.StaticMeshes.Observations.NativeDrawSubmissions = 4;
	Resolved.Receiver.StaticMeshes.Observations.RejectedDraws = 2;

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

TEST(FRendererSceneContractTests, SceneRenderGraphInspectionPublishesOwningSnapshot)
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

TEST(FRendererSceneContractTests, ViewSettingsDefaultToProductionVisibilityAndLOD)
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

TEST(FRendererSceneContractTests, ViewRenderOptionsDefaultToSafeProductionScheduling)
{
	const Durin::FSceneViewRenderOptions Options;
	EXPECT_FALSE(Options.bEnableAsyncCompute);
}

TEST(FRendererSceneContractTests, ViewStatisticsDefaultToAnEmptyBoundedSummary)
{
	const Durin::FSceneViewStatistics Statistics;
	EXPECT_EQ(Statistics.Visibility.SubmittedPrimitives, 0u);
	EXPECT_EQ(Statistics.Visibility.VisiblePrimitives, 0u);
	EXPECT_EQ(Statistics.Summary.Triangles, 0u);
	EXPECT_EQ(Statistics.Summary.DrawCalls, 0u);
	EXPECT_FALSE(Statistics.Shadow.bEnabled);
	EXPECT_EQ(Statistics.Shadow.ContactRoute, Durin::EContactShadowExecutionRoute::None);
	EXPECT_EQ(Statistics.VolumetricCloud.Quality, Durin::EVolumetricCloudQuality::High);
	EXPECT_EQ(Statistics.VolumetricCloud.Route, Durin::EVolumetricCloudExecutionRoute::None);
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

TEST(FRendererSceneContractTests, ViewStatisticsPreserveStableMetricSemantics)
{
	Durin::FSceneRenderTelemetry SceneTelemetry;
	auto& Telemetry = SceneTelemetry.View;
	Durin::FSceneRenderPlan Prepared;
	Durin::FViewInfo RenderView;
	auto& Resolved = RenderView.Resolved.Scene;
	Telemetry.Visibility.SubmittedPrimitives = 13;
	Telemetry.Visibility.VisiblePrimitives = 8;
	Prepared.Receiver.StaticMeshes.PreparedLocalPrimitives = 4;
	Prepared.Receiver.StaticMeshes.PreparedSplinePrimitives = 1;
	Prepared.Receiver.StaticMeshes.SelectedTriangles = 120;
	Prepared.Receiver.StaticMeshes.PreparedSplineTriangles = 20;
	Telemetry.DirectionalShadow.ShadowPreparedTriangles = 500;
	Telemetry.StaticMesh.StaticMeshSuccessfulDraws = 64;
	Resolved.Receiver.StaticMeshes.Observations.NativeDrawSubmissions = 2;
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
	Telemetry.DirectionalShadow.ShadowCascadeCount = 3;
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
	EXPECT_EQ(Statistics.StaticMesh.Primitives, 4u);
	EXPECT_EQ(Statistics.SplineMesh.Primitives, 1u);
	EXPECT_EQ(Statistics.StaticMesh.Triangles, 100u);
	EXPECT_EQ(Statistics.SplineMesh.Triangles, 20u);
	EXPECT_EQ(Statistics.Summary.Triangles, 120u);
	EXPECT_EQ(Statistics.Shadow.Triangles, 500u);
	EXPECT_EQ(Statistics.StaticMesh.DrawCalls, 2u);
	EXPECT_EQ(Statistics.Shadow.DrawCalls, 3u);
	EXPECT_TRUE(Statistics.Shadow.bEnabled);
	EXPECT_EQ(Statistics.Shadow.Cascades, 3u);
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

TEST(FRendererSceneContractTests, SceneViewportStatisticsAreCoherentAndIsolated)
{
	FRenderingThreadScope RenderingThread;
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

TEST(FRendererSceneContractTests, SceneViewportStatisticsPublishDuringConcurrentReads)
{
	FRenderingThreadScope RenderingThread;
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

TEST(FRendererSceneContractTests, SceneViewportRenderGraphCaptureIsExplicitAndIsolated)
{
	FRenderingThreadScope RenderingThread;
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

TEST(FRendererSceneContractTests, DirectionalShadowCandidatesStartFromSceneAndKeepRelevantOffCameraCasters)
{
	Durin::FStaticMeshRenderData RenderData;
	FRenderingThreadScope RenderingThread;
	Durin::FSceneTestOwner SceneOwner;
	Durin::FScene& Scene = *SceneOwner;
	RenderData.LocalBounds = Durin::FBox(
		Durin::FVector3(-0.25), Durin::FVector3(0.25)
	);
	auto Add = [&](uint64 Id, const Durin::FVector3& Position) {
		Durin::FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, Durin::FPrimitiveComponentId(Id), std::make_unique<Durin::FStaticMeshSceneProxy>(&RenderData, std::vector<Durin::FMaterialRenderProxyRef>{}), Durin::Math::TranslationMatrix(Position));
	};
	Add(1, {3.0, 0.0, 0.0});
	Add(2, {3.0, 10.0, 0.0});
	Add(3, {3.0, 1000.0, 0.0});
	Durin::FlushRenderingCommands();
	Durin::FSceneView View;
	View.ProjectionMatrix = MakePerspectiveProjection();
	View.ViewProjectionMatrix = View.ProjectionMatrix;
	View.Settings.DirectionalShadow.Candidate =
		Durin::EDirectionalShadowCandidate::SingleMap;
	View.ViewRect.Width = 1920;
	View.ViewRect.Height = 1080;
	const Durin::FSceneVisibilityResult Camera =
		Durin::PrepareSceneVisibility(Scene, View);
	ASSERT_EQ(Camera.SceneInfos.size(), 1u);
	EXPECT_EQ(Camera.SceneInfos.front()->GetId().Value, 1u);

	Durin::FDirectionalLightSceneData Light;
	Light.Direction = {0.0, 0.0, -1.0};
	Light.Intensity = 1.0f;
	Durin::FPreparedDirectionalShadowView Shadow;
	View.FeatureLevel = Durin::ERHIFeatureLevel::ES3_1;
	ASSERT_TRUE(Durin::TryPrepareDirectionalShadowView(
		View, Durin::FLightComponentId(8), Light, Shadow
	));
	EXPECT_EQ(Shadow.Cascades[0].CasterView.GetFeatureLevel(), View.GetFeatureLevel());
	const Durin::FDirectionalShadowCasterTable Table =
		Durin::PrepareDirectionalShadowCasterTable(Scene, Shadow);
	const Durin::FDirectionalShadowCasterCandidates& Casters = Table.Cascades[0];
	ASSERT_EQ(Casters.SceneInfos.size(), 2u);
	EXPECT_EQ(Casters.SceneInfos[0]->GetId().Value, 1u);
	EXPECT_EQ(Casters.SceneInfos[1]->GetId().Value, 2u);
	EXPECT_EQ(Casters.Culled, 1u);
	const Durin::FDirectionalShadowCasterTable ComparisonTable =
		Durin::PrepareDirectionalShadowCasterTable(Scene, Shadow, true);
	const Durin::FDirectionalShadowCasterCandidates& Comparison =
		ComparisonTable.Cascades[0];
	EXPECT_EQ(Comparison.SceneInfos.size(), 3u);
	EXPECT_EQ(Table.SceneTraversals, 1u);
	EXPECT_EQ(Table.UniqueSubmitted, 3u);
	EXPECT_EQ(Table.CascadeClassificationTests, 3u);
	EXPECT_EQ(Table.MembershipPopcount, 2u);
}

TEST(FRendererSceneContractTests, DirectionalShadowCasterTableBuildsZeroThroughAllCascadeMasksOnce)
{
	Durin::FStaticMeshRenderData RenderData;
	FRenderingThreadScope RenderingThread;
	Durin::FSceneTestOwner SceneOwner;
	Durin::FScene& Scene = *SceneOwner;
	RenderData.LocalBounds = Durin::FBox(
		Durin::FVector3(-0.05), Durin::FVector3(0.05)
	);
	for (const auto [Id, X] : std::array{
			 std::pair<uint64, double>{1u, 0.0},
			 std::pair<uint64, double>{2u, 1.5},
			 std::pair<uint64, double>{3u, 2.5},
			 std::pair<uint64, double>{4u, 10.0}
		 })
	{
		Durin::FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, Durin::FPrimitiveComponentId(Id), std::make_unique<Durin::FStaticMeshSceneProxy>(&RenderData, std::vector<Durin::FMaterialRenderProxyRef>{}), Durin::Math::TranslationMatrix(Durin::FVector3(X, 0.0, 0.0)));
	}
	Durin::FlushRenderingCommands();

	Durin::FPreparedDirectionalShadowView Shadow;
	Shadow.bEnabled = true;
	Shadow.CascadeCount = Durin::DirectionalShadowCascadeCount;
	for (uint32 CascadeIndex = 0;
		 CascadeIndex < Shadow.CascadeCount; ++CascadeIndex)
	{
		auto& Cascade = Shadow.Cascades[CascadeIndex];
		Cascade.bEnabled = true;
		Cascade.CasterVolume.Right = {1.0, 0.0, 0.0};
		Cascade.CasterVolume.Up = {0.0, 1.0, 0.0};
		Cascade.CasterVolume.Forward = {0.0, 0.0, 1.0};
		const double Extent = static_cast<double>(CascadeIndex + 1);
		Cascade.CasterVolume.Minimum = {-Extent, -Extent, -Extent};
		Cascade.CasterVolume.Maximum = {Extent, Extent, Extent};
	}
	const Durin::FDirectionalShadowCasterTable Table =
		Durin::PrepareDirectionalShadowCasterTable(Scene, Shadow);
	ASSERT_EQ(Table.Records.size(), 4u);
	std::array<uint8, 4> Masks{};
	for (const Durin::FDirectionalShadowCasterRecord& Record : Table.Records)
	{
		ASSERT_NE(Record.SceneInfo, nullptr);
		Masks[Record.SceneInfo->GetId().Value - 1] = Record.CascadeMask;
	}
	EXPECT_EQ(Masks[0], 0b111u);
	EXPECT_EQ(Masks[1], 0b110u);
	EXPECT_EQ(Masks[2], 0b100u);
	EXPECT_EQ(Masks[3], 0u);
	EXPECT_EQ(Table.SceneTraversals, 1u);
	EXPECT_EQ(Table.CascadeClassificationTests, 12u);
	EXPECT_EQ(Table.MembershipPopcount, 6u);
	EXPECT_EQ(Table.Cascades[0].SceneInfos.size(), 1u);
	EXPECT_EQ(Table.Cascades[1].SceneInfos.size(), 2u);
	EXPECT_EQ(Table.Cascades[2].SceneInfos.size(), 3u);
}

TEST(FRendererSceneContractTests, PrimitiveMembershipOwnsClassificationBoundsAndFifoLifetime)
{
	Durin::FStaticMeshRenderData RenderData;
	FRenderingThreadScope RenderingThread;
	Durin::FSceneTestOwner SceneOwner;
	Durin::FScene& Scene = *SceneOwner;
	RenderData.LocalBounds = Durin::FBox(
		Durin::FVector3(-1.0, -2.0, -3.0),
		Durin::FVector3(1.0, 2.0, 3.0)
	);
	const Durin::FPrimitiveComponentId Id(41);
	const Durin::FMatrix InitialTransform = Durin::Math::TranslationMatrix(
		Durin::FVector3(10.0, 20.0, 30.0)
	);

	Durin::FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, Id, std::make_unique<Durin::FStaticMeshSceneProxy>(&RenderData, std::vector<Durin::FMaterialRenderProxyRef>{}), InitialTransform);
	Durin::FlushRenderingCommands();
	ASSERT_EQ(Scene.GetPrimitiveSceneInfos().size(), 1u);
	ASSERT_EQ(Scene.GetPrimitiveSceneInfos().size(), 1u);
	const Durin::FPrimitiveSceneInfo* Info = Scene.GetPrimitiveSceneInfos().front();
	EXPECT_EQ(Info->GetId(), Id);
	EXPECT_TRUE(Info->GetLocalBounds().bIsValid);
	EXPECT_EQ(Info->GetWorldBounds().Min, Durin::FVector3(9.0, 18.0, 27.0));
	EXPECT_EQ(Info->GetWorldBounds().Max, Durin::FVector3(11.0, 22.0, 33.0));
	Scene.UpdatePrimitiveVisibility(Id, false);
	Durin::FlushRenderingCommands();
	EXPECT_FALSE(Info->IsVisible());
	Scene.UpdatePrimitiveVisibility(Id, true);
	Durin::FlushRenderingCommands();
	EXPECT_TRUE(Info->IsVisible());
	Scene.UpdatePrimitiveTransform(
		Id,
		Durin::Math::ScaleMatrix(Durin::FVector3(-2.0, 3.0, 0.5))
	);
	Durin::FlushRenderingCommands();
	EXPECT_EQ(Info->GetWorldBounds().Min, Durin::FVector3(-2.0, -6.0, -1.5));
	EXPECT_EQ(Info->GetWorldBounds().Max, Durin::FVector3(2.0, 6.0, 1.5));

	Durin::FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, Id, nullptr, Durin::FMatrix(1.0));
	Durin::FlushRenderingCommands();
	EXPECT_EQ(Scene.GetPrimitiveSceneInfos().size(), 1u);

	Durin::FSceneInterfaceTestAccess::RemovePrimitiveProxy(Scene, Id);
	Scene.UpdatePrimitiveTransform(Id, Durin::FMatrix(2.0));
	Durin::FlushRenderingCommands();
	EXPECT_TRUE(Scene.GetPrimitiveSceneInfos().empty());

	Durin::FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, Id, std::make_unique<Durin::FStaticMeshSceneProxy>(&RenderData, std::vector<Durin::FMaterialRenderProxyRef>{}), Durin::FMatrix(1.0));
	Durin::FlushRenderingCommands();
	EXPECT_EQ(Scene.GetPrimitiveSceneInfos().size(), 1u);
}

TEST(FRendererSceneContractTests, VisibilityClassifiesOnceAndKeepsFallbacksVisible)
{
	Durin::FStaticMeshRenderData ValidRenderData, InvalidBoundsRenderData;
	FRenderingThreadScope RenderingThread;
	Durin::FSceneTestOwner SceneOwner;
	Durin::FScene& Scene = *SceneOwner;
	ValidRenderData.LocalBounds = Durin::FBox(
		Durin::FVector3(-0.5), Durin::FVector3(0.5)
	);

	auto AddStaticMesh = [&](uint64 Id, const Durin::FVector3& Location,
							 bool bVisible, const Durin::FStaticMeshRenderData* RenderData) {
		Durin::FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, Durin::FPrimitiveComponentId(Id), std::make_unique<Durin::FStaticMeshSceneProxy>(RenderData, std::vector<Durin::FMaterialRenderProxyRef>{}), Durin::Math::TranslationMatrix(Location), bVisible);
	};
	AddStaticMesh(1, {3.0, 0.0, 0.0}, true, &ValidRenderData);
	AddStaticMesh(2, {3.0, 0.0, 0.0}, false, &ValidRenderData);
	AddStaticMesh(3, {3.0, 20.0, 0.0}, true, &ValidRenderData);
	AddStaticMesh(4, {3.0, 0.0, 0.0}, true, &InvalidBoundsRenderData);
	Durin::FlushRenderingCommands();

	Durin::FSceneView View;
	View.ProjectionMatrix = MakePerspectiveProjection();
	View.ViewProjectionMatrix = View.ProjectionMatrix;
	Durin::FSceneVisibilityResult Visibility;
	Durin::PrepareSceneVisibility(Scene, View, Visibility, true);
	EXPECT_EQ(Visibility.PrimitiveRecords.size(), 4u);
	EXPECT_EQ(Visibility.Counts.SubmittedPrimitives, 4u);
	EXPECT_EQ(Visibility.Counts.HiddenPrimitives, 1u);
	EXPECT_EQ(Visibility.Counts.FrustumCulledPrimitives, 1u);
	EXPECT_EQ(Visibility.Counts.InvalidBoundsFallbacks, 1u);
	EXPECT_EQ(Visibility.Counts.InvalidViewFallbacks, 0u);
	EXPECT_EQ(Visibility.SceneInfos.size(), 2u);
	const auto CandidateCapacity = Visibility.SceneInfos.capacity();
	Durin::PrepareSceneVisibility(Scene, View, Visibility);
	EXPECT_TRUE(Visibility.PrimitiveRecords.empty());
	EXPECT_EQ(Visibility.SceneInfos.size(), 2u);
	EXPECT_EQ(Visibility.SceneInfos.capacity(), CandidateCapacity);
	EXPECT_EQ(Visibility.Counts.SubmittedPrimitives, 4u);

	View.Settings.Mode.VisibilityMode =
		Durin::EViewVisibilityMode::FrustumCullingDisabled;
	const Durin::FSceneVisibilityResult Disabled =
		Durin::PrepareSceneVisibility(Scene, View);
	EXPECT_EQ(Disabled.Counts.HiddenPrimitives, 1u);
	EXPECT_EQ(Disabled.Counts.FrustumCulledPrimitives, 0u);
	EXPECT_EQ(Disabled.SceneInfos.size(), 3u);
	EXPECT_TRUE(Disabled.PrimitiveRecords.empty());
	EXPECT_EQ(Disabled.PrimitiveRecords.capacity(), 0u);

	View.Settings.Mode.VisibilityMode = Durin::EViewVisibilityMode::Normal;
	View.ProjectionMatrix[0][0] =
		std::numeric_limits<double>::quiet_NaN();
	const Durin::FSceneVisibilityResult InvalidView =
		Durin::PrepareSceneVisibility(Scene, View);
	EXPECT_EQ(InvalidView.Counts.HiddenPrimitives, 1u);
	EXPECT_EQ(InvalidView.Counts.InvalidViewFallbacks, 3u);
	EXPECT_EQ(InvalidView.SceneInfos.size(), 3u);
}

TEST(FRendererSceneContractTests, VisibilityPolicyAndSequentialViewsAreIndependent)
{
	Durin::FStaticMeshRenderData RenderData;
	FRenderingThreadScope RenderingThread;
	Durin::FSceneTestOwner SceneOwner;
	Durin::FScene& Scene = *SceneOwner;
	RenderData.LocalBounds = Durin::FBox(
		Durin::FVector3(-0.5), Durin::FVector3(0.5)
	);
	Durin::FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, Durin::FPrimitiveComponentId(9), std::make_unique<Durin::FStaticMeshSceneProxy>(&RenderData, std::vector<Durin::FMaterialRenderProxyRef>{}), Durin::Math::TranslationMatrix(Durin::FVector3(3.0, 0.0, 0.0)));
	Durin::FlushRenderingCommands();

	Durin::FSceneView MainView;
	MainView.ProjectionMatrix = MakePerspectiveProjection();
	MainView.ViewProjectionMatrix = MainView.ProjectionMatrix;
	Durin::FSceneView AuxiliaryView = MainView;
	AuxiliaryView.ViewProjectionMatrix = AuxiliaryView.ProjectionMatrix
										 * Durin::Math::TranslationMatrix(Durin::FVector3(0.0, -20.0, 0.0));

	Durin::FSceneVisibilityResult Scratch;
	Durin::PrepareSceneVisibility(Scene, AuxiliaryView, Scratch);
	EXPECT_TRUE(Scratch.SceneInfos.empty());
	EXPECT_EQ(Scratch.SceneInfos.capacity(), 0u);
	Durin::PrepareSceneVisibility(Scene, MainView, Scratch, true);
	ASSERT_EQ(Scratch.SceneInfos.size(), 1u);
	ASSERT_EQ(Scratch.PrimitiveRecords.size(), 1u);
	const auto* CandidateStorage = Scratch.SceneInfos.data();
	Durin::PrepareSceneVisibility(Scene, AuxiliaryView, Scratch);
	EXPECT_TRUE(Scratch.SceneInfos.empty());
	EXPECT_TRUE(Scratch.PrimitiveRecords.empty());
	Durin::PrepareSceneVisibility(Scene, MainView, Scratch);
	ASSERT_EQ(Scratch.SceneInfos.size(), 1u);
	EXPECT_EQ(Scratch.SceneInfos.data(), CandidateStorage);
	EXPECT_EQ(Scratch.SceneInfos.front()->GetId(), Durin::FPrimitiveComponentId(9));
	EXPECT_EQ(
		Durin::PrepareSceneVisibility(Scene, MainView)
			.SceneInfos.size(),
		1u
	);
	EXPECT_TRUE(
		Durin::PrepareSceneVisibility(Scene, AuxiliaryView)
			.SceneInfos.empty()
	);
	EXPECT_EQ(
		Durin::PrepareSceneVisibility(Scene, MainView)
			.SceneInfos.size(),
		1u
	);

	Durin::FSceneView SubmittedView = MainView;
	SubmittedView.Settings.Mode.VisibilityMode =
		Durin::EViewVisibilityMode::FrustumCullingDisabled;
	auto ObservedMode = std::make_shared<Durin::EViewVisibilityMode>(
		Durin::EViewVisibilityMode::Normal
	);
	Durin::EnqueueRenderCommand("ObserveVisibilityPolicy",
		[ViewSnapshot = SubmittedView, ObservedMode](
			Durin::FRHICommandListImmediate&
		) {
			*ObservedMode = ViewSnapshot.Settings.Mode.VisibilityMode;
		}
	);
	SubmittedView.Settings.Mode.VisibilityMode = Durin::EViewVisibilityMode::Normal;
	Durin::FlushRenderingCommands();
	EXPECT_EQ(
		*ObservedMode,
		Durin::EViewVisibilityMode::FrustumCullingDisabled
	);
}

TEST(FRendererSceneContractTests, DirectionalLightProxyOutlivesPublisherAndUsesFifoRetirement)
{
	FRenderingThreadScope RenderingThread;
	Durin::FSceneTestOwner SceneOwner;
	Durin::FScene& Scene = *SceneOwner;
	const Durin::FLightComponentId Id(7);
	Durin::FLightSceneProxy* FirstToken = nullptr;
	{
		Durin::FDirectionalLightSceneData Data;
		Data.Intensity = 2.0f;
		FirstToken = PublishLightForTest<Durin::FDirectionalLightSceneProxy>(
			Scene, Id, Data
		);
	}
	Durin::FlushRenderingCommands();
	FObservedLight Observed = ObserveLight(Scene);
	ASSERT_TRUE(Observed.bPresent);
	EXPECT_EQ(Observed.Data.Intensity, 2.0f);

	Durin::FDirectionalLightSceneData Replacement;
	Replacement.Intensity = 5.0f;
	Durin::FSceneInterfaceTestAccess::TryRemoveLightProxy(Scene, FirstToken);
	auto* ReplacementToken =
		PublishLightForTest<Durin::FDirectionalLightSceneProxy>(
			Scene, Id, Replacement
		);
	Durin::FSceneInterfaceTestAccess::TryRemoveLightProxy(Scene, ReplacementToken);
	Durin::FlushRenderingCommands();
	EXPECT_FALSE(ObserveLight(Scene).bPresent);

	PublishLightForTest<Durin::FDirectionalLightSceneProxy>(
		Scene, Id, Replacement
	);
	Durin::FlushRenderingCommands();
	Observed = ObserveLight(Scene);
	ASSERT_TRUE(Observed.bPresent);
	EXPECT_EQ(Observed.Data.Intensity, 5.0f);
}

TEST(FRendererSceneContractTests, ComponentPublicationRequiresCommandAdmission)
{
	ASSERT_FALSE(Durin::IsRenderingThreadRunning());
	EXPECT_DEATH_IF_SUPPORTED({
		auto Scene = Durin::FSceneInterfaceTestAccess::CreateScene();
		auto* World = Durin::NewObject<Durin::DWorld>();
		EXPECT_NO_THROW(World->InitializeSubsystems());
		auto* Level = Durin::NewObject<Durin::DLevel>(World, "RejectedScenePublicationLevel");
		World->SetRootLevel(Level);
		World->SetRenderScene(Scene.get());
		Level->SpawnActor<Durin::ADirectionalLightActor>("RejectedScenePublicationLight"); }, "");
}

TEST(FRendererSceneContractTests, LightRemovalCompactsSceneIndicesAndPreservesComponentIdentity)
{
	FRenderingThreadScope RenderingThread;
	Durin::FSceneTestOwner SceneOwner;
	Durin::FScene& Scene = *SceneOwner;
	Durin::FPointLightSceneData Point;
	Point.Intensity = 1.0f;
	auto* PointToken = PublishLightForTest<Durin::FPointLightSceneProxy>(
		Scene, Durin::FLightComponentId(77), Point
	);
	Durin::FSpotLightSceneData Spot;
	Spot.Intensity = 1.0f;
	auto* Surviving = PublishLightForTest<Durin::FPointLightSceneProxy>(Scene, Durin::FLightComponentId(9001), Point);
	Durin::FlushRenderingCommands();
	ASSERT_EQ(Scene.GetLightSceneInfos().size(), 2u);
	const auto* Moved = Scene.GetLightSceneInfos().back();
	EXPECT_EQ(Moved->GetSceneIndex(), 1u);
	Durin::FSceneInterfaceTestAccess::TryRemoveLightProxy(Scene, PointToken);
	PublishLightForTest<Durin::FSpotLightSceneProxy>(Scene, Durin::FLightComponentId(77), Spot);
	Durin::FlushRenderingCommands();
	ASSERT_EQ(Scene.GetLightSceneInfos().size(), 2u);
	EXPECT_EQ(Scene.GetLightSceneInfos().front(), Moved);
	EXPECT_EQ(Moved->GetSceneIndex(), 0u);
	EXPECT_EQ(Moved->GetId().Value, 9001u);
	EXPECT_EQ(Scene.GetLightSceneInfos().back()->GetSceneIndex(), 1u);
	Durin::FSceneInterfaceTestAccess::TryRemoveLightProxy(Scene, Surviving);
	Durin::FlushRenderingCommands();
	const auto Lights = Scene.GetLightSceneInfos();
	ASSERT_EQ(Lights.size(), 1u);
	EXPECT_EQ(Lights.front()->GetKind(), Durin::ELightSceneProxyKind::Spot);
	EXPECT_EQ(Lights.front()->GetId().Value, 77u);
	EXPECT_EQ(Lights.front()->GetSceneIndex(), 0u);
}

TEST(FRendererSceneContractTests, LocalLightConsumersFollowViewAndOutput)
{
	using namespace Durin;
	FSceneView View;
	FSceneViewRenderOptions Options;
	auto Check = [&](bool Select, bool Deferred) {
		const auto Requirements = BuildSceneViewRequirements(View, Options);
		EXPECT_EQ(Requirements.bSelectLocalLights, Select);
		EXPECT_EQ(Requirements.bEvaluateDeferredLocalLights, Deferred);
	};
	View.Settings.Mode.RenderMode = ERenderMode::Lit;
	Check(true, true);
	View.Settings.Mode.RasterMode = ERasterMode::Wireframe;
	Check(true, false);
	View.Settings.Mode.RenderMode = ERenderMode::Unlit;
	View.Settings.Mode.RasterMode = ERasterMode::Solid;
	Check(false, false);
	for (const auto Output : {EDeferredDirectionalDebugMode::Local, EDeferredDirectionalDebugMode::Final})
	{
		Options.DeferredDirectionalDebugMode = Output;
		Check(true, true);
	}
	Options.GroundTruthAmbientOcclusionDebugMode = EGroundTruthAmbientOcclusionDebugMode::Raw;
	Check(false, false);
	Options.GroundTruthAmbientOcclusionDebugMode = EGroundTruthAmbientOcclusionDebugMode::Disabled;
	Options.DeferredDirectionalDebugMode = EDeferredDirectionalDebugMode::Directional;
	Check(false, false);
}

static auto PrepareLightsForContract(Durin::FScene& Scene, const Durin::FSceneView& View) -> Durin::FSortedLightSetSceneInfo
{
	using namespace Durin;
	FSceneViewFamily Family(&Scene, FSceneViewInitOptions{});
	Family.GetViews().front() = View;
	FRendererResources SharedResources;
	auto Output = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2D("LightContract", 32, 32, EPixelFormat::RGBA16_FLOAT));
	FSceneRenderer Renderer(SharedResources, Family, *Output);
	return FSceneRendererTestAccess::GatherLights(Renderer);
}

TEST(FRendererSceneContractTests, PreparedLightsKeepStableTypeAndIdOrder)
{
	FRenderingThreadScope RenderingThread;
	for (const bool bReverse : {false, true})
	{
		Durin::FSceneTestOwner SceneOwner;
		Durin::FScene& Scene = *SceneOwner;
		for (uint64 Id : {101u, 100u})
		{
			Durin::FDirectionalLightSceneData Data;
			Data.Intensity = 1.0f;
			PublishLightForTest<Durin::FDirectionalLightSceneProxy>(
				Scene, Durin::FLightComponentId(Id), Data
			);
		}
		for (const auto& [Id, Direction] : std::array<std::pair<uint64, Durin::FVector3>, 3>{{
			{102, {0, 0, 0}}, {103, {1e-6, 0, 0}}, {104, {std::numeric_limits<double>::quiet_NaN(), 0, 0}}}})
		{
			PublishLightForTest<Durin::FDirectionalLightSceneProxy>(Scene, Durin::FLightComponentId(Id),
				Durin::FDirectionalLightSceneData{.Direction = Direction, .Intensity = 10, .ForwardShadingPriority = 9});
		}
		for (uint64 Index = 0; Index < 6; ++Index)
		{
			const uint64 Id = bReverse ? 6 - Index : Index + 1;
			if ((Id & 1u) == 0)
			{
				Durin::FPointLightSceneData Data;
				Data.Intensity = static_cast<float>(Id);
				Data.Range = 5.0f;
				PublishLightForTest<Durin::FPointLightSceneProxy>(
					Scene, Durin::FLightComponentId(Id), Data
				);
			}
			else
			{
				Durin::FSpotLightSceneData Data;
				Data.Intensity = static_cast<float>(Id);
				Data.Range = 5.0f;
				PublishLightForTest<Durin::FSpotLightSceneProxy>(
					Scene, Durin::FLightComponentId(Id), Data
				);
			}
		}
		Durin::FlushRenderingCommands();
		auto Observed = std::make_shared<Durin::FSortedLightSetSceneInfo>();
		Durin::FSceneView View;
		View.Settings.Mode.RenderMode = Durin::ERenderMode::Lit;
		View.Settings.Mode.VisibilityMode = Durin::EViewVisibilityMode::FrustumCullingDisabled;
		Durin::EnqueueRenderCommand("PrepareLights",
			[&Scene, View, Observed](Durin::FRHICommandListImmediate&) {
				*Observed = PrepareLightsForContract(Scene, View);
			}
		);
		Durin::FlushRenderingCommands();
		ASSERT_EQ(Observed->GetDirectionalLights().size(), 2u);
		Durin::FViewInfo RenderView;
		RenderView.VisibleLightInfos.resize(Scene.GetLightSceneInfos().size(), {true});
		RenderView.SelectDirectionalLights(*Observed);
		ASSERT_EQ(RenderView.VisibleDirectionalLights.size(), 2u);
		ASSERT_NE(RenderView.GetMainDirectionalLight(), nullptr);
		EXPECT_EQ(RenderView.GetMainDirectionalLight()->GetDesc().Id.Value, 100u);
		ASSERT_EQ(Observed->GetLocalLights().size(), 6u);
		const std::array ExpectedIds{2u, 4u, 6u, 1u, 3u, 5u};
		for (size_t Index = 0; Index < Observed->GetLocalLights().size(); ++Index)
			EXPECT_EQ(Observed->GetLocalLights()[Index].LightSceneInfo->GetId().Value, ExpectedIds[Index]);
	}
}

TEST(FRendererSceneContractTests, ClusteredDeferredBoundaryFollowsVisibleRecords)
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
	Mixed.Logical.Requirements.bSelectLocalLights = true;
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
	Clustered.Logical.Requirements.bSelectLocalLights = true;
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

TEST(FRendererSceneContractTests, ForwardDirectionalSelectionPrefersPriorityThenBrightnessAndFiltersHiddenLights)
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
		const auto* Main = View.GetMainDirectionalLight();
		ASSERT_NE(Main, nullptr);
		EXPECT_EQ(Main->GetDesc().Id.Value, Remaining);
		EXPECT_EQ(BuildViewLightingUniform(Main, View).HasDirectionalLight, 1u);
		View.VisibleLightInfos[Remaining - 1].bVisible = false;
	}
	View.SelectDirectionalLights(Lights);
	EXPECT_TRUE(View.VisibleDirectionalLights.empty());
	EXPECT_EQ(View.GetMainDirectionalLight(), nullptr);
	EXPECT_EQ(BuildViewLightingUniform(View.GetMainDirectionalLight(), View).HasDirectionalLight, 0u);
}

TEST(FRendererSceneContractTests, LocalLightGridSeparatesScreenAndDepthAndHonorsDeviceCapacity)
{
	using namespace Durin;
	FViewInfo View;
	View.ViewRect = {16, 8, 128, 64};
	View.Logical.Requirements.bSelectLocalLights = true;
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

	auto& Frustum = View.Logical.Requirements.MainViewCulling.Frustum.emplace();
	Frustum.Planes.fill(FVector4(0, 0, 0, 1));
	Frustum.Planes[0] = FVector4(-1, 0, 0, 10);
	View.ComputeLightVisibility(SceneLights);
	View.UpdateLocalLightCounts(Family);
	EXPECT_EQ(View.NumVisibleLocalLights, 32u);
	EXPECT_EQ(View.StandardDeferredStart, 32u);
	EXPECT_FALSE(Points.back()->ShouldRenderLight(View));
	EXPECT_TRUE(SpotInfo.ShouldRenderLight(View));
}

TEST(FRendererSceneContractTests, PreparedLightsCullOnlyOutsideLocalInfluenceBounds)
{
	FRenderingThreadScope RenderingThread;
	Durin::FSceneTestOwner SceneOwner;
	Durin::FScene& Scene = *SceneOwner;
	auto AddPoint = [&](uint64 Id, const Durin::FVector3& Position) {
		Durin::FPointLightSceneData Data;
		Data.Position = Position;
		Data.Intensity = 1.0f;
		Data.Range = 1.0f;
		PublishLightForTest<Durin::FPointLightSceneProxy>(
			Scene, Durin::FLightComponentId(Id), Data
		);
	};
	AddPoint(1, {3.0, 0.0, 0.0});
	AddPoint(2, {3.0, 20.0, 0.0});
	AddPoint(3, {3.0, 7.0, 0.0}); // Center outside the side plane, influence overlaps.
	Durin::FlushRenderingCommands();
	auto Observed = std::make_shared<Durin::FSortedLightSetSceneInfo>();
	Durin::FSceneView View;
	View.Settings.Mode.RenderMode = Durin::ERenderMode::Lit;
	View.ProjectionMatrix = MakePerspectiveProjection();
	View.ViewProjectionMatrix = View.ProjectionMatrix;
	const auto Gather = [&](double CameraY, bool Cull) {
		*Observed = {};
		View.ViewProjectionMatrix = View.ProjectionMatrix * Durin::Math::TranslationMatrix(Durin::FVector3{0, -CameraY, 0});
		View.Settings.Mode.VisibilityMode = Cull ? Durin::EViewVisibilityMode::Normal
			: Durin::EViewVisibilityMode::FrustumCullingDisabled;
		Durin::EnqueueRenderCommand("CullLights",
			[&Scene, View, Observed](Durin::FRHICommandListImmediate&) {
				*Observed = PrepareLightsForContract(Scene, View);
			});
		Durin::FlushRenderingCommands();
		std::vector<uint64> Ids;
		for (const auto& Entry : Observed->GetLocalLights()) Ids.push_back(Entry.LightSceneInfo->GetId().Value);
		return Ids;
	};
	EXPECT_EQ(Gather(0, true), (std::vector<uint64>{1, 3}));
	EXPECT_EQ(Gather(20, true), (std::vector<uint64>{2}));
	EXPECT_TRUE(Gather(100, true).empty());
	EXPECT_EQ(Gather(100, false), (std::vector<uint64>{1, 2, 3}));
	EXPECT_EQ(Gather(0, true), (std::vector<uint64>{1, 3}));
}

TEST(FRendererSceneContractTests, SplineDeformationAndBoundsUpdateAtomicallyInTypedMembership)
{
	FRenderingThreadScope RenderingThread;
	Durin::FSceneTestOwner SceneOwner;
	Durin::FScene& Scene = *SceneOwner;
	Durin::FStaticMeshRenderData RenderData;
	Durin::FSplineMeshRenderDynamicData First{
		.Params = {},
		.LocalBounds = Durin::FBox({0.0, -1.0, -1.0}, {10.0, 1.0, 1.0})
	};
	const Durin::FPrimitiveComponentId Id(92);
	Durin::FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, Id, std::make_unique<Durin::FSplineMeshSceneProxy>(&RenderData, std::vector<Durin::FMaterialRenderProxyRef>{}, First), Durin::Math::TranslationMatrix(Durin::FVector3(2.0, 0.0, 0.0)));
	Durin::FlushRenderingCommands();
	ASSERT_EQ(Scene.GetPrimitiveSceneInfos().size(), 1u);
	const Durin::FPrimitiveSceneInfo* Info = Scene.GetPrimitiveSceneInfos().front();
	EXPECT_EQ(Info->GetSplineMeshProxy().GetDynamicData().Params, First.Params);
	EXPECT_EQ(Info->GetWorldBounds().Min.x, 2.0);

	auto Second = First;
	Second.Params.EndPosition = {20.0, 10.0, 0.0};
	Second.LocalBounds = Durin::FBox({-2.0, -3.0, -1.0}, {23.0, 13.0, 1.0});
	Scene.UpdateSplineMeshDynamicData(Id, Second);
	Durin::FlushRenderingCommands();
	Info = Scene.GetPrimitiveSceneInfos().front();
	EXPECT_EQ(Info->GetSplineMeshProxy().GetDynamicData().Params, Second.Params);
	EXPECT_EQ(Info->GetSplineMeshProxy().GetAcceptedDynamicUpdateCount(), 1u);
	EXPECT_EQ(Info->GetLocalBounds().Min.x, -2.0);
	EXPECT_EQ(Info->GetWorldBounds().Min.x, 0.0);
	auto Invalid = Second;
	Invalid.LocalBounds = {};
	Scene.UpdateSplineMeshDynamicData(Id, Invalid);
	Durin::FlushRenderingCommands();
	Info = Scene.GetPrimitiveSceneInfos().front();
	EXPECT_EQ(Info->GetSplineMeshProxy().GetDynamicData().Params, Second.Params);
	EXPECT_EQ(Info->GetSplineMeshProxy().GetAcceptedDynamicUpdateCount(), 1u);
	EXPECT_EQ(Info->GetLocalBounds().Min.x, -2.0);

	Durin::FSceneView View;
	View.Settings.Mode.VisibilityMode = Durin::EViewVisibilityMode::FrustumCullingDisabled;
	const Durin::FSceneVisibilityResult Visibility =
		Durin::PrepareSceneVisibility(Scene, View);
	ASSERT_EQ(Visibility.SceneInfos.size(), 1u);
	EXPECT_EQ(Visibility.SceneInfos.front()->GetId(), Id);
	Durin::FSceneInterfaceTestAccess::RemovePrimitiveProxy(Scene, Id);
	Scene.UpdateSplineMeshDynamicData(Id, Second); // No membership; cannot affect the replacement.
	Durin::FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, Id, std::make_unique<Durin::FSplineMeshSceneProxy>(&RenderData,
		std::vector<Durin::FMaterialRenderProxyRef>{}, First), Durin::FMatrix(1.0));
	Durin::FlushRenderingCommands();
	ASSERT_EQ(Scene.GetPrimitiveSceneInfos().size(), 1u);
	EXPECT_EQ(Scene.GetPrimitiveSceneInfos().front()->GetSplineMeshProxy().GetDynamicData().Params, First.Params);
	Scene.UpdateSplineMeshDynamicData(Id, Second);
	Scene.UpdateSplineMeshDynamicData(Id, First); // Later submission wins even when its values repeat.
	Durin::FlushRenderingCommands();
	EXPECT_EQ(Scene.GetPrimitiveSceneInfos().front()->GetSplineMeshProxy().GetDynamicData().Params, First.Params);
	EXPECT_EQ(Scene.GetPrimitiveSceneInfos().front()->GetSplineMeshProxy().GetAcceptedDynamicUpdateCount(), 2u);

}

TEST(FRendererSceneContractTests, CollectsIndependentGeometrySnapshotsTransactionally)
{
	using namespace Durin;
	class alignas(64) FTestBinding final : public FVertexFactoryBinding
	{
	public:
		explicit FTestBinding(int& InDestructions) : Destructions(InDestructions) {}
		~FTestBinding() override { ++Destructions; }
		auto GetFactoryKey() const -> FXxHash64 override { return {123}; }
		auto GetLayoutKey() const -> FXxHash64 override { return {456}; }
	private:
		int& Destructions;
	};
	int Destructions = 0;
	{
		auto Binding = std::make_shared<const FTestBinding>(Destructions);
		FMeshBatch Batch{
			.PrimitiveId = FPrimitiveComponentId(77),
			.BatchId = 5,
			.LocalToWorld = FMatrix(1.0),
			.WorldBounds = FBox({-1.0, -1.0, -1.0}, {1.0, 1.0, 1.0}),
			.FactoryKey = Binding->GetFactoryKey(),
			.LayoutKey = Binding->GetLayoutKey(),
			.Binding = Binding};
		FMeshBatchCollector Collector(EMeshCollectionPurpose::Receiver);
		EXPECT_EQ(Collector.Add(Batch), EGeometrySubmissionOutcome::Empty);
		EXPECT_EQ(Collector.GetOutcomeCount(EGeometrySubmissionOutcome::Empty), 1u);
		FMeshBatchElement Element{
			.ElementId = 8,
			.Draw = {.bIndexed = false, .ElementCount = 3},
			.Vertices = {
				.Buffer = new FRHIBuffer(FRHIBufferCreateDesc::CreateVertex("CollectionContract", 36)),
				.Range = {36, 0, 12, 12}}};
		Batch.Elements.push_back(Element);
		Batch.Elements.push_back(Element);
		Batch.Elements.back().ElementId = 9;
		EXPECT_EQ(Collector.Validate(Batch), EGeometrySubmissionOutcome::Submitted);
		EXPECT_TRUE(Collector.GetBatches().empty());
		EXPECT_EQ(Collector.GetOutcomeCount(EGeometrySubmissionOutcome::Submitted), 0u);
		EXPECT_EQ(Collector.Add(Batch), EGeometrySubmissionOutcome::Submitted);
		EXPECT_EQ(Collector.Validate(Batch), EGeometrySubmissionOutcome::InvalidSubmission);
		EXPECT_EQ(Collector.Add(Batch), EGeometrySubmissionOutcome::InvalidSubmission);
		Batch.BatchId = 6;
		Batch.Elements.back().Draw.ElementCount = 6;
		EXPECT_EQ(Collector.Add(Batch), EGeometrySubmissionOutcome::InvalidSubmission);
		EXPECT_EQ(Collector.GetBatches().size(), 1u);
		Batch.Elements.back().Draw.ElementCount = 3;
		Batch.Elements.back().Vertices.Buffer = nullptr;
		EXPECT_EQ(Collector.Add(Batch), EGeometrySubmissionOutcome::ResourceFailure);
		Batch.Elements.back().Vertices.Buffer = new FRHIBuffer(
			FRHIBufferCreateDesc::CreateIndex("WrongVertexUsage", 36, 4));
		EXPECT_EQ(Collector.Add(Batch), EGeometrySubmissionOutcome::InvalidSubmission);
		Batch.Elements.back().Vertices = Element.Vertices;
		Batch.LayoutKey = {999};
		EXPECT_EQ(Collector.Add(Batch), EGeometrySubmissionOutcome::InvalidSubmission);
		Batch.LayoutKey = Binding->GetLayoutKey();
		Batch.bUseForMaterial = false;
		EXPECT_EQ(Collector.Add(Batch), EGeometrySubmissionOutcome::Excluded);
		Batch.bUseForMaterial = true;
		Batch.LocalToWorld = FMatrix(0.0);
		EXPECT_EQ(Collector.Add(Batch), EGeometrySubmissionOutcome::InvalidSubmission);
		Batch.LocalToWorld = FMatrix(1.0);
		EXPECT_EQ(Collector.Add(Batch), EGeometrySubmissionOutcome::Submitted);
		Batch.WorldBounds = {};
		Batch.BatchId = 7;
		EXPECT_EQ(Collector.Add(Batch), EGeometrySubmissionOutcome::InvalidSubmission);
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
	class FPublicationTestDeclaration final : public Durin::FRHIVertexDeclaration
	{
	public:
		Durin::FVertexDeclarationElementList Elements;
		auto GetElements() const -> const Durin::FVertexDeclarationElementList& override { return Elements; }
	};

	struct FGeometryPublicationFixture
	{
		Durin::FMeshGeometryElement Element;
		FGeometryPublicationFixture()
		{
			using namespace Durin;
			Element.ElementId = 13;
			Element.Draw = {.bIndexed = false, .ElementCount = 3};
			Element.Vertices = {new FRHIBuffer(FRHIBufferCreateDesc::CreateVertex("PublishedGeometry", 36)), {36, 0, 12, 12}};
		}
		auto MakeBinding() const -> std::unique_ptr<Durin::FStaticMeshBatchBinding>
		{
			using namespace Durin;
			auto Binding = std::make_unique<FStaticMeshBatchBinding>();
			auto* Declaration = new FPublicationTestDeclaration;
			Declaration->Elements[0] = FVertexElement(0, 0, EVertexElementType::Float3, 0, 12);
			Binding->Declaration = Declaration;
			Binding->DeclarationElements = Declaration->Elements;
			Binding->Streams = {{0, Element.Vertices.Buffer, 0, 12}};
			Binding->NumVertices = 3;
			return Binding;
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

TEST(FRendererSceneContractTests, GeometryPublicationRejectsInvalidRangesInputsAndDuplicateIds)
{
	using namespace Durin;
	FGeometryPublicationFixture Fixture;
	auto ExpectFailure = [](const FMeshGeometryRecord::FResult& Result, EGeometrySubmissionOutcome Outcome) {
		EXPECT_FALSE(Result);
		if (!Result) EXPECT_EQ(Result.error(), Outcome);
	};
	ExpectFailure(FMeshGeometryRecord::Publish({}, {Fixture.Element}), EGeometrySubmissionOutcome::ResourceFailure);
	ExpectFailure(FMeshGeometryRecord::Publish(Fixture.MakeBinding(), {}), EGeometrySubmissionOutcome::Empty);
	ExpectFailure(FMeshGeometryRecord::Publish(Fixture.MakeBinding(), {Fixture.Element, Fixture.Element}), EGeometrySubmissionOutcome::InvalidSubmission);
	auto Invalid = Fixture.Element;
	Invalid.Draw.ElementCount = 6;
	ExpectFailure(FMeshGeometryRecord::Publish(Fixture.MakeBinding(), {Invalid}), EGeometrySubmissionOutcome::InvalidSubmission);
	Invalid = Fixture.Element;
	Invalid.Vertices.Buffer = nullptr;
	ExpectFailure(FMeshGeometryRecord::Publish(Fixture.MakeBinding(), {Invalid}), EGeometrySubmissionOutcome::ResourceFailure);
	auto Binding = Fixture.MakeBinding();
	Binding->Streams[0].Offset = 12;
	ExpectFailure(FMeshGeometryRecord::Publish(std::move(Binding), {Fixture.Element}), EGeometrySubmissionOutcome::InvalidSubmission);
	Binding = Fixture.MakeBinding();
	Binding->DeclarationElements[0].Stride = 16;
	ExpectFailure(FMeshGeometryRecord::Publish(std::move(Binding), {Fixture.Element}), EGeometrySubmissionOutcome::InvalidSubmission);
	Invalid = Fixture.Element;
	Invalid.ElementId = 99;
	Invalid.Draw.ElementCount = 0;
	auto Published = FMeshGeometryRecord::Publish(Fixture.MakeBinding(), {Invalid, Fixture.Element});
	ASSERT_TRUE(Published);
	ASSERT_EQ((*Published)->GetElements().size(), 1u);
	EXPECT_EQ((*Published)->GetElements()[0].ElementId, Fixture.Element.ElementId);
}

TEST(FRendererSceneContractTests, PublishedGeometryAdmissionRejectsMixedOrMismatchedSnapshots)
{
	using namespace Durin;
	FGeometryPublicationFixture Fixture;
	auto Published = FMeshGeometryRecord::Publish(Fixture.MakeBinding(), {Fixture.Element});
	ASSERT_TRUE(Published);
	FMeshBatch Batch;
	Batch.PrimitiveId = FPrimitiveComponentId(81);
	Batch.WorldBounds = FBox(FVector3(-1.0), FVector3(1.0));
	Batch.GeometryRecord = *Published;
	Batch.Binding = (*Published)->GetBinding();
	Batch.FactoryKey = Batch.Binding->GetFactoryKey();
	Batch.LayoutKey = Batch.Binding->GetLayoutKey();
	FMeshBatchCollector Collector(EMeshCollectionPurpose::Receiver);
	EXPECT_EQ(Collector.Add(Batch), EGeometrySubmissionOutcome::InvalidSubmission);
	Batch.PublishedMaterials.resize(1);
	Batch.Elements.emplace_back();
	EXPECT_EQ(Collector.Add(Batch), EGeometrySubmissionOutcome::InvalidSubmission);
	Batch.Elements.clear();
	Batch.Binding = Fixture.MakeBinding();
	EXPECT_EQ(Collector.Add(Batch), EGeometrySubmissionOutcome::InvalidSubmission);
	Batch.Binding = (*Published)->GetBinding();
	Batch.LocalToWorld = FMatrix(0.0);
	EXPECT_EQ(Collector.Add(Batch), EGeometrySubmissionOutcome::InvalidSubmission);
	Batch.LocalToWorld = FMatrix(1.0);
	EXPECT_EQ(Collector.Add(Batch), EGeometrySubmissionOutcome::Submitted);
	ASSERT_EQ(Collector.GetBatches().size(), 1u);
	EXPECT_TRUE(Collector.GetBatches()[0].Elements.empty());
	const auto View = Collector.GetBatches()[0].GetElement(0);
	EXPECT_EQ(&View.Draw, &(*Published)->GetElements()[0].Draw);
	Fixture.Element.Draw.ElementCount = 300;
	EXPECT_EQ(View.Draw.ElementCount, 3u);
	EXPECT_EQ(Collector.Add(Batch), EGeometrySubmissionOutcome::InvalidSubmission);
}

TEST(FRendererSceneContractTests, GeometryRebindingSharesStorageAndRetainsPriorRevision)
{
	using namespace Durin;
	FGeometryPublicationFixture Fixture;
	auto Published = FMeshGeometryRecord::Publish(Fixture.MakeBinding(), {Fixture.Element});
	ASSERT_TRUE(Published);
	const auto OldId = (*Published)->GetRecordId();
	auto InvalidBinding = Fixture.MakeBinding();
	InvalidBinding->Streams.clear();
	auto Failed = (*Published)->WithBinding(std::move(InvalidBinding));
	ASSERT_FALSE(Failed);
	EXPECT_EQ(Failed.error(), EGeometrySubmissionOutcome::ResourceFailure);
	EXPECT_EQ((*Published)->GetRecordId(), OldId);
	auto Rebound = (*Published)->WithBinding(Fixture.MakeBinding());
	ASSERT_TRUE(Rebound);
	EXPECT_NE((*Rebound)->GetRecordId(), OldId);
	EXPECT_EQ((*Rebound)->GetGeometryId(), (*Published)->GetGeometryId());
	EXPECT_EQ((*Rebound)->GetElements().data(), (*Published)->GetElements().data());
	EXPECT_NE((*Rebound)->GetBinding(), (*Published)->GetBinding());
	std::weak_ptr<const FMeshGeometryRecord> Old = *Published;
	Published->reset();
	EXPECT_TRUE(Old.expired());
	EXPECT_TRUE((*Rebound)->GetElements()[0].Vertices.IsValid());
}

TEST(FRendererSceneContractTests, PrimitiveCollectionHasAnEmptyDefault)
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
#endif

namespace Durin::Tests
{
	namespace
	{
		constexpr uint64 MiB = 1024ull * 1024ull;

		class FAllocatorRenderingThreadScope final
		{
		public:
			FAllocatorRenderingThreadScope()
			{
				if (!GIsGameThreadIdInitialized)
				{
					GGameThreadId = FPlatformLTS::GetCurrentThreadId();
					GIsGameThreadIdInitialized = true;
				}
				if (!IsTaskSchedulerRunning()) require(InitializeTaskScheduler(2));
				InitRenderingThread();
			}
			~FAllocatorRenderingThreadScope() { ShutdownRenderingThread(); }
		};

		// Account native lifetime separately from pool lifetime without consuming VRAM.
		template<typename Resource>
		class TAccountedRDGResource final : public Resource
		{
		public:
			template<typename Desc>
			TAccountedRDGResource(const Desc& InDesc, uint64 InBytes, uint64& InLiveBytes)
				: Resource(InDesc), Bytes(InBytes), LiveBytes(InLiveBytes)
			{
				LiveBytes += Bytes;
			}
			~TAccountedRDGResource() override { LiveBytes -= Bytes; }
		private:
			uint64 Bytes;
			uint64& LiveBytes;
		};

		// A scoped CPU backend exercises the production allocator and graph transaction.
		class FRDGAllocationTestRHI final : public FDynamicRHI
		{
		public:
			FRDGAllocationTestRHI() : Previous(GDynamicRHI) { GDynamicRHI = this; }
			~FRDGAllocationTestRHI() override
			{
				RHIFlushDeferredResources();
				EXPECT_EQ(LiveBytes, 0u);
				GDynamicRHI = Previous;
			}
			uint64 LiveBytes = 0, PeakBytes = 0;
			uint32 Creates = 0, Collections = 0;
			uint32 FailOnCreate = 0;
			bool bSupportAliasing = false;
			uint32 AliasCreates = 0;
			auto RHISupportsTransientAliasing() const -> bool override { return bSupportAliasing; }
			template<typename Resource> class TAlias final : public Resource
			{
			public:
				template<typename Desc> TAlias(const Desc& Description, Resource* InSource)
					: Resource(Description), Source(InSource) {}
				TRefCountPtr<Resource> Source;
			};
			auto RHICreateAliasedTexture(const FRHITextureCreateDesc& Desc, FRHITexture* Source) noexcept -> FTextureRHIRef override
			{
				++AliasCreates;
				return MakeRefCount<TAlias<FRHITexture>>(Desc, Source);
			}
			auto RHICreateAliasedBuffer(const FRHIBufferCreateDesc& Desc, FRHIBuffer* Source) noexcept -> FBufferRHIRef override
			{
				++AliasCreates;
				return MakeRefCount<TAlias<FRHIBuffer>>(Desc, Source);
			}
			auto Init(const FRHIInitializationContext&) -> void override {}
			auto Shutdown() -> void override {}
			auto RHIBeginFrame(const FRHIBeginFrameArgs&) -> void override {}
			auto RHIEndFrame() -> void override {}
			auto RHICreateViewport(const FRHIViewportCreateInfo&) -> FViewportRHIRef override { return {}; }
			auto RHIResizeViewport(FRHIViewport*, uint32, uint32, bool) -> void override {}
			auto RHICreateGraphicsPipelineState(FName, const FGraphicsPipelineStateInitializer&) noexcept -> TRefCountPtr<FRHIGraphicsPipelineState> override { return {}; }
			auto RHIGetDefaultContext() -> IRHICommandContext* override { return nullptr; }
			auto RHIGetViewportBackBuffer(FRHIViewport*) -> FTextureRHIRef override { return {}; }
			auto RHICreateVertexDeclaration(const FVertexDeclarationElementList&) noexcept -> TRefCountPtr<FRHIVertexDeclaration> override { return {}; }
			auto RHIIsTextureSupported(const FRHITextureCreateDesc&) const -> bool override { return true; }
			auto RHICreateSampler(const FRHISamplerDesc&) noexcept -> TRefCountPtr<FRHISampler> override { return {}; }
			auto RHICreateShader(const FRHIShaderCreateDesc&) noexcept -> FShaderRHIRef override { return {}; }
			auto RHICreateTexture(FRHICommandListBase&, const FRHITextureCreateDesc& Desc) noexcept -> FTextureRHIRef override
			{
				CheckCreation();
				auto Resource = MakeRefCount<TAccountedRDGResource<FRHITexture>>(
					Desc, uint64(Desc.Extent.x) * Desc.Extent.y * 4, LiveBytes);
				PeakBytes = std::max(PeakBytes, LiveBytes);
				return Resource;
			}
			auto RHICreateBuffer(FRHICommandListImmediate&, const FRHIBufferCreateDesc& Desc) noexcept -> FBufferRHIRef override
			{
				CheckCreation();
				auto Resource = MakeRefCount<TAccountedRDGResource<FRHIBuffer>>(
					Desc, Desc.Size, LiveBytes);
				PeakBytes = std::max(PeakBytes, LiveBytes);
				return Resource;
			}
			auto RHICollectCompletedResources() -> void override
			{
				++Collections;
				RHIFlushDeferredResources();
			}
		private:
			auto CheckCreation() -> void
			{
				if (++Creates == FailOnCreate) RHITerminateOnOutOfMemory("RDG native allocation");
			}
			FDynamicRHI* Previous;
		};

		class FUnpublishedAllocator final : public FRDGResourceAllocator
		{
		public:
			explicit FUnpublishedAllocator(FRendererRDGAllocator& InPool) : Pool(InPool) {}
			auto Acquire(const FRDGAllocationRequest& Request, const FRDGResourceBacking* Source,
				std::shared_ptr<const FRDGAllocationRetirement>, FRDGResourceBacking& Backing, FRDGAllocationStatistics& Statistics) -> void override
			{
				Pool.Acquire(Request, Source, std::make_shared<FRDGAllocationRetirement>(), Backing, Statistics);
			}
			auto Release(const FRDGAllocationRequest& Request, const FRDGResourceBacking& Backing) -> void override { Pool.Release(Request, Backing); }
		private:
			FRendererRDGAllocator& Pool;
		};

		class FInjectedRetirementAllocator final : public FRDGResourceAllocator
		{
		public:
			FInjectedRetirementAllocator(FRendererRDGAllocator& InPool,
				std::shared_ptr<const FRDGAllocationRetirement> InRetirement)
				: Pool(InPool), Retirement(std::move(InRetirement)) {}
			auto Acquire(const FRDGAllocationRequest& Request, const FRDGResourceBacking* Source,
				std::shared_ptr<const FRDGAllocationRetirement>, FRDGResourceBacking& Backing, FRDGAllocationStatistics& Statistics) -> void override
			{
				Pool.Acquire(Request, Source, Retirement, Backing, Statistics);
			}
			auto Release(const FRDGAllocationRequest& Request, const FRDGResourceBacking& Backing) -> void override { Pool.Release(Request, Backing); }
		private:
			FRendererRDGAllocator& Pool;
			std::shared_ptr<const FRDGAllocationRetirement> Retirement;
		};

		struct FRDGTestRequest final
		{
			bool bTexture;
			uint32 Megabytes;
			bool bExtracted = false;
		};

		auto ExecuteAllocationBatch(FRDGResourceAllocator& Allocator,
			std::span<const FRDGTestRequest> Requests) -> FRDGCapture
		{
			FRHICommandListExecutor Executor;
			FRDGBuilder Builder;
			Builder.BeginCapture();
			std::vector<FTextureRHIRef> ExportedTextures(Requests.size());
			std::vector<FBufferRHIRef> ExportedBuffers(Requests.size());
			uint32 Index = 0;
			for (const auto& Request : Requests)
			{
				const auto Name = "Resource" + std::to_string(Index++);
				if (Request.bTexture)
				{
					const auto Texture = Builder.CreateTexture({.Texture =
						FRHITextureCreateDesc::Create2D("BudgetTest", 8192,
							Request.Megabytes * 32, EPixelFormat::RGBA8_UNORM)
							.SetFlags(ETextureCreateFlags::RenderTargetable)}, Name);
					RDGTest::AddPass(Builder, "Write" + Name, ERDGPassType::Graphics,
						RDGTest::FClearColor{{Texture, {ERHITextureAspect::Color, 0, 1, 0, 1}}});
					if (Request.bExtracted)
						Builder.QueueTextureExtraction(Texture, &ExportedTextures[Index - 1],
							ERHIAccess::ColorAttachmentReadWrite);
				}
				else
				{
					const auto Buffer = Builder.CreateBuffer({.Buffer = FRHIBufferDesc(
						Request.Megabytes * uint32(MiB), 4, EBufferUsageFlags::UnorderedAccess)}, Name);
					RDGTest::AddPass(Builder, "Write" + Name, ERDGPassType::Compute,
						RDGTest::FBuffer{{Buffer, 0, Request.Megabytes * MiB, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});
					if (Request.bExtracted)
						Builder.QueueBufferExtraction(Buffer, &ExportedBuffers[Index - 1],
							ERHIAccess::ComputeShaderReadWrite);
				}
			}

			Builder.Execute(Executor.GetImmediateCommandList(), &Allocator);
			return Builder.Capture();
		}

		auto ExecuteAllocationBatch(FRDGResourceAllocator& Allocator,
			std::initializer_list<FRDGTestRequest> Requests) -> FRDGCapture
		{
			return ExecuteAllocationBatch(Allocator,
				std::span<const FRDGTestRequest>(Requests.begin(), Requests.size()));
		}
	}

#if defined(DURIN_RENDERER_RDG_ALLOCATOR_TESTS)

	TEST(FRendererRDGAllocatorTests, GraphAliasingSharesOnePoolEntryAcrossExecutions)
	{
		FAllocatorRenderingThreadScope RenderingThread;
		EnqueueRenderCommand("RDGAllocatorTest", [](FRHICommandListImmediate&) {
			FRDGAllocationTestRHI RHI;
			RHI.bSupportAliasing = true;
			FRendererResourceCoordinator Coordinator;
			FRendererRDGAllocator Allocator(Coordinator);
			uint32 Callbacks = 0;
			auto Execute = [&]() {
				FRHICommandListExecutor Executor;
				FRDGBuilder Graph;
				Graph.BeginCapture();
				Graph.Configure({.bEnableTransientAliasing = true});
				for (uint32 Index = 0; Index != 3; ++Index)
				{
					const auto Buffer = Graph.CreateBuffer({.Buffer = FRHIBufferDesc(64, 4, EBufferUsageFlags::UnorderedAccess)}, std::format("Buffer{}", Index));
					RDGTest::AddPass(Graph, std::format("Write{}", Index), ERDGPassType::Compute,
						RDGTest::FBuffer{{Buffer, 0, 64, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}},
						[&](FRHICommandListImmediate&) { ++Callbacks; });
				}
				Graph.Execute(Executor.GetImmediateCommandList(), &Allocator);
				{
					const auto Capture = Graph.Capture();
					EXPECT_EQ(Capture.AllocationStatistics.ActiveBytes, 64u);
					EXPECT_EQ(Capture.AllocationStatistics.RetainedResources, 1u);
					EXPECT_EQ(Capture.Resources[0].PhysicalAllocationId, Capture.Resources[2].PhysicalAllocationId);
				}

			};
			Execute();
			Execute();
			EXPECT_EQ(RHI.Creates, 1u);
			EXPECT_EQ(RHI.AliasCreates, 4u);
			EXPECT_EQ(Callbacks, 6u);

		});
		FlushRenderingCommands();
	}

	TEST(FRendererRDGAllocatorTests, NativeAllocationFailureExitsInsteadOfRetryingGraph)
	{
		EXPECT_EXIT(([] {
						GGameThreadId = FPlatformLTS::GetCurrentThreadId();
						GIsGameThreadIdInitialized = true;
						FAllocatorRenderingThreadScope RenderingThread;
						EnqueueRenderCommand("RDGAllocatorTest", [](FRHICommandListImmediate&) {
							FRDGAllocationTestRHI RHI;
							RHI.FailOnCreate = 2;
							FRendererResourceCoordinator Coordinator;
							FRendererRDGAllocator Allocator(Coordinator);
							(void)ExecuteAllocationBatch(Allocator, {{true, 1}, {false, 1}});
						});
						FlushRenderingCommands();
					}()),
					testing::ExitedWithCode(EXIT_FAILURE), "RDG native allocation: out of memory");
	}

	TEST(FRendererRDGAllocatorTests, UnpublishedRetirementStaysProtectedAbovePoolBudget)
	{
		FAllocatorRenderingThreadScope RenderingThread;
		EnqueueRenderCommand("RDGAllocatorTest", [](FRHICommandListImmediate&) {
			FRDGAllocationTestRHI RHI;
			FRendererResourceCoordinator Coordinator;
			FRendererRDGAllocator Allocator(Coordinator);
			FUnpublishedAllocator Unpublished(Allocator);
			const auto Held = ExecuteAllocationBatch(Unpublished, {{true, 160}, {false, 320}});
			EXPECT_EQ(Held.AllocationStatistics.RetainedBytes, 480 * MiB);
			const auto Full = ExecuteAllocationBatch(Allocator, {{false, 160}});
			EXPECT_EQ(Full.AllocationStatistics.RetainedBytes, 640 * MiB);
			const auto OverBudget = ExecuteAllocationBatch(Allocator, {{false, 161}});
			EXPECT_EQ(OverBudget.AllocationStatistics.ActiveResources, 1u);
			EXPECT_EQ(OverBudget.AllocationStatistics.Evictions, 1u);
			EXPECT_EQ(OverBudget.AllocationStatistics.RetainedBytes, 641 * MiB);
			EXPECT_EQ(OverBudget.AllocationStatistics.RetainedResources, 3u);
			EXPECT_EQ(RHI.Creates, 4u);
			Allocator.Release_RenderThread();
			const auto Recovered = ExecuteAllocationBatch(Allocator, {{false, 641}});
			EXPECT_EQ(Recovered.AllocationStatistics.ActiveBytes, 641 * MiB);
			EXPECT_EQ(Recovered.AllocationStatistics.ActiveResources, 1u);
		});
		FlushRenderingCommands();
	}

	TEST(FRendererRDGAllocatorTests, FailedSubmissionRemainsQuarantinedUnderPoolPressure)
	{
		FAllocatorRenderingThreadScope RenderingThread;
		EnqueueRenderCommand("RDGAllocatorTest", [](FRHICommandListImmediate&) {
			FRDGAllocationTestRHI RHI;
			FRendererResourceCoordinator Coordinator;
			FRendererRDGAllocator Allocator(Coordinator);
			const auto Generation = AllocateRHIDeviceGeneration();

			auto FailedRetirement = std::make_shared<FRDGAllocationRetirement>();
			FRHIGPUQueueTimeline FailedQueue(Generation, {0});
			const auto FailedPoint = FailedQueue.Reserve();
			const auto FailedSignal = FRHIGPUSyncPoint::Create();
			ASSERT_TRUE(FRHIGPUSyncPointBackend::Attach(FailedSignal, FailedPoint));
			ASSERT_TRUE(FailedQueue.MarkSubmitted(FailedPoint));
			FailedQueue.Fail();
			ASSERT_EQ(FailedSignal.GetState(), ERHIGPUSubmissionState::Failed);
			FRDGBuilderTestAccessor::SetAllocationRetirementCompletion(
				*FailedRetirement, FailedSignal);
			FInjectedRetirementAllocator Failed(Allocator, FailedRetirement);
			const auto Quarantined = ExecuteAllocationBatch(Failed, {{false, 320}});
			ASSERT_EQ(Quarantined.Resources.size(), 1u);
			const uint64 QuarantinedId = Quarantined.Resources[0].PhysicalAllocationId;

			auto CompleteRetirement = std::make_shared<FRDGAllocationRetirement>();
			FRHIGPUQueueTimeline CompleteQueue(Generation, {1});
			const auto CompletePoint = CompleteQueue.Reserve();
			const auto CompleteSignal = FRHIGPUSyncPoint::Create();
			ASSERT_TRUE(FRHIGPUSyncPointBackend::Attach(
				CompleteSignal, CompletePoint));
			ASSERT_TRUE(CompleteQueue.MarkSubmitted(CompletePoint));
			ASSERT_TRUE(CompleteQueue.ObserveCompleted(CompletePoint));
			FRDGBuilderTestAccessor::SetAllocationRetirementCompletion(
				*CompleteRetirement, CompleteSignal);
			FInjectedRetirementAllocator Complete(Allocator, CompleteRetirement);
			const auto Unrelated = ExecuteAllocationBatch(Complete, {{false, 320}});
			ASSERT_EQ(Unrelated.Resources.size(), 1u);
			EXPECT_NE(Unrelated.Resources[0].PhysicalAllocationId, QuarantinedId);
			const auto Reused = ExecuteAllocationBatch(Complete, {{false, 320}});
			ASSERT_EQ(Reused.Resources.size(), 1u);
			EXPECT_EQ(Reused.Resources[0].PhysicalAllocationId,
				Unrelated.Resources[0].PhysicalAllocationId);

			const auto Pressured = ExecuteAllocationBatch(Complete, {{false, 321}});
			EXPECT_EQ(Pressured.AllocationStatistics.ActiveResources, 1u);
			EXPECT_EQ(Pressured.AllocationStatistics.RetainedResources, 2u);
			EXPECT_EQ(Pressured.AllocationStatistics.RetainedBytes, 641 * MiB);
			Allocator.Release_RenderThread();
			const auto Recovered = ExecuteAllocationBatch(Complete, {{false, 321}});
			EXPECT_EQ(Recovered.AllocationStatistics.ActiveResources, 1u);
		});
		FlushRenderingCommands();
	}

	TEST(FRendererRDGAllocatorTests, DisjointLifetimesReuseOneEntryPerDescriptor)
	{
		FAllocatorRenderingThreadScope RenderingThread;
		EnqueueRenderCommand("RDGAllocatorTest", [](FRHICommandListImmediate&) {
			FRDGAllocationTestRHI RHI;
			FRendererResourceCoordinator Coordinator;
			FRendererRDGAllocator Allocator(Coordinator);
			std::vector<FRDGTestRequest> Requests;
			for (uint32 Index = 0; Index < 64; ++Index)
			{
				Requests.push_back({true, 1});
				Requests.push_back({false, 1});
			}
			const auto First = ExecuteAllocationBatch(Allocator, Requests);
			ASSERT_EQ(First.AllocationStatistics.ActiveResources, 1u);
			for (auto& Request : Requests) Request.bTexture = !Request.bTexture;
			for (uint32 Batch = 0; Batch < 3; ++Batch)
			{
				const auto Reused = ExecuteAllocationBatch(Allocator, Requests);
				ASSERT_EQ(Reused.AllocationStatistics.ActiveResources, 1u);
				for (size_t Index = 0; Index < Requests.size(); ++Index)
					EXPECT_EQ(Reused.Resources[Index].PhysicalAllocationId,
						First.Resources[Index ^ 1].PhysicalAllocationId);
			}
			EXPECT_EQ(RHI.Creates, 2u);
			const auto Replaced = ExecuteAllocationBatch(Allocator, {{false, 640}});
			EXPECT_EQ(Replaced.AllocationStatistics.Evictions, 2u);
			EXPECT_EQ(Replaced.AllocationStatistics.RetainedResources, 1u);
			const auto Restored = ExecuteAllocationBatch(Allocator, Requests);
			EXPECT_EQ(Restored.AllocationStatistics.ActiveResources, 1u);
			EXPECT_EQ(Restored.AllocationStatistics.Evictions, 3u);
			EXPECT_EQ(RHI.Creates, 5u);
			EXPECT_LE(RHI.PeakBytes, 640 * MiB);
		});
		FlushRenderingCommands();
	}

	TEST(FRendererRDGAllocatorTests, PressureEvictsOldestIdleEntriesAcrossKinds)
	{
		FAllocatorRenderingThreadScope RenderingThread;
		EnqueueRenderCommand("RDGAllocatorTest", [](FRHICommandListImmediate&) {
			FRDGAllocationTestRHI RHI;
			FRendererResourceCoordinator Coordinator;
			FRendererRDGAllocator Allocator(Coordinator);
			const auto First = ExecuteAllocationBatch(Allocator,
				{{true, 98}, {false, 99}, {true, 100}, {false, 101},
					{true, 102}, {false, 103}});
			const auto Evicted = ExecuteAllocationBatch(Allocator,
				{{false, 240}, {true, 102}});
			ASSERT_EQ(Evicted.AllocationStatistics.ActiveResources, 1u);
			EXPECT_EQ(Evicted.AllocationStatistics.Evictions, 3u);
			EXPECT_EQ(Evicted.AllocationStatistics.RetainedBytes, 546 * MiB);
			EXPECT_EQ(RHI.Collections, 1u);
			const auto Reused = ExecuteAllocationBatch(Allocator,
				{{true, 102}, {false, 101}, {false, 103}, {false, 240}});
			ASSERT_EQ(Reused.AllocationStatistics.ActiveResources, 1u);
			EXPECT_EQ(Reused.Resources[0].PhysicalAllocationId, First.Resources[4].PhysicalAllocationId);
			EXPECT_EQ(Reused.Resources[1].PhysicalAllocationId, First.Resources[3].PhysicalAllocationId);
			EXPECT_EQ(Reused.Resources[2].PhysicalAllocationId, First.Resources[5].PhysicalAllocationId);
			EXPECT_EQ(Reused.Resources[3].PhysicalAllocationId, Evicted.Resources[0].PhysicalAllocationId);
			EXPECT_EQ(RHI.Creates, 7u);
			EXPECT_LE(RHI.PeakBytes, 640 * MiB);
		});
		FlushRenderingCommands();
	}

	TEST(FRendererRDGAllocatorTests, ExportCompactionRemovesIdsAndPreservesBucketOrder)
	{
		FAllocatorRenderingThreadScope RenderingThread;
		EnqueueRenderCommand("RDGAllocatorTest", [](FRHICommandListImmediate&) {
			FRDGAllocationTestRHI RHI;
			FRendererResourceCoordinator Coordinator;
			FRendererRDGAllocator Allocator(Coordinator);
			const auto First = ExecuteAllocationBatch(Allocator,
				{{true, 1, true}, {true, 1}, {false, 1, true}, {false, 1}});
			ASSERT_EQ(First.AllocationStatistics.ActiveResources, 3u);
			EXPECT_EQ(First.AllocationStatistics.RetainedResources, 2u);
			const auto Second = ExecuteAllocationBatch(Allocator,
				{{true, 1}, {true, 1}, {false, 1}, {false, 1}});
			ASSERT_EQ(Second.AllocationStatistics.ActiveResources, 1u);
			EXPECT_EQ(Second.Resources[0].PhysicalAllocationId, First.Resources[1].PhysicalAllocationId);
			EXPECT_EQ(Second.Resources[2].PhysicalAllocationId, First.Resources[3].PhysicalAllocationId);
			EXPECT_EQ(Second.Resources[1].PhysicalAllocationId, Second.Resources[0].PhysicalAllocationId);
			EXPECT_EQ(Second.Resources[3].PhysicalAllocationId, Second.Resources[2].PhysicalAllocationId);
			EXPECT_EQ(RHI.Creates, 4u);
			Allocator.Release_RenderThread();
			const auto Released = ExecuteAllocationBatch(Allocator, {{true, 1}, {false, 1}});
			EXPECT_EQ(Released.AllocationStatistics.ActiveResources, 1u);
			EXPECT_EQ(RHI.Creates, 6u);
			Coordinator.Apply_RenderThread(ERendererResourceInvalidationCause::Device, {});
			const auto Invalidated = ExecuteAllocationBatch(Allocator, {{true, 1}, {false, 1}});
			EXPECT_EQ(Invalidated.AllocationStatistics.ActiveResources, 1u);
			EXPECT_EQ(RHI.Creates, 8u);
		});
		FlushRenderingCommands();
	}

	TEST(FRendererRDGAllocatorTests, NonOverlappingRequestsUsePeakLiveBytes)
	{
		FAllocatorRenderingThreadScope RenderingThread;
		EnqueueRenderCommand("RDGAllocatorTest", [](FRHICommandListImmediate&) {
			FRDGAllocationTestRHI RHI;
			FRendererResourceCoordinator Coordinator;
			FRendererRDGAllocator Allocator(Coordinator);
			const auto First = ExecuteAllocationBatch(Allocator,
				{{true, 200}, {true, 200}, {false, 200}});
			ASSERT_EQ(First.AllocationStatistics.ActiveBytes, 200 * MiB);
			const auto Second = ExecuteAllocationBatch(Allocator,
				{{false, 240}, {true, 200}, {true, 200}});
			EXPECT_EQ(Second.AllocationStatistics.ActiveBytes, 240 * MiB);
			EXPECT_EQ(RHI.Creates, 3u);
			EXPECT_EQ(RHI.Collections, 0u);
			EXPECT_LE(RHI.PeakBytes, 640 * MiB);
			EXPECT_EQ(Second.AllocationStatistics.Evictions, 0u);
			EXPECT_EQ(First.Resources[0].PhysicalAllocationId, Second.Resources[1].PhysicalAllocationId);
			EXPECT_EQ(First.Resources[1].PhysicalAllocationId, Second.Resources[2].PhysicalAllocationId);
			EXPECT_EQ(Second.Resources[1].PhysicalAllocationId, Second.Resources[2].PhysicalAllocationId);
		});
		FlushRenderingCommands();
	}
#endif

}

#if !defined(DURIN_RENDERER_RDG_ALLOCATOR_TESTS)
TEST(FRendererSceneContractTests, CompiledSurfaceLayoutsRejectUnsupportedContracts)
{
	using namespace Durin;
	using namespace Durin::RendererPrivate;
	FShaderReflectionData Reflection;
	Reflection.ResourceBindings = {
		{.Name = "MaterialView", .SetIndex = 3, .BindingIndex = 9, .Type = ERHIBindingType::UniformBuffer},
		{.Name = "Material", .SetIndex = 2, .BindingIndex = 11, .Type = ERHIBindingType::UniformBuffer},
		{.Name = "HitProxy", .SetIndex = 0, .BindingIndex = 7, .Type = ERHIBindingType::UniformBuffer}};
	auto Schema = BuildShaderParameterSchema(*FSurfaceParameterProviders::GetParametersMetadata());
    ASSERT_TRUE(Schema);
    std::erase_if(Schema->Fields, [](const auto& F) { return F.ShaderName != "MaterialView" && F.ShaderName != "Material" && F.ShaderName != "HitProxy"; });
    Schema = CanonicalizeShaderParameterSchema(std::move(*Schema));
    ASSERT_TRUE(Schema);
    const auto Accepted = DescribeMaterialShaderBindings(Reflection, *Schema);
    ASSERT_TRUE(Accepted);
    const FCompiledSurfaceBindingLayout Layout(*Accepted);
	ASSERT_TRUE(Layout.IsValid());
	ASSERT_EQ(Layout.GetEntries().size(), 3u);
    const auto View = std::ranges::find(Layout.GetEntries(), std::string("MaterialView"), &FCompiledSurfaceBindingLayout::FEntry::Name);
    const auto Material = std::ranges::find(Layout.GetEntries(), std::string("Material"), &FCompiledSurfaceBindingLayout::FEntry::Name);
    ASSERT_NE(View, Layout.GetEntries().end()); ASSERT_NE(Material, Layout.GetEntries().end());
    EXPECT_EQ(View->SetIndex, 3u); EXPECT_EQ(Material->BindingIndex, 11u);
	EXPECT_EQ(View->StaticSlot, ERHIUniformBufferStaticSlot::View);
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

TEST(FRendererSceneContractTests, CommandDescriptionsInvalidatePolicyAndRetainUnseenEntries)
{
	using namespace Durin;
	FMeshDrawDescriptionCache Cache;
	Cache.BeginSubmission();
	auto Command = std::make_shared<FMeshDrawDescription>();
	Command->Material = GetErrorMaterialRenderData();
	const FMeshDrawDescriptionCache::FKey Key{11, 2, Command->Material.Representation.GetRecordId(), 0};
	Cache.Store(Key, Command);
	Cache.EndSubmission();
	Cache.BeginSubmission();
	EXPECT_EQ(Cache.Find(Key, Command->Material), Command);
	auto ChangedMaterial = Command->Material;
	ChangedMaterial.PlanningPassIdentity.bTwoSided = !ChangedMaterial.PlanningPassIdentity.bTwoSided;
	EXPECT_FALSE(Cache.Find(Key, ChangedMaterial));
	for (uint32 Index = 0; Index < Key.size(); ++Index)
	{
		auto ChangedKey = Key;
		++ChangedKey[Index];
		EXPECT_FALSE(Cache.Find(ChangedKey, Command->Material));
	}
	Cache.EndSubmission();
	EXPECT_EQ(Cache.Num(), 1u);
	std::weak_ptr<const FMeshDrawDescription> Weak = Command;
	Cache.BeginSubmission();
	Cache.EndSubmission();
	EXPECT_EQ(Cache.Num(), 1u);
	Cache.BeginSubmission();
	EXPECT_EQ(Cache.Find(Key, Command->Material), Command);
	Cache.EndSubmission();
	Cache.Reset();
	EXPECT_FALSE(Weak.expired());
	Command.reset();
	EXPECT_TRUE(Weak.expired());
}

TEST(FRendererSceneContractTests, PreparationCacheBoundsRetentionAndAgesIdleEntries)
{
	using namespace Durin;
	FMeshDrawDescriptionCache Cache;
	Cache.BeginSubmission(1);
	auto Command = std::make_shared<FMeshDrawDescription>();
	const FMeshDrawDescriptionCache::FKey First{1};
	for (size_t Index = 1; Index <= FMeshDrawDescriptionCache::MaxEntries + 1; ++Index)
		Cache.Store({Index}, Command);
	ASSERT_GT(Cache.Num(), 0u);
	EXPECT_LE(Cache.Num(), FMeshDrawDescriptionCache::MaxEntries);
	EXPECT_LE(Cache.GetBudgetedBytes(), FMeshDrawDescriptionCache::MaxBytes);
	const FMeshDrawDescriptionCache::FKey Rejected{FMeshDrawDescriptionCache::MaxEntries + 1};
	EXPECT_FALSE(Cache.Find(Rejected, Command->Material));

	Cache.BeginSubmission(2);
	ASSERT_EQ(Cache.Find(First, Command->Material), Command);
	Cache.BeginSubmission(3);
	Cache.Store(Rejected, Command);
	EXPECT_FALSE(Cache.Find({2}, Command->Material));
	EXPECT_EQ(Cache.Find(First, Command->Material), Command);
	EXPECT_EQ(Cache.Find(Rejected, Command->Material), Command);

	Cache.BeginSubmission(3 + FMeshDrawDescriptionCache::MaxIdleFrames);
	Cache.EndSubmission();
	EXPECT_EQ(Cache.Num(), 0u);
	EXPECT_EQ(Cache.GetBudgetedBytes(), 0u);

	auto Oversize = std::make_shared<FMeshDrawDescription>();
	Oversize->SortKey.VertexFactory.reserve(FMeshDrawDescriptionCache::MaxBytes / sizeof(uint32));
	Cache.Store(First, Oversize);
	EXPECT_EQ(Cache.Num(), 0u);
}

TEST(FRendererSceneContractTests, CompactOrderingMatchesFullKeysAndRetainsTemplateStorage)
{
	using namespace Durin;
	FMeshDrawSortKey Original;
	Original.VertexFactory = {3, 7, 1};
	Original.PrimitiveId = 9;
	Original.BatchId = 2;
	Original.SelectedLODIndex = 1;
	Original.SectionIndex = 4;
	auto MakeVisible = [](const FMeshDrawSortKey& Full) {
		auto Owner = std::make_shared<FMeshDrawDescription>();
		Owner->SortKey = Full;
		FVisibleMeshDrawSortKey Visible;
		Visible.State = {Owner, &Owner->SortKey};
		Visible.PrimitiveId = Full.PrimitiveId;
		Visible.BatchId = Full.BatchId;
		Visible.SelectedLODIndex = Full.SelectedLODIndex;
		return Visible;
	};
	const auto Visible = MakeVisible(Original);
	EXPECT_EQ(Visible.GetState().VertexFactory, Original.VertexFactory);
	for (uint32 Field = 0; Field < 7; ++Field)
	{
		auto Changed = Original;
		switch (Field)
		{
		case 0: Changed.Pipeline[0]++; break;
		case 1: Changed.VertexFactory[0]++; break;
		case 2: Changed.Geometry[0]++; break;
		case 3: Changed.PrimitiveId++; Changed.SectionIndex = 0; break;
		case 4: Changed.BatchId++; Changed.SectionIndex = 0; break;
		case 5: Changed.SelectedLODIndex++; Changed.SectionIndex = 0; break;
		case 6: Changed.SectionIndex++; break;
		}
		const auto Other = MakeVisible(Changed);
		EXPECT_EQ(Visible <=> Other, Original <=> Changed) << Field;
	}
	auto Shared = Visible;
	Shared.PrimitiveId++;
	EXPECT_LT(Visible, Shared);
	EXPECT_EQ(Shared.GetState().VertexFactory.data(), Visible.GetState().VertexFactory.data());
}

TEST(FRendererSceneContractTests, ResolvesRegisteredMeshFactoriesWithoutFamilyDispatch)
{
	using namespace Durin;
	using namespace Durin::RendererPrivate;
	const auto Local = FindMeshVertexFactory(FStaticMeshBatchBinding{}.GetFactoryKey());
	const auto Spline = FindMeshVertexFactory(FSplineMeshBatchBinding{}.GetFactoryKey());
	ASSERT_TRUE(Local);
	ASSERT_TRUE(Spline);
	EXPECT_NE(Local->GetType().GetStableKey(), Spline->GetType().GetStableKey());
	EXPECT_NE(Local->GetLayoutKey(), Spline->GetLayoutKey());
	for (uint32 Pass = 0; Pass < 3; ++Pass)
	{
		ASSERT_NE(Local->GetShaderType(Pass), nullptr);
		ASSERT_NE(Spline->GetShaderType(Pass), nullptr);
		EXPECT_NE(Local->GetShaderType(Pass), Spline->GetShaderType(Pass));
	}
	EXPECT_EQ(Local->GetShaderType(99), nullptr);
	EXPECT_EQ(Spline->GetShaderType(99), nullptr);
	EXPECT_FALSE(FindMeshVertexFactory({0}));
	EXPECT_FALSE(RegisterMeshVertexFactory(nullptr));
	EXPECT_FALSE(RegisterMeshVertexFactory(Local));
	EXPECT_EQ(FindMeshVertexFactory(Local->GetType().GetStableKey()), Local);
	FShaderCompileOptions Options;
	const auto* SplineShader = Spline->GetShaderType(MaterialMeshPassForward);
	SplineShader->ModifyCompilationEnvironment({SplineShader, SplineShader->GetVirtualShaderPath(), SplineShader->GetEntryPoint(), SplineShader->GetFrequency()}, Options);
	EXPECT_TRUE(std::ranges::any_of(Options.Macros, [](const auto& Macro) {
		return Macro.Name == "DURIN_SPLINE_MESH" && Macro.Value == "1";
	}));
}

namespace Durin
{


	TEST(FRendererSceneContractTests, FamilyPipelineStateCapturesOutputLayoutAndGraphPolicy)
	{
		FRenderingThreadScope RenderingThread;
		EnqueueRenderCommand("FamilyPipelineStateTest", [](FRHICommandListImmediate&) {
			Tests::FRDGAllocationTestRHI RHI;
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


	TEST(FRendererSceneContractTests, AcceptedPipelineDoesNotRetryDescriptionsOrHideRequiredFailure)
	{
		FRenderingThreadScope RenderingThread;
		FThreadEvent Release;
		FRHICapabilities Caps;
		Caps.MaxComputeWorkGroupCount = {65535, 65535, 65535};
		FRHIPipelineStateCache Cache(Caps, {
			.FindGraphics = [](const auto&) -> FGraphicsPipelineStateRHIRef { return {}; },
			.FindCompute = [](const auto&) -> FComputePipelineStateRHIRef { return {}; },
			.CreateGraphics = [](const auto&, const auto&) -> FGraphicsPipelineStateRHIRef { return {}; },
			.CreateCompute = [&](const auto&, const auto&) {
				Release.Wait();
				return MakeRefCount<FRHIComputePipelineState>();
			}
		});
		auto Shader = MakeRefCount<FRHIShader>(FRHIShaderDesc(EShaderFrequency::Compute, {}));
		FComputePipelineStateInitializer Initializer;
		Initializer.ComputeShader = Shader;
		Initializer.PipelineLayout.BindingLayouts.emplace_back().BindingLayouts.emplace_back(
			EShaderStageFlags::Compute, 0, ERHIBindingType::UniformBuffer);
		auto Pipeline = Cache.GetCompute(Initializer, "ViewPreparationTest");
		std::vector<std::shared_ptr<FPipelineState>> Requests;
		FViewResourcePreparation Preparation{&Requests};
		if (Pipeline)
		{
			{
				FViewResourcePreparation::FBatch Batch(Preparation);
				Batch.Add(Pipeline);
			}
			EXPECT_EQ(Pipeline->GetState(), ERHIPipelineState::Pending);
			EXPECT_EQ(Requests.size(), 1u);
			EXPECT_EQ(Preparation.Descriptions, ERenderResourcePreparationState::Ready);
			Preparation.ObserveDraw(ERenderViewResult::RendererResourcesUnavailable);
			EXPECT_EQ(Preparation.Descriptions, ERenderResourcePreparationState::Failed);
		}
		Release.Trigger();
		ASSERT_TRUE(Pipeline);
	}

	TEST(FRendererSceneContractTests, ExtraPipelineVariantsAffectOnlyPrecacheCoverage)
	{
		bool bAttempted = false;
		auto MissingVariant = [&] { bAttempted = true; return false; };
		FViewResourcePreparation Draw;
		{
			FViewResourcePreparation::FBatch Batch(Draw);
			EXPECT_TRUE(Batch.PrepareVariant(false, MissingVariant));
			EXPECT_FALSE(bAttempted);
			EXPECT_FALSE(Batch.PrepareVariant(true, MissingVariant));
			EXPECT_TRUE(bAttempted);
		}
		std::vector<std::shared_ptr<FPipelineState>> Requests;
		FViewResourcePreparation Warmup{&Requests};
		{
			FViewResourcePreparation::FBatch Batch(Warmup);
			EXPECT_TRUE(Batch.PrepareVariant(false, MissingVariant));
			EXPECT_TRUE(Batch.PrepareVariant(true, [] { return true; }));
		}
		EXPECT_EQ(Warmup.Descriptions, ERenderResourcePreparationState::Failed);
	}

	TEST(FRendererSceneContractTests, RequiredFailureSurvivesIndependentPendingPreparation)
	{
		FViewResourcePreparation Preparation;
		{
			FViewResourcePreparation::FBatch Material(Preparation);
			Material.MarkResourcePending();
			Material.Observe(false);
		}
		Preparation.ObserveDraw(ERenderViewResult::Success);
		EXPECT_EQ(Preparation.Descriptions, ERenderResourcePreparationState::Pending);
		Preparation.ObserveDraw(ERenderViewResult::RendererResourcesUnavailable);
		EXPECT_EQ(Preparation.Descriptions, ERenderResourcePreparationState::Failed);

		// A later view in the same preparation request can also be waiting on a shader.
		Preparation.ObserveDraw(ERenderViewResult::RendererResourcesPending);
		EXPECT_EQ(Preparation.Descriptions, ERenderResourcePreparationState::Failed);
	}

	TEST(FRendererSceneContractTests, ResourcePreparationReadsSamplingSequenceWithoutBeginningHistory)
	{
		FRenderingThreadScope RenderingThread;
		EnqueueRenderCommand("RDGAllocatorTest", [](FRHICommandListImmediate&) {
			FSceneViewState State;
			EXPECT_EQ(State.GetVolumetricCloudHistory().GetSuccessfulSequence(), 0u);
			EXPECT_FALSE(State.GetVolumetricCloudHistory().IsSubmissionActive());
			FSceneViewTemporalMetadata Metadata;
			auto First = State.GetVolumetricCloudHistory().Begin(Metadata, 1, false);
			EXPECT_EQ(First.SuccessfulSequence, State.GetVolumetricCloudHistory().GetSuccessfulSequence());
			State.GetVolumetricCloudHistory().SetPendingClear(0, 0);
			State.GetVolumetricCloudHistory().Commit();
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

	TEST(FRendererSceneContractTests, InitOptionsAssignCameraToFamilyAndLeaveViewRectForInitViews)
	{
		FSceneViewFamily Left, Right;
		FSceneViewInitOptions Options(Right);
		Options.ViewState = FSceneViewStateIdAccess::Make(2);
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
		EXPECT_EQ(Submitted.ViewStateId, Options.ViewState);
		EXPECT_EQ(Submitted.ViewLocation, Options.ViewLocation);
		EXPECT_EQ(Submitted.ViewMatrix, Options.ViewMatrix);
		EXPECT_EQ(Submitted.ProjectionMatrix, Options.ProjectionMatrix);
		EXPECT_EQ(Submitted.ViewProjectionMatrix, Options.ProjectionMatrix * Options.ViewMatrix);
		EXPECT_EQ(Submitted.UnconstrainedViewRect, Options.UnconstrainedViewRect);
		EXPECT_EQ(Submitted.ViewRect, FSceneViewRect{});
		EXPECT_EQ(Submitted.AspectRatioConstraint, Options.AspectRatioConstraint);
		EXPECT_FALSE(Left.GetViews().front().ViewStateId.IsValid());
		EXPECT_EQ(Left.GetViews().front().UnconstrainedViewRect, FSceneViewRect{});
		Options.ViewProjectionMatrixOverride = Options.ViewMatrix;
		const FSceneView Capture(Options);
		EXPECT_EQ(Capture.ViewProjectionMatrix, Options.ViewMatrix);
		EXPECT_EQ(Capture.ViewRect, FSceneViewRect{});
	}

	TEST(FRendererSceneContractTests, SceneRenderAuthorsIntoCallerGraphAndAllocationFailureDoesNotPublish)
	{
		FRenderingThreadScope RenderingThread;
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
			auto& InstanceCullingManager = *Graph.AllocObject<FInstanceCullingManager>(Submission.GetSceneUniforms(), CullingResources);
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
#endif

#if !defined(DURIN_RENDERER_RDG_ALLOCATOR_TESTS)
TEST(FRendererSceneContractTests, SkyLightingDependencyPollingDoesNotDelayFirstOrFinalCapture)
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

TEST(FRendererSceneContractTests, SkyLightingFailureBackoffDoesNotBlockNewCaptureRequests)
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

TEST(FRendererSceneContractTests, SkyLightingPublishesOnlyCompletedJobs)
{
    using namespace Durin;
    const auto Device = AllocateRHIDeviceGeneration();
    FRHIGPUQueueTimeline Timeline(Device, {0});
    FSkyLightingSceneState Scene;
    auto Previous = std::make_shared<FSkyLightingGeneration>();
    Previous->Revision = 7;
    Scene.Published = Previous;
    auto Candidate = std::make_shared<FSkyLightingGeneration>();
    Candidate->Revision = 8;
    auto Completion = Timeline.Reserve();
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

TEST(FRendererSceneContractTests, SkyLightingUntimedUpdateClearsPreviousMeasurementAndStillPublishes)
{
    using namespace Durin;
    FRHIGPUQueueTimeline Timeline(AllocateRHIDeviceGeneration(), {0});
    FSkyLightingSceneState Scene;
    auto Status = std::make_shared<FSkyLightUpdateStatus>();
    Status->UpdateMilliseconds = 2.5;
    const auto Completion = Timeline.Reserve();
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

TEST(FRendererSceneContractTests, SkyLightingFailuresReleaseSchedulingButPreserveResultAndRetirementLease)
{
    using namespace Durin;
    for (const auto Failure : {ERHIGPUSubmissionState::Canceled, ERHIGPUSubmissionState::Failed, ERHIGPUSubmissionState::DeviceLost})
    {
        const auto Device = AllocateRHIDeviceGeneration();
        FRHIGPUQueueTimeline Timeline(Device, {0});
        FSkyLightingSceneState Scene;
        auto Previous = std::make_shared<FSkyLightingGeneration>();
        Previous->Revision = 7;
        Scene.Published = Previous;
        auto Candidate = std::make_shared<FSkyLightingGeneration>();
        const std::weak_ptr<const FSkyLightingGeneration> Lease = Candidate;
        auto Completion = Timeline.Reserve();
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

TEST(FRendererSceneContractTests, SkyLightingChangedAuthorityNeverPublishesCompletedOldJob)
{
    using namespace Durin;
    FRHIGPUQueueTimeline Timeline(AllocateRHIDeviceGeneration(), {0});
    FSkyLightingSceneState Scene;
    const auto Completion = Timeline.Reserve();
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

TEST(FRendererSceneContractTests, RetirementReleasesCompletedWorkDuringCollection)
{
    using namespace Durin;
    FRHIGPUQueueTimeline Timeline(AllocateRHIDeviceGeneration(), {0});
    FRendererResourceRetirementQueue Retirement;
    auto Resource = std::make_shared<int>(7);
    const std::weak_ptr<int> Lease = Resource;
    const auto Completion = Timeline.Reserve();
    Retirement.Retire(std::move(Resource), Completion);
    ASSERT_TRUE(Timeline.MarkSubmitted(Completion));
    Retirement.Collect();
    EXPECT_FALSE(Lease.expired());
    ASSERT_TRUE(Timeline.ObserveCompleted(Completion));
    Retirement.Collect();
    EXPECT_TRUE(Lease.expired());
}

TEST(FRendererSceneContractTests, HitProxyCacheRetainsTextureIdentityUntilInvalidation)
{
    using namespace Durin;
    FRenderingThreadScope RenderingThread;
    EnqueueRenderCommand("RetainHitProxyTextureIdentity", [](FRHICommandListImmediate&) {
        class FTrackedTexture final : public FRHITexture
        {
        public:
            explicit FTrackedTexture(bool& InDestroyed)
                : FRHITexture(FRHITextureCreateDesc::Create2D("CachedIdentity", 1, 1, EPixelFormat::RGBA8_UNORM)), Destroyed(InDestroyed) {}
            ~FTrackedTexture() override { Destroyed = true; }
        private:
            bool& Destroyed;
        };
        bool bDestroyed = false;
        FHitProxyMapCache Cache;
        FTextureRHIRef Texture = MakeRefCount<FTrackedTexture>(bDestroyed);
        auto* Identity = Texture.GetReference();
        Cache.Publish_RenderThread({}, FHitProxyMap::Create(1, 1, FByteBuffer(sizeof(FHitProxyPixel))), false, {Texture});
        Texture = nullptr;
        EXPECT_EQ(Identity->GetRefCount(), 1u);
        EXPECT_FALSE(bDestroyed);
        Cache.Invalidate_RenderThread();
        RHIFlushDeferredResources();
        EXPECT_TRUE(bDestroyed);
    });
    FlushRenderingCommands();
}

TEST(FRendererSceneContractTests, ViewportPreparationNeverBlocksInteractiveRendering)
{
    using namespace Durin;
    FRenderingThreadScope RenderingThread;
    auto Viewport = FSceneViewport::CreateOffscreen(nullptr);
    Viewport->RequestResourcePreparation();
    EnqueueRenderCommand("RecheckViewportPreparation", [&](FRHICommandListImmediate& Commands) {
        FTestViewStateRenderer Renderer;
        FSceneViewInitOptions View;
        auto Output = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2D("Viewport", 128, 64, EPixelFormat::RGBA16_FLOAT));
        View.UnconstrainedViewRect = {0, 0, 64, 64};
        const FMatrix CaptureClip = Math::TranslationMatrix(FVector3(4.0, 2.0, 1.0));
        View.ViewProjectionMatrixOverride = CaptureClip;
        EXPECT_EQ(Viewport->RenderViewFamily_RenderThread(Renderer, Commands, FSceneViewFamily(nullptr, View), Output).Result, ERenderViewResult::Success);
        View.UnconstrainedViewRect.Width = 128;
        EXPECT_EQ(Viewport->RenderViewFamily_RenderThread(Renderer, Commands, FSceneViewFamily(nullptr, View), Output).Result, ERenderViewResult::Success);
        EXPECT_EQ(Viewport->GetResourcePreparationProgress_RenderThread().State, ERenderResourcePreparationState::Ready);
        EXPECT_EQ(Renderer.PrepareCount, 1u);
        EXPECT_EQ(Renderer.RenderCount, 2u);
        EXPECT_EQ(Renderer.PreparedClip, CaptureClip);
        EXPECT_EQ(Renderer.RenderedClip, CaptureClip);
        View.UnconstrainedViewRect.Width = 64;
        EXPECT_EQ(Viewport->RenderViewFamily_RenderThread(Renderer, Commands, FSceneViewFamily(nullptr, View), Output).Result, ERenderViewResult::Success);
        EXPECT_EQ(Renderer.RenderCount, 3u);
        Viewport->RequestResourcePreparation();
        View.UnconstrainedViewRect.Width = 128;
        EXPECT_EQ(Viewport->RenderViewFamily_RenderThread(Renderer, Commands, FSceneViewFamily(nullptr, View), Output).Result, ERenderViewResult::Success);
        EXPECT_EQ(Renderer.PrepareCount, 2u);
        EXPECT_EQ(Viewport->GetResourcePreparationProgress_RenderThread().State, ERenderResourcePreparationState::Pending);
    });
    FlushRenderingCommands();
}

TEST(FRendererSceneContractTests, ViewportRefreshesOnlyTheStaleFamilyPreparation)
{
	using namespace Durin;
	FRenderingThreadScope RenderingThread;
	auto Viewport = FSceneViewport::CreateOffscreen(nullptr);
	Viewport->RequestResourcePreparation();
	EnqueueRenderCommand("RefreshSplitViewportPreparation", [&](FRHICommandListImmediate&) {
		FSceneView Left, Right;
		std::array Requests{FViewPreparationRequest{Left, {}}, FViewPreparationRequest{Right, {}}};
		Viewport->GetViewPreparations_RenderThread(Requests);
		const auto First = Requests[0].Handle;
		const auto Second = Requests[1].Handle;
		Second.Complete_RenderThread(ERenderResourcePreparationState::Ready);
		EXPECT_TRUE(First.NeedsPreparation());
		First.Retire_RenderThread(ERenderResourcePreparationState::Stale);
		Viewport->GetViewPreparations_RenderThread(Requests);
		EXPECT_EQ(Requests[1].Handle.GetProgress().State, ERenderResourcePreparationState::Ready);
		EXPECT_TRUE(Requests[0].Handle.NeedsPreparation());
		Requests[0].Handle.Complete_RenderThread(ERenderResourcePreparationState::Ready);
		EXPECT_EQ(First.GetProgress().State, ERenderResourcePreparationState::Stale);
		EXPECT_EQ(Viewport->GetResourcePreparationProgress_RenderThread().State, ERenderResourcePreparationState::Ready);
	});
	FlushRenderingCommands();
}

TEST(FRendererSceneContractTests, RetirementShutdownDrainsDeviceBeforeReleasingFailedLeases)
{
    using namespace Durin;
    Testing::FVisibilityReadbackContext Context;
    FRHICommandListExecutor Executor(Context);
    FRHIGPUQueueTimeline Timeline(AllocateRHIDeviceGeneration(), {0});
    FRendererResourceRetirementQueue Retirement;
    const auto Completion = Timeline.Reserve();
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

TEST(FRendererSceneContractTests, RetirementNeedsNeitherSceneNorNewWorkAndHonorsCanceledPrefix)
{
    using namespace Durin;
    FRHIGPUQueueTimeline Timeline(AllocateRHIDeviceGeneration(), {0});
    FRendererResourceRetirementQueue Retirement;
    const auto Prior = Timeline.Reserve();
    const auto Canceled = Timeline.Reserve();
    ASSERT_TRUE(Timeline.MarkSubmitted(Prior));
    ASSERT_TRUE(Timeline.Cancel(Canceled));
    std::weak_ptr<int> Lease;
    {
        auto SceneOwned = std::make_shared<int>(42);
        Lease = SceneOwned;
        Retirement.Retire(SceneOwned, Canceled);
    }
    Retirement.Collect();
    EXPECT_FALSE(Lease.expired());
    ASSERT_TRUE(Timeline.ObserveCompleted(Prior));
    Retirement.Collect();
    EXPECT_TRUE(Lease.expired());
}

TEST(FRendererSceneContractTests, CollectionSnapshotsDoNotMergeAcrossConsumersOrRemoval)
{
    using namespace Durin;
    FRenderingThreadScope RenderingThread;
    FSceneTestOwner SceneOwner;
    auto& Scene = *SceneOwner;
    const FGuid Id(5, 6, 7, 8);
    auto First = std::make_shared<FMaterialParameterCollectionSnapshot>();
    First->Layout.CollectionId = Id; First->Version = 1;
    auto Second = std::make_shared<FMaterialParameterCollectionSnapshot>(*First);
    Second->Version = 2;
    std::promise<void> Started, Release;
    auto StartedEvent = Started.get_future();
    auto ReleaseEvent = Release.get_future().share();
    EnqueueRenderCommand("BlockCollectionPublication", [&](FRHICommandListImmediate&) {
        Started.set_value(); ReleaseEvent.wait();
    });
    StartedEvent.wait();
    Scene.UpdateMaterialParameterCollection(First);
    std::shared_ptr<const FMaterialParameterCollectionSnapshot> Between, Removed, Final;
    EnqueueRenderCommand("ReadFirstCollection", [&](FRHICommandListImmediate&) {
        Between = Scene.GetMaterialParameterCollection_RenderThread(Id);
    });
    Scene.UpdateMaterialParameterCollection(Second);
    Scene.RemoveMaterialParameterCollection(Id);
    EnqueueRenderCommand("ReadRemovedCollection", [&](FRHICommandListImmediate&) {
        Removed = Scene.GetMaterialParameterCollection_RenderThread(Id);
    });
    Scene.UpdateMaterialParameterCollection(First);
    EnqueueRenderCommand("ReadRepublishedCollection", [&](FRHICommandListImmediate&) {
        Final = Scene.GetMaterialParameterCollection_RenderThread(Id);
    });
    Release.set_value();
    FlushRenderingCommands();
    EXPECT_EQ(Between, First);
    EXPECT_FALSE(Removed);
    EXPECT_EQ(Final, First);
}

TEST(FRendererSceneContractTests, OnlyTheUnreadyBatchIsExcludedAcrossPassBuckets)
{
    using namespace Durin;
    FPreparedStaticMeshView Receiver;
    Receiver.Primitives.resize(3);
    Receiver.Primitives[0].PrimitiveId = FPrimitiveComponentId(11);
    Receiver.Primitives[1].PrimitiveId = FPrimitiveComponentId(22);
    Receiver.Primitives[2].PrimitiveId = FPrimitiveComponentId(11);
    Receiver.Opaque.push_back({.ResolvedIndex = 0, .PrimitiveIndex = 0});
    Receiver.Opaque.push_back({.ResolvedIndex = 1, .PrimitiveIndex = 1});
    Receiver.Masked.push_back({.ResolvedIndex = 2, .PrimitiveIndex = 2});
    Receiver.Translucent.push_back({.ResolvedIndex = 3, .PrimitiveIndex = 0});
    Receiver.Opaque[0].SortKey.BatchId = 4;
    Receiver.Opaque[1].SortKey.BatchId = 7;
    Receiver.Masked[0].SortKey.BatchId = 7;
    Receiver.Translucent[0].SortKey.BatchId = 7;
    const auto Original = Receiver;
    FResolvedStaticMeshView Resolved;
    Resolved.Draws.resize(4);
    for (auto& Draw : Resolved.Draws) Draw.bReady = true;
    Resolved.Draws[2].bReady = false;
    EXPECT_EQ(AdmitStaticMeshDraws(Receiver, Resolved), 1u);
    ASSERT_EQ(Receiver.Opaque.size(), 2u);
    EXPECT_EQ(Receiver.Opaque.front().ResolvedIndex, 0u);
    EXPECT_TRUE(Receiver.Masked.empty());
    EXPECT_TRUE(Receiver.Translucent.empty());
    // No permanent visibility state: the next submission can admit the component.
    Receiver = Original;
    Resolved.Draws[2].bReady = true;
    AdmitStaticMeshDraws(Receiver, Resolved);
    EXPECT_EQ(Receiver.GetNumSections(), 4u);
    Receiver.UnavailableBatches.push_back({FPrimitiveComponentId(22), 7});
    AdmitStaticMeshDraws(Receiver, Resolved);
    EXPECT_EQ(Receiver.GetNumSections(), 3u);
    EXPECT_EQ(Receiver.Opaque.front().ResolvedIndex, 0u);
}


TEST(FRendererSceneContractTests, ShadowOnlyPendingComponentIsExcludedFromItsOwnCascade)
{
    using namespace Durin;
    FPreparedStaticMeshView Receiver;
    Receiver.Primitives.resize(2);
    Receiver.Primitives[0].PrimitiveId = FPrimitiveComponentId(1);
    Receiver.Primitives[1].PrimitiveId = FPrimitiveComponentId(2);
    Receiver.Opaque = {{.ResolvedIndex = 0, .PrimitiveIndex = 0}, {.ResolvedIndex = 1, .PrimitiveIndex = 1}};
    FResolvedStaticMeshView Ready;
    Ready.Draws.resize(2); for (auto& Draw : Ready.Draws) Draw.bReady = true;
    std::array Shadows{Receiver, Receiver};
    FResolvedStaticMeshView Pending;
    Pending.Draws.resize(2);
    Pending.Draws[1].bReady = true;
    EXPECT_EQ(AdmitStaticMeshDraws(Receiver, Ready), 0u);
    EXPECT_EQ(AdmitStaticMeshDraws(Shadows[0], Ready), 0u);
    EXPECT_EQ(AdmitStaticMeshDraws(Shadows[1], Pending), 1u);
    EXPECT_EQ(Receiver.Opaque.size(), 2u);
    EXPECT_EQ(Shadows[0].Opaque.size(), 2u);
    ASSERT_EQ(Shadows[1].Opaque.size(), 1u);
    EXPECT_EQ(Shadows[1].Opaque.front().ResolvedIndex, 1u);
}

#endif
