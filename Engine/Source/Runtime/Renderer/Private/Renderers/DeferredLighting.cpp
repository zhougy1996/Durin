#include "Renderers/DeferredLighting.h"
#include "RDG/RDG.h"
#include "RDG/RDGShaderParameters.h"
#include "Renderers/SceneTextures.h"
#include "Renderers/DeferredDirectionalLightingRendering.h"
#include "Renderers/DirectionalLightParameters.h"
#include "Renderers/ForwardLighting.h"
#include "Renderers/SceneRendererProfiling.h"
#include "Renderers/SceneRenderTelemetry.h"
#include "Renderers/ViewInfo.h"
#include "Renderers/ViewUniformBuffer.h"
#include "Renderers/ScreenPass.h"

#include "Resources/FullscreenGeometryResources.h"
#include "Resources/DeferredLightingResources.h"
#include "Resources/TextureSubresourceRange.h"
#include "Resources/RenderTargetLayouts.h"
#include "RHI.h"
#include "RHICommandList.h"
#include "RenderingThread.h"
#include "SceneInfo.h"
#include "SceneView.h"
#include "Shader/GlobalShader.h"
#include "Shader/ShaderCompilerCore.h"

namespace Durin
{
	namespace
	{
		BEGIN_RDG_PARAMETERS(FDeferredLightVolumePassParameters)
			RDG_PARAMETER_FIELD(View, (FViewUniformBufferRef), MakeViewUniformMetadata)
			RDG_PARAMETER_FIELD(GBuffer, (FDeferredGBufferParameters), MakeRDGNestedFieldMetadata)
			RDG_PARAMETER_FIELD(RenderTargets, (FRenderTargetBindingSlots), MakeRDGNestedFieldMetadata)
		END_RDG_PARAMETERS();
		DEFINE_RDG_PARAMETERS(FDeferredLightVolumePassParameters)

		class FLightVolumeVS final : public FGlobalShader
		{
		public:
			BEGIN_SHADER_PARAMETERS(FLightVolumeVS)
				SHADER_PARAMETER_UNIFORM_BUFFER(Volume);
			END_SHADER_PARAMETERS();
			DURIN_DECLARE_GLOBAL_SHADER(FLightVolumeVS, FGlobalShader, "/Engine/DeferredLocalLight", EShaderFrequency::Vertex, "VolumeVS");
		};
		class FLightVolumePS final : public FGlobalShader
		{
		public:
			using FPassParameters = FDeferredLightVolumePassParameters;
			BEGIN_SHADER_PARAMETERS(FLightVolumePS)
				SHADER_PARAMETER_STRUCT_INCLUDE(FDeferredGBufferShaderParameters, GBuffer);
				SHADER_PARAMETER_UNIFORM_BUFFER(Volume);
				SHADER_PARAMETER_RDG_UNIFORM_BUFFER(FViewUniformShaderParameters, View);
			END_SHADER_PARAMETERS();
			DURIN_DECLARE_GLOBAL_SHADER(FLightVolumePS, FGlobalShader, "/Engine/DeferredLocalLight", EShaderFrequency::Fragment, "VolumePS");
		};
		DURIN_IMPLEMENT_GLOBAL_SHADER(FLightVolumeVS);
		DURIN_IMPLEMENT_GLOBAL_SHADER(FLightVolumePS);
		const FGlobalShaderSetRegistration GLightVolumeShaders("Renderer", "DeferredLocalLight",
			EShaderRequestEligibility::GameAndEditor, {&FLightVolumeVS::StaticType(), &FLightVolumePS::StaticType()});
	} // namespace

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

	DURIN_IMPLEMENT_GLOBAL_SHADER(FDeferredDirectionalVertexShader);
	DURIN_IMPLEMENT_GLOBAL_SHADER(FDeferredProductionVertexShader);
	DURIN_IMPLEMENT_GLOBAL_SHADER(FDeferredDirectionalLightPS);
	DURIN_IMPLEMENT_GLOBAL_SHADER(FDeferredProductionFragmentShader);

