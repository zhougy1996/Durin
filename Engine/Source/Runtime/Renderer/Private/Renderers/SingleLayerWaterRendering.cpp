#include "Renderers/SingleLayerWaterRendering.h"
#include "Renderers/MeshDrawCommandSubmission.h"
#include "PSOPrecache.h"
#include "Renderers/MeshDrawCommandPassSet.h"
#include "Renderers/SingleLayerWaterPass.h"
#include "Renderers/SceneViewPreparation.h"
#include "Renderers/BaseSceneRendering.h"
#include "Renderers/ScreenPass.h"
#include "RHIResources.h"

#include "RDG/RDG.h"
#include "RDG/RDGParameterStruct.h"
#include "RDG/RDGShaderParameterStruct.h"
#include "Math/Operations.h"
#include "RHICommandList.h"
#include "Renderers/MeshPassProcessor.h"
#include "SceneView.h"

namespace Durin
{
	class FWaterSnapshotFragmentShader final : public FGlobalShader
	{
	public:
		BEGIN_RDG_SHADER_PARAMETER_STRUCT(FWaterSnapshotFragmentShader,
			"FWaterSnapshotParameters", ERDGAccessDomain::Graphics)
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
			"FWaterReflectionParameters", ERDGAccessDomain::Graphics)
			RDG_SHADER_TEXTURE_SRV(WaterReflectionDepth, "Texture2D")
			RDG_SHADER_TEXTURE_SRV(WaterReflectionNormalRoughness, "Texture2D")
			RDG_SHADER_TEXTURE_SRV(WaterReflectionSpecularF0, "Texture2D")
			RDG_SHADER_TEXTURE_SRV(WaterReflectionEnvironment, "TextureCube")
			RDG_SHADER_TEXTURE_SRV(WaterReflectionBrdfLut, "Texture2D")
			RDG_SHADER_SAMPLER(WaterReflectionSampler)
			RDG_SHADER_UNIFORM_BUFFER(WaterReflectionView)
			RDG_SHADER_UNIFORM_BUFFER(WaterReflectionLighting)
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
				{},
				{float(View.ViewRect.X), float(View.ViewRect.Y), float(View.ViewRect.Width), float(View.ViewRect.Height)}};
			return Commands.CreateUniformBufferRange(&Data, sizeof(Data));
		}

		constexpr FRHITextureSubresourceRange ColorRange{ERHITextureAspect::Color, 0, 1, 0, 1};
		constexpr FRHITextureSubresourceRange DepthRange{ERHITextureAspect::Depth, 0, 1, 0, 1};

		BEGIN_RDG_PARAMETERS(FWaterDepthParameters)
			RDG_PARAMETER_FIELD(View, (FViewUniformBufferRef), MakeViewUniformMetadata)
			RDG_PARAMETER_FIELD(InstanceCulling, (FInstanceCullingDrawParams), MakeRDGNestedFieldMetadata)
			RDG_PARAMETER_FIELD(RenderTargets, (FRenderTargetBindingSlots), MakeRDGNestedFieldMetadata)
		END_RDG_PARAMETERS();
		DEFINE_RDG_PARAMETERS(FWaterDepthParameters)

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
			MakeRDGTextureSRVMetadata<P, FRDGTextureSRVRef>("WaterBackgroundColor", offsetof(P, WaterBackgroundColor)),
			MakeRDGTextureSRVMetadata<P, FRDGTextureSRVRef>("WaterBackgroundDepth", offsetof(P, WaterBackgroundDepth)),
			MakeRDGTextureSRVMetadata<P, FRDGTextureSRVRef>("WaterCoverage", offsetof(P, WaterCoverage)),
			MakeRDGUniformConstantsMetadata<P::FWaterViewUniform>("WaterView", offsetof(P, WaterView))};
		static const FRDGUniformBufferLayout Layout(Members, ERHIUniformBufferStaticSlot::SingleLayerWater);
		static const auto Metadata = MakeInlineRDGParametersMetadata<P>("FSingleLayerWaterPassUniformParameters", Members, &Layout);
		return &Metadata;
	}

	auto AddSingleLayerWaterPasses(FRDGBuilder& Graph, FRHICommandListImmediate& Commands,
		const RendererPrivate::FScreenPassViewInfo& Screen, const FSingleLayerWaterPassInputs& Inputs) -> bool
	{
		using namespace RendererPrivate;
		const auto& View = Inputs.View;
		const auto& Base = Inputs.SceneColor;
		const auto Extent = Inputs.Extent;
		auto* DepthDraws = Inputs.MeshPasses.Find(EMeshPipelinePass::SingleLayerWaterDepth);
		auto* Draws = Inputs.MeshPasses.Find(EMeshPipelinePass::SingleLayerWater);
		// Check estimates first, then the surviving commands after direct preparation.
		const auto HasWaterDraws = [&] {
			return (Draws && Draws->GetMaxNumDraws()) || (DepthDraws && DepthDraws->GetMaxNumDraws());
		};
		if (!HasWaterDraws()) return true;
		auto Depth = Graph.AllocParameters<FWaterDepthParameters>();
		auto Shading = Graph.AllocParameters<FWaterShadingParameters>();
		Depth->InstanceCulling.Scene = Shading->InstanceCulling.Scene = Inputs.SceneUniform;
		if (DepthDraws && !DepthDraws->BuildRenderingCommands(Graph, Depth->InstanceCulling)) return false;
		if (Draws && !Draws->BuildRenderingCommands(Graph, Shading->InstanceCulling)) return false;
		if (!HasWaterDraws()) return true;

		const auto& Map = GetGlobalShaderMap();
		const auto Vertex = Map.GetShader<FPostProcessVertexShader>();
		const auto SnapshotShader = Map.GetShader<FWaterSnapshotFragmentShader>();
		if (!Vertex.GetRHIShader(false) || !SnapshotShader.GetRHIShader(false)) return false;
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
		const auto Target = FScreenPassRenderTarget::FromRect(BackgroundColor, View.ViewRect, ERHIRenderTargetLoadAction::DontCare);
		Snapshot->RenderTargets[0] = Target.GetRenderTargetBinding();
		Snapshot->RenderTargets[1] = FScreenPassRenderTarget::FromRect(BackgroundDepth, View.ViewRect,
			ERHIRenderTargetLoadAction::DontCare).GetRenderTargetBinding();
		AddDrawScreenPass(Graph, RDG_EVENT_NAME("Water.Snapshot"), Screen, Target.GetViewport(),
			Vertex, SnapshotShader, Snapshot);

		Depth->View = Inputs.ViewUniform;
		Depth->RenderTargets.DepthStencil = {Base.Depth, DepthRange};
		Depth->RenderTargets[0] = {Coverage, ColorRange, ERHIRenderTargetLoadAction::Clear};
		AddPreparedMeshPass(Graph, RDG_EVENT_NAME("Water.NearestDepth"), DepthDraws, View.ViewRect, Depth);

		Shading->View = Inputs.ViewUniform;
		const auto Projection = Math::TransposeToFloat(View.ProjectionMatrix);
		Shading->SingleLayerWater = Graph.CreateUniformBuffer(FSingleLayerWaterPassUniformParameters{
			Graph.CreateSRV(BackgroundColor, ColorRange),
			Graph.CreateSRV(BackgroundDepth, ColorRange),
			Graph.CreateSRV(Coverage, ColorRange),
			{{Projection[0], Projection[1], Projection[2], Projection[3]},
				FVector4f(0.0f,
					0.0f, View.Settings.Mode.bEnableWaterRefractionMask ? 1.0f : 0.0f, 0.0f)}});
		Shading->BasePass = Inputs.BasePass;
		Shading->RenderTargets.DepthStencil = {Base.Depth, DepthRange};
		Shading->RenderTargets[0] = {Base.Color.Texture, ColorRange};
		Shading->RenderTargets[1] = {NormalRoughness, ColorRange, ERHIRenderTargetLoadAction::Clear};
		Shading->RenderTargets[2] = {SpecularF0, ColorRange, ERHIRenderTargetLoadAction::Clear};
		AddPreparedMeshPass(Graph, RDG_EVENT_NAME("Water.Shading"), Draws, View.ViewRect, Shading);
		const auto& BasePass = Inputs.BasePass;
		if (!Inputs.bEnableReflections || !BasePass || !BasePass->EnvironmentSampler || !BasePass->EnvironmentPrefiltered
			|| !BasePass->EnvironmentBrdfLut || !Inputs.Lighting.Buffer) return true;
		const auto Pixel = Map.GetShader<FWaterReflectionFragmentShader>();
		if (!Pixel.GetRHIShader(false)) return true;
		FScreenPassPipelineState State{Vertex, Pixel};
		State.Blend = RHICreateBlendState({FRHIColorBlendState{
			.bEnable = true, .SrcColorFactor = ERHIBlendFactor::One, .DstColorFactor = ERHIBlendFactor::One,
			.ColorWriteMask = ERHIColorWriteMask::Red | ERHIColorWriteMask::Green | ERHIColorWriteMask::Blue}});
		const auto Output = FScreenPassRenderTarget::FromRect(Base.Color.Texture, View.ViewRect);
		const auto Warmup = PrecachePSO(FPSOPrecacheData(State.GetPrecacheInitializer(Screen, Output)));
		if (!Warmup) return true;
		const auto Status = Warmup.GetState();
		if (Status == ERHIPipelineState::Failed || Status == ERHIPipelineState::Canceled) return true;
		const auto ViewUniform = CreateWaterReflectionViewUniform(Commands, View);
		if (!ViewUniform.Buffer) return true;

		using FReflectionParameters = FWaterReflectionFragmentShader::FParameters;
		auto Reflection = Graph.AllocParameters<FReflectionParameters>();
		Reflection->WaterReflectionDepth = Graph.CreateSRV(Base.Depth, DepthRange);
		Reflection->WaterReflectionNormalRoughness = Graph.CreateSRV(NormalRoughness, ColorRange);
		Reflection->WaterReflectionSpecularF0 = Graph.CreateSRV(SpecularF0, ColorRange);
		Reflection->WaterReflectionEnvironment = BasePass->EnvironmentPrefiltered;
		Reflection->WaterReflectionBrdfLut = BasePass->EnvironmentBrdfLut;
		Reflection->WaterReflectionSampler = BasePass->EnvironmentSampler;
		Reflection->WaterReflectionView = ViewUniform;
		Reflection->WaterReflectionLighting = Inputs.Lighting;
		Reflection->RenderTargets[0] = Output.GetRenderTargetBinding();
		AddDrawScreenPass(Graph, RDG_EVENT_NAME("Water.SkyReflection"), Screen, Output.GetViewport(),
			State, Reflection);
		return true;
	}
}
