#include "Renderers/VolumetricCloudRenderer.h"
#include "Renderers/VolumetricCloudRendering.h"
#include "RDG/RDG.h"
#include "Renderers/BaseSceneRendering.h"
#include "Renderers/RendererRDGAllocator.h"
#include "Renderers/SceneRendererProfiling.h"
#include "Renderers/SceneRenderTelemetry.h"
#include "Renderers/SceneRenderPlan.h"
#include "Renderers/ScreenPass.h"
#include "PSOPrecache.h"
#include "Renderers/SceneViewPreparation.h"

#include "Renderers/RendererResourceDiagnostics.h"
#include "Resources/FullscreenGeometryResources.h"
#include "Resources/TextureSubresourceRange.h"
#include "Resources/RendererResourceCoordinator.h"
#include "Resources/RenderTargetLayouts.h"
#include "Math/Operations.h"
#include "RHI.h"
#include "RHICommandList.h"
#include "RenderingThread.h"
#include "SceneView.h"
#include "Renderers/SceneViewState.h"
#include "Shader/GlobalShader.h"
#include "Shader/ShaderCompilerCore.h"

namespace Durin
{
	namespace
	{
		std::atomic<FVolumetricCloudRenderer::FTimingQuerySink>
			GVolumetricCloudTimingQuerySink = nullptr;
		std::atomic<FVolumetricCloudRenderer::FCaptureSink>
			GVolumetricCloudCaptureSink = nullptr;

		class FCloudVertexShader final : public FGlobalShader
		{
		public:
			DURIN_DECLARE_GLOBAL_SHADER(FCloudVertexShader, FGlobalShader, "/Engine/VolumetricCloud", EShaderFrequency::Vertex, "VertexMain");
		};

		class FCloudFragmentShader final : public FGlobalShader
		{
		public:
			BEGIN_SHADER_PARAMETERS(FCloudFragmentShader)
				SHADER_PARAMETER_GRAPH_TEXTURE(BaseDensity);
				SHADER_PARAMETER_GRAPH_TEXTURE(DetailDensity);
				SHADER_PARAMETER_GRAPH_TEXTURE(WeatherTexture);
				SHADER_PARAMETER_GRAPH_TEXTURE(SceneDepth);
				SHADER_PARAMETER_SAMPLER(DensitySampler);
				SHADER_PARAMETER_UNIFORM_BUFFER_DYNAMIC(Params);
			END_SHADER_PARAMETERS();
			DURIN_DECLARE_GLOBAL_SHADER(FCloudFragmentShader, FGlobalShader, "/Engine/VolumetricCloud", EShaderFrequency::Fragment, "CloudFragmentMain");
		};

		class FCloudComputeShader final : public FGlobalShader
		{
		public:
			BEGIN_SHADER_PARAMETERS(FCloudComputeShader)
				SHADER_PARAMETER_GRAPH_TEXTURE(BaseDensity);
				SHADER_PARAMETER_GRAPH_TEXTURE(DetailDensity);
				SHADER_PARAMETER_GRAPH_TEXTURE(WeatherTexture);
				SHADER_PARAMETER_GRAPH_TEXTURE(SceneDepth);
				SHADER_PARAMETER_SAMPLER(DensitySampler);
				SHADER_PARAMETER_UNIFORM_BUFFER(Params);
				SHADER_PARAMETER_GRAPH_STORAGE_IMAGE(CloudOutput);
			END_SHADER_PARAMETERS();
			DURIN_DECLARE_GLOBAL_SHADER(FCloudComputeShader, FGlobalShader, "/Engine/VolumetricCloud", EShaderFrequency::Compute, "CloudComputeMain");
		};

		class FCloudCompositeVertexShader final : public FGlobalShader
		{
		public:
			DURIN_DECLARE_GLOBAL_SHADER(FCloudCompositeVertexShader, FGlobalShader, "/Engine/VolumetricCloudComposite", EShaderFrequency::Vertex, "VertexMain");
		};

		class FCloudTemporalVertexShader final : public FGlobalShader
		{
		public:
			DURIN_DECLARE_GLOBAL_SHADER(FCloudTemporalVertexShader, FGlobalShader, "/Engine/VolumetricCloudTemporal", EShaderFrequency::Vertex, "VertexMain");
		};

		class FCloudTemporalFragmentShader final : public FGlobalShader
		{
		public:
			BEGIN_SHADER_PARAMETERS(FCloudTemporalFragmentShader)
				SHADER_PARAMETER_GRAPH_TEXTURE(CurrentCloud);
				SHADER_PARAMETER_GRAPH_TEXTURE(PreviousCloud);
				SHADER_PARAMETER_SAMPLER(HistorySampler);
				SHADER_PARAMETER_UNIFORM_BUFFER_DYNAMIC(Params);
			END_SHADER_PARAMETERS();
			DURIN_DECLARE_GLOBAL_SHADER(FCloudTemporalFragmentShader, FGlobalShader, "/Engine/VolumetricCloudTemporal", EShaderFrequency::Fragment, "FragmentMain");
		};

		class FCloudCompositeFragmentShader final : public FGlobalShader
		{
		public:
			BEGIN_SHADER_PARAMETERS(FCloudCompositeFragmentShader)
				SHADER_PARAMETER_GRAPH_TEXTURE(SceneColorTexture);
				SHADER_PARAMETER_GRAPH_TEXTURE(CloudTexture);
				SHADER_PARAMETER_GRAPH_TEXTURE(SceneDepthTexture);
				SHADER_PARAMETER_GRAPH_TEXTURE(DebugTexture);
				SHADER_PARAMETER_UNIFORM_BUFFER_DYNAMIC(Params);
			END_SHADER_PARAMETERS();
			DURIN_DECLARE_GLOBAL_SHADER(FCloudCompositeFragmentShader, FGlobalShader, "/Engine/VolumetricCloudComposite", EShaderFrequency::Fragment, "FragmentMain");
		};
		DURIN_IMPLEMENT_GLOBAL_SHADER(FCloudVertexShader);
		DURIN_IMPLEMENT_GLOBAL_SHADER(FCloudFragmentShader);
		DURIN_IMPLEMENT_GLOBAL_SHADER(FCloudComputeShader);
		DURIN_IMPLEMENT_GLOBAL_SHADER(FCloudCompositeVertexShader);
		DURIN_IMPLEMENT_GLOBAL_SHADER(FCloudTemporalVertexShader);
		DURIN_IMPLEMENT_GLOBAL_SHADER(FCloudTemporalFragmentShader);
		DURIN_IMPLEMENT_GLOBAL_SHADER(FCloudCompositeFragmentShader);
		const FGlobalShaderSetRegistration GCloudComputeShaderSet(
			"Renderer", "VolumetricCloud.Compute",
			EShaderRequestEligibility::GameAndEditor,
			{&FCloudComputeShader::StaticType()});
		const FGlobalShaderSetRegistration GCloudFragmentShaderSet(
			"Renderer", "VolumetricCloud.Fragment",
			EShaderRequestEligibility::GameAndEditor,
			{&FCloudVertexShader::StaticType(),
			 &FCloudFragmentShader::StaticType()});
		const FGlobalShaderSetRegistration GCloudTemporalShaderSet(
			"Renderer", "VolumetricCloud.Temporal",
			EShaderRequestEligibility::GameAndEditor,
			{&FCloudTemporalVertexShader::StaticType(),
			 &FCloudTemporalFragmentShader::StaticType()});
		const FGlobalShaderSetRegistration GCloudCompositeShaderSet(
			"Renderer", "VolumetricCloud.Composite",
			EShaderRequestEligibility::GameAndEditor,
			{&FCloudCompositeVertexShader::StaticType(),
			 &FCloudCompositeFragmentShader::StaticType()});

		struct alignas(16) FCloudUniform
		{
			float InverseViewProjection[16]{};
			float Layer[4]{};
			float Density[4]{};
			float Sampling[4]{};
			float BaseFrequency[4]{};
			float DetailFrequency[4]{};
			float BasePhase[4]{};
			float DetailPhase[4]{};
			float Weather[4]{};
			float LightDirection[4]{};
			float LightColor[4]{};
			float AmbientColor[4]{};
			float CameraPosition[4]{};
			float Viewport[4]{};
			float OutputViewport[4]{};
			float Target[4]{};
			float Jitter[4]{};
		};
		static_assert(sizeof(FCloudUniform) == 320);