	class FDeferredReflectionPS final : public FGlobalShader
	{
	public:
		BEGIN_RDG_SHADER_PARAMETER_STRUCT(FDeferredReflectionPS, "DeferredReflection", ERDGPassType::Graphics)
			RDG_SHADER_UNIFORM_BUFFER_REF(FViewUniformShaderParameters, View)
			RDG_SHADER_UNIFORM_BUFFER(Deferred)
			RDG_SHADER_STRUCT_INCLUDE(FDeferredCompositionShaderParameters, Inputs)
			RDG_SHADER_UNIFORM_BUFFER(ReflectionEnvironment)
			RDG_SHADER_TEXTURE_SRV(ReflectionCubes, "TextureCubeArray<float4>")
			RENDER_TARGET_BINDING_SLOTS()
		END_RDG_SHADER_PARAMETER_STRUCT()
		DURIN_DECLARE_GLOBAL_SHADER(FDeferredReflectionPS, FGlobalShader, "/Engine/DeferredReflectionLighting",
			EShaderFrequency::Fragment, "ProductionFragmentMain");
	};
	DURIN_IMPLEMENT_GLOBAL_SHADER(FDeferredReflectionPS);

	const FGlobalShaderSetRegistration GDeferredDirectionalShaderSet(
		"Renderer", "DeferredDirectionalLighting.LocalBuffer",
		EShaderRequestEligibility::GameAndEditor,
		{&FDeferredDirectionalVertexShader::StaticType(),
		 &FDeferredDirectionalLightPS::StaticType()});
	const FGlobalShaderSetRegistration GDeferredProductionShaderSet(
		"Renderer", "DeferredProductionLighting.LocalBuffer",
		EShaderRequestEligibility::GameAndEditor,
		{&FDeferredProductionVertexShader::StaticType(),
		 &FDeferredProductionFragmentShader::StaticType()});
	const FGlobalShaderSetRegistration GReflectionShaderSet("Renderer", "DeferredReflectionLighting",
		EShaderRequestEligibility::GameAndEditor, {&FDeferredReflectionPS::StaticType()});

} // namespace Durin

namespace Durin::DeferredLighting
{
	template<typename TVertexShader, typename TPixelShader>
	static auto MakePipeline(const FDeferredLightingResources& Resources, const FRasterizerStateRHIRef& Rasterizer,
		const TShaderMapRef<TVertexShader>& Vertex, const TShaderMapRef<TPixelShader>& Pixel,
		const FVertexDeclarationRHIRef& Declaration, bool bAdditive,
		FGraphicsPipelineStateInitializer& Pipeline) -> bool
	{
		Pipeline.BoundShaders.VertexShader = Vertex.GetRHIShader(false);
		Pipeline.BoundShaders.FragmentShader = Pixel.GetRHIShader(false);
		if (!Pipeline.BoundShaders.VertexShader || !Pipeline.BoundShaders.FragmentShader) return false;
		Pipeline.VertexDeclaration = Declaration;
		Pipeline.RasterizerState = Rasterizer;
		if (bAdditive) Pipeline.BlendState = Resources.AdditiveBlend;
		return true;
	}

	static void SetVolumeState(FGraphicsPipelineStateInitializer& Pipeline, const FDeferredLightingResources& Resources,
		const FDepthStencilStateRHIRef& ExitDepth, bool bEntry)
	{
		Pipeline.RasterizerState = bEntry ? Resources.EntryRasterizer : Resources.ExitRasterizer;
		Pipeline.DepthStencilState = bEntry ? Resources.NearOrEqual : ExitDepth;
	}

	auto PrepareResources(FRHICommandListImmediate& CommandList, FFullscreenGeometryResources& FullscreenGeometry,
		FDeferredLightingResources& Resources, bool bLightVolumes) -> bool
	{
		FullscreenGeometry.EnsureResources_RenderThread(CommandList);
		if (!FullscreenGeometry.GetVertexBuffer_RenderThread() || !FullscreenGeometry.GetIndexBuffer_RenderThread()
			|| !FullscreenGeometry.GetRasterizerState_RenderThread() || !Resources.EnsureCommonResources()) return false;
		const auto& Map = GetGlobalShaderMap();
		if (!Map.GetShader<FDeferredProductionVertexShader>().GetRHIShader(false)
			|| !Map.GetShader<FDeferredProductionFragmentShader>().GetRHIShader(false)) return false;
		if (!Map.GetShader<FDeferredDirectionalVertexShader>().GetRHIShader(false)
			|| !Map.GetShader<FDeferredDirectionalLightPS>().GetRHIShader(false)) return false;
		return !bLightVolumes || (Resources.EnsureVolumeMesh(CommandList)
			&& Map.GetShader<FLightVolumeVS>().GetRHIShader(false) && Map.GetShader<FLightVolumePS>().GetRHIShader(false));
	}

