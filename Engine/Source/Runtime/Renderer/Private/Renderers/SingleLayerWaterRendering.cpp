#include "Renderers/SingleLayerWaterRendering.h"
#include "Renderers/ViewInfo.h"
#include "Renderers/SingleLayerWaterPass.h"
#include "Rendering/SceneInterface.h"
#include "Rendering/WaterSceneData.h"
#include "Renderers/SceneViewPreparation.h"
#include "Renderers/BaseSceneRendering.h"
#include "Renderers/ScreenPass.h"
#include "RenderPipelineCreation.h"
#include "Resources/RenderTargetLayouts.h"
#include "Shader/ShaderCompilerCore.h"
#include "RHIResources.h"

#include "RDG/RDG.h"
#include "RDG/RDGParameterStruct.h"
#include "RDG/RDGShaderParameterStruct.h"
#include "Math/Operations.h"
#include "RHICommandList.h"
#include "Renderers/SceneEnvironment.h"
#include "Renderers/MeshPassProcessor.h"
#include "Renderers/SceneRenderGraphTypes.h"
#include "SceneView.h"

namespace Durin
{
	class FWaterSnapshotFragmentShader final : public FGlobalShader
	{
	public:
		BEGIN_RDG_SHADER_PARAMETER_STRUCT(FWaterSnapshotFragmentShader,
			"FWaterSnapshotParameters", ERDGPassType::Graphics)
			RDG_SHADER_TEXTURE_SRV(SceneColor, "Texture2D")
			RDG_SHADER_TEXTURE_SRV(WaterSnapshotDepth, "Texture2D")
			RENDER_TARGET_BINDING_SLOTS()
		END_RDG_SHADER_PARAMETER_STRUCT()
		DURIN_DECLARE_GLOBAL_SHADER(FWaterSnapshotFragmentShader, FGlobalShader, "/Engine/PostProcess",
			EShaderFrequency::Fragment, "WaterSnapshotFragmentMain");
	};
	DURIN_IMPLEMENT_GLOBAL_SHADER(FWaterSnapshotFragmentShader);

	class FWaterReflectionFragmentShader final : public FGlobalShader
	{
	public:
		BEGIN_RDG_SHADER_PARAMETER_STRUCT(FWaterReflectionFragmentShader,
			"FWaterReflectionParameters", ERDGPassType::Graphics)
			RDG_SHADER_TEXTURE_SRV(WaterReflectionDepth, "Texture2D")
			RDG_SHADER_TEXTURE_SRV(WaterReflectionNormalRoughness, "Texture2D")
			RDG_SHADER_TEXTURE_SRV(WaterReflectionSpecularF0, "Texture2D")
			RDG_SHADER_TEXTURE_SRV(WaterReflectionEnvironment, "TextureCube")
			RDG_SHADER_TEXTURE_SRV(WaterReflectionBrdfLut, "Texture2D")
			RDG_SHADER_SAMPLER(WaterReflectionSampler)
			RDG_SHADER_UNIFORM_BUFFER_DYNAMIC(WaterReflectionView)
			RDG_SHADER_UNIFORM_BUFFER_DYNAMIC(WaterReflectionLighting)
			RENDER_TARGET_BINDING_SLOTS()
		END_RDG_SHADER_PARAMETER_STRUCT()
		DURIN_DECLARE_GLOBAL_SHADER(FWaterReflectionFragmentShader, FGlobalShader, "/Engine/PostProcess",
			EShaderFrequency::Fragment, "WaterReflectionFragmentMain");
	};
	DURIN_IMPLEMENT_GLOBAL_SHADER(FWaterReflectionFragmentShader);

	namespace
	{
		using namespace RendererPrivate;
		const FGlobalShaderSetRegistration GWaterSnapshotShaderSet("Renderer", "Water.Snapshot",
			EShaderRequestEligibility::GameAndEditor,
			{&FPostProcessVertexShader::StaticType(), &FWaterSnapshotFragmentShader::StaticType()});
		const FGlobalShaderSetRegistration GWaterReflectionShaderSet("Renderer", "Water.SkyReflection",
			EShaderRequestEligibility::GameAndEditor,
			{&FPostProcessVertexShader::StaticType(), &FWaterReflectionFragmentShader::StaticType()});