		struct alignas(16) FCloudCompositeUniform
		{
			float Extent[4]{};
			float Viewport[4]{};
			float Debug[4]{};
		};
		static_assert(sizeof(FCloudCompositeUniform) == 48);

		struct alignas(16) FCloudTemporalUniform
		{
			float InverseViewProjection[16]{};
			float PreviousViewProjection[16]{};
			float Layer[4]{};
			float CameraPosition[4]{};
			float Viewport[4]{};
			float Target[4]{};
		};
		static_assert(sizeof(FCloudTemporalUniform) == 192);

	} // namespace

	struct FVolumetricCloudRenderer::FState
	{
		struct FFragmentPayload
		{
			TShaderMapRef<FCloudVertexShader> VertexShader;
			TShaderMapRef<FCloudFragmentShader> FragmentShader;
			FVertexDeclarationRHIRef PipelineVertexDeclaration;
			FGraphicsPipelineStateInitializer PipelineInitializer;
		};
		struct FComputePayload
		{
			TShaderMapRef<FCloudComputeShader> ComputeShader;
			FComputePipelineStateInitializer PipelineInitializer;
		};
		struct FCompositePayload
		{
			TShaderMapRef<FCloudCompositeVertexShader> VertexShader;
			TShaderMapRef<FCloudCompositeFragmentShader> FragmentShader;
			FVertexDeclarationRHIRef PipelineVertexDeclaration;
			FGraphicsPipelineStateInitializer PipelineInitializer;
		};
		struct FTemporalPayload
		{
			TShaderMapRef<FCloudTemporalVertexShader> VertexShader;
			TShaderMapRef<FCloudTemporalFragmentShader> FragmentShader;
			FVertexDeclarationRHIRef PipelineVertexDeclaration;
			FGraphicsPipelineStateInitializer PipelineInitializer;
		};
		struct FFallbackPayload
		{
			FTextureRHIRef WhiteWeather;
		};
		struct FDensitySamplerPayload
		{
			FSamplerRHIRef Sampler;
		};

		std::optional<FFragmentPayload> FragmentResources;
		std::optional<FComputePayload> ComputeResources;
		std::optional<FCompositePayload> CompositeResources;
		std::optional<FTemporalPayload> TemporalResources;
		TRenderResourceCreationSlot<FFallbackPayload> FallbackResources{
			ERenderResourceGenerationDependency::Device
		};
		TRenderResourceCreationSlot<FDensitySamplerPayload> DensitySamplerResources{
			ERenderResourceGenerationDependency::Device
		};
	};

	FVolumetricCloudRenderer::FVolumetricCloudRenderer(
		FRendererResourceCoordinator& InCoordinator,
		FFullscreenGeometryResources& InFullscreenGeometry
	)
		: Coordinator(InCoordinator)
		, FullscreenGeometry(InFullscreenGeometry)
		, State(std::make_unique<FState>())
	{
	}

	FVolumetricCloudRenderer::~FVolumetricCloudRenderer() = default;

	auto FVolumetricCloudRenderer::EnsureTemporalResources_RenderThread(FRHICommandListImmediate& CommandList) -> bool
	{
		using FPayload = FState::FTemporalPayload;
		State->TemporalResources.reset();
		FPayload CandidatePayload;
		CandidatePayload.VertexShader = GetGlobalShaderMap().GetShader<FCloudTemporalVertexShader>();
		CandidatePayload.FragmentShader = GetGlobalShaderMap().GetShader<FCloudTemporalFragmentShader>();
		if (!FullscreenGeometry.EnsureResources_RenderThread(CommandList))
		{
			return false;
		}
		FRHIShader* VertexRHI =
			CandidatePayload.VertexShader.GetRHIShader(false);
		FRHIShader* FragmentRHI =
			CandidatePayload.FragmentShader.GetRHIShader(false);
		if (VertexRHI == nullptr || FragmentRHI == nullptr
			|| GDynamicRHI == nullptr)
		{
			return false;
		}
		FGraphicsPipelineStateInitializer Initializer;
		Initializer.RenderTargetLayout =
			RenderTargetLayouts::MakeVolumetricCloudOutput();
		Initializer.BoundShaders.VertexShader = VertexRHI;
		Initializer.BoundShaders.FragmentShader = FragmentRHI;
		Initializer.VertexDeclaration =
			CandidatePayload.PipelineVertexDeclaration = FullscreenGeometry.GetVertexDeclaration_RenderThread();
		Initializer.RasterizerState = RHICreateRasterizerState({.CullMode = ERHICullMode::None});
		Initializer.PipelineLayout =
			CandidatePayload.FragmentShader.GetPipelineLayout();
		CandidatePayload.PipelineInitializer = Initializer;
		State->TemporalResources.emplace(std::move(CandidatePayload));
		return true;
	}

	auto FVolumetricCloudRenderer::EnsureCompositeResources_RenderThread(FRHICommandListImmediate& CommandList) -> bool
	{
		using FPayload = FState::FCompositePayload;
		State->CompositeResources.reset();
		FPayload Candidate;
		Candidate.VertexShader = GetGlobalShaderMap().GetShader<FCloudCompositeVertexShader>();
		Candidate.FragmentShader = GetGlobalShaderMap().GetShader<FCloudCompositeFragmentShader>();
		if (!FullscreenGeometry.EnsureResources_RenderThread(CommandList))
			return false;
		FRHIShader* VertexRHI = Candidate.VertexShader.GetRHIShader(false);
		FRHIShader* FragmentRHI = Candidate.FragmentShader.GetRHIShader(false);
		if (VertexRHI == nullptr || FragmentRHI == nullptr || GDynamicRHI == nullptr)
			return false;
		FGraphicsPipelineStateInitializer Initializer;
		Initializer.RenderTargetLayout =
			RenderTargetLayouts::MakeVolumetricCloudComposite();
		Initializer.BoundShaders.VertexShader = VertexRHI;
		Initializer.BoundShaders.FragmentShader = FragmentRHI;
		Initializer.VertexDeclaration = Candidate.PipelineVertexDeclaration = FullscreenGeometry.GetVertexDeclaration_RenderThread();
		Initializer.RasterizerState = RHICreateRasterizerState({.CullMode = ERHICullMode::None});
		Initializer.PipelineLayout = Candidate.FragmentShader.GetPipelineLayout();
		Candidate.PipelineInitializer = Initializer;
		State->CompositeResources.emplace(std::move(Candidate));
		return true;
	}

	void FVolumetricCloudRenderer::CollectTemporalPSOInitializers(FPSOPrecacheDataArray& Initializers) const
	{
		check(State->TemporalResources);
		Initializers.emplace_back(State->TemporalResources->PipelineInitializer);
	}

	void FVolumetricCloudRenderer::CollectCompositePSOInitializers(FPSOPrecacheDataArray& Initializers) const
	{
		check(State->CompositeResources);
		Initializers.emplace_back(State->CompositeResources->PipelineInitializer);
	}

	auto FVolumetricCloudRenderer::EnsureDensitySampler_RenderThread()
		-> FRHISampler*
	{
		check(IsInRenderingThread());
		using FResult = TRenderResourceCreateResult<FState::FDensitySamplerPayload>;
		auto* Payload = State->DensitySamplerResources.Resolve(
			Coordinator.GetGeneration_RenderThread(), []() -> FResult {
				FState::FDensitySamplerPayload Candidate{
					.Sampler = RHICreateSampler(FRHISamplerDesc::LinearClamp())
				};

				return FResult::Success(std::move(Candidate));
			},
			ReportRendererResourceCreateDiagnostic
		);
		return Payload != nullptr ? Payload->Sampler.GetReference() : nullptr;
	}

	auto FVolumetricCloudRenderer::SetTimingQuerySink(FTimingQuerySink Sink) -> void
	{
		GVolumetricCloudTimingQuerySink.store(Sink, std::memory_order_release);
	}