	static bool IsDirectionalDiagnosticEnabled(const FViewInfo& View)
	{
		const auto& Main = View.GraphResources.GetDirectionalVisibility(View.GetMainDirectionalLight());
		const auto& Settings = View.Settings.DirectionalShadow;
		return Settings.DiagnosticMode == EDirectionalShadowDiagnosticMode::ContactShadowContribution
			? Main.Contact != nullptr : Main.HasShadow() && Settings.GetMapDiagnostic() != EDirectionalShadowDiagnosticMode::Lit;
	}

	static auto MakeDirectionalUniform(const FViewInfo& View, const FDirectionalLightSceneProxy& Light,
		const FViewInfo::FGraphResources::FDirectionalVisibility& Visibility) -> FDirectionalLightUniform
	{
		FDirectionalLightUniform Uniform;
		Uniform.Light = PackDirectionalLight(Light);
		Uniform.DirectionalShadowEnabled = Visibility.HasShadow();
		Uniform.ContactVisibilityEnabled = Visibility.Contact != nullptr;
		Uniform.ContactVisibilityDebug = &Light == View.GetMainDirectionalLight() && Uniform.ContactVisibilityEnabled
			&& View.Settings.DirectionalShadow.DiagnosticMode == EDirectionalShadowDiagnosticMode::ContactShadowContribution;
		if (Visibility.Cloud)
		{
			Uniform.CloudProjection = Visibility.CloudProjection;
			const auto& Data = Light.GetData();
			Uniform.CloudShadowStrength = std::clamp(Data.CloudShadowStrength * Data.CloudShadowOnSurfaceStrength, 0.0f, 1.0f);
		}

		return Uniform;
	}

	static auto CreateCompositionUniform(FRHICommandListImmediate& CommandList, const FViewInfo& View,
		const FDeferredCompositionShaderParameters::FParameters& Parameters)
		-> FRHIUniformBufferRange
	{
		check(IsInRenderingThread());
		check(!CommandList.IsInsideRenderPass());
		if (!View.ViewRect.Width || !View.ViewRect.Height) return {};

		FDeferredLightingUniform Uniform;
		Uniform.StandardDeferredStart = static_cast<uint32>(View.StandardDeferredStart);
		Uniform.AmbientOcclusionEnabled = Parameters.bAmbientOcclusionEnabled;
		return CommandList.CreateUniformBufferRange(&Uniform, sizeof(Uniform));
	}

	static bool HasValidInputs(const FDeferredDirectionalLightingPassResources& Parameters)
	{
		const auto& Composition = Parameters.Composition;
		return Composition.GBuffer.IsComplete()
			&& Composition.Environment.SkyIrradianceSH
			&& Composition.Environment.EnvironmentPrefiltered
			&& Composition.Environment.EnvironmentBrdfLut
			&& Parameters.FallbackShadow.DirectionalShadowTexture && Parameters.FallbackShadow.DirectionalShadowSampler
			&& Composition.GroundTruthAmbientOcclusionResolved
			&& Parameters.White
			&& Composition.LocalLighting.LocalLights && Composition.Lighting.Buffer;
	}

	auto HasValidLightingInputs(const FViewInfo& View, const FSceneTextures& SceneTextures) -> bool
	{
		return SceneTextures.Color && SceneTextures.Depth && View.ViewRect.Width && View.ViewRect.Height
			&& HasValidInputs(View.DeferredLightingInputs)
			&& (!View.Resolved.Scene.Reflections || GetGlobalShaderMap().GetShader<FDeferredReflectionPS>().GetRHIShader(false));
	}

