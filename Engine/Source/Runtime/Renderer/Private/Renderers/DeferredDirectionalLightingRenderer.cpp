#include "Renderers/DeferredDirectionalLightingRenderer.h"
#include "Renderers/SceneViewPreparation.h"

#include "Resources/FullscreenGeometryResources.h"
#include "Resources/RenderTargetLayouts.h"
#include "RHI.h"
#include "RHICommandList.h"
#include "RenderingThread.h"
#include "SceneView.h"
#include "Shader/GlobalShader.h"
#include "Shader/ShaderCompilerCore.h"

namespace Durin
{
	namespace
	{
		class FDeferredDirectionalVertexShader final : public FGlobalShader
		{
		public:
			DURIN_DECLARE_GLOBAL_SHADER(FDeferredDirectionalVertexShader, FGlobalShader, "/Engine/DeferredDirectionalLighting", EShaderFrequency::Vertex, "VertexMain");
		};

		class FDeferredProductionVertexShader final : public FGlobalShader
		{
		public:
			DURIN_DECLARE_GLOBAL_SHADER(FDeferredProductionVertexShader, FGlobalShader, "/Engine/DeferredProductionLighting", EShaderFrequency::Vertex, "VertexMain");
		};


		class FDeferredDirectionalFragmentShader final : public FGlobalShader
		{
		public:
			using FParameters = FDeferredLightingShaderParameters::FParameters;
			friend auto GetOwnShaderParametersMetadata(TShaderParametersOwnerTag<FDeferredDirectionalFragmentShader>) -> const FShaderParametersMetadata*
			{
				return FDeferredLightingShaderParameters::GetOwnParametersMetadata();
			}

			DURIN_DECLARE_GLOBAL_SHADER(FDeferredDirectionalFragmentShader, FGlobalShader, "/Engine/DeferredDirectionalLighting", EShaderFrequency::Fragment, "FragmentMain");
		};

		class FDeferredProductionFragmentShader final : public FGlobalShader
		{
		public:
			using FParameters = FDeferredLightingShaderParameters::FParameters;
			friend auto GetOwnShaderParametersMetadata(TShaderParametersOwnerTag<FDeferredProductionFragmentShader>) -> const FShaderParametersMetadata*
			{
				return FDeferredLightingShaderParameters::GetOwnParametersMetadata();
			}
			DURIN_DECLARE_GLOBAL_SHADER(FDeferredProductionFragmentShader, FGlobalShader, "/Engine/DeferredProductionLighting", EShaderFrequency::Fragment, "ProductionFragmentMain");
		};


		DURIN_IMPLEMENT_GLOBAL_SHADER(FDeferredDirectionalVertexShader);
		DURIN_IMPLEMENT_GLOBAL_SHADER(FDeferredProductionVertexShader);
		DURIN_IMPLEMENT_GLOBAL_SHADER(FDeferredDirectionalFragmentShader);
		DURIN_IMPLEMENT_GLOBAL_SHADER(FDeferredProductionFragmentShader);
		const FGlobalShaderSetRegistration GDeferredDirectionalShaderSet(
			"Renderer", "DeferredDirectionalLighting.LocalBuffer",
			EShaderRequestEligibility::GameAndEditor,
			{&FDeferredDirectionalVertexShader::StaticType(),
			 &FDeferredDirectionalFragmentShader::StaticType()});
		const FGlobalShaderSetRegistration GDeferredProductionShaderSet(
			"Renderer", "DeferredProductionLighting.LocalBuffer",
			EShaderRequestEligibility::GameAndEditor,
			{&FDeferredProductionVertexShader::StaticType(),
			 &FDeferredProductionFragmentShader::StaticType()});
	} // namespace

	struct FDeferredDirectionalLightingRenderer::FState
	{
		FSamplerRHIRef FallbackEnvironmentSampler;
		FSamplerRHIRef FallbackShadowSampler;
		FRasterizerStateRHIRef Rasterizer;
		FBlendStateRHIRef AdditiveBlend;

		template<typename TVertexShader, typename TPixelShader>
		auto MakePipeline(const TShaderMapRef<TVertexShader>& Vertex, const TShaderMapRef<TPixelShader>& Pixel,
			const FVertexDeclarationRHIRef& Declaration, bool bProduction, bool bAdditive,
			FGraphicsPipelineStateInitializer& Pipeline) const -> bool
		{
			Pipeline.BoundShaders.VertexShader = Vertex.GetRHIShader(false);
			Pipeline.BoundShaders.FragmentShader = Pixel.GetRHIShader(false);
			if (!Pipeline.BoundShaders.VertexShader || !Pipeline.BoundShaders.FragmentShader) return false;
			Pipeline.VertexDeclaration = Declaration;
			Pipeline.RasterizerState = Rasterizer;
			Pipeline.RenderTargetLayout = bProduction ? RenderTargetLayouts::MakeGraphHybridDeferredOutput()
				: RenderTargetLayouts::MakeDeferredDirectionalOutput();
			if (bAdditive) Pipeline.BlendState = AdditiveBlend;
			Pipeline.PipelineLayout = Pixel.GetPipelineLayout();
			return true;
		}
	};

