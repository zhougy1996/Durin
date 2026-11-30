#include "Renderers/SceneRenderer.h"
#include "IRendererModule.h"
#include "Renderers/SceneRenderTelemetry.h"
#include "Renderers/SceneRenderingService.h"
#include "RDG/RDG.h"

#include "Renderers/AmbientOcclusionRendering.h"
#include "Renderers/BaseSceneRendering.h"
#include "Renderers/ContactShadowVisibilityRendering.h"
#include "Renderers/DeferredDirectionalLightingRendering.h"
#include "Renderers/DirectionalShadowRendering.h"
#include "Renderers/EditorAssistanceRendering.h"
#include "Renderers/GBufferRendering.h"
#include "Renderers/GPUSceneRendering.h"
#include "Renderers/PostProcessRendering.h"
#include "Renderers/SceneColorRendering.h"
#include "Renderers/SingleLayerWaterRendering.h"
#include "Renderers/VolumetricCloudRendering.h"
#include "Renderers/SceneRendererProfiling.h"
#include "Profiling/Profiling.h"
#include "Misc/Time.h"
#include "RHICommandList.h"
#include "Scene.h"
#include "Resources/RenderTargetLayouts.h"

namespace Durin
{
	FSceneRenderer::FSceneRenderer(FSceneRenderingService& Service, const FSceneViewFamily& InFamily, FRHITexture& InOutput,
		std::vector<std::shared_ptr<FPipelineState>>* InPreparationRequests)
		: PreparationRequests(InPreparationRequests), Service(Service), Family(InFamily), Output(InOutput), Views(InFamily.GetViews().size())
	{
		check(!Views.empty());
		for (size_t Index = 0; Index < Views.size(); ++Index)
		{
			auto& View = Views[Index];
			static_cast<FSceneView&>(View) = InFamily.GetViews()[Index];
			auto& Logical = View.Logical;
			Logical.Scene = dynamic_cast<FScene*>(InFamily.Scene);
			Logical.OutputTarget = &Output;
			Logical.Options = InFamily.Options;
			Logical.Width = Output.GetSizeX();
			Logical.Height = Output.GetSizeY();
			Logical.bPresentOutput = InFamily.bPresentOutput;
		}
	}

	auto FSceneRenderer::ConfigureGraph(FRDGBuilder& Graph, const FSceneViewRenderOptions& Options) const -> void
	{
		uint64 AttributeRanges = 0;
		for (const auto& View : Views)
			if (const auto& Context = View.Resolved.GPUSceneDynamicContext) AttributeRanges += Context->GetAttributeUploadRanges();
		const auto ViewCount = Views.size();
		const auto Limit = [ViewCount](uint32 PerView) -> uint32 {
			constexpr auto Max = std::numeric_limits<uint32>::max();
			return ViewCount > Max / PerView ? Max : uint32(ViewCount) * PerView;
		};
		// Sparse updates author one transfer pass per range. Each drawing pass can read all ranges.
		const auto WithUploads = [AttributeRanges](uint32 Base, uint32 PerRange) -> uint32 {
			constexpr auto Max = std::numeric_limits<uint32>::max();
			return AttributeRanges > (Max - Base) / std::max(1u, PerRange) ? Max : Base + uint32(AttributeRanges) * PerRange;
		};
		Graph.SetAsyncComputeEnabled(Options.bEnableAsyncCompute);
		Graph.SetTransientAliasingEnabled(Options.bEnableTransientAliasing);
		Graph.SetBudget({
			.MaxPasses = WithUploads(Limit(256), 1),
			.MaxDependencies = WithUploads(Limit(4096), Limit(256)),
			.MaxBufferTransitions = WithUploads(Limit(4096), Limit(256)),
			.MaxTextureTransitions = Limit(4096),
			.MaxCompileMicroseconds = Limit(5000),
			.MaxExecuteMicroseconds = Limit(250000),
		});
		Graph.EnablePassCulling();
	}