	template<typename VertexShader, typename PixelShader>
	static void DrawFullscreen(FRHICommandListImmediate& Cmd, FFullscreenGeometryResources& Geometry,
		const FSceneViewRect& Rect, const FDeferredLightingResources& Resources, const TShaderMapRef<VertexShader>& Vertex,
		const TShaderMapRef<PixelShader>& Pixel, bool bAdditive, const typename PixelShader::FParameters& Parameters)
	{
		FGraphicsPipelineStateInitializer Pipeline;
		Cmd.ApplyCachedRenderTargets(Pipeline);
		require(MakePipeline(Resources, Geometry.GetRasterizerState_RenderThread(), Vertex, Pixel,
			Geometry.GetVertexDeclaration_RenderThread(), bAdditive, Pipeline));
		RendererPrivate::DrawScreenPass(Cmd, Geometry, Rect, Pipeline,
			[&] { SetShaderParameters(Cmd, Pixel, Parameters); });
	}

	static auto LoadSceneColor(const FSceneTextures& SceneTextures) -> FRDGColorAttachmentBinding
	{
		return {SceneTextures.Color, {ERHITextureAspect::Color, 0, 1, 0, 1},
			ERHIRenderTargetLoadAction::Load, ERHIRenderTargetStoreAction::Store};
	}