	FDeferredDirectionalLightingRenderer::FDeferredDirectionalLightingRenderer(
		FFullscreenGeometryResources& InFullscreenGeometry
	)
		: FullscreenGeometry(InFullscreenGeometry)
		, State(std::make_unique<FState>())
	{
	}

	FDeferredDirectionalLightingRenderer::~FDeferredDirectionalLightingRenderer() = default;

	auto FDeferredDirectionalLightingRenderer::EnsureCommonResources_RenderThread(FRHICommandListImmediate& CommandList) -> bool
	{
		if (!FullscreenGeometry.EnsureResources_RenderThread(CommandList)) return false;
		if (!State->Rasterizer) State->Rasterizer = RHICreateRasterizerState({.CullMode = ERHICullMode::None});
		if (!State->AdditiveBlend)
		{
			FBlendStateInitializerRHI Blend{};
			Blend[0] = {.bEnable = true, .DstColorFactor = ERHIBlendFactor::One,
				.SrcAlphaFactor = ERHIBlendFactor::Zero, .DstAlphaFactor = ERHIBlendFactor::One};
			State->AdditiveBlend = RHICreateBlendState(Blend);
		}
		if (!State->FallbackEnvironmentSampler)
			State->FallbackEnvironmentSampler = RHICreateSampler(FRHISamplerDesc::LinearClamp());
		if (!State->FallbackShadowSampler)
		{
			FRHISamplerDesc ShadowDesc = FRHISamplerDesc::LinearClamp();
			ShadowDesc.AddressU = ESamplerAddressMode::ClampToBorder;
			ShadowDesc.AddressV = ESamplerAddressMode::ClampToBorder;
			ShadowDesc.AddressW = ESamplerAddressMode::ClampToBorder;
			ShadowDesc.BorderColor = ESamplerBorderColor::FloatOpaqueWhite;
			ShadowDesc.bEnableCompare = true;
			ShadowDesc.CompareOp = ESamplerCompareOp::LessOrEqual;
			State->FallbackShadowSampler = RHICreateSampler(ShadowDesc);
		}
		return State->Rasterizer && State->AdditiveBlend && State->FallbackEnvironmentSampler && State->FallbackShadowSampler;
	}

	auto FDeferredDirectionalLightingRenderer::EnsureResources_RenderThread(
		FRHICommandListImmediate& CommandList, FViewResourcePreparation::FBatch& Preparation, bool bProduction, bool bIsolated) -> bool
	{
		if (!Preparation.Observe(EnsureCommonResources_RenderThread(CommandList))) return false;
		const auto& Map = GetGlobalShaderMap();
		const auto Check = [&](const auto& Vertex, const auto& Pixel, bool bProductionPass, bool bAdditive, const char* Name) {
			if (!Preparation.IsPrecaching())
				return Vertex.GetRHIShader(false) && Pixel.GetRHIShader(false);
			FGraphicsPipelineStateInitializer Pipeline;
			if (!State->MakePipeline(Vertex, Pixel, FullscreenGeometry.GetVertexDeclaration_RenderThread(),
				bProductionPass, bAdditive, Pipeline)) return false;
			return Preparation.PrecacheGraphicsPipeline(Pipeline, Name);
		};
		const bool bIsolatedReady = Preparation.PrepareVariant(bIsolated, [&] {
			return Check(Map.GetShader<FDeferredDirectionalVertexShader>(), Map.GetShader<FDeferredDirectionalFragmentShader>(),
				false, false, "DeferredDirectionalLightingPipeline");
		});
		const auto Production = [&](bool bAdditive, const char* Name) {
			return Check(Map.GetShader<FDeferredProductionVertexShader>(), Map.GetShader<FDeferredProductionFragmentShader>(),
				true, bAdditive, Name);
		};
		const bool bProductionReady = Preparation.PrepareVariant(bProduction, [&] {
			return Production(true, "DeferredProductionLightingPipeline");
		});
		Preparation.PrepareVariant(false, [&] { return Production(false, "DeferredProductionDiagnosticPipeline"); });
		return bIsolatedReady && bProductionReady;
	}