	namespace
	{
		struct FFamilySceneColorParameters
		{
			TRDGValueRead<FSceneColorPassResult> Previous, Current;
			TRDGValueWrite<FSceneColorPassResult> Result;
			static auto GetRDGParametersMetadata() -> const FRDGParametersMetadata*
			{
				using P = FFamilySceneColorParameters;
				static const std::array Members{
					MakeRDGValueParameterMemberMetadata<P, decltype(Previous), FSceneColorPassResult>("Previous", offsetof(P, Previous)),
					MakeRDGValueParameterMemberMetadata<P, decltype(Current), FSceneColorPassResult>("Current", offsetof(P, Current)),
					MakeRDGValueParameterMemberMetadata<P, decltype(Result), FSceneColorPassResult>("Result", offsetof(P, Result))};
				static const auto Metadata = MakeInlineRDGParametersMetadata<P>("FFamilySceneColorParameters", Members);
				return &Metadata;
			}
		};
	}

	auto FSceneRenderer::Render(FRDGBuilder& Graph, FRHICommandListImmediate& Commands) -> bool
	{
		const auto AuthoringSink = GetSceneGraphAuthoringTimingSink();
		const uint64 AuthoringStarted = AuthoringSink ? FTime::Nanoseconds() : 0;
		check(!OutputTexture);
		const auto& Logical = Views.front().Logical;
		ConfigureGraph(Graph, Logical.Options);
		SceneTextures = CreateSceneTextures(Graph, Logical.Width, Logical.Height);
		if (Logical.bFamilyOutput && !Service.PostProcessRenderer.AddFamilyClearPass(Graph, Commands, Views, SceneTextures.Color, SceneTextures.Depth))
			return false;
		OutputTexture = Graph.RegisterExternalTexture(FTextureRHIRef(Logical.OutputTarget), "Scene.Output",
			Logical.bFamilyOutput ? ERHIAccess::Tracked : ERHIAccess::Discard,
			Logical.bPresentOutput ? ERHIAccess::Present : ERHIAccess::GraphicsShaderRead);

		for (size_t Index = 0; Index < Views.size(); ++Index)
		{
			auto& View = Views[Index];
			check(View.Logical.PreparedView.has_value());
			std::optional<FGBufferViewBindings> Bindings;
			if (View.Features.GBuffer.IsEnabled())
			{
				if (Logical.bFamilyOutput) Graph.SetNameScope({});
				Bindings = AcquireGBufferTextures(Graph, SceneTextures.GBuffer, Logical.Width, Logical.Height,
					FStaticMeshRenderer::NeedsGBufferModelData(View.Logical.PreparedView->Receiver.StaticMeshes));
			}
			if (Logical.bFamilyOutput) Graph.SetNameScope(std::format("View[{}]", Index));
			AddBasePasses(Graph, View, Bindings);
		}

		std::optional<TRDGValueHandle<FSceneColorPassResult>> Ready;
		for (size_t Index = 0; Index < Views.size(); ++Index)
		{
			auto& View = Views[Index];
			if (Logical.bFamilyOutput) Graph.SetNameScope(std::format("View[{}]", Index));
			AddLightingPasses(Graph, View);
			if (Views.size() == 1) continue;
			if (!Ready) Ready = View.SceneColorOutput.Completion;
			else
			{
				auto Parameters = Graph.AllocParameters<FFamilySceneColorParameters>();
				Parameters->Previous = {*Ready};
				Parameters->Current = {View.SceneColorOutput.Completion};
				Ready = Graph.CreateValue<FSceneColorPassResult>("ViewFamily.SceneColorReady", "scene-color-result");
				Parameters->Result = {*Ready};
				(void)Graph.AddPass("ViewFamily.CheckSceneColor", ERDGPassType::Graphics, std::move(Parameters),
					[](FRHICommandListImmediate&, const FFamilySceneColorParameters& P, const FRDGParameterResolver& Resolver) {
						const auto& Previous = Resolver.ReadValue(P.Previous);
						Resolver.WriteValue(P.Result) = Previous.IsSuccess() ? Resolver.ReadValue(P.Current) : Previous;
					});
			}
		}
		for (size_t Index = 0; Index < Views.size(); ++Index)
		{
			if (Logical.bFamilyOutput) Graph.SetNameScope(std::format("View[{}]", Index));
			AddOutputPasses(Graph, Views[Index], Ready);
		}
		if (AuthoringSink) AuthoringSink(FTime::Nanoseconds() - AuthoringStarted);
		return true;
	}

