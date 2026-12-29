#include "Renderers/VolumetricCloudShadowRenderer.h"
#include "RenderGraphUtils.h"
#include "PSOPrecache.h"
#include "Renderers/SceneViewPreparation.h"
#include "Renderers/VolumetricCloudRendering.h"
#include "ViewRenderStatistics.h"
#include "Renderers/RendererRDGAllocator.h"
#include "Renderers/ScreenPass.h"
#include "RDG/RDG.h"
#include "RDG/RDGShaderParameters.h"
#include "RDG/RDGShaderParameterStruct.h"

#include "Math/Operations.h"
#include "Resources/FullscreenGeometryResources.h"
#include "RHI.h"
#include "RHICommandList.h"
#include "RenderingThread.h"
#include "SceneView.h"
#include "Shader/GlobalShader.h"
#include "VolumetricCloudView.h"

namespace Durin
{
	namespace
	{
		constexpr auto CloudShadowFormat = EPixelFormat::RGBA16_FLOAT;

		class FCloudShadowVertexShader final : public FGlobalShader
		{
		public:
			DURIN_DECLARE_GLOBAL_SHADER(FCloudShadowVertexShader, FGlobalShader,
				"/Engine/VolumetricCloudShadow", EShaderFrequency::Vertex, "VertexMain");
		};
		#define DURIN_CLOUD_SHADOW_INPUTS \
			RDG_SHADER_TEXTURE_SRV(BaseDensity, "Texture3D") \
			RDG_SHADER_TEXTURE_SRV(DetailDensity, "Texture3D") \
			RDG_SHADER_TEXTURE_SRV(WeatherTexture, "Texture2D") \
			RDG_SHADER_SAMPLER(DensitySampler)

		class FCloudShadowFragmentShader final : public FGlobalShader
		{
		public:
			BEGIN_RDG_SHADER_PARAMETER_STRUCT(FCloudShadowFragmentShader,
				"FCloudShadowFragmentParameters", ERDGAccessDomain::Graphics)
				DURIN_CLOUD_SHADOW_INPUTS
				RDG_SHADER_UNIFORM_BUFFER(Params)
				RENDER_TARGET_BINDING_SLOTS()
			END_RDG_SHADER_PARAMETER_STRUCT()
			DURIN_DECLARE_GLOBAL_SHADER(FCloudShadowFragmentShader, FGlobalShader,
				"/Engine/VolumetricCloudShadow", EShaderFrequency::Fragment,
				"CloudVisibilityFragmentMain");
		};
		class FCloudShadowComputeShader final : public FGlobalShader
		{
		public:
			BEGIN_RDG_SHADER_PARAMETER_STRUCT(FCloudShadowComputeShader,
				"FCloudShadowComputeParameters", ERDGAccessDomain::Compute)
				DURIN_CLOUD_SHADOW_INPUTS
				RDG_SHADER_UNIFORM_BUFFER(Params)
				RDG_SHADER_TEXTURE_UAV(CloudVisibilityOutput, "RWTexture2D", ERDGUse::Write, true)
			END_RDG_SHADER_PARAMETER_STRUCT()
			DURIN_DECLARE_GLOBAL_SHADER(FCloudShadowComputeShader, FGlobalShader,
				"/Engine/VolumetricCloudShadow", EShaderFrequency::Compute,
				"CloudVisibilityComputeMain");
		};
		#undef DURIN_CLOUD_SHADOW_INPUTS
		DURIN_IMPLEMENT_GLOBAL_SHADER(FCloudShadowVertexShader);
		DURIN_IMPLEMENT_GLOBAL_SHADER(FCloudShadowFragmentShader);
		DURIN_IMPLEMENT_GLOBAL_SHADER(FCloudShadowComputeShader);
		const FGlobalShaderSetRegistration GCloudShadowComputeShaderSet(
			"Renderer", "VolumetricCloudShadow.Compute",
			EShaderRequestEligibility::GameAndEditor,
			{&FCloudShadowComputeShader::StaticType()});
		const FGlobalShaderSetRegistration GCloudShadowFragmentShaderSet(
			"Renderer", "VolumetricCloudShadow.Fragment",
			EShaderRequestEligibility::GameAndEditor,
			{&FCloudShadowVertexShader::StaticType(),
			 &FCloudShadowFragmentShader::StaticType()});
		struct alignas(16) FCloudShadowUniform
		{
			FCloudShadowProjection Projection;
			float Density[4]{};
			float BaseFrequency[4]{};
			float DetailFrequency[4]{};
			float BasePhase[4]{};
			float DetailPhase[4]{};
			float Weather[4]{};
			float LightDirection[4]{};
			float MapSize[4]{};
		};
		static_assert(sizeof(FCloudShadowUniform) == 176);