	auto FVolumetricCloudRenderer::SetCaptureSink(FCaptureSink Sink) -> void
	{
		GVolumetricCloudCaptureSink.store(Sink, std::memory_order_release);
	}

	auto FVolumetricCloudRenderer::DescribeFragmentTarget(
		uint32 Width, uint32 Height) -> FRHITextureCreateDesc
	{
		return FRHITextureCreateDesc::Create2D(
							  "VolumetricCloudFragment", Width, Height, EPixelFormat::RGBA16_FLOAT
		)
							  .SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy | ETextureCreateFlags::CPUReadback)
							  .SetClearValue(FClearValueBinding(0.0f, 0.0f, 0.0f, 1.0f));
	}

	auto FVolumetricCloudRenderer::DescribeComputeTarget(
		uint32 Width, uint32 Height) -> FRHITextureCreateDesc
	{
		return FRHITextureCreateDesc::Create2D(
							  "VolumetricCloudCompute", Width, Height, EPixelFormat::RGBA16_FLOAT
		)
							  .SetFlags(ETextureCreateFlags::Storage | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy | ETextureCreateFlags::CPUReadback);
	}

	auto FVolumetricCloudRenderer::DescribeCompositeTarget(
		uint32 Width, uint32 Height) -> FRHITextureCreateDesc
	{
		return FRHITextureCreateDesc::Create2D(
							  "VolumetricCloudComposite", Width, Height, EPixelFormat::RGBA16_FLOAT
		)
							  .SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy | ETextureCreateFlags::CPUReadback)
							  .SetClearValue(FClearValueBinding(0.0f, 0.0f, 0.0f, 1.0f));
	}

	auto FVolumetricCloudRenderer::EnsureComputeResources_RenderThread() -> bool
	{
		using FPayload = FState::FComputePayload;
		State->ComputeResources.reset();
		FPayload Candidate;
		Candidate.ComputeShader =
			GetGlobalShaderMap().GetShader<FCloudComputeShader>();
		FRHIShader* RHIShader = Candidate.ComputeShader.GetRHIShader(false);
		if (RHIShader == nullptr || GDynamicRHI == nullptr)
			return false;
		FComputePipelineStateInitializer Initializer;
		Initializer.ComputeShader = RHIShader;
		Initializer.PipelineLayout = Candidate.ComputeShader.GetPipelineLayout();
		Candidate.PipelineInitializer = Initializer;
		State->ComputeResources.emplace(std::move(Candidate));
		return true;
	}

	auto FVolumetricCloudRenderer::EnsureFragmentResources_RenderThread(
		FRHICommandListImmediate& CommandList) -> bool
	{
		using FPayload = FState::FFragmentPayload;
		State->FragmentResources.reset();
		FPayload Candidate;
		Candidate.VertexShader =
			GetGlobalShaderMap().GetShader<FCloudVertexShader>();
		Candidate.FragmentShader =
			GetGlobalShaderMap().GetShader<FCloudFragmentShader>();
		if (!FullscreenGeometry.EnsureResources_RenderThread(CommandList))
			return false;
		FRHIShader* VertexRHI = Candidate.VertexShader.GetRHIShader(false);
		FRHIShader* FragmentRHI = Candidate.FragmentShader.GetRHIShader(false);
		if (VertexRHI == nullptr || FragmentRHI == nullptr
			|| GDynamicRHI == nullptr)
			return false;
		FGraphicsPipelineStateInitializer Initializer;
		Initializer.RenderTargetLayout =
			RenderTargetLayouts::MakeVolumetricCloudOutput();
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

	static void RecordObservedSpatial(FRHICommandListImmediate& CommandList, FVolumetricCloudRenderer::ERoute Route, auto&& Record)
	{
		FGPUTimingQueryRHIRef TimingQuery;
		const auto TimingSink = GVolumetricCloudTimingQuerySink.load(std::memory_order_acquire);
		if (TimingSink != nullptr && ShouldSampleRHIGPUTiming())
		{
			TimingQuery = GDynamicRHI->RHICreateGPUTimingQuery();
			if (TimingQuery) CommandList.BeginGPUTimingQuery(TimingQuery);
		}
		auto* Cloud = Record();
		if (TimingQuery)
		{
			CommandList.EndGPUTimingQuery(TimingQuery);
			TimingSink(TimingQuery, Route);
		}
		const auto CaptureSink = GVolumetricCloudCaptureSink.load(std::memory_order_acquire);
		if (CaptureSink != nullptr) CaptureSink(Cloud, Route);
	}

	static void DispatchSpatial(FRHICommandListImmediate& CommandList, const auto& Payload, const std::array<uint32, 3>& GroupCount,
		const auto& Bind)
	{
		CommandList.SwitchPipeline(ERHIPipeline::Compute);
		SetComputePipelineState(CommandList, Payload.PipelineInitializer);
		FCloudComputeShader::FParameters Params;
		Bind(CommandList, Payload.ComputeShader, Params);
		CommandList.Dispatch(GroupCount[0], GroupCount[1], GroupCount[2]);
	}

	static auto CloudRasterOptions() -> FRDGRasterPassOptions
	{
		FRDGRasterPassOptions Options;
		Options.ColorClearValues[0] = FClearValueBinding(0.0f, 0.0f, 0.0f, 1.0f);
		return Options;
	}

	// Standalone qualification renders import their targets and return them shader-readable.
	static auto ImportCloudTexture(FRDGBuilder& Graph, FRHITexture* Texture, std::string_view Name,
		ERHIAccess Initial = ERHIAccess::GraphicsShaderRead) -> FRDGTextureRef
	{
		return Graph.RegisterExternalTexture(Texture, Name, Initial, ERHIAccess::GraphicsShaderRead);
	}

	static void DrawSpatial(FRHICommandListImmediate& Commands, const auto& Payload,
		FVolumetricCloudSpatialRenderer::FViewportRect Viewport, const FFullscreenGeometryResources& Geometry, const auto& Bind)
	{
		RendererPrivate::DrawScreenPass(Commands, Geometry, {Viewport.X, Viewport.Y, Viewport.Width, Viewport.Height},
			Payload.PipelineInitializer, [&] {
				FCloudFragmentShader::FParameters Params;
				Bind(Commands, Payload.FragmentShader, Params);
			});
	}

	auto FVolumetricCloudRenderer::Render_RenderThread(
		FRHICommandListImmediate& CommandList,
		const FTargets* FragmentTargets,
		const FComputeTargets* ComputeTargets,
		const FRenderInput& Input
	) -> FRenderResult
	{
		auto NativeInput = Input;
		const auto Quality = FSpatial::ResolveQualityPolicy(Input.QualityTier);
		NativeInput.Parameters.PrimarySampleCount = Quality.PrimarySampleCount;
		NativeInput.Parameters.LightSampleCount = Quality.LightSampleCount;
		auto Route = PrepareRoute_RenderThread(CommandList, NativeInput,
			FragmentTargets && FragmentTargets->Cloud, ComputeTargets && ComputeTargets->Cloud);
		using FFallbackResult = TRenderResourceCreateResult<FState::FFallbackPayload>;
		FState::FFallbackPayload* Fallback = nullptr;
		if (Route.Route != ERoute::Disabled && Input.Textures.HasRequiredInputs() && !Input.Textures.Weather)
		{
			Fallback = State->FallbackResources.Resolve(
				Coordinator.GetGeneration_RenderThread(), [&CommandList]() -> FFallbackResult {
					FState::FFallbackPayload Candidate;
					const auto Desc = FRHITextureCreateDesc::Create2D(
										  "VolumetricCloudWhiteWeather", 1, 1, EPixelFormat::R8_UNORM
					)
										  .SetFlags(ETextureCreateFlags::ShaderResource);
					Candidate.WhiteWeather = GDynamicRHI != nullptr ? GDynamicRHI->RHICreateTexture(CommandList, Desc) : nullptr;
					if (Candidate.WhiteWeather)
					{
						const std::byte White{255};
						CommandList.UpdateTexture2D(Candidate.WhiteWeather,
							0, 0, FUpdateTextureRegion2D(0, 0, 0, 0, 1, 1), 1,
							std::span{&White, 1});
						CommandList.TransitionTextures(std::array{Durin::FRHITextureTransition{
							Candidate.WhiteWeather, {Durin::ERHITextureAspect::Color, 0, 1, 0, 1},
							Durin::ERHIAccess::TransferWrite, Durin::ERHIAccess::GraphicsShaderRead}});
					}

					return FFallbackResult::Success(std::move(Candidate));
				},
				ReportRendererResourceCreateDiagnostic
			);
		}
		if (Fallback) NativeInput.Textures.Weather = Fallback->WhiteWeather.GetReference();
		if (Input.bRequested && (!NativeInput.Textures.HasRequiredInputs() || !NativeInput.Textures.Weather))
			Route = {ERoute::Disabled, ERouteReason::InvalidInputs};
		const auto Draw = PrepareSpatialDraw(CommandList, NativeInput, Route);
		if (!Draw.Uniform.Buffer) return {.Counters = Draw.Counters};
		FRHITexture* Cloud = Route.Route == ERoute::Compute ? ComputeTargets->Cloud.GetReference() : FragmentTargets->Cloud.GetReference();
		FRDGBuilder Graph;
		const auto Read = [&](FRHITexture* Texture, std::string_view Name) -> FRDGTextureParameter {
			return {ImportCloudTexture(Graph, Texture, Name), GetFullTextureSubresourceRange(*Texture)};
		};
		const FCloudDensityReads Density{
			Read(NativeInput.Textures.BaseDensity, "Cloud.BaseDensity"), Read(NativeInput.Textures.DetailDensity, "Cloud.DetailDensity"),
			Read(NativeInput.Textures.Weather, "Cloud.Weather")};
		AddSpatialDrawPass(Graph, Draw, Density, Read(NativeInput.Textures.SceneDepth, "Cloud.SceneDepth"),
			NativeInput.Textures.DensitySampler, ImportCloudTexture(Graph, Cloud, "Cloud.Spatial", ERHIAccess::Discard), nullptr);
		RecordObservedSpatial(CommandList, Route.Route, [&] {
			Graph.Execute(CommandList);
			return Cloud;
		});
		return {.Cloud = Cloud, .Counters = Draw.Counters};
	}

	auto FVolumetricCloudRenderer::PrepareSpatialDraw(FRHICommandListImmediate& CommandList, const FRenderInput& Input,
		FSpatial::FRouteDecision Route, bool bOmitUniform) -> FPreparedSpatialDraw
	{
		const uint32 OutputWidth = Input.OutputWidth ? Input.OutputWidth : Input.Width;
		const uint32 OutputHeight = Input.OutputHeight ? Input.OutputHeight : Input.Height;
		const auto MakeCounters = [&](FSpatial::FRouteDecision Decision, uint64 Samples = 0, uint64 LightSamples = 0) {
			auto Counters = FSpatial::MakeExecutionCounters({.Width = Input.Width, .Height = Input.Height}, Decision, Samples, LightSamples);
			Counters.TargetWidth = Input.Width;
			Counters.TargetHeight = Input.Height;
			Counters.OutputWidth = OutputWidth;
			Counters.OutputHeight = OutputHeight;
			Counters.QualityTier = Input.QualityTier;
			return Counters;
		};
		FPreparedSpatialDraw Draw{};
		Draw.Counters = MakeCounters({ERoute::Disabled, Route.Reason});
		if (Route.Route == ERoute::Disabled) return Draw;

		const auto* View = Input.View;
		const auto Quality = FSpatial::ResolveQualityPolicy(Input.QualityTier);
		auto Parameters = Input.Parameters;
		Parameters.PrimarySampleCount = Quality.PrimarySampleCount;
		Parameters.LightSampleCount = Quality.LightSampleCount;
		const auto& Rect = View->ViewRect;
		Draw.Viewport = FSpatial::CalculateScaledViewport({Rect.X, Rect.Y, Rect.Width, Rect.Height},
			{OutputWidth, OutputHeight}, {Input.Width, Input.Height});
		FMatrix InverseViewProjection;
		if (!Parameters.IsValid() || !Draw.Viewport.Width || !Draw.Viewport.Height ||
			!Math::TryInverse(View->GetTranslatedWorldToClip(), InverseViewProjection, 1.0e-8))
		{
			Draw.Counters.Reason = ERouteReason::InvalidInputs;
			return Draw;
		}
		FCloudUniform Uniform;
		for (uint32 Row = 0; Row < 4; ++Row)
			for (uint32 Col = 0; Col < 4; ++Col)
				Uniform.InverseViewProjection[Row * 4 + Col] =
					static_cast<float>(InverseViewProjection[Col][Row]);
		auto Copy3 = [](float* Out, const FVector3f& V) { Out[0] = V.x; Out[1] = V.y; Out[2] = V.z; };
		Uniform.Layer[0] = static_cast<float>(Parameters.MinimumZ - View->ViewLocation.z);
		Uniform.Layer[1] = static_cast<float>(Parameters.MaximumZ - View->ViewLocation.z);
		Uniform.Layer[2] = static_cast<float>(Parameters.MaximumDistance);
		Uniform.Layer[3] = Parameters.Extinction;
		Uniform.Density[0] = Parameters.Coverage;
		Uniform.Density[1] = Parameters.DetailErosion;
		Uniform.Density[2] = Parameters.LightExtinction;
		Uniform.Density[3] = Parameters.Ambient;
		Uniform.Sampling[0] = static_cast<float>(Parameters.PrimarySampleCount);
		Uniform.Sampling[1] = static_cast<float>(Parameters.LightSampleCount);
		Uniform.Sampling[2] = Parameters.TransmittanceCutoff;
		Uniform.Sampling[3] = View->DepthConvention == ESceneDepthConvention::ReversedZ ? 1.0f : 0.0f;
		Copy3(Uniform.BaseFrequency, Parameters.BaseFrequency);
		Copy3(Uniform.DetailFrequency, Parameters.DetailFrequency);
		const auto Phases = FSpatial::CalculateTexturePhases(Parameters, View->ViewLocation);
		Copy3(Uniform.BasePhase, Phases.Base);
		Copy3(Uniform.DetailPhase, Phases.Detail);
		Uniform.Weather[0] = Parameters.WeatherFrequency.x;
		Uniform.Weather[1] = Parameters.WeatherFrequency.y;
		Uniform.Weather[2] = Phases.Weather.x;
		Uniform.Weather[3] = Phases.Weather.y;
		Copy3(Uniform.LightDirection, Math::Normalize(Parameters.LightDirection));
		Copy3(Uniform.LightColor, Parameters.LightColor);
		Copy3(Uniform.AmbientColor, Parameters.AmbientColor);
		Uniform.CameraPosition[0] = 0.0f;
		Uniform.CameraPosition[1] = 0.0f;
		Uniform.CameraPosition[2] = 0.0f;
		Uniform.Viewport[0] = 1.0f / static_cast<float>(Draw.Viewport.Width);
		Uniform.Viewport[1] = 1.0f / static_cast<float>(Draw.Viewport.Height);
		Uniform.Viewport[2] = static_cast<float>(Draw.Viewport.X);
		Uniform.Viewport[3] = static_cast<float>(Draw.Viewport.Y);
		Uniform.OutputViewport[0] = static_cast<float>(View->ViewRect.X);
		Uniform.OutputViewport[1] = static_cast<float>(View->ViewRect.Y);
		Uniform.OutputViewport[2] = static_cast<float>(View->ViewRect.Width);
		Uniform.OutputViewport[3] = static_cast<float>(View->ViewRect.Height);
		Uniform.Target[0] = static_cast<float>(Input.Width);
		Uniform.Target[1] = static_cast<float>(Input.Height);
		Uniform.Target[2] = static_cast<float>(OutputWidth);
		Uniform.Target[3] = static_cast<float>(OutputHeight);
		const FVector2f Jitter = FSpatial::CalculateJitter(
			Input.SuccessfulSequence, Quality
		);
		Uniform.Jitter[0] = Jitter.x;
		Uniform.Jitter[1] = Jitter.y;
		if (!bOmitUniform) Draw.Uniform = CommandList.CreateUniformBufferRange(&Uniform, sizeof(Uniform));
		if (!Draw.Uniform.Buffer || Draw.Uniform.Size != sizeof(Uniform))
		{
			Draw.Uniform = {};
			Draw.Counters.Reason = ERouteReason::InvalidInputs;
			return Draw;
		}
		const uint64 Samples = uint64(Draw.Viewport.Width) * Draw.Viewport.Height * Parameters.PrimarySampleCount;
		Draw.Counters = MakeCounters(Route, Samples, Samples * Parameters.LightSampleCount);
		return Draw;
	}

	static void RecordSpatialCounters(FSceneRenderTelemetry& Telemetry, const FVolumetricCloudRenderer::FExecutionCounters& Counters)
	{
		auto& Cloud = Telemetry.View.VolumetricCloud;
		const auto RouteIndex = static_cast<size_t>(Counters.Reason);
		if (RouteIndex < Cloud.VolumetricCloudRouteReasons.size())
			++Cloud.VolumetricCloudRouteReasons[RouteIndex];
		Cloud.VolumetricCloudDispatches += Counters.Dispatches;
		Cloud.VolumetricCloudDraws += Counters.Draws;
		Cloud.VolumetricCloudPrimarySamples += Counters.PrimarySamples;
		Cloud.VolumetricCloudLightSamples += Counters.LightSamples;
		Cloud.VolumetricCloudTargetWidth = Counters.TargetWidth;
		Cloud.VolumetricCloudTargetHeight = Counters.TargetHeight;
		Cloud.VolumetricCloudOutputWidth = Counters.OutputWidth;
		Cloud.VolumetricCloudOutputHeight = Counters.OutputHeight;
		Cloud.VolumetricCloudActiveBytes = Counters.TargetBytes;
		if (Counters.Route == FVolumetricCloudRenderer::ERoute::Compute)
			++Cloud.VolumetricCloudComputeViews;
		else if (Counters.Route == FVolumetricCloudRenderer::ERoute::Fragment)
			++Cloud.VolumetricCloudFragmentViews;
		else
			++Cloud.VolumetricCloudDisabledViews;
	}

	auto FVolumetricCloudRenderer::AddSpatialPass(FRDGBuilder& Graph, const FVolumetricCloudPassInputs& Inputs,
		const FCloudDensityReads& DensityReads) -> FRDGTextureRef
	{
		if (Inputs.Cloud == nullptr)
		{
			auto& Telemetry = Inputs.Telemetry.View.VolumetricCloud;
			++Telemetry.VolumetricCloudDisabledViews;
			++Telemetry.VolumetricCloudRouteReasons[static_cast<size_t>(
				ERouteReason::DisabledOrUnneeded)];
			return {};
		}
		const auto Prepared = Inputs.Prepared.value_or(FPreparedCloudSpatial{});
		auto Decision = Prepared.Decision;
		if (Decision.Route != ERoute::Disabled &&
			(!DensityReads.BaseDensity.Texture || !DensityReads.DetailDensity.Texture || !DensityReads.Weather.Texture ||
			 !Inputs.Resolved || !Inputs.Resolved->DensitySampler || !Inputs.BaseScene.Depth ||
			 Inputs.BaseScene.Depth->Desc.Extent.x != Inputs.Extent.Width || Inputs.BaseScene.Depth->Desc.Extent.y != Inputs.Extent.Height))
			Decision = {ERoute::Disabled, ERouteReason::InvalidInputs};
		const auto [CloudWidth, CloudHeight] = Prepared.Extent;
		const auto [Width, Height] = Inputs.Extent;
		const auto Draw = PrepareSpatialDraw(Inputs.Commands,
			{.bRequested = true,
			 .Parameters = Inputs.Cloud->Parameters, .View = &Inputs.View,
			 .QualityTier = CanonicalizeVolumetricCloudQuality(Inputs.View.Settings.VolumetricCloud.Quality),
			 .SuccessfulSequence = Inputs.Temporal.SuccessfulSequence, .Width = CloudWidth, .Height = CloudHeight,
			 .OutputWidth = Width, .OutputHeight = Height}, Decision, Inputs.Qualification.bOmitCloudSpatialUniform);
		if (Draw.Counters.Route == ERoute::Disabled)
		{
			RecordSpatialCounters(Inputs.Telemetry, Draw.Counters);
			return nullptr;
		}
		const bool bCompute = Draw.Counters.Route == ERoute::Compute;
		const auto SpatialTexture = Graph.CreateTexture({
			.Texture = bCompute ? FVolumetricCloudRenderer::DescribeComputeTarget(CloudWidth, CloudHeight)
				: FVolumetricCloudRenderer::DescribeFragmentTarget(CloudWidth, CloudHeight),
			.ObservationTag = static_cast<uint32>(bCompute ? ERDGAllocationObservation::VolumetricCloudCompute
				: ERDGAllocationObservation::VolumetricCloudFragment)},
			bCompute ? "Scene.VolumetricCloud.Compute" : "Scene.VolumetricCloud.Fragment");
		AddSpatialDrawPass(Graph, Draw, DensityReads, {Inputs.BaseScene.Depth, {ERHITextureAspect::Depth, 0, 1, 0, 1}},
			Inputs.Resolved->DensitySampler, SpatialTexture, &Inputs.Telemetry);
		return SpatialTexture;
	}

	void FVolumetricCloudRenderer::AddSpatialDrawPass(FRDGBuilder& Graph, const FPreparedSpatialDraw& Draw,
		const FCloudDensityReads& DensityReads, const FRDGTextureParameter& Depth, FRHISampler* Sampler,
		FRDGTextureRef SpatialTexture, FSceneRenderTelemetry* Telemetry)
	{
		const bool bCompute = Draw.Counters.Route == ERoute::Compute;
		auto Parameters = Graph.AllocParameters<
			FVolumetricCloudSpatialPassParameters>();
		const auto Access = bCompute ? ERHIAccess::ComputeShaderRead : ERHIAccess::GraphicsShaderRead;
		const auto Sampled = [Access](const FRDGTextureParameter& Input) {
			return FRDGTextureAccess{Input.Texture, Input.Range, ERDGUse::Read, Access};
		};
		Parameters->BaseDensity = Sampled(DensityReads.BaseDensity);
		Parameters->DetailDensity = Sampled(DensityReads.DetailDensity);
		Parameters->WeatherTexture = Sampled(DensityReads.Weather);
		Parameters->SceneDepth = Sampled(Depth);

		const auto* Params = &Parameters.Get();
		const auto Bind = [Params, Uniform = Draw.Uniform, Sampler](
			FRHICommandListImmediate& Cmd, const auto& Shader, auto& ShaderParams) {
			ShaderParams.Params = Uniform;
			ShaderParams.DensitySampler = Sampler;
			SetShaderParameters(Cmd, Shader, *Params, ShaderParams);
		};
		auto WithTimingAndStats = [&](auto Record) {
			return [Record = std::move(Record), Counters = Draw.Counters, Telemetry](FRHICommandListImmediate& Cmd) {
				if (!Telemetry) { Record(Cmd); return; }
				TScopedRendererGPUTimingQuery Timing(Cmd, GetVolumetricCloudTimingQuerySink());
				RecordObservedSpatial(Cmd, Counters.Route, [&] { return Record(Cmd); });
				RecordSpatialCounters(*Telemetry, Counters);
				Timing.Commit();
			};
		};
		if (bCompute)
		{
			Parameters->CloudOutput = Graph.CreateUAV(SpatialTexture, {ERHITextureAspect::Color, 0, 1, 0, 1});
			const std::array GroupCount{Draw.Counters.GroupCountX, Draw.Counters.GroupCountY, 1u};
			(void)Graph.AddPass(RDG_EVENT_NAME(VolumetricCloudSpatialPassName), ERDGPassType::Compute, Parameters,
				WithTimingAndStats([Payload = *State->ComputeResources, GroupCount, Bind, Params](FRHICommandListImmediate& Cmd) {
					auto* Target = Params->CloudOutput->GetRHI()->GetTexture();
					DispatchSpatial(Cmd, Payload, GroupCount, Bind);
					Cmd.SwitchPipeline(ERHIPipeline::Graphics);
					return Target;
				}));
		}
		else
		{
			Parameters->RenderTargets[0] = {SpatialTexture, {ERHITextureAspect::Color, 0, 1, 0, 1},
				ERHIRenderTargetLoadAction::Clear, ERHIRenderTargetStoreAction::Store};
			Graph.AddRasterPass(RDG_EVENT_NAME(VolumetricCloudSpatialPassName), Parameters,
				WithTimingAndStats([Payload = *State->FragmentResources, Viewport = Draw.Viewport, &Geometry = FullscreenGeometry,
					Bind, Params](FRHICommandListImmediate& Cmd) {
					auto* Target = Params->RenderTargets[0].Texture->GetRHI();
					DrawSpatial(Cmd, Payload, Viewport, Geometry, Bind);
					return Target;
				}), CloudRasterOptions());
		}
	}

	auto FVolumetricCloudRenderer::PrepareRoute_RenderThread(
		FRHICommandListImmediate& CommandList,
		const FRenderInput& Input,
		bool bFragmentTargetExpected,
		bool bComputeTargetExpected,
		FPSOPrecacheDataArray* Initializers) -> FSpatial::FRouteDecision
	{
		check(IsInRenderingThread());
		check(!CommandList.IsInsideRenderPass());
		const FSceneView* View = Input.View;
		const uint32 OutputWidth =
			Input.OutputWidth != 0 ? Input.OutputWidth : Input.Width;
		const uint32 OutputHeight =
			Input.OutputHeight != 0 ? Input.OutputHeight : Input.Height;
		const FSpatial::FQualityPolicy Quality =
			FSpatial::ResolveQualityPolicy(Input.QualityTier);
		const FSpatial::FExtent ExpectedExtent = FSpatial::CalculateScaledExtent(
			OutputWidth, OutputHeight, Quality);
		const bool bTargetMatchesPolicy = ExpectedExtent.Width == Input.Width
			&& ExpectedExtent.Height == Input.Height;
		const bool bViewFits = View != nullptr && View->ViewRect.X <= OutputWidth
			&& View->ViewRect.Y <= OutputHeight
			&& View->ViewRect.Width <= OutputWidth - View->ViewRect.X
			&& View->ViewRect.Height <= OutputHeight - View->ViewRect.Y;
		FSpatial::FViewportRect ScaledViewport{};
		if (bViewFits && bTargetMatchesPolicy)
			ScaledViewport = FSpatial::CalculateScaledViewport(
				{View->ViewRect.X, View->ViewRect.Y, View->ViewRect.Width, View->ViewRect.Height},
				{OutputWidth, OutputHeight}, {Input.Width, Input.Height});
		const bool bInputsValid = Input.Parameters.IsValid() && ScaledViewport.Width && ScaledViewport.Height;
		if (Input.bRequested && bInputsValid && Input.Width != 0
			&& Input.Height != 0 && bComputeTargetExpected)
		{
			if (EnsureComputeResources_RenderThread() && Initializers)
				Initializers->emplace_back(State->ComputeResources->PipelineInitializer);
		}
		const FRHICapabilities* Capabilities =
			GDynamicRHI != nullptr ? GDynamicRHI->RHIGetCapabilities() : nullptr;
		FSpatial::FRouteInputs Inputs{
			.bRequested = Input.bRequested,
			.bRequiredInputsValid = bInputsValid,
			.bComputePayloadReady = State->ComputeResources.has_value(),
			.bComputeTargetReady = bComputeTargetExpected,
			.bFragmentPayloadReady = false,
			.bFragmentTargetReady = bFragmentTargetExpected,
			.Width = Input.Width,
			.Height = Input.Height,
			.MaxGroupCountX = Capabilities
				? Capabilities->MaxComputeWorkGroupCount[0] : 0,
			.MaxGroupCountY = Capabilities
				? Capabilities->MaxComputeWorkGroupCount[1] : 0};
		FSpatial::FRouteDecision Decision = FSpatial::SelectRoute(Inputs);
		if (Decision.Route != ERoute::Compute && Input.bRequested && bInputsValid
			&& bFragmentTargetExpected)
		{
			if (EnsureFragmentResources_RenderThread(CommandList) && Initializers)
				Initializers->emplace_back(State->FragmentResources->PipelineInitializer);
		}
		Inputs.bFragmentPayloadReady =
			State->FragmentResources.has_value()
			&& FullscreenGeometry.GetVertexBuffer_RenderThread() != nullptr
			&& FullscreenGeometry.GetIndexBuffer_RenderThread() != nullptr;
		return FSpatial::SelectRoute(Inputs);
	}

	auto FVolumetricCloudRenderer::PrepareHistoryCandidate(const FTextureRHIRef& Spare, uint32 Width, uint32 Height) -> FTextureRHIRef
	{
		if (Spare && Spare->GetSizeX() == Width && Spare->GetSizeY() == Height) return Spare;
		return RHICreateTexture(FRHITextureCreateDesc::Create2D("VolumetricCloudTemporalHistory", Width, Height, EPixelFormat::RGBA16_FLOAT)
			.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource)
			.SetClearValue(FClearValueBinding(0.0f, 0.0f, 0.0f, 1.0f)));
	}

	auto FVolumetricCloudRenderer::PrepareTemporalDraw(FRHICommandListImmediate& CommandList,
		const FSceneView& View, const FSceneViewTemporalContext& Temporal, const FParameters& Parameters,
		FSpatial::FExtent Extent, float HistoryWeight, bool bHistoryAccepted)
		-> FPreparedTemporalDraw
	{
		FRHISampler* Sampler = EnsureDensitySampler_RenderThread();
		if (!State->TemporalResources || Sampler == nullptr)
			return {};

		FMatrix InverseViewProjection;
		if (!Math::TryInverse(View.GetTranslatedWorldToClip(), InverseViewProjection, 1.0e-8))
		{
			return {};
		}
		FCloudTemporalUniform Uniform;
		auto CopyMatrix = [](float* Out, const FMatrix& Matrix) {
			for (uint32 Row = 0; Row < 4; ++Row)
				for (uint32 Column = 0; Column < 4; ++Column)
					Out[Row * 4 + Column] =
						static_cast<float>(Matrix[Column][Row]);
		};
		CopyMatrix(Uniform.InverseViewProjection, InverseViewProjection);
		CopyMatrix(Uniform.PreviousViewProjection, Temporal.PreviousViewProjectionMatrix * Math::TranslationMatrix(View.ViewLocation));
		Uniform.Layer[0] = static_cast<float>(Parameters.MinimumZ - View.ViewLocation.z);
		Uniform.Layer[1] = static_cast<float>(Parameters.MaximumZ - View.ViewLocation.z);
		Uniform.Layer[2] = static_cast<float>(Parameters.MaximumDistance);
		Uniform.Layer[3] = View.DepthConvention
								   == ESceneDepthConvention::ReversedZ ?
							   1.0f :
							   0.0f;
		Uniform.CameraPosition[0] = 0.0f;
		Uniform.CameraPosition[1] = 0.0f;
		Uniform.CameraPosition[2] = 0.0f;
		const auto Viewport = FSpatial::CalculateScaledViewport(
			{View.ViewRect.X, View.ViewRect.Y,
			 View.ViewRect.Width, View.ViewRect.Height},
			{Temporal.OutputWidth,
			 Temporal.OutputHeight},
			Extent
		);
		if (Viewport.Width == 0 || Viewport.Height == 0)
			return {};
		Uniform.Viewport[0] = static_cast<float>(Viewport.X);
		Uniform.Viewport[1] = static_cast<float>(Viewport.Y);
		Uniform.Viewport[2] = static_cast<float>(Viewport.Width);
		Uniform.Viewport[3] = static_cast<float>(Viewport.Height);
		Uniform.Target[0] = static_cast<float>(Extent.Width);
		Uniform.Target[1] = static_cast<float>(Extent.Height);
		Uniform.Target[2] = HistoryWeight;
		Uniform.Target[3] = bHistoryAccepted ? 1.0f : 0.0f;
		const FRHIUniformBufferRange UniformBuffer = CommandList.CreateUniformBufferRange(&Uniform, sizeof(Uniform));
		if (UniformBuffer.Buffer == nullptr
			|| UniformBuffer.Size != sizeof(Uniform))
		{
			return {};
		}
		return {UniformBuffer, Sampler};
	}

	auto FVolumetricCloudRenderer::AddTemporalPass(FRDGBuilder& Graph, const FVolumetricCloudPassInputs& Inputs,
		FRDGTextureRef Spatial) -> FCloudTemporalGraphOutput
	{
		if (!Inputs.Prepared->bTemporalReady || !Inputs.ViewState) return {Spatial};

		return AddTemporalReconstruction(Graph, Inputs.Commands, Spatial,
			{.View = &Inputs.View, .TemporalContext = &Inputs.Temporal, .ViewState = Inputs.ViewState,
			 .Parameters = Inputs.Cloud->Parameters, .QualityTier = CanonicalizeVolumetricCloudQuality(Inputs.View.Settings.VolumetricCloud.Quality),
			 .CloudHistoryKey = Inputs.Cloud->HistoryKey}, Inputs.Qualification.bOmitCloudTemporalUniform, &Inputs.Telemetry);
	}

	auto FVolumetricCloudRenderer::AddTemporalReconstruction(FRDGBuilder& Graph, FRHICommandListImmediate& Commands,
		FRDGTextureRef Spatial, const FTemporalReconstructionInput& Input, bool bOmitUniform,
		FSceneRenderTelemetry* Telemetry) -> FCloudTemporalGraphOutput
	{
		const auto Policy = FSpatial::ResolveQualityPolicy(Input.QualityTier);
		const auto PolicyKey = FSpatial::CalculatePolicyKey(Input.QualityTier);
		auto& History = Input.ViewState->GetVolumetricCloudHistory();
		const auto CommitHistory = [&History, PolicyKey, CloudKey = Input.CloudHistoryKey, Telemetry](
			FRHITexture* Candidate, bool bAccepted) {
			if (Candidate) History.SetPending(Candidate, PolicyKey, CloudKey);
			else History.SetPendingClear(PolicyKey, CloudKey);
			History.Commit();
			if (!Telemetry) return;
			auto& Stats = Telemetry->View.VolumetricCloud;
			Stats.VolumetricCloudHistoryBytes = History.GetRetainedBytes();
			++Stats.VolumetricCloudTemporalDraws;
			if (bAccepted) ++Stats.VolumetricCloudHistoryAccepted;
			else ++Stats.VolumetricCloudHistoryRejected;
		};
		const FRHITextureSubresourceRange Range{ERHITextureAspect::Color, 0, 1, 0, 1};
		auto Parameters = Graph.AllocParameters<FCloudTemporalPassParameters>();
		Parameters->CurrentCloud = Graph.CreateSRV(Spatial, Range);
		Parameters->PreviousCloud = Parameters->CurrentCloud;
		if (Policy.IsFullResolution() || Policy.HistoryWeight <= 0.0f)
		{
			const auto Pass = Graph.AddPass(RDG_EVENT_NAME(VolumetricCloudTemporalPassName), ERDGPassType::Graphics, Parameters,
				[CommitHistory](FRHICommandListImmediate&) { CommitHistory(nullptr, false); });
			Graph.MarkPassRoot(Pass, "cloud-view-history");
			return {Spatial, ECloudHistoryStatus::Rejected};
		}

		const FSpatial::FExtent Extent{static_cast<uint32>(Spatial->Desc.Extent.x), static_cast<uint32>(Spatial->Desc.Extent.y)};
		const bool bAccepted = Input.TemporalContext->bHistoryValid && History.CanReproject(PolicyKey, Input.CloudHistoryKey, Extent.Width, Extent.Height);
		if (bOmitUniform) return {Spatial};
		const auto Draw = PrepareTemporalDraw(Commands, *Input.View, *Input.TemporalContext, Input.Parameters,
			Extent, Policy.HistoryWeight, bAccepted);
		if (!Draw.Uniform.Buffer) return {Spatial};
		const auto Target = PrepareHistoryCandidate(History.SpareTexture, Extent.Width, Extent.Height);
		if (!Target) return {Spatial};
		if (bAccepted)
		{
			const auto Previous = Graph.RegisterExternalTexture(History.CommittedTexture, "Scene.CloudPreviousHistory",
				ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
			Parameters->PreviousCloud = Graph.CreateSRV(Previous, Range);
		}
		const auto Candidate = Graph.RegisterExternalTexture(Target, "Scene.CloudHistoryCandidate",
			Target == History.SpareTexture ? ERHIAccess::GraphicsShaderRead : ERHIAccess::Discard, ERHIAccess::GraphicsShaderRead);
		Parameters->RenderTargets[0] = {Candidate, Range, ERHIRenderTargetLoadAction::Clear, ERHIRenderTargetStoreAction::Store};
		const auto* Params = &Parameters.Get();
		const FSceneViewRect OutputRect{0, 0, Extent.Width, Extent.Height};
		const auto Pass = Graph.AddRasterPass(RDG_EVENT_NAME(VolumetricCloudTemporalPassName), Parameters,
			[Params, Payload = *State->TemporalResources, &Geometry = FullscreenGeometry,
			 OutputRect, Draw, CommitHistory, bAccepted, TimingSink = Telemetry ? GetVolumetricCloudTimingQuerySink() : nullptr](FRHICommandListImmediate& Commands) {
				auto* Output = Params->RenderTargets[0].Texture->GetRHI();
				TScopedRendererGPUTimingQuery Timing(Commands, TimingSink);
				RendererPrivate::DrawScreenPass(Commands, Geometry, OutputRect, Payload.PipelineInitializer, [&] {
					SetShaderParameters(Commands, Payload.FragmentShader, *Params, {.HistorySampler = Draw.Sampler, .Params = Draw.Uniform});
				});
				Timing.Commit();
				CommitHistory(Output, bAccepted);
			}, CloudRasterOptions());
		Graph.MarkPassRoot(Pass, "cloud-view-history");
		return {Candidate, bAccepted ? ECloudHistoryStatus::Accepted : ECloudHistoryStatus::Rejected};
	}

	auto FVolumetricCloudRenderer::ReconstructTemporal_RenderThread(
		FRHICommandListImmediate& CommandList,
		const FTemporalReconstructionInput& Input
	)
		-> FTemporalReconstructionResult
	{
		check(IsInRenderingThread());
		check(!CommandList.IsInsideRenderPass());
		FTemporalReconstructionResult Result{.Cloud = Input.CurrentCloud};
		if (!Input.CurrentCloud || Input.View == nullptr
			|| Input.TemporalContext == nullptr || Input.ViewState == nullptr)
		{
			return Result;
		}
		FRDGBuilder Graph;
		const auto Current = ImportCloudTexture(Graph, Input.CurrentCloud, "Cloud.Current");
		const auto Output = AddTemporalReconstruction(Graph, CommandList, Current, Input, false, nullptr);
		if (Output.Status == ECloudHistoryStatus::Unavailable) return Result;
		Graph.Execute(CommandList);
		auto& History = Input.ViewState->GetVolumetricCloudHistory();
		if (Output.Cloud != Current) Result.Cloud = History.CommittedTexture;
		Result.bHistoryAccepted = Output.Status == ECloudHistoryStatus::Accepted;
		Result.bCandidatePublished = true;
		Result.HistoryBytes = History.GetRetainedBytes();
		return Result;
	}

	static void AddCloudCompositeDraw(FRDGBuilder& Graph, const auto& Draw, const FFullscreenGeometryResources& Geometry,
		FRDGTextureRef CompositeTexture, FRDGTextureRef SceneColor, FRDGTextureRef Cloud, FRDGTextureRef Depth, FRDGTextureRef Visibility,
		FRHIUniformBufferRange Uniform, auto RecordStats, FVolumetricCloudTimingQuerySink TimingSink)
	{
		auto Parameters = Graph.AllocParameters<FVolumetricCloudCompositePassParameters>();
		const FRHITextureSubresourceRange ColorRange{ERHITextureAspect::Color, 0, 1, 0, 1};
		Parameters->SceneColorTexture = Graph.CreateSRV(SceneColor, ColorRange);
		Parameters->CloudTexture = Graph.CreateSRV(Cloud, ColorRange);
		Parameters->SceneDepthTexture = Graph.CreateSRV(Depth, {GetTextureAspects(Depth->Desc.Format), 0, 1, 0, 1});
		Parameters->DebugTexture = Visibility ? Graph.CreateSRV(Visibility, ColorRange) : Parameters->SceneDepthTexture;
		Parameters->RenderTargets[0] = {CompositeTexture, ColorRange, ERHIRenderTargetLoadAction::Clear, ERHIRenderTargetStoreAction::Store};

		const auto* Params = &Parameters.Get();
		const FSceneViewRect OutputRect{0, 0, static_cast<uint32>(CompositeTexture->Desc.Extent.x), static_cast<uint32>(CompositeTexture->Desc.Extent.y)};
		Graph.AddRasterPass(RDG_EVENT_NAME(VolumetricCloudCompositePassName), Parameters,
			[Params, Uniform, Draw, &Geometry, OutputRect, RecordStats, TimingSink](
				FRHICommandListImmediate& Commands) {
				TScopedRendererGPUTimingQuery Timing(Commands, TimingSink);
				RendererPrivate::DrawScreenPass(Commands, Geometry, OutputRect, Draw.PipelineInitializer,
					[&] { SetShaderParameters(Commands, Draw.FragmentShader, *Params, {.Params = Uniform}); });
				RecordStats();
				Timing.Commit();
			}, CloudRasterOptions());
	}

	auto FVolumetricCloudRenderer::AddCompositePass(FRDGBuilder& Graph, const FVolumetricCloudPassInputs& Inputs,
		const FCloudTemporalGraphOutput& Temporal) -> FSceneColorGraphOutput
	{
		const auto SceneColor = Inputs.BaseScene.Color.Texture;
		if (!Inputs.Prepared->bCompositeReady || !SceneColor) return Inputs.BaseScene;
		const auto Uniform = Inputs.Qualification.bOmitCloudCompositeUniform ? FRHIUniformBufferRange{} :
			PrepareCompositeUniform(Inputs.Commands, SceneColor->Desc.Extent, Temporal.Cloud->Desc.Extent,
				Inputs.CloudShadow.Visibility != nullptr, Temporal.Status, Inputs.View);
		if (!Uniform.Buffer) return Inputs.BaseScene;

		const auto [Width, Height] = Inputs.Extent;
		const auto CompositeTexture = Graph.CreateTexture({
			.Texture = DescribeCompositeTarget(Width, Height),
			.ObservationTag = static_cast<uint32>(ERDGAllocationObservation::VolumetricCloudComposite)},
			"Scene.VolumetricCloud.Composite");
		const auto RecordStats = [&Stats = Inputs.Telemetry.View.VolumetricCloud, &Allocator = Inputs.Allocator] {
			++Stats.VolumetricCloudEnabledViews;
			++Stats.VolumetricCloudCompositeDraws;
			Stats.VolumetricCloudRetainedBytes =
				Allocator.GetObservedRetainedBytes_RenderThread(ERDGAllocationObservation::VolumetricCloudFragment)
				+ Allocator.GetObservedRetainedBytes_RenderThread(ERDGAllocationObservation::VolumetricCloudCompute)
				+ Allocator.GetObservedRetainedBytes_RenderThread(ERDGAllocationObservation::VolumetricCloudComposite);
		};
		AddCloudCompositeDraw(Graph, *State->CompositeResources, FullscreenGeometry, CompositeTexture, SceneColor,
			Temporal.Cloud, Inputs.BaseScene.Depth, Inputs.CloudShadow.Visibility, Uniform, RecordStats, GetVolumetricCloudTimingQuerySink());
		auto Output = Inputs.BaseScene;
		Output.Color.Texture = CompositeTexture;
		return Output;
	}

	auto FVolumetricCloudRenderer::Composite_RenderThread(FRHICommandListImmediate& Commands, const FTargets& Targets,
		FRHITexture* SceneColor, FRHITexture* Cloud, FRHITexture* SceneDepth, FRHITexture* ShadowVisibility,
		bool bHistoryAvailable, bool bHistoryAccepted, const FSceneView& View) -> FRHITexture*
	{
		if (!Targets.Cloud || !SceneColor || !Cloud || !SceneDepth) return nullptr;
		const auto Uniform = PrepareCompositeUniform(Commands, FIntPoint(SceneColor->GetSizeX(), SceneColor->GetSizeY()),
			FIntPoint(Cloud->GetSizeX(), Cloud->GetSizeY()),
			ShadowVisibility != nullptr, !bHistoryAvailable ? ECloudHistoryStatus::Unavailable : bHistoryAccepted ? ECloudHistoryStatus::Accepted : ECloudHistoryStatus::Rejected, View);
		if (!Uniform.Buffer) return nullptr;
		FRDGBuilder Graph;
		AddCloudCompositeDraw(Graph, *State->CompositeResources, FullscreenGeometry,
			ImportCloudTexture(Graph, Targets.Cloud, "Cloud.Composite", ERHIAccess::Discard),
			ImportCloudTexture(Graph, SceneColor, "Cloud.SceneColor"), ImportCloudTexture(Graph, Cloud, "Cloud.Spatial"),
			ImportCloudTexture(Graph, SceneDepth, "Cloud.SceneDepth"),
			ShadowVisibility ? ImportCloudTexture(Graph, ShadowVisibility, "Cloud.ShadowVisibility") : nullptr,
			Uniform, [] {}, nullptr);
		Graph.Execute(Commands);
		return Targets.Cloud;
	}

	auto FVolumetricCloudRenderer::PrepareCompositeUniform(FRHICommandListImmediate& CommandList,
		FIntPoint SceneExtent, FIntPoint CloudExtent, bool bHasShadow, ECloudHistoryStatus HistoryStatus, const FSceneView& View)
		-> FRHIUniformBufferRange
	{
		if (!State->CompositeResources || !View.ViewRect.Width || !View.ViewRect.Height) return {};
		FCloudCompositeUniform Uniform;
		Uniform.Extent[0] = static_cast<float>(SceneExtent.x);
		Uniform.Extent[1] = static_cast<float>(SceneExtent.y);
		Uniform.Extent[2] = static_cast<float>(CloudExtent.x);
		Uniform.Extent[3] = static_cast<float>(CloudExtent.y);
		Uniform.Viewport[0] = static_cast<float>(View.ViewRect.X);
		Uniform.Viewport[1] = static_cast<float>(View.ViewRect.Y);
		Uniform.Viewport[2] = static_cast<float>(View.ViewRect.Width);
		Uniform.Viewport[3] = static_cast<float>(View.ViewRect.Height);
		const EVolumetricCloudDebugMode DebugMode =
			CanonicalizeVolumetricCloudDebugMode(
				View.Settings.VolumetricCloud.DebugMode);
		Uniform.Debug[0] = static_cast<float>(DebugMode);
		Uniform.Debug[1] = static_cast<float>(HistoryStatus);
		Uniform.Debug[2] = bHasShadow ? 1.0f : 0.0f;
		const FRHIUniformBufferRange UniformBuffer =
			CommandList.CreateUniformBufferRange(&Uniform, sizeof(Uniform));
		return UniformBuffer.Size == sizeof(Uniform) ? UniformBuffer : FRHIUniformBufferRange{};
	}

	auto FVolumetricCloudRenderer::ReleaseResources_RenderThread() -> void
	{
		check(IsInRenderingThread());
		State->FragmentResources.reset();
		State->ComputeResources.reset();
		State->CompositeResources.reset();
		State->TemporalResources.reset();
		State->FallbackResources.Reset();
		State->DensitySamplerResources.Reset();
	}
} // namespace Durin