	auto FSceneRenderer::AddBasePasses(FRDGBuilder& Graph, FViewInfo& View, const std::optional<FGBufferViewBindings>& Bindings) -> void
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.ComposeBasePass");
		const auto& Logical = View.Logical;
		auto& Resolved = View.Resolved;
		const auto& PreparedView = *Logical.PreparedView;
		const auto& Options = Logical.Options;
		const auto& Features = View.Features;
		const uint32 Width = Logical.Width;
		const uint32 Height = Logical.Height;
		auto& Telemetry = View.Observation.Telemetry;
		auto& Lighting = Resolved.Scene.Lighting;
		if (Lighting.LocalBuffer)
		{
			const auto Range = Lighting.GetLocalRange();
			const bool bUpload = !Lighting.LocalRecords.empty();
			const auto Buffer = Graph.RegisterExternalBuffer(Lighting.LocalBuffer,
				bUpload ? "Scene.LocalLights" : "Scene.EmptyLocalLights",
				bUpload ? ERHIAccess::None : ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
			if (bUpload)
			{
				Graph.QueueBufferUpload(Buffer, 0, std::as_bytes(std::span(Lighting.LocalRecords)));
				Telemetry.View.Lighting.LocalRecordUploadBytes = Range.Size;
			}
			Lighting.LocalRead = FRDGBufferAccess{Buffer, 0, Range.Size, ERDGUse::Read, ERHIAccess::GraphicsShaderRead};
		}
		PrepareGraphResources(Graph, View);
		View.GBufferOutput = AddGBufferPasses(Graph, { .View = View,
			.Receiver = PreparedView.Receiver,
			.Resolved = Resolved.Scene, .Telemetry = Telemetry,
			.CullingManager = Service.InstanceCullingManager,
			.StaticMeshes = Service.StaticMeshRenderer,
			.MeshDrawCommandStats = View.Observation.MeshDrawCommandStats,
			.Depth = SceneTextures.Depth, .SceneColor = SceneTextures.Color, .bLoadSceneTextures = Logical.bFamilyOutput,
			.GBuffer = Bindings, .DebugRenderer = Service.GBufferDebugRenderer, .Options = Options,
			.Failure = Logical.Qualification.GPUCullingFailure,
			.Width = Width, .Height = Height, .Feature = Features.GBuffer,
			.DeferredFeature = Features.Deferred});
		if (PreparedView.OcclusionFeedback && View.Transaction.ViewState)
			View.Transaction.ViewState->HZBOcclusionTester.Submit(Graph, View.GBufferOutput, PreparedView.OcclusionFeedback);
	}