		constexpr FRHITextureSubresourceRange CloudShadowColorRange{ERHITextureAspect::Color, 0, 1, 0, 1};

		auto CreateCloudShadowUniform(FRHICommandListImmediate& Commands,
			const FVolumetricCloudShadowRenderer::FRenderInput& Input, FCloudShadowProjection* OutProjection) -> FRHIUniformBufferRange
		{
			const auto* View = Input.View;
			// The scene supplies each shadow light after route preparation.
			const auto LengthSquared = Math::Dot(Input.Parameters.LightDirection, Input.Parameters.LightDirection);
			if (!View || !Input.Width || !Input.Height || !std::isfinite(LengthSquared) || LengthSquared <= 1.0e-8f) return {};
			const auto Light = Math::Normalize(FVector3(Input.Parameters.LightDirection));
			const auto Up = std::abs(Light.z) < 0.99 ? FVector3(0, 0, 1) : FVector3(0, 1, 0);
			const auto U = Math::Normalize(Math::Cross(Up, Light));
			const auto V = Math::Cross(Light, U);
			constexpr double Span = 20'000.0;
			const auto SnapAxis = [&](const FVector3& Axis, uint32 Resolution) {
				const double Texel = Span / Resolution;
				const double Center = Math::Dot(View->ViewLocation, Axis);
				return FVector4f(FVector3f(Axis), static_cast<float>(std::round(Center / Texel) * Texel - Center));
			};
			FCloudShadowUniform Uniform;
			Uniform.Projection.AxisU = SnapAxis(U, Input.Width);
			Uniform.Projection.AxisV = SnapAxis(V, Input.Height);
			Uniform.Projection.Layer = FVector4f(static_cast<float>(Input.Parameters.MinimumZ - View->ViewLocation.z),
				static_cast<float>(Input.Parameters.MaximumZ - View->ViewLocation.z), float(Span), float(1.0 / Span));
			if (OutProjection) *OutProjection = Uniform.Projection;
			Uniform.Density[3] = Input.Parameters.LightExtinction;
			Uniform.Density[0] = Input.Parameters.Coverage;
			Uniform.Density[1] = Input.Parameters.DetailErosion;
			Uniform.Density[2] = static_cast<float>(FVolumetricCloudShadowRenderer::ResolveSampleCount(Input.QualityTier));
			auto Copy3 = [](float* Out, const FVector3f& Value) {
				Out[0] = Value.x; Out[1] = Value.y; Out[2] = Value.z;
			};
			Copy3(Uniform.BaseFrequency, Input.Parameters.BaseFrequency);
			Copy3(Uniform.DetailFrequency, Input.Parameters.DetailFrequency);
			const auto Phases = FVolumetricCloudSpatialRenderer::CalculateTexturePhases(Input.Parameters, View->ViewLocation);
			Copy3(Uniform.BasePhase, Phases.Base);
			Copy3(Uniform.DetailPhase, Phases.Detail);
			Uniform.Weather[0] = Input.Parameters.WeatherFrequency.x;
			Uniform.Weather[1] = Input.Parameters.WeatherFrequency.y;
			Uniform.Weather[2] = Phases.Weather.x;
			Uniform.Weather[3] = Phases.Weather.y;
			Copy3(Uniform.LightDirection, FVector3f(Light));
			Uniform.MapSize[0] = 1.0f / static_cast<float>(Input.Width);
			Uniform.MapSize[1] = 1.0f / static_cast<float>(Input.Height);
			return Commands.CreateUniformBufferRange(&Uniform, sizeof(Uniform));
		}

	}

