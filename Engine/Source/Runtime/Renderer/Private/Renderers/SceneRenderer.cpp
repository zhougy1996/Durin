#include "Renderers/SceneRenderer.h"
#include "IRendererModule.h"
#include "Rendering/PrimitiveDrawInterface.h"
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
#include "Renderers/SceneEnvironment.h"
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
	namespace
	{
		auto BuildFamilyPipelineState(const FSceneViewFamily& Family, const FRHITexture& Output) -> FFamilyPipelineState
		{
			const auto Views = Family.GetViews();
			const FSceneViewRect FullRect{0, 0, Output.GetSizeX(), Output.GetSizeY()};
			const bool bFamilyOutput = Views.size() > 1 || (Views.size() == 1
				&& Views.front().UnconstrainedViewRect != FSceneViewRect{}
				&& Views.front().UnconstrainedViewRect != FullRect);
			std::optional<ESceneColorRoute> SceneColorRoute;
			if (!Views.empty())
			{
				const auto FirstRoute = GetSceneColorRoute(Views.front().Settings.Mode);
				if (std::ranges::all_of(Views.subspan(1), [FirstRoute](const FSceneView& View) {
					return GetSceneColorRoute(View.Settings.Mode) == FirstRoute;
				}))
					SceneColorRoute = FirstRoute;
			}
			return {.SceneColorRoute = SceneColorRoute, .bFamilyOutput = bFamilyOutput, .bPresentOutput = Family.bPresentOutput,
				.bEnableAsyncCompute = Family.Options.bEnableAsyncCompute,
				.bEnableTransientAliasing = Family.Options.bEnableTransientAliasing};
		}
	}

	FSceneRenderer::FSceneRenderer(FSceneRenderingService& Service, const FSceneViewFamily& InFamily, FRHITexture& InOutput)
		: Service(Service), Family(InFamily), Output(InOutput), Scene(dynamic_cast<FScene*>(InFamily.Scene)),
		FamilyPipelineState(BuildFamilyPipelineState(InFamily, InOutput)), Views(InFamily.GetViews().size())
	{
		check(!Views.empty());
		for (size_t Index = 0; Index < Views.size(); ++Index)
		{
			auto& View = Views[Index];
			static_cast<FSceneView&>(View) = InFamily.GetViews()[Index];
			// Direct render-thread draws and warmups borrow the family. Close only our copy.
			if (!View.SimpleElements.IsSealed()) FViewPrimitiveDrawInterface(View).Seal();
		}
	}

	auto FSceneRenderer::ConfigureGraph(FRDGBuilder& Graph) const -> void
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
		Graph.SetAsyncComputeEnabled(FamilyPipelineState.bEnableAsyncCompute);
		Graph.SetTransientAliasingEnabled(FamilyPipelineState.bEnableTransientAliasing);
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

	auto FSceneRenderer::Render(FRDGBuilder& Graph, FRHICommandListImmediate& Commands) -> bool
	{
		if (!FamilyPipelineState.SceneColorRoute) return false;
		const auto AuthoringSink = GetSceneGraphAuthoringTimingSink();
		const uint64 AuthoringStarted = AuthoringSink ? FTime::Nanoseconds() : 0;
		check(!OutputTexture);
		ConfigureGraph(Graph);
		SceneTextures = CreateSceneTextures(Graph, {Output.GetSizeX(), Output.GetSizeY()});
		if (FamilyPipelineState.bFamilyOutput && !Service.PostProcessRenderer.AddFamilyClearPass(Graph, Commands, Views, SceneTextures.Color, SceneTextures.Depth))
			return false;
		OutputTexture = Graph.RegisterExternalTexture(FTextureRHIRef(&Output), "Scene.Output",
			FamilyPipelineState.bFamilyOutput ? ERHIAccess::Tracked : ERHIAccess::Discard,
			FamilyPipelineState.bPresentOutput ? ERHIAccess::Present : ERHIAccess::GraphicsShaderRead);

		FGBufferFamilyLayout GBufferLayout;
		for (size_t Index = 0; Index < Views.size(); ++Index)
		{
			const auto& View = Views[Index];
			check(View.Logical.PreparedView.has_value());
			if (View.PipelineState.bNeedsGBuffer)
				GBufferLayout.AddView(Index, View.Logical.PreparedView->Receiver.StaticMeshes.GBufferLayout);
		}
		if (const auto Layout = GBufferLayout.GetLayout())
		{
			if (FamilyPipelineState.bFamilyOutput) Graph.SetNameScope({});
			SceneTextures.GBuffer = CreateGBufferTextures(Graph, SceneTextures.Extent, *Layout);
		}

		for (size_t Index = 0; Index < Views.size(); ++Index)
		{
			auto& View = Views[Index];
			std::optional<FGBufferViewBindings> Bindings;
			if (View.PipelineState.bNeedsGBuffer)
				Bindings = GBufferLayout.BindView(Index,
					View.Logical.PreparedView->Receiver.StaticMeshes.GBufferLayout, *SceneTextures.GBuffer);
			if (FamilyPipelineState.bFamilyOutput) Graph.SetNameScope(std::format("View[{}]", Index));
			AddBasePasses(Graph, Commands, View, Bindings);
		}

		for (size_t Index = 0; Index < Views.size(); ++Index)
		{
			auto& View = Views[Index];
			if (FamilyPipelineState.bFamilyOutput) Graph.SetNameScope(std::format("View[{}]", Index));
			AddLightingPasses(Graph, Commands, View);
		}

		OutputReady = AddFamilySceneColorChecks(Graph);
		for (size_t Index = 0; Index < Views.size(); ++Index)
		{
			if (FamilyPipelineState.bFamilyOutput) Graph.SetNameScope(std::format("View[{}]", Index));
			AddOutputPasses(Graph, Commands, Views[Index]);
		}
		if (AuthoringSink) AuthoringSink(FTime::Nanoseconds() - AuthoringStarted);
		return true;
	}

	namespace
	{
		struct FFamilySceneColorParameters
		{
			std::array<std::optional<TRDGValueRead<FSceneColorPassResult>>, 4> Inputs;
			TRDGValueWrite<FSceneColorPassResult> Result;
			static auto GetRDGParametersMetadata() -> const FRDGParametersMetadata*
			{
				using P = FFamilySceneColorParameters;
				static const std::array Members{
					MakeRDGValueParameterMemberMetadata<P, decltype(Inputs), FSceneColorPassResult>("Inputs", offsetof(P, Inputs)),
					MakeRDGValueParameterMemberMetadata<P, decltype(Result), FSceneColorPassResult>("Result", offsetof(P, Result))};
				static const auto Metadata = MakeInlineRDGParametersMetadata<P>("FFamilySceneColorParameters", Members);
				return &Metadata;
			}
		};
	}

	auto FSceneRenderer::AddFamilySceneColorChecks(FRDGBuilder& Graph) const -> TRDGValueHandle<FSceneColorPassResult>
	{
		// All shared-output passes consume the same final result.
		auto SceneColorReady = Views.front().SceneColorOutput.Completion;
		for (size_t NextView = 1; NextView < Views.size();)
		{
			auto Parameters = Graph.AllocParameters<FFamilySceneColorParameters>();
			Parameters->Inputs[0] = {SceneColorReady};
			for (size_t Slot = 1; Slot < Parameters->Inputs.size() && NextView < Views.size(); ++Slot, ++NextView)
				Parameters->Inputs[Slot] = {Views[NextView].SceneColorOutput.Completion};
			Graph.SetNameScope(std::format("View[{}]", NextView - 1));
			SceneColorReady = Graph.CreateValue<FSceneColorPassResult>("ViewFamily.SceneColorReady", "scene-color-result");
			Parameters->Result = {SceneColorReady};
			(void)Graph.AddPass("ViewFamily.CheckSceneColor", ERDGPassType::Graphics, std::move(Parameters),
				[](FRHICommandListImmediate&, const FFamilySceneColorParameters& P, const FRDGParameterResolver& Resolver) {
					auto& Result = Resolver.WriteValue(P.Result);
					for (const auto& Input : P.Inputs)
					{
						const auto* Value = Resolver.ReadValue(Input);
						if (!Value) break;
						Result = *Value;
						if (!Result.IsSuccess()) break;
					}
				});
		}
		return SceneColorReady;
	}

	auto FSceneRenderer::AddBasePasses(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, FViewInfo& View, const std::optional<FGBufferViewBindings>& Bindings) -> void
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.ComposeBasePass");
		const auto& Logical = View.Logical;
		auto& Resolved = View.Resolved;
		const auto& PreparedView = *Logical.PreparedView;
		const auto& Options = Family.Options;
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
		View.GBufferOutput = AddGBufferPasses(Graph, Commands, { .View = View,
			.Receiver = PreparedView.Receiver,
			.Resolved = Resolved.Scene, .Telemetry = Telemetry,
			.CullingManager = Service.InstanceCullingManager,
			.StaticMeshes = Service.StaticMeshRenderer,
			.MeshDrawCommandStats = View.Observation.MeshDrawCommandStats,
			.SceneTextures = SceneTextures, .bLoadSceneTextures = FamilyPipelineState.bFamilyOutput,
			.GBuffer = Bindings, .DebugRenderer = Service.GBufferDebugRenderer, .Options = Options,
			.Failure = Logical.Qualification.GPUCullingFailure,
			.bIsolatedDeferred = Logical.Requirements.bIsolatedDeferred});
		if (PreparedView.OcclusionFeedback && View.Transaction.ViewState)
			View.Transaction.ViewState->HZBOcclusionTester.Submit(Graph, View.GBufferOutput, PreparedView.OcclusionFeedback);
	}

	auto FSceneRenderer::AddLightingPasses(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, FViewInfo& View) -> void
	{
		const auto& GraphResources = View.GraphResources;
		DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.ComposeLighting");
		const auto& Logical = View.Logical;
		auto& Resolved = View.Resolved;
		const auto& PreparedView = *Logical.PreparedView;
		const auto& Options = Family.Options;
		const bool bDeferredSceneColor = FamilyPipelineState.UsesDeferredSceneColor();
		auto& Telemetry = View.Observation.Telemetry;
		const FPreparedDirectionalShadow* DirectionalShadow =
			PreparedView.DirectionalShadow ? &*PreparedView.DirectionalShadow : nullptr;
		const FPreparedVolumetricCloud* VolumetricCloud =
			PreparedView.VolumetricCloud ? &*PreparedView.VolumetricCloud : nullptr;
		const FResolvedVolumetricCloud* ResolvedCloud =
			Resolved.Scene.VolumetricCloud ? &*Resolved.Scene.VolumetricCloud : nullptr;
		const FPreparedEnvironment* Environment =
			PreparedView.Environment ? &*PreparedView.Environment : nullptr;
		const auto DirectionalShadowOutput =
			AddDirectionalShadowPasses(Graph, { .ShadowRecord = DirectionalShadow,
				.Shadow = GraphResources.DirectionalShadow,
				.Renderer = Service.DirectionalShadowRenderer,
				.Resolved = Resolved.Scene, .Telemetry = Telemetry});
		const auto AmbientOcclusionOutput =
			AddAmbientOcclusionPasses(Graph, Commands, { .View = View,
				.GBuffer = View.GBufferOutput,
				.Allocator = Service.RDGAllocator,
				.Renderer = Service.GroundTruthAmbientOcclusionRenderer,
				.Telemetry = Telemetry,
				.Extent = SceneTextures.Extent,
				.Prepared = Resolved.Scene.AmbientOcclusion});
		const auto ContactShadowOutput =
			AddContactShadowVisibilityPasses(Graph, Commands, { .View = View,
				.Shadow = DirectionalShadow,
				.Resolved = Resolved.Scene, .Telemetry = Telemetry,
				.Allocator = Service.RDGAllocator,
				.Renderer = Service.ContactShadowRenderer,
				.DirectionalShadow = DirectionalShadowOutput,
				.GBuffer = View.GBufferOutput, .Prepared = Resolved.Scene.ContactShadow,
				.Extent = SceneTextures.Extent});
		const auto CloudShadowOutput =
			AddVolumetricCloudShadowPasses(Graph, Commands, {
				.Record = {View, VolumetricCloud, PreparedView.Lighting},
				.GBuffer = View.GBufferOutput,
				.Allocator = Service.RDGAllocator,
				.Renderer = Service.VolumetricCloudShadowRenderer,
				.Resolved = ResolvedCloud, .Telemetry = Telemetry,
				.SceneTextures = SceneTextures,
				.Density = GraphResources.CloudDensity,
				.Prepared = Resolved.Scene.VolumetricCloudPasses.Shadow});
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
				.Extent = SceneTextures.Extent,
				.Outputs = {.bSceneColor = bDeferredSceneColor, .bIsolated = Logical.Requirements.bIsolatedDeferred}});
		const FSceneGeometryRecordInputs GeometryInputs{
			View, Environment, PreparedView.Receiver};
		const auto BaseSceneOutput = AddBaseScenePasses(Graph, { .Record = GeometryInputs,
			.Deferred = View.DeferredOutput, .SceneTextures = SceneTextures,
			.bLoadSceneTextures = FamilyPipelineState.bFamilyOutput,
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
			.bDeferredSceneColor = bDeferredSceneColor,
			.Failure = Logical.Qualification.RasterFailure});
		const auto CloudCompositeOutput = AddVolumetricCloudPasses(Graph, {
			.View = View, .Cloud = VolumetricCloud,
			.Allocator = Service.RDGAllocator, .Renderer = Service.VolumetricCloudRenderer,
			.Resolved = ResolvedCloud, .Telemetry = Telemetry,
			.Temporal = View.Transaction.Temporal, .ViewState = View.Transaction.ViewState,
			.Density = GraphResources.CloudDensity, .Prepared = Resolved.Scene.VolumetricCloudPasses.Spatial,
			.BaseScene = BaseSceneOutput, .CloudShadow = CloudShadowOutput, .Qualification = Logical.Qualification,
			.Extent = SceneTextures.Extent});
		const auto WaterOutput = AddSingleLayerWaterPasses(Graph, Commands, View,
			CloudCompositeOutput, Resolved.Scene, Service.FullscreenGeometry,
			GraphResources.Environment, GraphResources.DirectionalShadow, SceneTextures.Extent,
			Logical.Qualification);
		View.SceneColorOutput = AddSceneColorPasses(Graph, { .Record = GeometryInputs,
			.BaseScene = WaterOutput,
			.StaticMeshes = Service.StaticMeshRenderer,
			.Resolved = Resolved.Scene, .Telemetry = Telemetry,
			.bDeferredSceneColor = bDeferredSceneColor,
			.Failure = Logical.Qualification.RasterFailure});
	}

	auto FSceneRenderer::AddOutputPasses(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, FViewInfo& View) -> void
	{
		const auto& Logical = View.Logical;
		const auto PostProcessPass = AddPostProcessPasses(Graph, Commands, { .View = View, .GBufferDebugMode = Family.Options.GBufferDebugMode, .SceneColor = View.SceneColorOutput,
			.GBuffer = View.GBufferOutput, .Deferred = View.DeferredOutput,
			.GBufferDebug = Service.GBufferDebugRenderer,
			.Renderer = Service.PostProcessRenderer, .Telemetry = View.Observation.Telemetry,
			.Output = GetOutputTexture(),
			.Extent = SceneTextures.Extent,
			.bGBufferDebug = View.PipelineState.bGBufferDebug,
			.OutputReady = OutputReady,
			.bPresentOutput = FamilyPipelineState.bPresentOutput, .Draw = std::move(View.Resolved.Scene.PostProcess)});
		const auto EditorAssistancePass = AddEditorAssistancePasses(Graph, { .View = View,
			.Prepared = Logical.EditorAssistance, .OutputReady = OutputReady, .Output = GetOutputTexture(),
			.Renderer = Service.EditorAssistanceRenderer,
			.SceneDepth = SceneTextures.Depth,
			.bPresentOutput = FamilyPipelineState.bPresentOutput});
		Graph.MarkPassRoot(EditorAssistancePass ? EditorAssistancePass : PostProcessPass,
			FamilyPipelineState.bPresentOutput ? "present" : "offscreen-output");
	}

	auto FSceneRenderer::CreateSceneTextures(FRDGBuilder& Graph, FSceneTextureExtent Extent) -> FSceneTextures
	{
		const auto Descs = FPostProcessRenderer::DescribeSceneTargets(Extent.Width, Extent.Height);
		const auto Tag = static_cast<uint32>(ERDGAllocationObservation::Scene);
		return {.Extent = Extent, .Color = Graph.CreateTexture({.Texture = Descs[0], .ObservationTag = Tag}, "Scene.Color"),
			.Depth = Graph.CreateTexture({.Texture = Descs[1], .ObservationTag = Tag}, "Scene.Depth")};
	}

	auto FSceneRenderer::PrepareGraphResources(FRDGBuilder& Graph, FViewInfo& View) -> void
	{
		auto& GraphResources = View.GraphResources;
		const auto& Logical = View.Logical;
		const auto& PreparedView = *Logical.PreparedView;
		const auto& Resolved = View.Resolved;

		auto ImportPersistentTexture = [&](std::string_view Name,
			FRHITexture* Texture) -> FRDGTextureHandle {
			if (!Texture) return {};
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
			const auto& Textures = PreparedView.VolumetricCloud->Textures;
			GraphResources.CloudDensity = {
				.BaseDensity = ImportPersistentTexture("Scene.VolumetricCloud.BaseDensity", Textures.BaseDensity),
				.DetailDensity = ImportPersistentTexture("Scene.VolumetricCloud.DetailDensity", Textures.DetailDensity),
				.Weather = ImportPersistentTexture("Scene.VolumetricCloud.Weather", Resolved.Scene.VolumetricCloud->Weather)};
		}
		GraphResources.DefaultWhite = ImportPersistentTexture(
			"Scene.Default.White",
			Service.DefaultTextures.Get_RenderThread(EDefaultTexture::White));
		GraphResources.DefaultShadowArray = ImportPersistentTexture(
			"Scene.Default.ShadowArray", Service.DefaultTextures.GetArray_RenderThread());
		if (FamilyPipelineState.UsesDeferredSceneColor() || Logical.Requirements.bIsolatedDeferred || Resolved.Scene.AmbientOcclusion)
			GraphResources.Environment = ImportSceneEnvironment(Graph,
				Resolved.Scene.Receiver.StaticMeshes.Environment.get(), Service.DefaultTextures);
	}

} // namespace Durin
