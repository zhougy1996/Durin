#include "Renderers/VolumetricCloudShadowRenderer.h"
#include "Renderers/SceneViewPreparation.h"
#include "Renderers/VolumetricCloudRendering.h"
#include "Renderers/SceneRenderPlan.h"
#include "Renderers/SceneRenderTelemetry.h"
#include "Renderers/RendererRDGAllocator.h"
#include "Renderers/ScreenPass.h"
#include "RDG/RDG.h"
#include "RDG/RDGShaderParameterStruct.h"

#include "Math/Operations.h"
#include "RenderPipelineCreation.h"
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
		class FCloudShadowVertexShader final : public FGlobalShader
		{
		public:
			DURIN_DECLARE_GLOBAL_SHADER(FCloudShadowVertexShader, FGlobalShader,
				"/Engine/VolumetricCloudShadow", EShaderFrequency::Vertex, "VertexMain");
		};
		#define DURIN_CLOUD_SHADOW_INPUTS \
			DURIN_RDG_SHADER_OPTIONAL_VALUE_READ(GBufferReady, FGBufferPassResult) \
			DURIN_RDG_SHADER_VALUE_WRITE(Completion, FVolumetricCloudShadowPassResult) \
			DURIN_RDG_SHADER_TEXTURE_SRV(BaseDensity, "Texture3D") \
			DURIN_RDG_SHADER_TEXTURE_SRV(DetailDensity, "Texture3D") \
			DURIN_RDG_SHADER_TEXTURE_SRV(WeatherTexture, "Texture2D") \
			DURIN_RDG_SHADER_TEXTURE_SRV(SceneDepth, "Texture2D") \
			DURIN_RDG_SHADER_SAMPLER(DensitySampler)

		class FCloudShadowFragmentShader final : public FGlobalShader
		{
		public:
			DURIN_BEGIN_RDG_SHADER_PARAMETER_STRUCT(FCloudShadowFragmentShader,
				"FCloudShadowFragmentParameters", ERDGPassType::Graphics)
				DURIN_CLOUD_SHADOW_INPUTS
				DURIN_RDG_SHADER_UNIFORM_BUFFER_DYNAMIC(Params)
				DURIN_RDG_SHADER_MANAGED_COLOR_ATTACHMENT(Output, ERHIRenderTargetLoadAction::Clear,
					ERHIRenderTargetStoreAction::Store, ERHIAccess::GraphicsShaderRead)
			DURIN_END_RDG_SHADER_PARAMETER_STRUCT()
			DURIN_DECLARE_GLOBAL_SHADER(FCloudShadowFragmentShader, FGlobalShader,
				"/Engine/VolumetricCloudShadow", EShaderFrequency::Fragment,
				"CloudVisibilityFragmentMain");
		};
		class FCloudShadowComputeShader final : public FGlobalShader
		{
		public:
			DURIN_BEGIN_RDG_SHADER_PARAMETER_STRUCT(FCloudShadowComputeShader,
				"FCloudShadowComputeParameters", ERDGPassType::Compute)
				DURIN_CLOUD_SHADOW_INPUTS
				DURIN_RDG_SHADER_UNIFORM_BUFFER(Params)
				DURIN_RDG_SHADER_TEXTURE_UAV(CloudVisibilityOutput, "RWTexture2D", ERDGUse::Write, true)
			DURIN_END_RDG_SHADER_PARAMETER_STRUCT()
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

		auto DescribeDensityRead(FRDGTextureHandle Handle, const FRHITexture& Texture) -> FRDGTextureParameter
		{
			return {Handle, {GetTextureAspects(Texture.GetFormat()), 0, Texture.GetNumMips(), 0, Texture.GetArraySize()}};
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
		const auto& Payload = State->ComputeResources.emplace(std::move(Candidate));
		if (FRenderPipelinePreparationBatch::ShouldPrecachePipelines())
		{
			auto Pipeline = PipelineStateCache::PrecacheComputePipelineState(Payload.PipelineInitializer);
			if (!Pipeline) return false;
			FRenderPipelinePreparationBatch::Add(Pipeline);
			if (Pipeline->GetState() == ERHIPipelineState::Failed || Pipeline->GetState() == ERHIPipelineState::Canceled) return false;
		}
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
		const auto& Payload = State->FragmentResources.emplace(std::move(Candidate));
		if (FRenderPipelinePreparationBatch::ShouldPrecachePipelines())
		{
			auto Pipeline = PipelineStateCache::PrecacheGraphicsPipelineState(Payload.PipelineInitializer);
			if (!Pipeline) return false;
			FRenderPipelinePreparationBatch::Add(Pipeline);
			if (Pipeline->GetState() == ERHIPipelineState::Failed || Pipeline->GetState() == ERHIPipelineState::Canceled) return false;
		}
		return true;
	}

	auto FVolumetricCloudShadowRenderer::PrepareRoute_RenderThread(
		FRHICommandListImmediate& CommandList,
		const FRenderInput& Input,
		bool bFragmentTargetExpected,
		bool bComputeTargetExpected) -> FRouteDecision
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
			EnsureComputeResources_RenderThread();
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
			EnsureFragmentResources_RenderThread(CommandList);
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
		std::optional<FRDGTextureParameter> BaseDensity, DetailDensity, Weather, Depth;
		std::optional<FRDGTextureHandle> Output;
		std::optional<TRDGValueHandle<FGBufferPassResult>> GBufferReady;
		FRendererRDGAllocator* Allocator = nullptr;
		FSceneRenderTelemetry* Telemetry = nullptr;
		FRenderResult* ImmediateResult = nullptr;
		bool bSceneReady = true;
	};

	auto FVolumetricCloudShadowRenderer::AddShadowPass(FRDGBuilder& Graph, FRHICommandListImmediate& Commands,
		const FPassInputs& Inputs) -> TRDGValueHandle<FVolumetricCloudShadowPassResult>
	{
		const auto Completion = Graph.CreateValue<FVolumetricCloudShadowPassResult>(
			"Scene.CloudShadowValue", "cloud-shadow-result");
		const auto Decision = Inputs.Decision;
		const uint32 Width = Inputs.Draw.Width;
		const uint32 Height = Inputs.Draw.Height;
		const auto Rect = Inputs.Draw.View ? Inputs.Draw.View->ViewRect : FSceneViewRect{};
		const uint32 SampleCount = ResolveSampleCount(Inputs.Draw.QualityTier);
		const auto Uniform = Inputs.Output && Inputs.bSceneReady
			? CreateCloudShadowUniform(Commands, Inputs.Draw) : FRHIUniformBufferRange{};

		auto MakeSRV = [&](const std::optional<FRDGTextureParameter>& Read)
			-> std::optional<FRDGTextureSRVHandle> {
			if (!Read) return std::nullopt;
			return Graph.CreateSRV(Read->Texture, Read->Range);
		};
		auto AddPass = [&]<typename Shader>(ERDGPassType Domain) {
			using FParameters = typename Shader::FParameters;
			constexpr bool bCompute = std::same_as<Shader, FCloudShadowComputeShader>;
			auto Parameters = Graph.AllocParameters<FParameters>();
			if (Inputs.GBufferReady) Parameters->GBufferReady = TRDGValueRead<FGBufferPassResult>{*Inputs.GBufferReady};
			Parameters->Completion = {Completion};
			Parameters->BaseDensity = MakeSRV(Inputs.BaseDensity);
			Parameters->DetailDensity = MakeSRV(Inputs.DetailDensity);
			Parameters->WeatherTexture = MakeSRV(Inputs.Weather);
			Parameters->SceneDepth = MakeSRV(Inputs.Depth);
			Parameters->DensitySampler = Inputs.Draw.DensitySampler;
			Parameters->Params = Uniform;
			if (Inputs.Output)
			{
				if constexpr (bCompute)
					Parameters->CloudVisibilityOutput = Graph.CreateUAV(*Inputs.Output, CloudShadowColorRange);
				else
					Parameters->Output = FRDGColorAttachmentParameter{*Inputs.Output, CloudShadowColorRange};
			}
			(void)Graph.AddPass(VolumetricCloudShadowPassName, Domain, std::move(Parameters),
				[this, Decision, Width, Height, Rect, SampleCount, bSceneReady = Inputs.bSceneReady,
				 Allocator = Inputs.Allocator, Telemetry = Inputs.Telemetry, ImmediateResult = Inputs.ImmediateResult](
					FRHICommandListImmediate& PassCommands, const FParameters& P, const FRDGParameterResolver& R) {
					constexpr bool bComputePass = std::same_as<Shader, FCloudShadowComputeShader>;
					auto& Completion = R.WriteValue(P.Completion);
					const auto* GBufferReady = R.ReadValue(P.GBufferReady);
					const bool bInputsReady = bSceneReady && (!GBufferReady || GBufferReady->IsComplete()) && R.GetTexture(P.SceneDepth);
					const bool bCanDraw = bInputsReady && P.Params.Buffer && P.DensitySampler
						&& R.GetTexture(P.BaseDensity) && R.GetTexture(P.DetailDensity) && R.GetTexture(P.WeatherTexture);
					FRenderResult Result{.Reason = bCanDraw ? Decision.Reason : ERouteReason::InvalidInputs};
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
						if (bCanDraw && Output && State->ComputeResources)
						{
							const auto& Draw = *State->ComputeResources;
							TimingQuery = BeginTiming();
							PassCommands.SwitchPipeline(ERHIPipeline::Compute);
							SetComputePipelineState(PassCommands, Draw.PipelineInitializer);
							SetShaderParameters(PassCommands, Draw.ComputeShader, P, R);
							PassCommands.Dispatch(CalculateGroupCount(Width), CalculateGroupCount(Height), 1);
							PassCommands.SwitchPipeline(ERHIPipeline::Graphics);
							Result.Visibility = Output;
							Result.Route = ERoute::Compute;
						}
						else if (bCanDraw)
							Result.Reason = Output ? ERouteReason::ComputePayloadUnavailable : ERouteReason::ComputeTargetUnavailable;
					}
					else if (const auto Output = R.GetColorAttachment(P.Output); Output)
					{
						const bool bDraw = bCanDraw && State->FragmentResources
							&& FullscreenGeometry.GetVertexBuffer_RenderThread() && FullscreenGeometry.GetIndexBuffer_RenderThread();
						if (bDraw) TimingQuery = BeginTiming();
						FRHIRenderPassInfo Pass{};
						Pass.RenderTargetLayout = RenderTargetLayouts::MakeVolumetricCloudShadowOutput();
						Pass.ColorRenderTargets[0] = Output.Texture;
						Pass.ColorClearValues[0] = FClearValueBinding(1.f, 1.f, 1.f, 1.f);
						PassCommands.BeginRenderPass(Pass, "VolumetricCloudShadowRenderPass");
						if (bDraw)
						{
							const auto& Draw = *State->FragmentResources;
							RendererPrivate::DrawScreenPass(PassCommands, FullscreenGeometry, Rect, Rect, Draw.PipelineInitializer,
								[&](const FSceneViewRect&) { SetShaderParameters(PassCommands, Draw.FragmentShader, P, R); });
							Result.Visibility = Output.Texture;
							Result.Route = ERoute::Fragment;
						}
						else if (bCanDraw)
							Result.Reason = ERouteReason::FragmentUnavailable;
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
					if (!bInputsReady) return;
					Completion.Status = Result.Visibility ? EScenePassStatus::Complete : EScenePassStatus::Failed;
					if (!Telemetry) return;

					auto& Stats = Telemetry->View.VolumetricCloud;
					++Stats.VolumetricCloudShadowRouteReasons[static_cast<size_t>(Result.Reason)];
					Stats.VolumetricCloudShadowRetainedBytes =
						Allocator->GetObservedRetainedBytes_RenderThread(ERDGAllocationObservation::VolumetricCloudShadowFragment)
						+ Allocator->GetObservedRetainedBytes_RenderThread(ERDGAllocationObservation::VolumetricCloudShadowCompute);
					if (!Result.Visibility)
					{
						++Stats.VolumetricCloudShadowFactorOneViews;
						return;
					}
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
			AddPass.template operator()<FCloudShadowComputeShader>(ERDGPassType::Compute);
		else
			AddPass.template operator()<FCloudShadowFragmentShader>(ERDGPassType::Graphics);
		return Completion;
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
		FRenderResult Result;
		(void)AddShadowPass(Graph, Commands, {
			.Draw = Input, .Decision = Decision,
			.BaseDensity = DescribeDensityRead(Import(Input.BaseDensity, "CloudShadow.BaseDensity"), *Input.BaseDensity),
			.DetailDensity = DescribeDensityRead(Import(Input.DetailDensity, "CloudShadow.DetailDensity"), *Input.DetailDensity),
			.Weather = DescribeDensityRead(Import(Input.Weather, "CloudShadow.Weather"), *Input.Weather),
			.Depth = FRDGTextureParameter{Import(Input.SceneDepth, "CloudShadow.Depth"), CloudShadowDepthRange},
			.Output = Graph.RegisterExternalTexture(Target, "CloudShadow.Visibility", ERHIAccess::Discard, ERHIAccess::GraphicsShaderRead),
			.ImmediateResult = &Result});
		if (!Graph.Execute(Commands))
			return {.Reason = Decision.Route == ERoute::Compute
				? ERouteReason::ComputeTargetUnavailable : ERouteReason::FragmentUnavailable};
		return Result;
	}

	auto AddVolumetricCloudShadowPasses(FRDGBuilder& Graph, FRHICommandListImmediate& Commands,
		const FCloudShadowFeatureInputs& Inputs) -> FCloudShadowGraphOutput
	{
		if (!Inputs.Feature.bEnabled) return {};
		using FRenderer = FVolumetricCloudShadowRenderer;
		using ERoute = FRenderer::ERoute;
		const auto Decision = Inputs.Feature.Decision;
		const auto [Width, Height] = Inputs.SceneTextures.Extent;
		std::optional<FRDGTextureHandle> Visibility;
		if (Decision.Route == ERoute::Compute)
			Visibility = Graph.CreateTexture({.Texture = FRenderer::DescribeComputeTarget(Width, Height),
				.ObservationTag = static_cast<uint32>(ERDGAllocationObservation::VolumetricCloudShadowCompute)},
				"Scene.VolumetricCloudShadow.Compute");
		if (Decision.Route == ERoute::Fragment)
			Visibility = Graph.CreateTexture({.Texture = FRenderer::DescribeFragmentTarget(Width, Height),
				.ObservationTag = static_cast<uint32>(ERDGAllocationObservation::VolumetricCloudShadowFragment)},
				"Scene.VolumetricCloudShadow.Fragment");

		const auto* Cloud = Inputs.Record.Cloud;
		const auto* Resolved = Inputs.Resolved.VolumetricCloud ? &*Inputs.Resolved.VolumetricCloud : nullptr;
		const bool bSceneReady = Inputs.GBuffer.Completion && Cloud && Resolved && !Inputs.Record.Lighting.Lights.Directional.empty()
			&& Cloud->Textures.BaseDensity && Cloud->Textures.DetailDensity && Resolved->DensitySampler;
		auto DescribeRead = [](const auto& Handle, FRHITexture* Texture) -> std::optional<FRDGTextureParameter> {
			if (!Handle || !Texture) return std::nullopt;
			return DescribeDensityRead(*Handle, *Texture);
		};

		FRenderer::FPassInputs Pass{
			.Draw = {.bRequested = true, .DensitySampler = Resolved ? Resolved->DensitySampler : nullptr,
				.Parameters = Cloud ? Cloud->Parameters : FVolumetricCloudSpatialRenderer::FParameters{},
				.View = &Inputs.Record.View, .QualityTier = CanonicalizeVolumetricCloudQuality(Inputs.Record.View.Settings.VolumetricCloud.Quality),
				.Width = Width, .Height = Height},
			.Decision = Decision,
			.Output = Visibility,
			.GBufferReady = Inputs.GBuffer.Completion,
			.Allocator = &Inputs.Allocator,
			.Telemetry = &Inputs.Telemetry,
			.bSceneReady = bSceneReady};
		if (Visibility && bSceneReady)
		{
			Pass.BaseDensity = DescribeRead(Inputs.Density.BaseDensity, Cloud->Textures.BaseDensity);
			Pass.DetailDensity = DescribeRead(Inputs.Density.DetailDensity, Cloud->Textures.DetailDensity);
			Pass.Weather = DescribeRead(Inputs.Density.Weather, Resolved->Weather);
			Pass.Depth = FRDGTextureParameter{Inputs.SceneTextures.Depth, CloudShadowDepthRange};
		}
		return {.Completion = Inputs.Renderer.AddShadowPass(Graph, Commands, Pass), .Visibility = Visibility};
	}

	auto FVolumetricCloudShadowRenderer::ReleaseResources_RenderThread() -> void
	{
		check(IsInRenderingThread());
		State->FragmentResources.reset();
		State->ComputeResources.reset();
	}
}