	struct FVolumetricCloudShadowRenderer::FState
	{
		using FFragmentPayload = RendererPrivate::TGlobalScreenPass<FCloudShadowVertexShader, FCloudShadowFragmentShader>;
		using FComputePayload = TShaderMapRef<FCloudShadowComputeShader>;
		RendererPrivate::FScreenPassViewInfo Screen;
		std::optional<FFragmentPayload> FragmentResources;
		std::optional<FComputePayload> ComputeResources;
	};

	FVolumetricCloudShadowRenderer::FVolumetricCloudShadowRenderer(
		FFullscreenGeometryResources& InFullscreenGeometry)
		: FullscreenGeometry(InFullscreenGeometry),
		  State(std::make_unique<FState>()) {}
	FVolumetricCloudShadowRenderer::~FVolumetricCloudShadowRenderer() = default;

	auto FVolumetricCloudShadowRenderer::DescribeFragmentTarget(
		uint32 Width, uint32 Height) -> FRHITextureCreateDesc
	{
		return FRHITextureCreateDesc::Create2D(
			"VolumetricCloudVisibility", Width, Height, CloudShadowFormat)
			.SetFlags(ETextureCreateFlags::RenderTargetable
				| ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy
				| ETextureCreateFlags::CPUReadback)
			.SetClearValue(FClearValueBinding(0.f, 0.f, 0.f, 0.f));
	}

	auto FVolumetricCloudShadowRenderer::DescribeComputeTarget(
		uint32 Width, uint32 Height) -> FRHITextureCreateDesc
	{
		return FRHITextureCreateDesc::Create2D(
			"VolumetricCloudVisibilityCompute", Width, Height, CloudShadowFormat)
			.SetFlags(ETextureCreateFlags::Storage | ETextureCreateFlags::ShaderResource
				| ETextureCreateFlags::SourceCopy | ETextureCreateFlags::CPUReadback);
	}

	auto FVolumetricCloudShadowRenderer::SelectRoute(const FRouteInputs& Inputs)
		-> FRouteDecision
	{
		if (!Inputs.bRequested)
			return {ERoute::FactorOne, ERouteReason::DisabledOrUnneeded};
		if (!Inputs.bInputsValid)
			return {ERoute::FactorOne, ERouteReason::InvalidInputs};
		if (Inputs.bComputePayloadReady && Inputs.bComputeTargetReady
			&& Inputs.bComputeExtentSupported)
			return {ERoute::Compute, ERouteReason::Compute};
		ERouteReason Reason = ERouteReason::ComputePayloadUnavailable;
		if (!Inputs.bComputeTargetReady)
			Reason = ERouteReason::ComputeTargetUnavailable;
		else if (Inputs.bComputePayloadReady && !Inputs.bComputeExtentSupported)
			Reason = ERouteReason::ComputeExtentUnsupported;
		if (Inputs.bFragmentReady)
			return {ERoute::Fragment, Reason};
		return {ERoute::FactorOne, ERouteReason::FragmentUnavailable};
	}

	auto FVolumetricCloudShadowRenderer::EnsureComputeResources_RenderThread()
		-> bool
	{
		State->ComputeResources.reset();
		auto Shader = GetGlobalShaderMap().GetShader<FCloudShadowComputeShader>();
		if (!GDynamicRHI || !Shader.GetRHIShader(false)) return false;
		State->ComputeResources.emplace(std::move(Shader));
		return true;
	}

	auto FVolumetricCloudShadowRenderer::EnsureFragmentResources_RenderThread(
		FRHICommandListImmediate& CommandList) -> bool
	{
		State->Screen = RendererPrivate::FScreenPassViewInfo::Prepare(CommandList, FullscreenGeometry);
		State->FragmentResources = GDynamicRHI
			? RendererPrivate::TryPrepareScreenPass<FCloudShadowVertexShader, FCloudShadowFragmentShader>(State->Screen)
			: std::nullopt;
		return State->FragmentResources.has_value();
	}