	auto FSceneRenderer::AddLightingPasses(FRDGBuilder& Graph, FViewInfo& View) -> void
	{
		const auto& GraphResources = View.GraphResources;
		DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.ComposeLighting");
		const auto& Logical = View.Logical;
		auto& Resolved = View.Resolved;
		const auto& PreparedView = *Logical.PreparedView;
		const auto& Options = Logical.Options;
		const auto& Features = View.Features;
		const uint32 Width = Logical.Width;
		const uint32 Height = Logical.Height;
		auto& Telemetry = View.Observation.Telemetry;
		const FCloudDensityInputs CloudDensity{
			.BaseDensity = GraphResources.VolumetricCloudBaseDensity,
			.DetailDensity = GraphResources.VolumetricCloudDetailDensity,
			.Weather = GraphResources.VolumetricCloudWeather};
		const FPreparedDirectionalShadow* DirectionalShadow =
			PreparedView.DirectionalShadow ? &*PreparedView.DirectionalShadow : nullptr;
		const FPreparedVolumetricCloud* VolumetricCloud =
			PreparedView.VolumetricCloud ? &*PreparedView.VolumetricCloud : nullptr;
		const FPreparedEnvironment* Environment =
			PreparedView.Environment ? &*PreparedView.Environment : nullptr;
		const auto DirectionalShadowOutput =
			AddDirectionalShadowPasses(Graph, { .ShadowRecord = DirectionalShadow,
				.Shadow = GraphResources.DirectionalShadow,
				.Renderer = Service.DirectionalShadowRenderer,
				.Resolved = Resolved.Scene, .Telemetry = Telemetry});
		const auto AmbientOcclusionOutput =
			AddAmbientOcclusionPasses(Graph, { .View = View,
				.Options = Options, .GBuffer = View.GBufferOutput,
				.Allocator = Service.RDGAllocator,
				.Renderer = Service.GroundTruthAmbientOcclusionRenderer,
				.Telemetry = Telemetry,
				.Width = Width, .Height = Height,
				.Feature = Features.AmbientOcclusion});
		const auto ContactShadowOutput =
			AddContactShadowVisibilityPasses(Graph, { .View = View,
				.Shadow = DirectionalShadow,
				.Resolved = Resolved.Scene, .Telemetry = Telemetry,
				.Allocator = Service.RDGAllocator,
				.Renderer = Service.ContactShadowRenderer,
				.DirectionalShadow = DirectionalShadowOutput,
				.GBuffer = View.GBufferOutput, .Feature = Features.ContactVisibility,
				.Width = Width, .Height = Height});
		const auto CloudShadowOutput =
			AddVolumetricCloudShadowPasses(Graph, {
				.Record = {View, VolumetricCloud, PreparedView.Lighting},
				.GBuffer = View.GBufferOutput,
				.Allocator = Service.RDGAllocator,
				.Renderer = Service.VolumetricCloudShadowRenderer,
				.Resolved = Resolved.Scene, .Telemetry = Telemetry,
				.Qualification = View.Logical.Qualification,
				.SceneDepth = SceneTextures.Depth,
				.Density = CloudDensity,
				.Feature = Features.CloudShadow,
				.Width = Width, .Height = Height});
		View.DeferredOutput =
			AddDeferredDirectionalLightingPasses(Graph, { .View = View,
				.Options = Options, .DirectionalShadow = DirectionalShadowOutput,
				.GBuffer = View.GBufferOutput, .AmbientOcclusion = AmbientOcclusionOutput,
				.ContactShadow = ContactShadowOutput, .CloudShadow = CloudShadowOutput,
				.DefaultTextures = Service.DefaultTextures,
				.DirectionalShadowRenderer = Service.DirectionalShadowRenderer,
				.Renderer = Service.DeferredDirectionalLightingRenderer,
				.Resolved = Resolved.Scene, .Telemetry = Telemetry,
				.DefaultWhite = GraphResources.DefaultWhite,
				.DefaultShadowArray = GraphResources.DefaultShadowArray,
				.Environment = GraphResources.Environment,
				.Width = Width, .Height = Height,
				.Feature = Features.Deferred,
				.AmbientOcclusionFeature = Features.AmbientOcclusion});
		const FSceneGeometryRecordInputs GeometryInputs{
			View, Environment, PreparedView.Receiver};
		const auto BaseSceneOutput = AddBaseScenePasses(Graph, { .Record = GeometryInputs,
			.Deferred = View.DeferredOutput, .SceneColor = SceneTextures.Color,
			.SceneDepth = SceneTextures.Depth, .bLoadSceneTextures = Logical.bFamilyOutput,
			.DirectionalShadow = DirectionalShadowOutput,
			.DefaultTextures = Service.DefaultTextures,
			.DirectionalShadowRenderer = Service.DirectionalShadowRenderer,
			.DeferredRenderer = Service.DeferredDirectionalLightingRenderer,
			.StaticMeshes = Service.StaticMeshRenderer,
			.SkyBox = Service.SkydomeMeshPass,
			.Resolved = Resolved.Scene, .Telemetry = Telemetry,
			.DefaultWhite = GraphResources.DefaultWhite,
			.DefaultShadowArray = GraphResources.DefaultShadowArray,
			.Environment = GraphResources.Environment,
			.DeferredFeature = Features.Deferred,
			.Failure = Logical.Qualification.RasterFailure});
		const FVolumetricCloudRecordInputs CloudInputs{
			View, VolumetricCloud};
		const auto CloudSpatialOutput =
			AddVolumetricCloudSpatialPasses(Graph, { .Record = CloudInputs,
				.BaseScene = BaseSceneOutput,
				.Allocator = Service.RDGAllocator,
				.Renderer = Service.VolumetricCloudRenderer,
				.Resolved = Resolved.Scene, .Telemetry = Telemetry,
				.Temporal = View.Transaction.Temporal,
				.ViewState = View.Transaction.ViewState,
				.Qualification = View.Logical.Qualification,
				.Density = CloudDensity,
				.Feature = Features.CloudSpatial,
				.Width = Width, .Height = Height});
		const auto CloudCompositeOutput =
			AddVolumetricCloudCompositePasses(Graph, { .Record = CloudInputs,
				.BaseScene = BaseSceneOutput, .Spatial = CloudSpatialOutput,
				.CloudShadow = CloudShadowOutput,
				.Allocator = Service.RDGAllocator,
				.Renderer = Service.VolumetricCloudRenderer,
				.Resolved = Resolved.Scene, .Telemetry = Telemetry,
				.Temporal = View.Transaction.Temporal,
				.ViewState = View.Transaction.ViewState,
				.Density = CloudDensity,
				.Feature = Features.CloudSpatial});
		const auto WaterCompletion = AddSingleLayerWaterPasses(Graph, View,
			BaseSceneOutput, CloudCompositeOutput, Resolved.Scene, Service.PostProcessRenderer,
			GraphResources.Environment, GraphResources.DirectionalShadow, Width, Height,
			Logical.Qualification);
		View.SceneColorOutput = AddSceneColorPasses(Graph, { .Record = GeometryInputs,
			.BaseScene = BaseSceneOutput, .VolumetricCloud = CloudCompositeOutput,
			.WaterCompletion = WaterCompletion,
			.StaticMeshes = Service.StaticMeshRenderer,
			.Resolved = Resolved.Scene, .Telemetry = Telemetry,
			.DeferredFeature = Features.Deferred,
			.Failure = Logical.Qualification.RasterFailure,
			.CloudFeature = Features.CloudSpatial});
	}

