#include "Renderers/VolumetricCloudShadowRenderer.h"
#include "Renderers/ComputePass.h"
#include "PSOPrecache.h"
#include "Renderers/SceneViewPreparation.h"
#include "Renderers/VolumetricCloudRendering.h"
#include "Renderers/SceneRenderPlan.h"
#include "Renderers/SceneRenderTelemetry.h"
#include "Renderers/RendererRDGAllocator.h"
#include "Renderers/ScreenPass.h"
#include "RDG/RDG.h"
#include "RDG/RDGShaderParameters.h"
#include "RDG/RDGShaderParameterStruct.h"

#include "Math/Operations.h"
#include "Resources/FullscreenGeometryResources.h"
#include "Resources/RenderTargetLayouts.h"
#include "RHI.h"
#include "RHICommandList.h"
#include "RenderingThread.h"
#include "SceneView.h"
#include "Shader/GlobalShader.h"
#include "Shader/ShaderCompilerCore.h"
#include "VolumetricCloudView.h"

namespace Durin
{
	namespace
	{
		auto GetRetainedShadowBytes(FRendererRDGAllocator& Allocator) -> uint64
		{
			return Allocator.GetObservedRetainedBytes_RenderThread(ERDGAllocationObservation::VolumetricCloudShadowFragment)
				+ Allocator.GetObservedRetainedBytes_RenderThread(ERDGAllocationObservation::VolumetricCloudShadowCompute);
		}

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
				"FCloudShadowFragmentParameters", ERDGPassType::Graphics)
				DURIN_CLOUD_SHADOW_INPUTS
				RDG_SHADER_UNIFORM_BUFFER_DYNAMIC(Params)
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
				"FCloudShadowComputeParameters", ERDGPassType::Compute)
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
			if (!View || !Input.Width || !Input.Height) return {};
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
		struct FFragmentPayload
		{
			TShaderMapRef<FCloudShadowVertexShader> VertexShader;
			TShaderMapRef<FCloudShadowFragmentShader> FragmentShader;
			FVertexDeclarationRHIRef PipelineVertexDeclaration;
			FGraphicsPipelineStateInitializer PipelineInitializer;
		};
		struct FComputePayload
		{
			TShaderMapRef<FCloudShadowComputeShader> ComputeShader;
			FComputePipelineStateInitializer PipelineInitializer;
		};
		std::optional<FFragmentPayload> FragmentResources;
		std::optional<FComputePayload> ComputeResources;
	};

	FVolumetricCloudShadowRenderer::FVolumetricCloudShadowRenderer(
		FFullscreenGeometryResources& InFullscreenGeometry)
		: FullscreenGeometry(InFullscreenGeometry),
		  State(std::make_unique<FState>()) {}
	FVolumetricCloudShadowRenderer::~FVolumetricCloudShadowRenderer() = default;
	TRendererSampleChannel<FVolumetricCloudShadowRenderer::FTimingQuerySink> FVolumetricCloudShadowRenderer::TimingSamples;

	auto FVolumetricCloudShadowRenderer::DescribeFragmentTarget(
		uint32 Width, uint32 Height) -> FRHITextureCreateDesc
	{
		return FRHITextureCreateDesc::Create2D(
			"VolumetricCloudVisibility", Width, Height, EPixelFormat::RGBA16_FLOAT)
			.SetFlags(ETextureCreateFlags::RenderTargetable
				| ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy
				| ETextureCreateFlags::CPUReadback)
			.SetClearValue(FClearValueBinding(0.f, 0.f, 0.f, 0.f));
	}

	auto FVolumetricCloudShadowRenderer::DescribeComputeTarget(
		uint32 Width, uint32 Height) -> FRHITextureCreateDesc
	{
		return FRHITextureCreateDesc::Create2D(
			"VolumetricCloudVisibilityCompute", Width, Height, EPixelFormat::RGBA16_FLOAT)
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
		if (Inputs.bComputePayloadReady && !Inputs.bComputeTargetReady)
			Reason = ERouteReason::ComputeTargetUnavailable;
		else if (Inputs.bComputePayloadReady && Inputs.bComputeTargetReady
			&& !Inputs.bComputeExtentSupported)
			Reason = ERouteReason::ComputeExtentUnsupported;
		if (Inputs.bFragmentReady)
			return {ERoute::Fragment, Reason};
		return {ERoute::FactorOne, ERouteReason::FragmentUnavailable};
	}

	auto FVolumetricCloudShadowRenderer::EnsureComputeResources_RenderThread()
		-> bool
	{
		using FPayload = FState::FComputePayload;
		State->ComputeResources.reset();
		FPayload Candidate;
		Candidate.ComputeShader =
			GetGlobalShaderMap().GetShader<FCloudShadowComputeShader>();
		FRHIShader* RHIShader = Candidate.ComputeShader.GetRHIShader(false);
		if (!RHIShader || !GDynamicRHI)
			return false;
		FComputePipelineStateInitializer Initializer;
		Initializer.ComputeShader = RHIShader;
		Initializer.PipelineLayout = Candidate.ComputeShader.GetPipelineLayout();
		Candidate.PipelineInitializer = Initializer;
		State->ComputeResources.emplace(std::move(Candidate));
		return true;
	}

	auto FVolumetricCloudShadowRenderer::EnsureFragmentResources_RenderThread(
		FRHICommandListImmediate& CommandList) -> bool
	{
		using FPayload = FState::FFragmentPayload;
		State->FragmentResources.reset();
		FPayload Candidate;
		FullscreenGeometry.EnsureResources_RenderThread(CommandList);
		Candidate.VertexShader =
			GetGlobalShaderMap().GetShader<FCloudShadowVertexShader>();
		Candidate.FragmentShader =
			GetGlobalShaderMap().GetShader<FCloudShadowFragmentShader>();
		FRHIShader* VertexRHI = Candidate.VertexShader.GetRHIShader(false);
		FRHIShader* FragmentRHI = Candidate.FragmentShader.GetRHIShader(false);
		if (!VertexRHI || !FragmentRHI || !GDynamicRHI)
			return false;
		FGraphicsPipelineStateInitializer Initializer;
		Initializer.RenderTargetLayout =
			RenderTargetLayouts::MakeVolumetricCloudShadowOutput();
		Initializer.BoundShaders.VertexShader = VertexRHI;
		Initializer.BoundShaders.FragmentShader = FragmentRHI;
		Initializer.VertexDeclaration =
			Candidate.PipelineVertexDeclaration = FullscreenGeometry.GetVertexDeclaration_RenderThread();
		Initializer.RasterizerState = RHICreateRasterizerState({.CullMode = ERHICullMode::None});
		Initializer.PipelineLayout = Candidate.FragmentShader.GetPipelineLayout();
		Candidate.PipelineInitializer = Initializer;
		State->FragmentResources.emplace(std::move(Candidate));
		return true;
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
		const double LightLengthSquared = Math::Dot(
			Input.Parameters.LightDirection, Input.Parameters.LightDirection);
		const bool bInputsValid = View && Input.Parameters.IsValid()
			&& std::isfinite(LightLengthSquared) && LightLengthSquared > 1.0e-8;
		if (!bInputsValid)
			return {ERoute::FactorOne, ERouteReason::InvalidInputs};
		if (Input.Width == 0 || Input.Height == 0)
			return {ERoute::FactorOne, ERouteReason::InvalidExtent};
		if (bComputeTargetExpected)
		{
			if (EnsureComputeResources_RenderThread() && Initializers)
				Initializers->emplace_back(State->ComputeResources->PipelineInitializer);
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
			.bComputeTargetReady = bComputeTargetExpected,
			.bFragmentReady = false,
			.bComputeExtentSupported = bComputeExtent};
		FRouteDecision Decision = SelectRoute(Inputs);
		if (Decision.Route != ERoute::Compute && bFragmentTargetExpected)
		{
			if (EnsureFragmentResources_RenderThread(CommandList) && Initializers)
				Initializers->emplace_back(State->FragmentResources->PipelineInitializer);
		}
		Inputs.bFragmentReady = bFragmentTargetExpected
			&& State->FragmentResources.has_value()
			&& FullscreenGeometry.GetVertexBuffer_RenderThread() != nullptr
			&& FullscreenGeometry.GetIndexBuffer_RenderThread() != nullptr;
		return SelectRoute(Inputs);
	}

	struct FVolumetricCloudShadowRenderer::FPassInputs
	{
		FRenderInput Draw;
		FRouteDecision Decision;
		FRDGTextureParameter BaseDensity, DetailDensity, Weather;
		FCloudShadowProjection* Projection = nullptr;
		FRDGTextureRef Output = nullptr;
		FRendererRDGAllocator* Allocator = nullptr;
		FSceneRenderTelemetry* Telemetry = nullptr;
		FRenderResult* ImmediateResult = nullptr;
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
			: State->FragmentResources && FullscreenGeometry.GetVertexBuffer_RenderThread() && FullscreenGeometry.GetIndexBuffer_RenderThread();
		if (!bInputsValid || !bRouteReady)
		{
			const auto Reason = !bInputsValid ? ERouteReason::InvalidInputs
				: bComputeRoute ? ERouteReason::ComputePayloadUnavailable : ERouteReason::FragmentUnavailable;
			if (Inputs.ImmediateResult) *Inputs.ImmediateResult = {.Reason = Reason};
			if (Inputs.Telemetry)
			{
				auto& Stats = Inputs.Telemetry->View.VolumetricCloud;
				++Stats.VolumetricCloudShadowRouteReasons[static_cast<size_t>(Reason)];
				++Stats.VolumetricCloudShadowFactorOneViews;
				Stats.VolumetricCloudShadowRetainedBytes = GetRetainedShadowBytes(*Inputs.Allocator);
			}
			return nullptr;
		}
		const auto Output = Inputs.Output ? Inputs.Output : Graph.CreateTexture({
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

		auto WithTimingAndStats = [&](auto RecordDraw) {
			return [RecordDraw = std::move(RecordDraw), Decision, SampleCount, TargetBytes = CalculateTargetBytes(Width, Height),
			 Samples = static_cast<uint64>(Width) * Height * SampleCount, Allocator = Inputs.Allocator,
			 Telemetry = Inputs.Telemetry, ImmediateResult = Inputs.ImmediateResult](FRHICommandListImmediate& Cmd) {
				const auto TimingSink = FVolumetricCloudShadowRenderer::TimingSamples.Get();
				FGPUTimingQueryRHIRef Query;
				if (TimingSink && ShouldSampleRHIGPUTiming())
				{
					Query = GDynamicRHI->RHICreateGPUTimingQuery();
					if (Query) Cmd.BeginGPUTimingQuery(Query);
				}
				auto* Visibility = RecordDraw(Cmd);
				if (Query)
				{
					Cmd.EndGPUTimingQuery(Query);
					TimingSink(Query, Decision.Route);
				}
				if (ImmediateResult)
					*ImmediateResult = {.Visibility = Visibility, .Route = Decision.Route, .Reason = Decision.Reason,
						.SampleCount = SampleCount, .TargetBytes = TargetBytes};
				if (!Telemetry) return;

				auto& Stats = Telemetry->View.VolumetricCloud;
				++Stats.VolumetricCloudShadowRouteReasons[static_cast<size_t>(Decision.Reason)];
				Stats.VolumetricCloudShadowRetainedBytes = GetRetainedShadowBytes(*Allocator);
				Stats.VolumetricCloudShadowActiveBytes += TargetBytes;
				Stats.VolumetricCloudShadowSamples += Samples;

				if (Decision.Route == ERoute::Compute)
				{
					++Stats.VolumetricCloudShadowDispatches;
				}
				else
				{
					++Stats.VolumetricCloudShadowDraws;
				}
			};
		};

		if (bComputeRoute)
		{
			auto Parameters = Graph.AllocParameters<FCloudShadowComputeShader::FParameters>();
			SetCommonParameters(Parameters.Get());
			Parameters->CloudVisibilityOutput = Graph.CreateUAV(Output, CloudShadowColorRange);
			const auto* Params = &Parameters.Get();
			const std::array<uint32, 3> GroupCount{CalculateGroupCount(Width), CalculateGroupCount(Height), 1};
			Graph.AddPass(RDG_EVENT_NAME(VolumetricCloudShadowPassName), ERDGPassType::Compute, Parameters,
				WithTimingAndStats([Params, GroupCount, Draw = *State->ComputeResources](FRHICommandListImmediate& Cmd) {
					auto* Visibility = Params->CloudVisibilityOutput->GetParentRHI();
					require(Visibility);
					RendererPrivate::DispatchComputeShader(Cmd, Draw.PipelineInitializer, Draw.ComputeShader, *Params, GroupCount);
					return Visibility;
				}));
		}
		else
		{
			auto Parameters = Graph.AllocParameters<FCloudShadowFragmentShader::FParameters>();
			SetCommonParameters(Parameters.Get());
			Parameters->RenderTargets[0] = {Output, CloudShadowColorRange, ERHIRenderTargetLoadAction::Clear, ERHIRenderTargetStoreAction::Store};
			const auto* Params = &Parameters.Get();
			const decltype(Inputs.Draw.View->ViewRect) Rect{0, 0, Width, Height};
			FRDGRasterPassOptions Options;
			Options.ColorClearValues[0] = FClearValueBinding(0.f, 0.f, 0.f, 0.f);
			Graph.AddRasterPass(RDG_EVENT_NAME(VolumetricCloudShadowPassName), Parameters,
				WithTimingAndStats([Params, Rect, &Geometry = FullscreenGeometry, Draw = *State->FragmentResources](FRHICommandListImmediate& Cmd) {
					auto* Visibility = Params->RenderTargets[0].Texture->GetRHI();
					require(Visibility);
					RendererPrivate::DrawScreenPass(Cmd, Geometry, Rect, Draw.PipelineInitializer,
						[&] { SetShaderParameters(Cmd, Draw.FragmentShader, *Params); });
					return Visibility;
				}), Options);
		}
		return Output;
	}

	auto FVolumetricCloudShadowRenderer::Render_RenderThread(FRHICommandListImmediate& Commands,
		const FTargets* FragmentTargets, const FComputeTargets* ComputeTargets, const FRenderInput& Input) -> FRenderResult
	{
		check(IsInRenderingThread());
		check(!Commands.IsInsideRenderPass());
		if (!Input.bRequested) return {};
		if (!Input.BaseDensity || !Input.DetailDensity || !Input.Weather || !Input.DensitySampler)
			return {.Reason = ERouteReason::InvalidInputs};
		const auto Decision = PrepareRoute_RenderThread(Commands, Input,
			FragmentTargets && FragmentTargets->Visibility, ComputeTargets && ComputeTargets->Visibility);
		if (Decision.Route == ERoute::FactorOne) return {.Reason = Decision.Reason};
		const auto& Target = Decision.Route == ERoute::Compute ? ComputeTargets->Visibility : FragmentTargets->Visibility;

		// Route qualification owns these textures. Import them into the same pass used by the scene.
		FRDGBuilder Graph;
		auto Import = [&](FRHITexture* Texture, std::string_view Name) {
			return Graph.RegisterExternalTexture(FTextureRHIRef(Texture), Name,
				ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
		};
		const auto DensityReads = DescribeCloudDensityReads(
			{.BaseDensity = Import(Input.BaseDensity, "CloudShadow.BaseDensity"),
			 .DetailDensity = Import(Input.DetailDensity, "CloudShadow.DetailDensity"),
			 .Weather = Import(Input.Weather, "CloudShadow.Weather")},
			Input.BaseDensity, Input.DetailDensity, Input.Weather);
		FRenderResult Result;
		const auto Visibility = AddShadowPass(Graph, Commands, {
			.Draw = Input, .Decision = Decision,
			.BaseDensity = DensityReads.BaseDensity,
			.DetailDensity = DensityReads.DetailDensity,
			.Weather = DensityReads.Weather,
			.Output = Graph.RegisterExternalTexture(Target, "CloudShadow.Visibility", ERHIAccess::Discard, ERHIAccess::GraphicsShaderRead),
			.ImmediateResult = &Result});
		if (Visibility) Graph.Execute(Commands);
		return Result;
	}

	auto AddVolumetricCloudShadowPasses(FRDGBuilder& Graph, FRHICommandListImmediate& Commands,
		const FCloudShadowFeatureInputs& Inputs) -> FCloudShadowGraphOutput
	{
		using FRenderer = FVolumetricCloudShadowRenderer;
		const auto& Textures = Inputs.Cloud.Textures;
		if (Inputs.Prepared.Route == FRenderer::ERoute::FactorOne || !Textures.BaseDensity
			|| !Textures.DetailDensity || !Inputs.Resolved.DensitySampler) return {};
		const auto Density = DescribeCloudDensityReads(Inputs.Density, Textures.BaseDensity, Textures.DetailDensity, Inputs.Resolved.Weather);
		FCloudShadowGraphOutput Output;
		FRenderer::FPassInputs Pass{
			.Draw = {.bRequested = true, .DensitySampler = Inputs.Resolved.DensitySampler,
				.Parameters = Inputs.Cloud.Parameters,
				.View = &Inputs.View, .QualityTier = CanonicalizeVolumetricCloudQuality(Inputs.View.Settings.VolumetricCloud.Quality),
				.Width = FRenderer::MapResolution, .Height = FRenderer::MapResolution},
			.Decision = Inputs.Prepared,
			.BaseDensity = Density.BaseDensity, .DetailDensity = Density.DetailDensity, .Weather = Density.Weather,
			.Projection = &Output.Projection,
			.Allocator = &Inputs.Allocator,
			.Telemetry = &Inputs.Telemetry};
		Pass.Draw.Parameters.LightDirection = Inputs.LightDirection;
		Output.Visibility = Inputs.Renderer.AddShadowPass(Graph, Commands, Pass);
		return Output;
	}

	auto FVolumetricCloudShadowRenderer::ReleaseResources_RenderThread() -> void
	{
		check(IsInRenderingThread());
		State->FragmentResources.reset();
		State->ComputeResources.reset();
	}
}