		auto PrepareWaterSnapshot_RenderThread(FRHICommandListImmediate& Commands,
			FFullscreenGeometryResources& Geometry, FPreparedWaterSnapshot& Out) -> bool
		{
			Geometry.EnsureResources_RenderThread(Commands);
			const auto& Map = GetGlobalShaderMap();
			Out.VertexShader = Map.GetShader<FPostProcessVertexShader>();
			Out.FragmentShader = Map.GetShader<FWaterSnapshotFragmentShader>();
			auto* Vertex = Out.VertexShader.GetRHIShader(false);
			auto* Fragment = Out.FragmentShader.GetRHIShader(false);
			if (!Vertex || !Fragment) return false;
			FRHIRenderTargetLayout Targets;
			Targets.NumColorRenderTargets = 2;
			Targets.ColorAttachments[0].RenderTarget = MakeRDGAttachmentLayout(EPixelFormat::RGBA16_FLOAT,
				ERHIAccess::ColorAttachmentReadWrite, ERHIRenderTargetLoadAction::DontCare);
			Targets.ColorAttachments[1].RenderTarget = MakeRDGAttachmentLayout(EPixelFormat::R32_FLOAT,
				ERHIAccess::ColorAttachmentReadWrite, ERHIRenderTargetLoadAction::DontCare);
			Out.VertexDeclaration = Geometry.GetVertexDeclaration_RenderThread();
			Out.Pipeline = CreateScreenPassPipeline(Vertex, Fragment, Out.VertexDeclaration,
				Out.FragmentShader.GetPipelineLayout(), Targets);
			return !FRenderPipelinePreparationBatch::ShouldPrecachePipelines()
				|| FRenderPipelinePreparationBatch::PrecacheGraphicsPipeline(Out.Pipeline);
		}

		auto PrepareWaterReflection_RenderThread(const FFullscreenGeometryResources& Geometry) -> std::optional<FPreparedWaterReflection>
		{
			FPreparedWaterReflection Out;
			const auto& Map = GetGlobalShaderMap();
			Out.VertexShader = Map.GetShader<FPostProcessVertexShader>();
			Out.FragmentShader = Map.GetShader<FWaterReflectionFragmentShader>();
			auto* Vertex = Out.VertexShader.GetRHIShader(false);
			auto* Fragment = Out.FragmentShader.GetRHIShader(false);
			if (!Vertex || !Fragment) return {};
			Out.VertexDeclaration = Geometry.GetVertexDeclaration_RenderThread();
			Out.Pipeline = CreateScreenPassPipeline(Vertex, Fragment, Out.VertexDeclaration,
				Out.FragmentShader.GetPipelineLayout(), RenderTargetLayouts::MakeGraphHybridDeferredOutput());
			Out.Pipeline.BlendState = RHICreateBlendState({FRHIColorBlendState{
				.bEnable = true, .SrcColorFactor = ERHIBlendFactor::One, .DstColorFactor = ERHIBlendFactor::One,
				.ColorWriteMask = ERHIColorWriteMask::Red | ERHIColorWriteMask::Green | ERHIColorWriteMask::Blue}});
			// A failed optional PSO must not fail the view's required preparation requests.
			const auto Request = PipelineStateCache::PrecacheGraphicsPipelineState(Out.Pipeline);
			if (!Request) return {};
			const auto Status = Request->GetState();
			if (Status == ERHIPipelineState::Pending && FRenderPipelinePreparationBatch::ShouldPrecachePipelines())
				FRenderPipelinePreparationBatch::MarkResourcePending();
			if (Status == ERHIPipelineState::Failed || Status == ERHIPipelineState::Canceled) return {};
			return Out;
		}

		auto CreateWaterReflectionViewUniform(FRHICommandListImmediate& Commands, const FSceneView& View)
			-> FRHIUniformBufferRange
		{
			FMatrix ViewToWorld;
			if (!Math::TryInverse(View.GetTranslatedWorldToView(), ViewToWorld, 1.0e-12)) return {};
			struct alignas(16) FViewUniform
			{
				FMatrix4f ViewToWorld;
				std::array<FVector4f, 4> Projection;
				FVector4f DepthParameters;
				FVector4f Viewport;
			};
			const auto Projection = Math::TransposeToFloat(View.ProjectionMatrix);
			const FViewUniform Data{Math::TransposeToFloat(ViewToWorld),
				{Projection[0], Projection[1], Projection[2], Projection[3]},
				{View.DepthConvention == ESceneDepthConvention::ReversedZ ? 0.f : 1.f, 0.f, 0.f, 0.f},
				{float(View.ViewRect.X), float(View.ViewRect.Y), float(View.ViewRect.Width), float(View.ViewRect.Height)}};
			return Commands.CreateUniformBufferRange(&Data, sizeof(Data));
		}