	auto FDeferredDirectionalLightingRenderer::DescribeTarget(
		uint32 Width, uint32 Height) -> FRHITextureCreateDesc
	{
		return FRHITextureCreateDesc::Create2D(
											   "DeferredDirectionalColor", Width, Height,
											   EPixelFormat::RGBA16_FLOAT
		)
											   .SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy)
											   .SetClearValue(FClearValueBinding(0.0f, 0.0f, 0.0f, 0.0f));
	}

	struct FDeferredDirectionalLightingRenderer::FPreparedDraw
	{
		FGraphicsPipelineStateInitializer Pipeline;
		TShaderMapRef<FDeferredDirectionalFragmentShader> IsolatedShader;
		TShaderMapRef<FDeferredProductionFragmentShader> ProductionShader;
		FDeferredLightingShaderParameters::FParameters Bindings;
		const FSceneView* View = nullptr;
	};

	auto FDeferredDirectionalLightingRenderer::PrepareIsolated_RenderThread(FRHICommandListImmediate& Commands,
		const FRenderParameters& Parameters) -> std::shared_ptr<const FPreparedDraw>
	{
		auto Draw = std::make_shared<FPreparedDraw>();
		return PrepareDraw(Commands, Parameters, false, *Draw) ? Draw : nullptr;
	}

	auto FDeferredDirectionalLightingRenderer::DrawIsolated_RenderThread(FRHICommandListImmediate& Commands,
		FRHITexture* Color, const FPreparedDraw& Draw) -> void
	{
		FRHIRenderPassInfo Pass{};
		Pass.RenderTargetLayout = RenderTargetLayouts::MakeDeferredDirectionalOutput();
		Pass.ColorRenderTargets[0] = Color;
		const auto& Clear = Draw.View->ClearColor;
		Pass.ColorClearValues[0] = FClearValueBinding(Clear.r, Clear.g, Clear.b, Clear.a);
		RecordDraw(Commands, Draw, Pass, false);
	}

	auto FDeferredDirectionalLightingRenderer::RenderProduction_RenderThread(FRHICommandListImmediate& Commands,
		const FRHIRenderPassInfo& Pass, const FRenderParameters& Parameters) -> bool
	{
		FPreparedDraw Draw;
		if (!Pass.ColorRenderTargets[0] || !PrepareDraw(Commands, Parameters, true, Draw)) return false;
		RecordDraw(Commands, Draw, Pass, true);
		return true;
	}

	auto FDeferredDirectionalLightingRenderer::PrepareDraw(FRHICommandListImmediate& CommandList,
		const FRenderParameters& Parameters, bool bProduction, FPreparedDraw& Draw) -> bool
	{
		check(IsInRenderingThread());
		check(!CommandList.IsInsideRenderPass());
		const FSceneView* View = Parameters.View;
		if (View == nullptr
			|| View->ViewRect.Width == 0 || View->ViewRect.Height == 0
			|| !Parameters.Shader.GBufferMaterial.Field || !Parameters.Shader.GBufferNormals.Field
			|| !Parameters.Shader.GBufferSurface.Field || (!bProduction && !Parameters.Shader.BasePassColor.Field)
			|| !Parameters.Shader.SceneDepth.Field
			|| !Parameters.Shader.EnvironmentIrradiance.Field
			|| !Parameters.Shader.EnvironmentPrefiltered.Field
			|| !Parameters.Shader.EnvironmentBrdfLut.Field
			|| !Parameters.Shader.DirectionalShadowTexture.Field
			|| !Parameters.Shader.GroundTruthAmbientOcclusionRaw.Field
			|| !Parameters.Shader.GroundTruthAmbientOcclusionFiltered.Field
			|| !Parameters.Shader.GroundTruthAmbientOcclusionResolved.Field
			|| !Parameters.Shader.GroundTruthAmbientOcclusionSelector.Field
			|| !Parameters.Shader.ContactVisibility.Field
			|| !Parameters.Shader.VolumetricCloudVisibility.Field
			|| Parameters.Shader.Lighting.Buffer == nullptr || !Parameters.Shader.LocalLights)
		{
			return false;
		}
		if (!EnsureCommonResources_RenderThread(CommandList)) return false;
		const auto& Map = GetGlobalShaderMap();
		const auto& Declaration = FullscreenGeometry.GetVertexDeclaration_RenderThread();
		if (bProduction)
		{
			const bool bAdditive = !Parameters.bContactVisibilityDebug
				&& View->Settings.DirectionalShadow.DiagnosticMode == EDirectionalShadowDiagnosticMode::Lit;
			Draw.ProductionShader = Map.GetShader<FDeferredProductionFragmentShader>();
			if (!State->MakePipeline(Map.GetShader<FDeferredProductionVertexShader>(), Draw.ProductionShader,
				Declaration, true, bAdditive, Draw.Pipeline)) return false;
		}
		else
		{
			Draw.IsolatedShader = Map.GetShader<FDeferredDirectionalFragmentShader>();
			if (!State->MakePipeline(Map.GetShader<FDeferredDirectionalVertexShader>(), Draw.IsolatedShader,
				Declaration, false, false, Draw.Pipeline)) return false;
		}
		if (FullscreenGeometry.GetVertexBuffer_RenderThread() == nullptr
			|| FullscreenGeometry.GetIndexBuffer_RenderThread() == nullptr)
		{
			return false;
		}

		FMatrix ViewToWorld;
		if (!Math::TryInverse(View->GetTranslatedWorldToView(), ViewToWorld, 1.0e-12))
			return false;
		FViewUniform Uniform;
		for (uint32 Row = 0; Row < 4; ++Row)
		{
			for (uint32 Col = 0; Col < 4; ++Col)
			{
				Uniform.ProjectionRows[Row][Col] =
					static_cast<float>(View->ProjectionMatrix[Col][Row]);
				Uniform.ViewToWorld[Row * 4 + Col] =
					static_cast<float>(ViewToWorld[Col][Row]);
			}
		}
		Uniform.ClearColor = View->ClearColor;
		Uniform.Params = {
			1.0f / static_cast<float>(View->ViewRect.Width),
			1.0f / static_cast<float>(View->ViewRect.Height),
			Parameters.bAmbientOcclusionEnabled ? static_cast<float>(Parameters.DiagnosticMode) : -static_cast<float>(Parameters.DiagnosticMode + 1u),
			bProduction ? 1.0f :
						  -static_cast<float>(Parameters.GroundTruthAmbientOcclusionDebugMode)
		};
		Uniform.DirectionalShadowEnabled = Parameters.bDirectionalShadowEnabled ? 1.0f : 0.0f;
		Uniform.ContactParams = {
			Parameters.bContactVisibilityEnabled ? 1.0f : 0.0f,
			Parameters.bContactVisibilityDebug ? 1.0f : 0.0f,
			Parameters.bHalfResolution ? 1.0f : 0.0f,
			Parameters.bVolumetricCloudVisibilityEnabled ? 1.0f : 0.0f
		};
		const FRHIUniformBufferRange ViewUniform =
			CommandList.CreateUniformBufferRange(&Uniform, sizeof(Uniform));
		if (ViewUniform.Buffer == nullptr || ViewUniform.Size != sizeof(Uniform))
			return false;

		Draw.View = View;
		Draw.Bindings = Parameters.Shader;
		Draw.Bindings.View = ViewUniform;
		if (!Draw.Bindings.EnvironmentSampler) Draw.Bindings.EnvironmentSampler = State->FallbackEnvironmentSampler.GetReference();
		if (!Draw.Bindings.DirectionalShadowSampler) Draw.Bindings.DirectionalShadowSampler = State->FallbackShadowSampler.GetReference();
		return true;
	}

	auto FDeferredDirectionalLightingRenderer::RecordDraw(FRHICommandListImmediate& CommandList,
		const FPreparedDraw& Draw, const FRHIRenderPassInfo& PassInfo, bool bProduction) -> void
	{
		CommandList.BeginRenderPass(PassInfo, bProduction ? "DeferredProductionLightingRenderPass" : "DeferredDirectionalQualificationRenderPass");
		SetGraphicsPipelineState(CommandList, Draw.Pipeline);
		RendererPrivate::SetViewportAndScissor(CommandList, Draw.View->ViewRect);
		CommandList.BindVertexBuffer(0, FullscreenGeometry.GetVertexBuffer_RenderThread(), 0);
		CommandList.BindIndexBuffer(
			FullscreenGeometry.GetIndexBuffer_RenderThread(), 0
		);

		if (bProduction)
			SetShaderParameters(CommandList, Draw.ProductionShader, Draw.Bindings);
		else
			SetShaderParameters(CommandList, Draw.IsolatedShader, Draw.Bindings);
		CommandList.DrawIndexed(3, 0, 0);
		CommandList.EndRenderPass();
	}

	auto FDeferredDirectionalLightingRenderer::ReleaseResources_RenderThread()
		-> void
	{
		*State = {};
	}
} // namespace Durin