	auto FSceneRenderer::AddOutputPasses(FRDGBuilder& Graph, FViewInfo& View,
		std::optional<TRDGValueHandle<FSceneColorPassResult>> FamilyReady) -> void
	{
		const auto& Logical = View.Logical;
		const auto PostProcessOutput = AddPostProcessPasses(Graph, { .View = View, .Options = Logical.Options, .SceneColor = View.SceneColorOutput,
			.GBuffer = View.GBufferOutput, .Deferred = View.DeferredOutput,
			.GBufferDebug = Service.GBufferDebugRenderer,
			.Renderer = Service.PostProcessRenderer, .Telemetry = View.Observation.Telemetry,
			.Output = GetOutputTexture(), .OutputTarget = Logical.OutputTarget,
			.Width = Logical.Width, .Height = Logical.Height,
			.GBufferDebugFeature = View.Features.GBufferDebug,
			.EditorAssistanceFeature = View.Features.EditorAssistance,
			.bFamilyOutput = Logical.bFamilyOutput, .FamilyReady = FamilyReady,
			.bPresentOutput = Logical.bPresentOutput, .Draw = std::move(View.Resolved.Scene.PostProcess), .Material = View.Resolved.Scene.PostProcessMaterial});
		View.Completion = PostProcessOutput.Completion;
		AddEditorAssistancePasses(Graph, { .View = View,
			.Prepared = Logical.EditorAssistance, .PostProcess = PostProcessOutput,
			.Renderer = Service.EditorAssistanceRenderer,
			.SceneDepth = SceneTextures.Depth, .OutputTarget = Logical.OutputTarget,
			.bFamilyOutput = Logical.bFamilyOutput, .Feature = View.Features.EditorAssistance,
			.bPresentOutput = Logical.bPresentOutput});
	}

	auto FSceneRenderer::CreateSceneTextures(FRDGBuilder& Graph, uint32 Width, uint32 Height) -> FSceneTextures
	{
		const auto Descs = FPostProcessRenderer::DescribeSceneTargets(Width, Height);
		const auto Tag = static_cast<uint32>(ERDGAllocationObservation::Scene);
		return {Graph.CreateTexture({.Texture = Descs[0], .ObservationTag = Tag}, "Scene.Color"),
			Graph.CreateTexture({.Texture = Descs[1], .ObservationTag = Tag}, "Scene.Depth")};
	}