	auto FVolumetricCloudShadowRenderer::PrepareRoute_RenderThread(
		FRHICommandListImmediate& CommandList,
		const FRenderInput& Input,
		bool bFragmentTargetExpected,
		bool bComputeTargetExpected,
		FPSOPrecacheDataArray* Initializers) -> FRouteDecision
	{
		check(IsInRenderingThread());
		check(!CommandList.IsInsideRenderPass());
		if (!Input.bRequested)
			return {ERoute::FactorOne, ERouteReason::DisabledOrUnneeded};
		const FSceneView* View = Input.View;
		const bool bInputsValid = View && Input.Parameters.IsValid();
		if (!bInputsValid)
			return {ERoute::FactorOne, ERouteReason::InvalidInputs};
		if (Input.Width == 0 || Input.Height == 0)
			return {ERoute::FactorOne, ERouteReason::InvalidExtent};
		const bool bComputeTarget = bComputeTargetExpected && GDynamicRHI
			&& GDynamicRHI->RHIIsTextureSupported(DescribeComputeTarget(Input.Width, Input.Height));
		if (bComputeTarget)
		{
			if (EnsureComputeResources_RenderThread() && Initializers)
				Initializers->emplace_back(FComputePipelineStateInitializer{State->ComputeResources->GetRHIShader()});
		}
		const FRHICapabilities* Capabilities =
			GDynamicRHI ? GDynamicRHI->RHIGetCapabilities() : nullptr;
		const uint32 GroupsX = CalculateGroupCount(Input.Width);
		const uint32 GroupsY = CalculateGroupCount(Input.Height);
		const bool bComputeExtent = Capabilities
			&& GroupsX <= Capabilities->MaxComputeWorkGroupCount[0]
			&& GroupsY <= Capabilities->MaxComputeWorkGroupCount[1];
		FRouteInputs Inputs{
			.bRequested = true,
			.bInputsValid = true,
			.bComputePayloadReady = State->ComputeResources.has_value(),
			.bComputeTargetReady = bComputeTarget,
			.bFragmentReady = false,
			.bComputeExtentSupported = bComputeExtent};
		FRouteDecision Decision = SelectRoute(Inputs);
		if (Decision.Route == ERoute::Compute || !bFragmentTargetExpected || !GDynamicRHI
			|| !GDynamicRHI->RHIIsTextureSupported(DescribeFragmentTarget(Input.Width, Input.Height)))
			return Decision;

		if (EnsureFragmentResources_RenderThread(CommandList) && Initializers)
			Initializers->emplace_back(State->FragmentResources->GetPrecacheInitializer(State->Screen, CloudShadowFormat));
		Inputs.bFragmentReady = State->FragmentResources.has_value();
		return SelectRoute(Inputs);
	}

	struct FVolumetricCloudShadowRenderer::FPassInputs
	{
		FRenderInput Draw;
		FRouteDecision Decision;
		FRDGTextureParameter BaseDensity, DetailDensity, Weather;
		FCloudShadowProjection* Projection = nullptr;
		FCloudPasses& Passes;
	};