		constexpr FRHITextureSubresourceRange ColorRange{ERHITextureAspect::Color, 0, 1, 0, 1};
		constexpr FRHITextureSubresourceRange DepthRange{ERHITextureAspect::Depth, 0, 1, 0, 1};

		void SetWaterViewRect(FRHICommandListImmediate& Commands, const FSceneView& View)
		{
			RendererPrivate::SetViewportAndScissor(Commands, View.ViewRect);
		}

		BEGIN_RDG_PARAMETERS(FWaterDepthParameters)
			RDG_PARAMETER_FIELD(View, (FViewUniformBufferRef), MakeViewUniformMetadata)
			RDG_PARAMETER_FIELD(SingleLayerWater, (FWaterPassUniformBufferRef), MakeWaterPassUniformMetadata)
			RDG_PARAMETER_FIELD(InstanceCulling, (FInstanceCullingDrawParams), MakeRDGNestedFieldMetadata)
			RDG_PARAMETER_FIELD(RenderTargets, (FRenderTargetBindingSlots), MakeRDGNestedFieldMetadata)
		END_RDG_PARAMETERS();
		DEFINE_RDG_PARAMETERS(FWaterDepthParameters)

		template<typename P, typename T>
		constexpr auto WaterTextureSRV(const char* Name, uint32 Offset)
		{
			return MakeRDGTextureSRVMetadata<P, T, ERDGPassType::Graphics>(Name, Offset);
		}

		BEGIN_RDG_PARAMETERS(FWaterShadingParameters)
			RDG_PARAMETER_FIELD(View, (FViewUniformBufferRef), MakeViewUniformMetadata)
			RDG_PARAMETER_FIELD(SingleLayerWater, (FWaterPassUniformBufferRef), MakeWaterPassUniformMetadata)
			RDG_PARAMETER_FIELD(InstanceCulling, (FInstanceCullingDrawParams), MakeRDGNestedFieldMetadata)
			RDG_PARAMETER_FIELD(BasePass, (TRDGUniformBufferRef<FBasePassUniformParameters>), MakeBasePassUniformMetadata)
			RDG_PARAMETER_FIELD(RenderTargets, (FRenderTargetBindingSlots), MakeRDGNestedFieldMetadata)
		END_RDG_PARAMETERS();
		DEFINE_RDG_PARAMETERS(FWaterShadingParameters)

	}

	auto FSingleLayerWaterPassUniformParameters::GetRDGParametersMetadata() -> const FRDGParametersMetadata*
	{
		using P = FSingleLayerWaterPassUniformParameters;
		static const std::array Members{
			MakeMeshShaderBufferReadMetadata<P, FRDGBufferSRVRef>("WaterData", offsetof(P, WaterData)),
			WaterTextureSRV<P, FRDGTextureSRVRef>("WaterBackgroundColor", offsetof(P, WaterBackgroundColor)),
			WaterTextureSRV<P, FRDGTextureSRVRef>("WaterBackgroundDepth", offsetof(P, WaterBackgroundDepth)),
			WaterTextureSRV<P, FRDGTextureSRVRef>("WaterCoverage", offsetof(P, WaterCoverage)),
			WithRDGShaderBinding(MakeRDGOpaqueMemberMetadata<P, P::FWaterViewUniform>("WaterView", offsetof(P, WaterView)),
				ERHIBindingType::UniformBufferDynamic)};
		static const auto Metadata = MakeInlineRDGParametersMetadata<P>("FSingleLayerWaterPassUniformParameters",
			Members, true, ERHIUniformBufferStaticSlot::SingleLayerWater);
		return &Metadata;
	}