	void AddFullscreenLightingPass(FRDGBuilder& Graph, FRHICommandListImmediate& Commands,
		const FViewInfo& View, const FSceneTextures& SceneTextures, FFullscreenGeometryResources& Geometry,
		const FDeferredLightingResources& Resources)
	{
		FProductionDeferredPassParameters Base{};
		Base.View = View.GetShaderParameters();
		const auto& Lighting = View.DeferredLightingInputs;
		Base.Inputs = Lighting.Composition;
		Base.Deferred = CreateCompositionUniform(Commands, View, Base.Inputs);
		Base.RenderTargets[0] = LoadSceneColor(SceneTextures);
		const auto& Map = GetGlobalShaderMap();
		const auto Vertex = Map.GetShader<FDeferredProductionVertexShader>();
		const auto Begin = [&Timing = View.Observation.SceneColorTiming](FRHICommandListImmediate& Cmd) {
			Timing.BeginLighting(Cmd);
		};
		const auto End = [&Timing = View.Observation.SceneColorTiming, bLastPass = View.NumStandardDeferredLights() == 0](FRHICommandListImmediate& Cmd) {
			if (bLastPass) Timing.Finish(Cmd);
		};
		const auto Rect = View.ViewRect;
		const bool bDiagnostic = IsDirectionalDiagnosticEnabled(View);
		const auto* MainLight = View.GetMainDirectionalLight();
		std::span<const FDirectionalLightSceneProxy* const> Lights;
		if (bDiagnostic)
		{
			check(MainLight);
			Lights = {&MainLight, 1};
		}
		else
			Lights = View.VisibleDirectionalLights;
		const bool bHasLights = !Lights.empty();

		if (!bDiagnostic)
		{
			const auto AddComposition = [&]<typename T>(const TShaderMapRef<T>& Pixel, auto& Composition) {
				Composition->View = Base.View;
				Composition->Inputs = Base.Inputs;
				Composition->Deferred = Base.Deferred;
				Composition->RenderTargets = Base.RenderTargets;
				Graph.AddRasterPass(RDG_EVENT_NAME("Scene.ProductionDeferred"), Composition,
					[&Geometry, &Resources, Rect, Vertex, Pixel, Begin, End, bHasLights](FRHICommandListImmediate& Cmd, const typename T::FParameters& Params) {
						Begin(Cmd);
						DrawFullscreen(Cmd, Geometry, Rect, Resources, Vertex, Pixel, true, Params);
						if (!bHasLights) End(Cmd);
					});
			};
			if (const auto& Captures = View.Resolved.Scene.Reflections)
			{
				struct FSphere { FVector4f CenterRadius, SlotBrightness; };
				struct FUniform
				{
					uint32 Count;
					float MaxMip;
					float Padding[2];
					std::array<FSphere, FReflectionEnvironmentSceneData::Capacity> Spheres;
				} Uniform{};
				const auto& Array = Captures->front().Slot->Array;
				Uniform.MaxMip = float(Array->GetNumMips() - 1);
				for (const auto& [Proxy, Slot] : *Captures)
					Uniform.Spheres[Uniform.Count++] = {
						FVector4f(FVector3f(Proxy->Center - View.ViewLocation), Proxy->Radius),
						FVector4f(float(Slot->Index), Proxy->Brightness, 0, 0)};
				const auto Texture = Graph.RegisterExternalTexture(Array, "Reflection.Cubes",
					ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
				auto Composition = Graph.AllocParameters<FDeferredReflectionPS::FParameters>();
				Composition->ReflectionCubes = Graph.CreateSRV(Texture, GetFullTextureSubresourceRange(*Array));
				Composition->ReflectionEnvironment = Commands.CreateUniformBufferRange(&Uniform, sizeof(Uniform));
				AddComposition(Map.GetShader<FDeferredReflectionPS>(), Composition);
			}
			else
			{
				auto Composition = Graph.AllocParameters<FProductionDeferredPassParameters>();
				AddComposition(Map.GetShader<FDeferredProductionFragmentShader>(), Composition);
			}
		}

		if (!bHasLights) return;
		const auto LightVertex = Map.GetShader<FDeferredDirectionalVertexShader>();
		const auto LightPixel = Map.GetShader<FDeferredDirectionalLightPS>();
		for (const auto* Light : Lights)
		{
			auto Parameters = Graph.AllocParameters<FDeferredDirectionalLightPS::FParameters>();
			Parameters->View = Base.View;
			const auto& Visibility = View.GraphResources.GetDirectionalVisibility(Light);
			Parameters->Lighting = Visibility.HasShadow() ? Visibility.Lighting : Base.Inputs.Lighting;
			Parameters->GBuffer = Base.Inputs.GBuffer;
			Parameters->Shadow = Visibility.HasShadow() ? Visibility.Shadow : Lighting.FallbackShadow;
			Parameters->Visibility.ContactVisibility = Visibility.Contact ? Visibility.Contact : Lighting.White;
			Parameters->Visibility.VolumetricCloudVisibility = Visibility.Cloud ? Visibility.Cloud : Lighting.White;
			const auto Uniform = MakeDirectionalUniform(View, *Light, Visibility);
			Parameters->Directional = Commands.CreateUniformBufferRange(&Uniform, sizeof(Uniform));
			Parameters->RenderTargets = Base.RenderTargets;
			const bool bLast = Light == Lights.back();
			Graph.AddRasterPass(RDG_EVENT_NAME("Scene.DeferredDirectionalLight"), Parameters,
				[&Geometry, &Resources, Rect, LightVertex, LightPixel, Begin, End, bDiagnostic, bLast](
					FRHICommandListImmediate& Cmd, const FDeferredDirectionalLightPS::FParameters& Params) {
					if (bDiagnostic) Begin(Cmd);
					DrawFullscreen(Cmd, Geometry, Rect, Resources, LightVertex, LightPixel, !bDiagnostic, Params);
					if (bLast) End(Cmd);
				});
		}
	}

	void AddLightVolumePass(FRDGBuilder& Graph, FRHICommandListImmediate& CommandList,
		const FViewInfo& View, const FSceneTextures& SceneTextures, const FSortedLightSetSceneInfo& SortedLightSet,
		const FDeferredLightingResources& Resources)
	{
		if (!View.NumStandardDeferredLights()) return;
		auto Parameters = Graph.AllocParameters<FDeferredLightVolumePassParameters>();
		Parameters->View = View.GetShaderParameters();
		Parameters->GBuffer = View.DeferredLightingInputs.Composition.GBuffer;
		Parameters->RenderTargets[0] = LoadSceneColor(SceneTextures);
		Parameters->RenderTargets.DepthStencil = {.Texture = SceneTextures.Depth,
			.Range = {ERHITextureAspect::Depth, 0, 1, 0, 1}, .LoadAction = ERHIRenderTargetLoadAction::Load,
			.Access = SampledDepthRead};
		const auto& Map = GetGlobalShaderMap();
		const auto VolumeVS = Map.GetShader<FLightVolumeVS>();
		const auto VolumePS = Map.GetShader<FLightVolumePS>();

		struct FLightDraw { FRHIUniformBufferRange Uniform; bool bEntry; };
		std::vector<FLightDraw> LightDraws;
		const auto M = View.GetTranslatedWorldToClip();
		const auto Row = [&](uint32 I) { return FVector3(M[0][I], M[1][I], M[2][I]); };
		// A reflected camera reverses the winding of the exit surface.
		const double Winding = glm::dot(glm::cross(Row(0), Row(1)), Row(3)) > 0 ? -1.0 : 1.0;
		const bool Perspective = glm::dot(Row(3), Row(3)) > 1e-12;
		const FVector3 NearNormal = Row(3) - Row(2);
		const double NearNormalLength = glm::length(NearNormal);
		LightDraws.reserve(View.NumStandardDeferredLights());
		for (const auto& SortedLight : View.GetStandardDeferredLights(SortedLightSet))
		{
			const auto* Info = SortedLight.LightSceneInfo;
			const auto Light = GetLocalLightParameters(View, *Info);
			struct alignas(16) FVolumeUniform { std::array<FVector4f, 4> ClipRows; FForwardLocalLightUniform Light; };
			FVolumeUniform Volume{};
			const FVector3 Position(Light.PositionInverseRange);
			const auto Center = M * FVector4(Position, 1.0);
			const double Radius = 1.0 / Light.PositionInverseRange.w;
			const auto& Sphere = Info->GetBoundingSphere();
			// Enclose the curved cap between rings and the circular cone between sides.
			FVector3 X{1, 0, 0}, Y{0, 1, 0}, Z{0, 0, 1};
			if (Light.DirectionType.w > 0.5f)
			{
				Z = glm::normalize(FVector3(Light.DirectionType));
				const FVector3 Up = std::abs(Z.z) < 0.9 ? FVector3{0, 0, 1} : FVector3{0, 1, 0};
				X = glm::normalize(glm::cross(Up, Z));
				Y = glm::cross(Z, X);
				const double CapScale = 1.0 / std::cos(std::acos(std::clamp(double(Light.SpotCone.y), -1.0, 1.0)) / FDeferredLightingResources::Rings);
				const double RingScale = CapScale / std::cos(3.141592653589793 / FDeferredLightingResources::Sides);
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
			const FVector3 BoundsCenter = View.TranslateWorldPosition(FVector3(Sphere));
			const double PaddedRadius = 1.05 * Sphere.w;
			const double Guard = PaddedRadius + 2.0 * View.NearClipDistance;
			const double NearDistance = (Center.w - Center.z) + glm::dot(NearNormal, BoundsCenter - Position);
			const bool Entry = Perspective && glm::dot(BoundsCenter, BoundsCenter) > Guard * Guard
				&& NearDistance > PaddedRadius * NearNormalLength;
			// Keep the exit surface for near-plane intersections and orthographic views.
			if (!Entry) Volume.ClipRows[2] = 0.5f * Volume.ClipRows[3];
			Volume.Light = Light;
			LightDraws.push_back({CommandList.CreateUniformBufferRange(&Volume, sizeof(Volume)), Entry});
		}

		Graph.AddRasterPass(RDG_EVENT_NAME("Scene.DeferredLightVolumes"), Parameters,
			[VolumeVS, VolumePS, &Resources, LightDraws = std::move(LightDraws),
			 Rect = View.ViewRect, &Timing = View.Observation.SceneColorTiming](FRHICommandListImmediate& Cmd,
				const FDeferredLightVolumePassParameters& Params) {
				RendererPrivate::SetViewportAndScissor(Cmd, Rect);
				FGraphicsPipelineStateInitializer Pipeline;
				Cmd.ApplyCachedRenderTargets(Pipeline);
				require(MakePipeline(Resources, Resources.ExitRasterizer, VolumeVS, VolumePS,
					Resources.VolumeDeclaration, true, Pipeline));
				const auto ExitDepth = Pipeline.DepthStencilState;
				std::optional<bool> BoundEntry;
				Cmd.BindVertexBuffer(0, Resources.VolumeVertices, 0);
				Cmd.BindIndexBuffer(Resources.VolumeIndices, 0);
				for (const auto& Volume : LightDraws)
				{
					if (BoundEntry != Volume.bEntry)
					{
						SetVolumeState(Pipeline, Resources, ExitDepth, Volume.bEntry);
						SetGraphicsPipelineState(Cmd, Pipeline, "DeferredLocalLight");
						BoundEntry = Volume.bEntry;
					}
					SetShaderParameters(Cmd, VolumeVS, {.Volume = Volume.Uniform});
					SetShaderParameters(Cmd, VolumePS, Params, {.Volume = Volume.Uniform});
					Cmd.DrawIndexed(FDeferredLightingResources::NumIndices, 0, 0);
				}
				Timing.Finish(Cmd);
			});
	}
} // namespace Durin::DeferredLighting