	auto FVolumetricCloudShadowRenderer::AddShadowPass(FRDGBuilder& Graph, FRHICommandListImmediate& Commands,
		const FPassInputs& Inputs) -> FRDGTextureRef
	{
		const auto Decision = Inputs.Decision;
		const uint32 Width = Inputs.Draw.Width;
		const uint32 Height = Inputs.Draw.Height;
		const uint32 SampleCount = ResolveSampleCount(Inputs.Draw.QualityTier);
		const auto Uniform = CreateCloudShadowUniform(Commands, Inputs.Draw, Inputs.Projection);
		const bool bComputeRoute = Decision.Route == ERoute::Compute;
		const bool bInputsValid = Uniform.Buffer && Inputs.Draw.DensitySampler
			&& Inputs.BaseDensity.Texture && Inputs.DetailDensity.Texture && Inputs.Weather.Texture;
		const bool bRouteReady = bComputeRoute ? State->ComputeResources.has_value()
			: State->FragmentResources.has_value();
		auto& Shadow = Inputs.Passes.Shadows.emplace_back();
		if (!bInputsValid || !bRouteReady) return nullptr;
		const auto Output = Graph.CreateTexture({
			.Texture = bComputeRoute ? DescribeComputeTarget(Width, Height) : DescribeFragmentTarget(Width, Height),
			.ObservationTag = static_cast<uint32>(bComputeRoute ? ERDGAllocationObservation::VolumetricCloudShadowCompute : ERDGAllocationObservation::VolumetricCloudShadowFragment)},
			bComputeRoute ? "Scene.VolumetricCloudShadow.Compute" : "Scene.VolumetricCloudShadow.Fragment");

		auto MakeSRV = [&](const FRDGTextureParameter& Read)
			-> FRDGTextureSRVRef {
			if (!Read.Texture) return {};
			return Graph.CreateSRV(Read.Texture, Read.Range);
		};
		auto SetCommonParameters = [&](auto& Parameters) {
			Parameters.BaseDensity = MakeSRV(Inputs.BaseDensity);
			Parameters.DetailDensity = MakeSRV(Inputs.DetailDensity);
			Parameters.WeatherTexture = MakeSRV(Inputs.Weather);
			Parameters.DensitySampler = Inputs.Draw.DensitySampler;
			Parameters.Params = Uniform;
		};

		Shadow.Bytes = CalculateTargetBytes(Width, Height);
		Shadow.Samples = static_cast<uint64>(Width) * Height * SampleCount;
		Shadow.bCompute = bComputeRoute;
		if (bComputeRoute)
		{
			auto Parameters = Graph.AllocParameters<FCloudShadowComputeShader::FParameters>();
			SetCommonParameters(*Parameters);
			Parameters->CloudVisibilityOutput = Graph.CreateUAV(Output, CloudShadowColorRange);
			const std::array<uint32, 3> GroupCount{CalculateGroupCount(Width), CalculateGroupCount(Height), 1};
			Shadow.Pass = FComputeShaderUtils::AddPass(Graph, RDG_EVENT_NAME(VolumetricCloudShadowPassName), ERDGPassFlags::Compute,
				*State->ComputeResources, Parameters, GroupCount);
		}
		else
		{
			auto Parameters = Graph.AllocParameters<FCloudShadowFragmentShader::FParameters>();
			SetCommonParameters(*Parameters);
			const auto Target = FScreenPassRenderTarget::FromRect(Output, {0, 0, Width, Height}, ERHIRenderTargetLoadAction::Clear);
			Parameters->RenderTargets[0] = Target.GetRenderTargetBinding();
			Shadow.Pass = RendererPrivate::AddDrawScreenPass(Graph, RDG_EVENT_NAME(VolumetricCloudShadowPassName), State->Screen,
				Target.GetViewport(), *State->FragmentResources, Parameters);
		}
		return Output;
	}

	auto AddVolumetricCloudShadowPasses(FRDGBuilder& Graph, FRHICommandListImmediate& Commands,
		const FCloudShadowFeatureInputs& Inputs) -> FCloudShadowGraphOutput
	{
		using FRenderer = FVolumetricCloudShadowRenderer;
		const auto& Density = Inputs.Density;
		if (!Inputs.Cloud.Shadow || Inputs.Cloud.Shadow->Route == FRenderer::ERoute::FactorOne
			|| !Density.BaseDensity.Texture || !Density.DetailDensity.Texture || !Density.Weather.Texture
			|| !Inputs.Cloud.DensitySampler) return {};
		FCloudShadowGraphOutput Output;
		FRenderer::FPassInputs Pass{
			.Draw = {.bRequested = true, .DensitySampler = Inputs.Cloud.DensitySampler,
				.Parameters = Inputs.Cloud.Parameters,
				.View = &Inputs.View, .QualityTier = CanonicalizeVolumetricCloudQuality(Inputs.View.Settings.VolumetricCloud.Quality),
				.Width = FRenderer::MapResolution, .Height = FRenderer::MapResolution},
			.Decision = *Inputs.Cloud.Shadow,
			.BaseDensity = Density.BaseDensity, .DetailDensity = Density.DetailDensity, .Weather = Density.Weather,
			.Projection = &Output.Projection,
			.Passes = Inputs.Passes};
		Pass.Draw.Parameters.LightDirection = Inputs.LightDirection;
		Output.Visibility = Inputs.Renderer.AddShadowPass(Graph, Commands, Pass);
		return Output;
	}

	auto FVolumetricCloudShadowRenderer::ReleaseResources_RenderThread() -> void
	{
		check(IsInRenderingThread());
		State->Screen = {};
		State->FragmentResources.reset();
		State->ComputeResources.reset();
	}
}
