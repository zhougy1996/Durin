#include "Renderers/DeferredDirectionalLightingRenderer.h"
#include "Renderers/BaseSceneRendering.h"
#include "Renderers/ForwardLighting.h"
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
		class FLightVolumeVS final : public FGlobalShader
		{
		public:
			BEGIN_SHADER_PARAMETERS(FLightVolumeVS)
				SHADER_PARAMETER_UNIFORM_BUFFER_DYNAMIC(Volume);
			END_SHADER_PARAMETERS();
			DURIN_DECLARE_GLOBAL_SHADER(FLightVolumeVS, FGlobalShader, "/Engine/DeferredLocalLight", EShaderFrequency::Vertex, "VolumeVS");
		};
		class FLightVolumePS final : public FGlobalShader
		{
		public:
			BEGIN_SHADER_PARAMETERS(FLightVolumePS)
				SHADER_PARAMETER_STRUCT_INCLUDE(FDeferredGBufferShaderParameters, GBuffer);
				SHADER_PARAMETER_UNIFORM_BUFFER_DYNAMIC(Volume);
				SHADER_PARAMETER_UNIFORM_BUFFER_DYNAMIC(View);
			END_SHADER_PARAMETERS();
			DURIN_DECLARE_GLOBAL_SHADER(FLightVolumePS, FGlobalShader, "/Engine/DeferredLocalLight", EShaderFrequency::Fragment, "VolumePS");
		};
		DURIN_IMPLEMENT_GLOBAL_SHADER(FLightVolumeVS);
		DURIN_IMPLEMENT_GLOBAL_SHADER(FLightVolumePS);
		const FGlobalShaderSetRegistration GLightVolumeShaders("Renderer", "DeferredLocalLight",
			EShaderRequestEligibility::GameAndEditor, {&FLightVolumeVS::StaticType(), &FLightVolumePS::StaticType()});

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

		FVertexDeclarationRHIRef VolumeDeclaration;
		FBufferRHIRef VolumeVertices, VolumeIndices;
		FRasterizerStateRHIRef ExitRasterizer, EntryRasterizer;
		FDepthStencilStateRHIRef NearOrEqual[2];
		static constexpr uint32 Sides = 16, Rings = 8, NumIndices = Sides * Rings * 6;

		bool PrepareVolumeMesh(FRHICommandListImmediate& Commands)
		{
			if (VolumeVertices && VolumeIndices && ExitRasterizer && VolumeDeclaration && EntryRasterizer && NearOrEqual[0] && NearOrEqual[1]) return true;
			FVertexDeclarationElementList Elements{};
			Elements[0] = FVertexElement(0, 0, EVertexElementType::Float4, 0, sizeof(FVector4f));
			VolumeDeclaration = GDynamicRHI->RHICreateVertexDeclaration(Elements);
			ExitRasterizer = RHICreateRasterizerState({.CullMode = ERHICullMode::Front});
			EntryRasterizer = RHICreateRasterizerState({.CullMode = ERHICullMode::Back});
			for (int Reversed = 0; Reversed < 2; ++Reversed)
				NearOrEqual[Reversed] = RHICreateDepthStencilState({.bEnableTest = true, .bEnableWrite = false,
					.CompareOp = Reversed ? ERHIDepthCompareOp::GreaterOrEqual : ERHIDepthCompareOp::LessOrEqual});
			std::array<FVector4f, Sides * (Rings + 1)> Vertices;
			std::array<uint16, NumIndices> Indices;
			// Inflate the inscribed mesh so that every face encloses the physical sphere.
			constexpr float Pi = 3.14159265359f;
			const float Scale = 1.f / (std::cos(Pi / Sides) * std::cos(Pi / (2 * Rings)));
			for (uint32 Y = 0; Y <= Rings; ++Y)
			{
				const float Latitude = Pi * Y / Rings;
				for (uint32 X = 0; X < Sides; ++X)
				{
					const float Longitude = 2 * Pi * X / Sides;
					const uint32 A = Y * Sides + X, B = Y * Sides + (X + 1) % Sides;
					const float Ring = Y == 0 || Y == Rings ? 0.f : std::sin(Latitude);
					Vertices[A] = FVector4f(Scale * FVector3f(Ring * std::cos(Longitude), Ring * std::sin(Longitude), std::cos(Latitude)), 2.f * Y / Rings);
					if (Y < Rings)
					{
						const std::array<uint16, 6> Face{uint16(A), uint16(A + Sides), uint16(B), uint16(B), uint16(A + Sides), uint16(B + Sides)};
						std::copy(Face.begin(), Face.end(), Indices.begin() + 6 * A);
					}
				}
			}
			auto V = FRHIBufferCreateDesc::CreateVertex("DeferredLightVolume.Vertices", sizeof(Vertices));
			V.InitialData = {Vertices.data(), sizeof(Vertices)};
			VolumeVertices = GDynamicRHI->RHICreateBuffer(Commands, V);
			auto I = FRHIBufferCreateDesc::CreateIndex("DeferredLightVolume.Indices", sizeof(Indices), sizeof(uint16));
			I.InitialData = {Indices.data(), sizeof(Indices)};
			VolumeIndices = GDynamicRHI->RHICreateBuffer(Commands, I);
			return VolumeVertices && VolumeIndices && ExitRasterizer && VolumeDeclaration && EntryRasterizer && NearOrEqual[0] && NearOrEqual[1];
		}

		bool MakeVolumePipeline(FGraphicsPipelineStateInitializer& Pipeline, bool Entry = false, bool DepthTest = false, bool Reversed = false) const
		{
			const auto& Map = GetGlobalShaderMap();
			if (!MakePipeline(Map.GetShader<FLightVolumeVS>(), Map.GetShader<FLightVolumePS>(),
				VolumeDeclaration, true, true, Pipeline)) return false;
			Pipeline.RenderTargetLayout = RenderTargetLayouts::MakeGraphHybridDeferredOutput(true);
			Pipeline.RasterizerState = Entry ? EntryRasterizer : ExitRasterizer;
			if (DepthTest) Pipeline.DepthStencilState = NearOrEqual[Reversed];
			return true;
		}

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
		FRHICommandListImmediate& CommandList, FViewResourcePreparation::FBatch& Preparation, bool bProduction, bool bIsolated, bool bLightVolumes) -> bool
	{
		if (!Preparation.Observe(EnsureCommonResources_RenderThread(CommandList))) return false;
		const auto& Map = GetGlobalShaderMap();
		const auto Check = [&](const auto& Vertex, const auto& Pixel, bool bProductionPass, bool bAdditive, const char* Name) {
			if (!Preparation.IsPrecaching())
				return Vertex.GetRHIShader(false) && Pixel.GetRHIShader(false);
			FGraphicsPipelineStateInitializer Pipeline;
			if (!State->MakePipeline(Vertex, Pixel, FullscreenGeometry.GetVertexDeclaration_RenderThread(),
				bProductionPass, bAdditive, Pipeline)) return false;
			if (bProductionPass && bLightVolumes) Pipeline.RenderTargetLayout = RenderTargetLayouts::MakeGraphHybridDeferredOutput(true);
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
		if (bLightVolumes)
		{
			FGraphicsPipelineStateInitializer Pipeline;
			if (!State->PrepareVolumeMesh(CommandList) || !State->MakeVolumePipeline(Pipeline)) return false;
			if (Preparation.IsPrecaching())
			{
				if (!Preparation.PrecacheGraphicsPipeline(Pipeline, "DeferredLocalLight")) return false;
				for (const bool Reversed : {false, true})
					if (!State->MakeVolumePipeline(Pipeline, true, true, Reversed)
						|| !Preparation.PrecacheGraphicsPipeline(Pipeline, "DeferredLocalLight.Entry")) return false;
				FGraphicsPipelineStateInitializer Reference;
				if (!State->MakeVolumePipeline(Reference, true) || !Preparation.PrecacheGraphicsPipeline(Reference, "DeferredLocalLight.Entry")) return false;
			}
		}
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
		FGraphicsPipelineStateInitializer VolumePipeline, EntryPipeline;
		TShaderMapRef<FLightVolumeVS> VolumeVS;
		TShaderMapRef<FLightVolumePS> VolumePS;
		struct FLightDraw { FRHIUniformBufferRange Uniform; bool bEntry; };
		std::vector<FLightDraw> LightDraws;
		TShaderMapRef<FDeferredDirectionalFragmentShader> IsolatedShader;
		TShaderMapRef<FDeferredProductionFragmentShader> ProductionShader;
		FDeferredLightingShaderParameters::FParameters Bindings;
		FSceneViewRect ViewRect{};
	};

	auto FDeferredDirectionalLightingRenderer::PrepareIsolated_RenderThread(FRHICommandListImmediate& Commands,
		const FRenderParameters& Parameters) -> std::shared_ptr<const FPreparedDraw>
	{
		auto Draw = std::make_shared<FPreparedDraw>();
		return PrepareDraw(Commands, Parameters, false, *Draw, {}) ? Draw : nullptr;
	}

	auto FDeferredDirectionalLightingRenderer::DrawIsolated_RenderThread(FRHICommandListImmediate& Commands,
		const FDeferredDirectionalLightingPassParameters& PassParameters, const FPreparedDraw& Draw) -> void
	{
		requiref(PassParameters.BasePass.BasePassColor, "Isolated deferred lighting requires a prepared BasePassColor SRV.");
		RecordDraw(Commands, Draw, PassParameters);
	}

	auto FDeferredDirectionalLightingRenderer::PrepareProduction_RenderThread(FRHICommandListImmediate& Commands,
		const FRenderParameters& Parameters, std::span<const FForwardLocalLightUniform> Lights) -> std::shared_ptr<const FPreparedDraw>
	{
		auto Draw = std::make_shared<FPreparedDraw>();
		return PrepareDraw(Commands, Parameters, true, *Draw, Lights) ? Draw : nullptr;
	}

	void FDeferredDirectionalLightingRenderer::DrawProduction_RenderThread(FRHICommandListImmediate& Commands,
		const FProductionDeferredPassParameters& Parameters, const FPreparedDraw& Draw)
	{
		RecordDraw(Commands, Draw, Parameters);
		if (Draw.LightDraws.empty()) return;
		std::optional<bool> BoundEntry;
		Commands.BindVertexBuffer(0, State->VolumeVertices, 0);
		Commands.BindIndexBuffer(State->VolumeIndices, 0);
		for (const auto& Volume : Draw.LightDraws)
		{
			if (BoundEntry != Volume.bEntry)
			{
				SetGraphicsPipelineState(Commands, Volume.bEntry ? Draw.EntryPipeline : Draw.VolumePipeline, "DeferredLocalLight");
				BoundEntry = Volume.bEntry;
			}
			SetShaderParameters(Commands, Draw.VolumeVS, {.Volume = Volume.Uniform});
			SetShaderParameters(Commands, Draw.VolumePS, Parameters, {.Volume = Volume.Uniform, .View = Draw.Bindings.View});
			Commands.DrawIndexed(FState::NumIndices, 0, 0);
		}
	}

	auto FDeferredDirectionalLightingRenderer::PrepareDraw(FRHICommandListImmediate& CommandList,
		const FRenderParameters& Parameters, bool bProduction, FPreparedDraw& Draw, std::span<const FForwardLocalLightUniform> Lights) -> bool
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
		Uniform.ViewOrigin = FVector2f(View->ViewRect.X, View->ViewRect.Y);
		Uniform.bUseLightVolumes = !Lights.empty();
		if (!Lights.empty())
		{
			Draw.VolumeVS = Map.GetShader<FLightVolumeVS>();
			Draw.VolumePS = Map.GetShader<FLightVolumePS>();
			Draw.Pipeline.RenderTargetLayout = RenderTargetLayouts::MakeGraphHybridDeferredOutput(true);
			const bool Reversed = View->DepthConvention == ESceneDepthConvention::ReversedZ;
			if (!State->VolumeVertices || !State->MakeVolumePipeline(Draw.VolumePipeline)
				|| !State->MakeVolumePipeline(Draw.EntryPipeline, true, !Parameters.bDisableLightVolumeDepthTest, Reversed)) return false;
			const auto M = View->GetTranslatedWorldToClip();
			const auto Row = [&](uint32 I) { return FVector3(M[0][I], M[1][I], M[2][I]); };
			// A reflected camera reverses the winding of the exit surface.
			const double Winding = glm::dot(glm::cross(Row(0), Row(1)), Row(3)) > 0 ? -1.0 : 1.0;
			const bool Perspective = glm::dot(Row(3), Row(3)) > 1e-12;
			const FVector3 NearNormal = Reversed ? Row(3) - Row(2) : Row(2);
			const double NearNormalLength = glm::length(NearNormal);
			Draw.LightDraws.reserve(Lights.size());
			for (const auto& Light : Lights)
			{
				struct alignas(16) FVolumeUniform { std::array<FVector4f, 4> ClipRows; FForwardLocalLightUniform Light; };
				FVolumeUniform Volume{};
				const FVector3 Position(Light.PositionInverseRange);
				const auto Center = M * FVector4(Position, 1.0);
				const double Radius = 1.0 / Light.PositionInverseRange.w;
				FVector3 BoundsOffset{0};
				double BoundsRadius = Radius;
				// Enclose the curved cap between rings and the circular cone between sides.
				FVector3 X{1, 0, 0}, Y{0, 1, 0}, Z{0, 0, 1};
				if (Light.DirectionType.w > 0.5f)
				{
					Z = glm::normalize(FVector3(Light.DirectionType));
					const FVector3 Up = std::abs(Z.z) < 0.9 ? FVector3{0, 0, 1} : FVector3{0, 1, 0};
					X = glm::normalize(glm::cross(Up, Z));
					Y = glm::cross(Z, X);
					const double CapScale = 1.0 / std::cos(std::acos(std::clamp(double(Light.SpotCone.y), -1.0, 1.0)) / FState::Rings);
					const double RingScale = CapScale / std::cos(3.141592653589793 / FState::Sides);
					if (!Parameters.bUseAttenuationSphereForSpotVolumes)
					{
						// UE's sphere encloses the attenuation-limited cone (including its spherical cap).
						const double CosOuter = std::clamp(double(Light.SpotCone.y), 0.0, 1.0);
						const bool Wide = CosOuter * CosOuter < 0.5;
						BoundsRadius = Wide ? Radius * std::sqrt(1.0 - CosOuter * CosOuter) : Radius / (2.0 * CosOuter);
						BoundsOffset = Z * (Wide ? Radius * CosOuter : BoundsRadius);
					}
					X *= RingScale;
					Y *= RingScale;
					Z *= CapScale;
				}
				for (uint32 I = 0; I < 4; ++I)
				{
					const auto R = Row(I);
					Volume.ClipRows[I] = FVector4f(Radius * FVector3(glm::dot(R, X), glm::dot(R, Y), glm::dot(R, Z)), Center[I]);
					Volume.ClipRows[I].x *= float(Winding);
				}
				const FVector3 BoundsCenter = Position + BoundsOffset;
				const double PaddedRadius = 1.05 * BoundsRadius;
				const double Guard = PaddedRadius + 2.0 * View->NearClipDistance;
				const double NearDistance = (Reversed ? Center.w - Center.z : Center.z) + glm::dot(NearNormal, BoundsOffset);
				const bool Entry = Perspective && glm::dot(BoundsCenter, BoundsCenter) > Guard * Guard
					&& NearDistance > PaddedRadius * NearNormalLength;
				// Keep the exit surface for near-plane intersections and orthographic views.
				if (!Entry) Volume.ClipRows[2] = 0.5f * Volume.ClipRows[3];
				Volume.Light = Light;
				auto Range = CommandList.CreateUniformBufferRange(&Volume, sizeof(Volume));
				if (!Range.Buffer) return false;
				Draw.LightDraws.push_back({Range, Entry});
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
