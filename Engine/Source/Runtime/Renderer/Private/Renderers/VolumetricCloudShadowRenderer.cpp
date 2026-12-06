#include "Renderers/VolumetricCloudShadowRenderer.h"
#include "Renderers/ComputePass.h"
#include "PSOPrecache.h"
#include "Renderers/SceneViewPreparation.h"
#include "Renderers/VolumetricCloudRendering.h"
#include "Renderers/GBufferRendering.h"
#include "Renderers/SceneRenderPlan.h"
#include "Renderers/SceneRenderTelemetry.h"
#include "Renderers/RendererRDGAllocator.h"
#include "Renderers/ScreenPass.h"
#include "RDG/RDG.h"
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
		std::atomic<FVolumetricCloudShadowRenderer::FTimingQuerySink>
			GVolumetricCloudShadowTimingQuerySink = nullptr;
		std::atomic<FVolumetricCloudShadowRenderer::FCaptureSink>
			GVolumetricCloudShadowCaptureSink = nullptr;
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
			RDG_SHADER_TEXTURE_SRV(SceneDepth, "Texture2D") \
			RDG_SHADER_SAMPLER(DensitySampler)

		class FCloudShadowFragmentShader final : public FGlobalShader
		{
		public:
			BEGIN_RDG_SHADER_PARAMETER_STRUCT(FCloudShadowFragmentShader,
				"FCloudShadowFragmentParameters", ERDGPassType::Graphics)
				DURIN_CLOUD_SHADOW_INPUTS
				RDG_SHADER_UNIFORM_BUFFER_DYNAMIC(Params)
				RDG_SHADER_MANAGED_COLOR_ATTACHMENT(Output, ERHIRenderTargetLoadAction::Clear,
					ERHIRenderTargetStoreAction::Store, ERHIAccess::GraphicsShaderRead)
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
			float InverseViewProjection[16]{};
			float Layer[4]{};
			float Density[4]{};
			float BaseFrequency[4]{};
			float DetailFrequency[4]{};
			float BasePhase[4]{};
			float DetailPhase[4]{};
			float Weather[4]{};
			float LightDirection[4]{};
			float Viewport[4]{};
		};
		static_assert(sizeof(FCloudShadowUniform) == 208);

		constexpr FRHITextureSubresourceRange CloudShadowColorRange{ERHITextureAspect::Color, 0, 1, 0, 1};
		constexpr FRHITextureSubresourceRange CloudShadowDepthRange{ERHITextureAspect::Depth, 0, 1, 0, 1};

		auto CreateCloudShadowUniform(FRHICommandListImmediate& Commands,
			const FVolumetricCloudShadowRenderer::FRenderInput& Input) -> FRHIUniformBufferRange
		{
			const auto* View = Input.View;
			if (!View || !View->ViewRect.Width || !View->ViewRect.Height) return {};
			FMatrix InverseViewProjection;
			if (!Math::TryInverse(View->GetTranslatedWorldToClip(), InverseViewProjection, 1.0e-8))
				return {};
			FCloudShadowUniform Uniform;
			for (uint32 Row = 0; Row < 4; ++Row)
				for (uint32 Col = 0; Col < 4; ++Col)
					Uniform.InverseViewProjection[Row * 4 + Col] =
						static_cast<float>(InverseViewProjection[Col][Row]);
			Uniform.Layer[0] = static_cast<float>(Input.Parameters.MinimumZ - View->ViewLocation.z);
			Uniform.Layer[1] = static_cast<float>(Input.Parameters.MaximumZ - View->ViewLocation.z);
			Uniform.Layer[2] = Input.Parameters.LightExtinction;
			Uniform.Layer[3] = View->DepthConvention == ESceneDepthConvention::ReversedZ ? 1.0f : 0.0f;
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
			Copy3(Uniform.LightDirection, Math::Normalize(Input.Parameters.LightDirection));
			Uniform.Viewport[0] = 1.0f / static_cast<float>(View->ViewRect.Width);
			Uniform.Viewport[1] = 1.0f / static_cast<float>(View->ViewRect.Height);
			Uniform.Viewport[2] = static_cast<float>(View->ViewRect.X);
			Uniform.Viewport[3] = static_cast<float>(View->ViewRect.Y);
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
	auto FVolumetricCloudShadowRenderer::SetTimingQuerySink(FTimingQuerySink Sink) -> void
	{
		GVolumetricCloudShadowTimingQuerySink.store(Sink, std::memory_order_release);
	}
	auto FVolumetricCloudShadowRenderer::SetCaptureSink(FCaptureSink Sink) -> void
	{
		GVolumetricCloudShadowCaptureSink.store(Sink, std::memory_order_release);
	}

	auto FVolumetricCloudShadowRenderer::DescribeFragmentTarget(
		uint32 Width, uint32 Height) -> FRHITextureCreateDesc
	{
		return FRHITextureCreateDesc::Create2D(
			"VolumetricCloudVisibility", Width, Height, EPixelFormat::R8_UNORM)
			.SetFlags(ETextureCreateFlags::RenderTargetable
				| ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy
				| ETextureCreateFlags::CPUReadback)
			.SetClearValue(FClearValueBinding(1.0f, 1.0f, 1.0f, 1.0f));
	}

	auto FVolumetricCloudShadowRenderer::DescribeComputeTarget(
		uint32 Width, uint32 Height) -> FRHITextureCreateDesc
	{
		return FRHITextureCreateDesc::Create2D(
			"VolumetricCloudVisibilityCompute", Width, Height, EPixelFormat::R8_UNORM)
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
		if (!FullscreenGeometry.EnsureResources_RenderThread(CommandList))
			return false;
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
		const bool bViewFits = View && View->ViewRect.X <= Input.Width
			&& View->ViewRect.Y <= Input.Height
			&& View->ViewRect.Width <= Input.Width - View->ViewRect.X
			&& View->ViewRect.Height <= Input.Height - View->ViewRect.Y;
		const bool bInputsValid = View && bViewFits && Input.Parameters.IsValid()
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
		FRDGTextureParameter BaseDensity, DetailDensity, Weather, Depth;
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
		const auto Rect = Inputs.Draw.View ? Inputs.Draw.View->ViewRect : FSceneViewRect{};
		const uint32 SampleCount = ResolveSampleCount(Inputs.Draw.QualityTier);
		const auto Uniform = CreateCloudShadowUniform(Commands, Inputs.Draw);
		const bool bComputeRoute = Decision.Route == ERoute::Compute;
		const bool bInputsValid = Uniform.Buffer && Inputs.Draw.DensitySampler && Inputs.Depth.Texture
			&& Inputs.BaseDensity.Texture && Inputs.DetailDensity.Texture && Inputs.Weather.Texture;
		const bool bRouteReady = bComputeRoute ? State->ComputeResources.has_value()
			: State->FragmentResources && FullscreenGeometry.GetVertexBuffer_RenderThread() && FullscreenGeometry.GetIndexBuffer_RenderThread();
		if (!bInputsValid || !bRouteReady)
		{
			const auto Reason = !bInputsValid ? ERouteReason::InvalidInputs
				: bComputeRoute ? ERouteReason::ComputePayloadUnavailable : ERouteReason::FragmentUnavailable;
			if (Inputs.ImmediateResult) *Inputs.ImmediateResult = {.Reason = Reason};
			if (Inputs.Telemetry && Inputs.Depth.Texture)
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
		auto AddPass = [&]<typename Shader>(ERDGPassType Domain, const auto& Draw) {
			using FParameters = typename Shader::FParameters;
			constexpr bool bCompute = std::same_as<Shader, FCloudShadowComputeShader>;
			auto Parameters = Graph.AllocParameters<FParameters>();
			Parameters->BaseDensity = MakeSRV(Inputs.BaseDensity);
			Parameters->DetailDensity = MakeSRV(Inputs.DetailDensity);
			Parameters->WeatherTexture = MakeSRV(Inputs.Weather);
			Parameters->SceneDepth = MakeSRV(Inputs.Depth);
			Parameters->DensitySampler = Inputs.Draw.DensitySampler;
			Parameters->Params = Uniform;
			if constexpr (bCompute)
				Parameters->CloudVisibilityOutput = Graph.CreateUAV(Output, CloudShadowColorRange);
			else
				Parameters->Output = FRDGColorAttachmentParameter{Output, CloudShadowColorRange};

			(void)Graph.AddPass(VolumetricCloudShadowPassName, Domain, Parameters,
				[this, Decision, Width, Height, Rect, SampleCount, Draw,
				 Allocator = Inputs.Allocator, Telemetry = Inputs.Telemetry, ImmediateResult = Inputs.ImmediateResult](
					FRHICommandListImmediate& PassCommands, const FParameters& P, const FRDGParameterResolver& R) {
					constexpr bool bComputePass = std::same_as<Shader, FCloudShadowComputeShader>;
					FRenderResult Result{.Reason = Decision.Reason};
					const auto TimingSink = GVolumetricCloudShadowTimingQuerySink.load(std::memory_order_acquire);
					auto BeginTiming = [&] {
						FGPUTimingQueryRHIRef Query;
						if (TimingSink && ShouldSampleRHIGPUTiming())
						{
							Query = GDynamicRHI->RHICreateGPUTimingQuery();
							if (Query) PassCommands.BeginGPUTimingQuery(Query);
						}
						return Query;
					};
					FGPUTimingQueryRHIRef TimingQuery;
					if constexpr (bComputePass)
					{
						auto* Output = R.GetTexture(P.CloudVisibilityOutput);
						require(Output);
						TimingQuery = BeginTiming();
						RendererPrivate::DispatchComputeShader(PassCommands, Draw.PipelineInitializer, Draw.ComputeShader, P,
							{CalculateGroupCount(Width), CalculateGroupCount(Height), 1});
						Result.Visibility = Output;
						Result.Route = ERoute::Compute;
					}
					else
					{
						const auto Output = R.GetColorAttachment(P.Output);
						require(Output);
						TimingQuery = BeginTiming();
						FRHIRenderPassInfo Pass{};
						Pass.RenderTargetLayout = RenderTargetLayouts::MakeVolumetricCloudShadowOutput();
						Pass.ColorRenderTargets[0] = Output.Texture;
						Pass.ColorClearValues[0] = FClearValueBinding(1.f, 1.f, 1.f, 1.f);
						PassCommands.BeginRenderPass(Pass, "VolumetricCloudShadowRenderPass");
						RendererPrivate::DrawScreenPass(PassCommands, FullscreenGeometry, Rect, Draw.PipelineInitializer,
							[&] { SetShaderParameters(PassCommands, Draw.FragmentShader, P); });
						Result.Visibility = Output.Texture;
						Result.Route = ERoute::Fragment;
						PassCommands.EndRenderPass();
					}

					if (Result.Visibility)
					{
						Result.SampleCount = SampleCount;
						Result.TargetBytes = CalculateTargetBytes(Width, Height);
						if (TimingQuery)
						{
							PassCommands.EndGPUTimingQuery(TimingQuery);
							TimingSink(TimingQuery, Result.Route);
						}
						if (const auto Capture = GVolumetricCloudShadowCaptureSink.load(std::memory_order_acquire))
							Capture(Result.Visibility, Result.Route);
					}
					if (ImmediateResult) *ImmediateResult = Result;
					if (!Telemetry) return;

					auto& Stats = Telemetry->View.VolumetricCloud;
					++Stats.VolumetricCloudShadowRouteReasons[static_cast<size_t>(Result.Reason)];
					Stats.VolumetricCloudShadowRetainedBytes = GetRetainedShadowBytes(*Allocator);
					Stats.VolumetricCloudShadowActiveBytes = Result.TargetBytes;
					Stats.VolumetricCloudShadowSamples = static_cast<uint64>(Width) * Height * SampleCount;
					++Stats.VolumetricCloudShadowEnabledViews;
					if constexpr (bComputePass)
					{
						++Stats.VolumetricCloudShadowComputeViews;
						++Stats.VolumetricCloudShadowDispatches;
					}
					else
					{
						++Stats.VolumetricCloudShadowFragmentViews;
						++Stats.VolumetricCloudShadowDraws;
					}
				});
		};
		if (Decision.Route == ERoute::Compute)
			AddPass.template operator()<FCloudShadowComputeShader>(ERDGPassType::Compute, *State->ComputeResources);
		else
			AddPass.template operator()<FCloudShadowFragmentShader>(ERDGPassType::Graphics, *State->FragmentResources);
		return Output;
	}

	auto FVolumetricCloudShadowRenderer::Render_RenderThread(FRHICommandListImmediate& Commands,
		const FTargets* FragmentTargets, const FComputeTargets* ComputeTargets, const FRenderInput& Input) -> FRenderResult
	{
		check(IsInRenderingThread());
		check(!Commands.IsInsideRenderPass());
		if (!Input.bRequested) return {};
		if (!Input.BaseDensity || !Input.DetailDensity || !Input.Weather || !Input.SceneDepth || !Input.DensitySampler)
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
			.Depth = FRDGTextureParameter{Import(Input.SceneDepth, "CloudShadow.Depth"), CloudShadowDepthRange},
			.Output = Graph.RegisterExternalTexture(Target, "CloudShadow.Visibility", ERHIAccess::Discard, ERHIAccess::GraphicsShaderRead),
			.ImmediateResult = &Result});
		if (Visibility) Graph.Execute(Commands);
		return Result;
	}

	auto AddVolumetricCloudShadowPasses(FRDGBuilder& Graph, FRHICommandListImmediate& Commands,
		const FCloudShadowFeatureInputs& Inputs) -> FCloudShadowGraphOutput
	{
		if (!Inputs.Prepared) return {};
		using FRenderer = FVolumetricCloudShadowRenderer;
		using ERoute = FRenderer::ERoute;
		const auto Decision = *Inputs.Prepared;
		const auto [Width, Height] = Inputs.SceneTextures.Extent;
		const auto* Cloud = Inputs.Record.Cloud;
		const auto* Resolved = Inputs.Resolved;
		if (Decision.Route == ERoute::FactorOne || !Inputs.GBuffer.Textures || !Cloud || !Resolved
			|| Inputs.Record.Lighting.Lights.Directional.empty() || !Cloud->Textures.BaseDensity
			|| !Cloud->Textures.DetailDensity || !Resolved->DensitySampler || !Inputs.SceneTextures.Depth) return {};
		const auto Density = DescribeCloudDensityReads(Inputs.Density, Cloud->Textures.BaseDensity, Cloud->Textures.DetailDensity, Resolved->Weather);
		FRenderer::FPassInputs Pass{
			.Draw = {.bRequested = true, .DensitySampler = Resolved->DensitySampler,
				.Parameters = Cloud->Parameters,
				.View = &Inputs.Record.View, .QualityTier = CanonicalizeVolumetricCloudQuality(Inputs.Record.View.Settings.VolumetricCloud.Quality),
				.Width = Width, .Height = Height},
			.Decision = Decision,
			.BaseDensity = Density.BaseDensity, .DetailDensity = Density.DetailDensity, .Weather = Density.Weather,
			.Depth = {Inputs.SceneTextures.Depth, CloudShadowDepthRange},
			.Allocator = &Inputs.Allocator,
			.Telemetry = &Inputs.Telemetry};
		return {.Visibility = Inputs.Renderer.AddShadowPass(Graph, Commands, Pass)};
	}

	auto FVolumetricCloudShadowRenderer::ReleaseResources_RenderThread() -> void
	{
		check(IsInRenderingThread());
		State->FragmentResources.reset();
		State->ComputeResources.reset();
	}
}