	auto CreateWaterDataUniformBuffer(FRDGBuilder& Graph, const FSceneInterface* Scene) -> FWaterPassUniformBufferRef
	{
		const auto Data = Scene ? Scene->GetWaterData_RenderThread() : nullptr;
		FRDGBufferSRVRef WaterData;
		if (Data && Data->GetBuffer())
		{
			const auto& Buffer = Data->GetBuffer();
			const auto External = Graph.RegisterExternalBuffer(Buffer, "Water.Data",
				ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
			WaterData = Graph.CreateSRV(External, 0, Buffer->GetSize());
		}
		else
		{
			// A material preview without a Water Zone reads a zero body count.
			const FVector4f Empty(0.f);
			const auto Buffer = Graph.CreateStructuredBuffer("Water.EmptyData", sizeof(Empty), std::as_bytes(std::span(&Empty, 1)));
			WaterData = Graph.CreateSRV(Buffer, 0, sizeof(Empty));
		}
		return Graph.CreateUniformBuffer(FSingleLayerWaterPassUniformParameters{.WaterData = WaterData});
	}

	auto PrepareSingleLayerWaterResources(FRHICommandListImmediate& Commands, FFullscreenGeometryResources& Geometry,
		const FPreparedStaticMeshView& Meshes, FResolvedSceneResources& Resolved,
		bool bEnableReflections) -> bool
	{
		const auto IsReadyWater = [&](const FPreparedStaticMeshDraw& Draw) {
			return Resolved.Receiver.StaticMeshes.IsReady(Draw)
				&& Draw.Command->PipelinePass == EMeshPipelinePass::SingleLayerWater;
		};
		if (!std::ranges::any_of(Meshes.Opaque, IsReadyWater) && !std::ranges::any_of(Meshes.Masked, IsReadyWater))
			return true;
		if (!PrepareWaterSnapshot_RenderThread(Commands, Geometry, Resolved.WaterSnapshot.emplace())) return false;
		if (bEnableReflections && Resolved.Receiver.StaticMeshes.Environment)
			Resolved.WaterReflection = PrepareWaterReflection_RenderThread(Geometry);
		return true;
	}

	auto AddSingleLayerWaterPasses(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, const FViewInfo& View,
		const FSceneColorGraphOutput& Base,
		const FResolvedSceneResources& Resolved, const FFullscreenGeometryResources& Geometry,
		const FSceneEnvironmentInputs& Environment,
		FSceneTextureExtent Extent) -> void
	{
		using namespace RendererPrivate;
		const auto& Meshes = Resolved.Receiver.StaticMeshes;
		const auto& Draws = Meshes.GetMeshDrawCommandPass(EMeshPipelinePass::SingleLayerWater);
		const auto& DepthDraws = Meshes.GetMeshDrawCommandPass(EMeshPipelinePass::SingleLayerWaterDepth);
		if (!Resolved.WaterSnapshot || (Draws.GetMeshDrawCommands().empty() && DepthDraws.GetMeshDrawCommands().empty())) return;

		auto Texture = [&](const char* Name, EPixelFormat Format) {
			return Graph.CreateTexture({.Texture = FRHITextureCreateDesc::Create2D(Name, Extent.Width, Extent.Height, Format)
				.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource)
				.SetClearValue(FClearValueBinding(0.0f, 0.0f, 0.0f, 0.0f))}, Name);
		};
		const auto BackgroundColor = Texture("Water.BackgroundColor", EPixelFormat::RGBA16_FLOAT);
		const auto BackgroundDepth = Texture("Water.BackgroundDeviceZ", EPixelFormat::R32_FLOAT);
		const auto Coverage = Texture("Water.Coverage", EPixelFormat::R8_UNORM);
		const auto NormalRoughness = Texture("Water.NormalRoughness", EPixelFormat::RGBA16_FLOAT);
		const auto SpecularF0 = Texture("Water.SpecularF0", EPixelFormat::RGBA16_FLOAT);
		auto Snapshot = Graph.AllocParameters<FWaterSnapshotFragmentShader::FParameters>();
		Snapshot->SceneColor = Graph.CreateSRV(Base.Color.Texture, ColorRange);
		Snapshot->WaterSnapshotDepth = Graph.CreateSRV(Base.Depth, DepthRange);
		Snapshot->RenderTargets[1] = {BackgroundDepth, ColorRange, ERHIRenderTargetLoadAction::DontCare};
		Snapshot->RenderTargets[0] = {BackgroundColor, ColorRange, ERHIRenderTargetLoadAction::DontCare};
		(void)AddFullscreenPass(Graph, "Water.Snapshot", Snapshot,
			Geometry, *Resolved.WaterSnapshot, View.ViewRect);

		const auto InstanceCulling = Meshes.GetInstanceCullingDrawParams(Graph, Resolved.SceneUniformBuffer);
		auto Depth = Graph.AllocParameters<FWaterDepthParameters>();
		Depth->View = View.GetShaderParameters();
		if (DepthDraws.UsesWaterData()) Depth->SingleLayerWater = Resolved.WaterDataUniformBuffer;
		Depth->InstanceCulling = InstanceCulling;
		Depth->RenderTargets.DepthStencil = {Base.Depth, DepthRange};
		Depth->RenderTargets[0] = {Coverage, ColorRange, ERHIRenderTargetLoadAction::Clear};
		(void)Graph.AddRasterPass(RDG_EVENT_NAME("Water.NearestDepth"), Depth,
			[&View, &DepthDraws](FRHICommandListImmediate& Commands, const FWaterDepthParameters& P) {
				SetWaterViewRect(Commands, View);
				FMeshDrawCommandStateCache Cache;
				for (const auto& Draw : DepthDraws.GetMeshDrawCommands())
					(void)Draw.SubmitDraw(Commands, &Cache, {.PassParameters = &P.InstanceCulling});
			});

		auto Shading = Graph.AllocParameters<FWaterShadingParameters>();
		Shading->View = View.GetShaderParameters();
		Shading->InstanceCulling = InstanceCulling;
		const auto Projection = Math::TransposeToFloat(View.ProjectionMatrix);
		Shading->SingleLayerWater = Graph.CreateUniformBuffer(FSingleLayerWaterPassUniformParameters{
			Draws.UsesWaterData() ? Resolved.WaterDataUniformBuffer->WaterData : nullptr,
			Graph.CreateSRV(BackgroundColor, ColorRange),
			Graph.CreateSRV(BackgroundDepth, ColorRange),
			Graph.CreateSRV(Coverage, ColorRange),
			{{Projection[0], Projection[1], Projection[2], Projection[3]},
				FVector4f(View.DepthConvention == ESceneDepthConvention::ReversedZ ? 0.0f : 1.0f,
					0.0f, View.Settings.Mode.bEnableWaterRefractionMask ? 1.0f : 0.0f, 0.0f)}});
		Shading->BasePass = CreateBasePassUniformBuffer(Graph, Resolved, {EMeshPipelinePass::SingleLayerWater});
		Shading->RenderTargets.DepthStencil = {Base.Depth, DepthRange};
		Shading->RenderTargets[0] = {Base.Color.Texture, ColorRange};
		Shading->RenderTargets[1] = {NormalRoughness, ColorRange, ERHIRenderTargetLoadAction::Clear};
		Shading->RenderTargets[2] = {SpecularF0, ColorRange, ERHIRenderTargetLoadAction::Clear};
		(void)Graph.AddRasterPass(RDG_EVENT_NAME("Water.Shading"), Shading,
			[&View, &Draws](FRHICommandListImmediate& Commands, const FWaterShadingParameters& P) {
				SetWaterViewRect(Commands, View);
				FMeshDrawCommandStateCache Cache;
				for (const auto& Draw : Draws.GetMeshDrawCommands())
					(void)Draw.SubmitDraw(Commands, &Cache, {.PassParameters = &P.InstanceCulling});
			});
		if (!Resolved.WaterReflection || !Environment.Sampler || !Environment.Prefiltered.Texture
			|| !Environment.BrdfLut.Texture || !Resolved.Lighting.UniformBuffer.Buffer)
			return;
		const auto ViewUniform = CreateWaterReflectionViewUniform(Commands, View);
		if (!ViewUniform.Buffer) return;

		using FReflectionParameters = FWaterReflectionFragmentShader::FParameters;
		auto Reflection = Graph.AllocParameters<FReflectionParameters>();
		Reflection->WaterReflectionDepth = Graph.CreateSRV(Base.Depth, DepthRange);
		Reflection->WaterReflectionNormalRoughness = Graph.CreateSRV(NormalRoughness, ColorRange);
		Reflection->WaterReflectionSpecularF0 = Graph.CreateSRV(SpecularF0, ColorRange);
		Reflection->WaterReflectionEnvironment = Graph.CreateSRV(Environment.Prefiltered.Texture, Environment.Prefiltered.Range);
		Reflection->WaterReflectionBrdfLut = Graph.CreateSRV(Environment.BrdfLut.Texture, Environment.BrdfLut.Range);
		Reflection->WaterReflectionSampler = Environment.Sampler;
		Reflection->WaterReflectionView = ViewUniform;
		Reflection->WaterReflectionLighting = Resolved.Lighting.UniformBuffer;
		Reflection->RenderTargets[0] = {Base.Color.Texture, ColorRange};
		(void)AddFullscreenPass(Graph, "Water.SkyReflection", Reflection,
			Geometry, *Resolved.WaterReflection, View.ViewRect);
	}
}