	auto FSceneRenderer::PrepareGraphResources(FRDGBuilder& Graph, FViewInfo& View) -> void
	{
		auto& GraphResources = View.GraphResources;
		const auto& Logical = View.Logical;
		const auto& PreparedView = *Logical.PreparedView;
		const auto& Resolved = View.Resolved;
		const auto& Features = View.Features;
		const bool bWantsDeferredInputs = Features.RequiresDeferredInputs();
		auto* CloudWeatherTexture = Resolved.Scene.VolumetricCloud ? Resolved.Scene.VolumetricCloud->Weather : nullptr;

		auto ImportPersistentTexture = [&](std::string_view Name,
			FRHITexture* Texture) -> std::optional<FRDGTextureHandle> {
			if (!Texture) return std::nullopt;
			return Graph.RegisterExternalTexture(FTextureRHIRef(Texture), Name,
				ERHIAccess::GraphicsShaderRead,
				ERHIAccess::GraphicsShaderRead);
		};
		FRHITexture* DirectionalShadowTexture =
			Service.DirectionalShadowRenderer.GetTexture_RenderThread();
		if (PreparedView.DirectionalShadow && Resolved.Scene.DirectionalShadow
			&& Resolved.Scene.DirectionalShadow->bEnabled
			&& DirectionalShadowTexture != nullptr)
			GraphResources.DirectionalShadow = ImportPersistentTexture(
				"Scene.DirectionalShadow", DirectionalShadowTexture);
		if (Resolved.Scene.VolumetricCloud)
		{
			GraphResources.VolumetricCloudBaseDensity = ImportPersistentTexture(
				"Scene.VolumetricCloud.BaseDensity",
				PreparedView.VolumetricCloud->Textures.BaseDensity);
			GraphResources.VolumetricCloudDetailDensity = ImportPersistentTexture(
				"Scene.VolumetricCloud.DetailDensity",
				PreparedView.VolumetricCloud->Textures.DetailDensity);
			GraphResources.VolumetricCloudWeather = ImportPersistentTexture(
				"Scene.VolumetricCloud.Weather", CloudWeatherTexture);
		}
		GraphResources.DefaultWhite = ImportPersistentTexture(
			"Scene.Default.White",
			Service.DefaultTextures.Get_RenderThread(EDefaultTexture::White));
		GraphResources.DefaultShadowArray = ImportPersistentTexture(
			"Scene.Default.ShadowArray", Service.DefaultTextures.GetArray_RenderThread());
		if (bWantsDeferredInputs)
		{
			const auto& Environment = Resolved.Scene.Receiver.StaticMeshes.Environment;
			FRHITexture* Irradiance =
				(Environment ? Environment->Irradiance.GetReference() : nullptr);
			FRHITexture* Prefiltered =
				(Environment ? Environment->Prefiltered.GetReference() : nullptr);
			FRHITexture* BrdfLut =
				(Environment ? Environment->BrdfLut.GetReference() : nullptr);
			GraphResources.Environment.Sampler =
				(Environment ? Environment->Sampler.GetReference() : nullptr);
			if (Irradiance == nullptr || Prefiltered == nullptr
				|| BrdfLut == nullptr || GraphResources.Environment.Sampler == nullptr)
			{
				Irradiance = Service.DefaultTextures.GetCube_RenderThread();
				Prefiltered = Service.DefaultTextures.GetCube_RenderThread();
				BrdfLut = Service.DefaultTextures.Get_RenderThread(
					EDefaultTexture::Black);
				GraphResources.Environment.Sampler = nullptr;
			}
			GraphResources.Environment.Irradiance = Graph.RegisterExternalTexture(
				FTextureRHIRef(Irradiance), "Scene.Environment.Irradiance",
				ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
			GraphResources.Environment.Prefiltered = Graph.RegisterExternalTexture(
				FTextureRHIRef(Prefiltered), "Scene.Environment.Prefiltered",
				ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
			GraphResources.Environment.BrdfLut = Graph.RegisterExternalTexture(
				FTextureRHIRef(BrdfLut), "Scene.Environment.BrdfLut",
				ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
			GraphResources.Environment.SelectedIrradiance = Irradiance;
			GraphResources.Environment.SelectedPrefiltered = Prefiltered;
			GraphResources.Environment.SelectedBrdfLut = BrdfLut;
		}
	}

} // namespace Durin
