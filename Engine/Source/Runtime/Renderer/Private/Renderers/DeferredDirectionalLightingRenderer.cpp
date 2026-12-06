#include "Renderers/DeferredDirectionalLightingRenderer.h"
#include "Renderers/BaseSceneRendering.h"
#include "Renderers/ScreenPass.h"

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
			BEGIN_SHADER_PARAMETERS(FDeferredDirectionalFragmentShader)
				SHADER_PARAMETER_STRUCT_INCLUDE(FDeferredLightingShaderParameters, Common);
				SHADER_PARAMETER_STRUCT_INCLUDE(FDeferredBasePassColorParameters, BasePass);
			END_SHADER_PARAMETERS();

			DURIN_DECLARE_GLOBAL_SHADER(FDeferredDirectionalFragmentShader, FGlobalShader, "/Engine/DeferredDirectionalLighting", EShaderFrequency::Fragment, "FragmentMain");
		};

		class FDeferredProductionFragmentShader final : public FGlobalShader
		{
		public:
			using FParameters = FDeferredLightingShaderParameters::FParameters;
			friend auto GetOwnShaderParametersMetadata(TShaderParametersOwnerTag<FDeferredProductionFragmentShader>) -> const FShaderParametersMetadata*
			{
				return GetShaderParametersMetadataOrNull<FDeferredLightingShaderParameters>();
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

	auto FDeferredDirectionalLightingRenderer::GetFallbackShadowSampler_RenderThread() const -> FRHISampler*
	{
		return State->FallbackShadowSampler.GetReference();
	}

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
		FSceneViewRect ViewRect{};
	};

	auto FDeferredDirectionalLightingRenderer::PrepareIsolated_RenderThread(FRHICommandListImmediate& Commands,
		const FRenderParameters& Parameters) -> std::shared_ptr<const FPreparedDraw>
	{
		auto Draw = std::make_shared<FPreparedDraw>();
		return PrepareDraw(Commands, Parameters, false, *Draw) ? Draw : nullptr;
	}

	auto FDeferredDirectionalLightingRenderer::DrawIsolated_RenderThread(FRHICommandListImmediate& Commands,
		const FDeferredDirectionalLightingPassParameters& PassParameters, const FPreparedDraw& Draw) -> void
	{
		requiref(PassParameters.BasePass.BasePassColor, "Isolated deferred lighting requires a prepared BasePassColor SRV.");
		RecordDraw(Commands, Draw, PassParameters);
	}

	auto FDeferredDirectionalLightingRenderer::PrepareProduction_RenderThread(FRHICommandListImmediate& Commands,
		const FRenderParameters& Parameters) -> std::shared_ptr<const FPreparedDraw>
	{
		auto Draw = std::make_shared<FPreparedDraw>();
		return PrepareDraw(Commands, Parameters, true, *Draw) ? Draw : nullptr;
	}

	void FDeferredDirectionalLightingRenderer::DrawProduction_RenderThread(FRHICommandListImmediate& Commands,
		const FProductionDeferredPassParameters& Parameters, const FPreparedDraw& Draw)
	{
		RecordDraw(Commands, Draw, Parameters);
	}

	auto FDeferredDirectionalLightingRenderer::PrepareDraw(FRHICommandListImmediate& CommandList,
		const FRenderParameters& Parameters, bool bProduction, FPreparedDraw& Draw) -> bool
	{
		check(IsInRenderingThread());
		check(!CommandList.IsInsideRenderPass());
		const FSceneView* View = Parameters.View;
		if (View == nullptr
			|| View->ViewRect.Width == 0 || View->ViewRect.Height == 0
			|| !Parameters.GBuffer.IsComplete()
			|| !Parameters.Environment.EnvironmentIrradiance
			|| !Parameters.Environment.EnvironmentPrefiltered
			|| !Parameters.Environment.EnvironmentBrdfLut
			|| !Parameters.Shadow.Bindings.DirectionalShadowTexture || !Parameters.Shadow.Bindings.DirectionalShadowSampler
			|| !Parameters.AmbientOcclusion.Bindings.GroundTruthAmbientOcclusionRaw
			|| !Parameters.AmbientOcclusion.Bindings.GroundTruthAmbientOcclusionFiltered
			|| !Parameters.AmbientOcclusion.Bindings.GroundTruthAmbientOcclusionResolved
			|| !Parameters.AmbientOcclusion.Bindings.GroundTruthAmbientOcclusionSelector
			|| !Parameters.Visibility.Bindings.ContactVisibility
			|| !Parameters.Visibility.Bindings.VolumetricCloudVisibility
			|| Parameters.Shader.Lighting.Buffer == nullptr)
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
			Parameters.AmbientOcclusion.bEnabled ? static_cast<float>(Parameters.DiagnosticMode) : -static_cast<float>(Parameters.DiagnosticMode + 1u),
			bProduction ? 1.0f :
						  -static_cast<float>(Parameters.GroundTruthAmbientOcclusionDebugMode)
		};
		Uniform.DirectionalShadowEnabled = Parameters.Shadow.bEnabled ? 1.0f : 0.0f;
		Uniform.ContactParams = {
			Parameters.Visibility.bContactEnabled ? 1.0f : 0.0f,
			Parameters.bContactVisibilityDebug ? 1.0f : 0.0f,
			Parameters.AmbientOcclusion.bHalfResolution ? 1.0f : 0.0f,
			Parameters.Visibility.bCloudEnabled ? 1.0f : 0.0f
		};
		const FRHIUniformBufferRange ViewUniform =
			CommandList.CreateUniformBufferRange(&Uniform, sizeof(Uniform));
		if (ViewUniform.Buffer == nullptr || ViewUniform.Size != sizeof(Uniform))
			return false;

		Draw.ViewRect = View->ViewRect;
		Draw.Bindings = Parameters.Shader;
		Draw.Bindings.View = ViewUniform;
		Draw.Bindings.Environment.EnvironmentSampler = Parameters.Environment.EnvironmentSampler ? Parameters.Environment.EnvironmentSampler : State->FallbackEnvironmentSampler.GetReference();
		Draw.Bindings.Shadow.DirectionalShadowSampler = Parameters.Shadow.Bindings.DirectionalShadowSampler;
		return true;
	}

	template<typename PassType>
	auto FDeferredDirectionalLightingRenderer::RecordDraw(FRHICommandListImmediate& CommandList,
		const FPreparedDraw& Draw, const PassType& PassParameters) -> void
	{
		RendererPrivate::DrawScreenPass(CommandList, FullscreenGeometry, Draw.ViewRect, Draw.Pipeline, [&] {
			if constexpr (std::same_as<PassType, FProductionDeferredPassParameters>)
				SetShaderParameters(CommandList, Draw.ProductionShader, PassParameters, Draw.Bindings);
			else
				SetShaderParameters(CommandList, Draw.IsolatedShader, PassParameters, {.Common = Draw.Bindings});
		});
	}

	auto FDeferredDirectionalLightingRenderer::ReleaseResources_RenderThread()
		-> void
	{
		*State = {};
	}
} // namespace Durin
