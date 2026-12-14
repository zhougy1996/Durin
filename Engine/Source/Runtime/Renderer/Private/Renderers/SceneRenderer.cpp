#include "Renderers/SceneRenderer.h"
#include "IRendererModule.h"
#include "SceneViewExtension.h"
#include "Rendering/PrimitiveDrawInterface.h"
#include "Renderers/SceneRenderTelemetry.h"
#include "Resources/RendererResources.h"
#include "RDG/RDG.h"

#include "Renderers/AmbientOcclusionRendering.h"
#include "Renderers/BasePassRendering.h"
#include "Renderers/BaseSceneRendering.h"
#include "Renderers/ContactShadowVisibilityRendering.h"
#include "Renderers/DeferredDirectionalLightingRendering.h"
#include "Renderers/DeferredLighting.h"
#include "Renderers/DirectionalShadowRendering.h"
#include "Renderers/EditorAssistanceRendering.h"
#include "Renderers/ForwardLighting.h"
#include "Renderers/GBufferRendering.h"
#include "Renderers/GPUSceneRendering.h"
#include "Renderers/PostProcessRendering.h"
#include "Renderers/PostProcessPasses.h"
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

	FSceneRenderer::FSceneRenderer(FRendererResources& SharedResources, const FSceneViewFamily& InFamily, FRHITexture& InOutput)
		: SharedResources(SharedResources), Family(InFamily), Output(InOutput), Scene(dynamic_cast<FScene*>(InFamily.Scene)),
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
		Graph.Configure({
			.bEnablePassCulling = true,
			.bEnableAsyncCompute = FamilyPipelineState.bEnableAsyncCompute,
			.bEnableTransientAliasing = FamilyPipelineState.bEnableTransientAliasing,
			.bMeasureTime = RendererSamples::SceneGraphStatistics.Get() != nullptr,
			.Budget = {
				.MaxPasses = WithUploads(Limit(256), 1),
				.MaxDependencies = WithUploads(Limit(4096), Limit(256)),
				.MaxBufferTransitions = WithUploads(Limit(4096), Limit(256)),
				.MaxTextureTransitions = Limit(4096),
			},
		});
	}

	auto FSceneRenderer::Render(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, FInstanceCullingManager& InstanceCullingManager) -> bool
	{
		if (!FamilyPipelineState.SceneColorRoute) return false;
		const auto AuthoringSink = RendererSamples::SceneGraphAuthoring.Get();
		const uint64 AuthoringStarted = AuthoringSink ? FTime::Nanoseconds() : 0;
		check(!OutputTexture);
		if (Scene) SceneUniforms.Set(Scene->GPUScene->GetShaderParameters(Graph));
		const auto SceneUniformBuffer = InstanceCullingManager.SceneUniforms.GetBuffer(Graph);
		ConfigureGraph(Graph);
		SceneTextures = CreateSceneTextures(Graph, {Output.GetSizeX(), Output.GetSizeY()});
		if (FamilyPipelineState.bFamilyOutput && !PostProcess::AddFamilyClearPass(Graph, Commands, SharedResources.FullscreenGeometry, Views, SceneTextures.Color, SceneTextures.Depth))
			return false;
		OutputTexture = Graph.RegisterExternalTexture(FTextureRHIRef(&Output), "Scene.Output",
			FamilyPipelineState.bFamilyOutput ? ERHIAccess::Tracked : ERHIAccess::Discard,
			FamilyPipelineState.bPresentOutput ? ERHIAccess::Present : ERHIAccess::GraphicsShaderRead);

		const auto Extensions = Family.GetViewExtensions();
		for (const auto& Extension : Extensions) Extension->PreRenderViewFamily_RenderThread(Graph, Family);

		const auto WaterData = SharedResources.GetWaterData(Graph, Scene);
		FGBufferFamilyLayout GBufferLayout;
		for (size_t Index = 0; Index < Views.size(); ++Index)
		{
			auto& View = Views[Index];
			View.Resolved.Scene.SceneUniformBuffer = SceneUniformBuffer;
			View.ViewUniformBuffer = CreateViewUniformBuffer(Graph, View, View.Settings.Mode.RenderMode == ERenderMode::Lit, WaterData);
			if (!View.ViewUniformBuffer.operator->()) return false;
			check(View.Logical.PreparedView.has_value());
			if (View.PipelineState.bNeedsGBuffer)
			{
				GBufferLayout.AddView(Index, View.Logical.PreparedView->Receiver.StaticMeshes.GBufferLayout);
				QueueGBufferInstanceCulling(InstanceCullingManager, View.Logical.PreparedView->Receiver, View.Resolved.Scene,
					View.Observation.Telemetry.View.GBuffer, Family.Options.bEnableAsyncCompute,
					View.Observation.MeshDrawCommandStats.CollectGPUVisibilityStats());
			}
		}
		if (const auto Layout = GBufferLayout.GetLayout())
		{
			if (FamilyPipelineState.bFamilyOutput) Graph.SetNameScope({});
			SceneTextures.GBuffer = CreateGBufferTextures(Graph, SceneTextures.Extent, *Layout);
		}

		InstanceCullingManager.EndDeferredCulling(Graph);

		const auto SetViewScope = [&](size_t Index) {
			if (FamilyPipelineState.bFamilyOutput) Graph.SetNameScope(std::format("View[{}]", Index));
			Graph.SetDrawCounter(Views[Index].Observation.DrawCounter);
		};

		for (size_t Index = 0; Index < Views.size(); ++Index)
		{
			auto& View = Views[Index];
			std::optional<FGBufferViewBindings> Bindings;
			if (View.PipelineState.bNeedsGBuffer)
			{
				Bindings = GBufferLayout.BindView(Index,
					View.Logical.PreparedView->Receiver.StaticMeshes.GBufferLayout, *SceneTextures.GBuffer);
			}
			SetViewScope(Index);
			for (const auto& Extension : Extensions) Extension->PreRenderView_RenderThread(Graph, View);
			if (!AddLightGridPass(Graph, View, SortedLights)) return false;
			AddBasePasses(Graph, Commands, View, Bindings);
			if (View.GBufferOutput.Textures)
				for (const auto& Extension : Extensions)
					Extension->PostRenderBasePass_RenderThread(Graph, View, View.GBufferOutput);
			if (FamilyPipelineState.UsesDeferredSceneColor() && !View.GBufferOutput.Textures)
				View.SceneResult = ERenderViewResult::RendererResourcesUnavailable;
		}

		for (size_t Index = 0; Index < Views.size(); ++Index)
		{
			auto& View = Views[Index];
			SetViewScope(Index);
			if (View.SceneResult == ERenderViewResult::Success) AddLightingPasses(Graph, Commands, View, SortedLights);
		}

		for (size_t Index = 0; Index < Views.size(); ++Index)
		{
			SetViewScope(Index);
			auto& View = Views[Index];
			if (View.SceneResult != ERenderViewResult::Success) continue;
			AddOutputPasses(Graph, Commands, View);
			for (const auto& Extension : Extensions) Extension->PostRenderView_RenderThread(Graph, View, OutputTexture);
		}
		Graph.SetDrawCounter(nullptr);
		if (FamilyPipelineState.bFamilyOutput) Graph.SetNameScope({});
		for (const auto& Extension : Extensions) Extension->PostRenderViewFamily_RenderThread(Graph, Family, OutputTexture);
		if (AuthoringSink) AuthoringSink(FTime::Nanoseconds() - AuthoringStarted);
		return true;
	}

	auto FSceneRenderer::AddBasePasses(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, FViewInfo& View,
		const std::optional<FGBufferViewBindings>& Bindings) -> void
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.ComposeBasePass");
		const auto& Logical = View.Logical;
		auto& Resolved = View.Resolved;
		const auto& PreparedView = *Logical.PreparedView;
		const auto& Options = Family.Options;
		auto& Telemetry = View.Observation.Telemetry;
		PrepareGraphResources(Graph, View);
		View.GBufferOutput = AddGBufferPasses(Graph, Commands, { .View = View,
			.Receiver = PreparedView.Receiver,
			.Resolved = Resolved.Scene, .Telemetry = Telemetry,
			.StaticMeshes = SharedResources.StaticMeshRenderer,
			.MeshDrawCommandStats = View.Observation.MeshDrawCommandStats,
			.SceneTextures = SceneTextures, .bLoadSceneTextures = FamilyPipelineState.bFamilyOutput,
			.GBuffer = Bindings, .FullscreenGeometry = SharedResources.FullscreenGeometry, .Options = Options,
			.bIsolatedDeferred = Logical.Requirements.bIsolatedDeferred});
		if (PreparedView.OcclusionFeedback && View.Transaction.ViewState)
			View.Transaction.ViewState->HZBOcclusionTester.Submit(Graph, View.GBufferOutput, Resolved.Scene.Receiver.StaticMeshes, PreparedView.OcclusionFeedback);
	}

	auto FSceneRenderer::AddLightingPasses(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, FViewInfo& View,
		const FSortedLightSetSceneInfo& SortedLightSet) -> void
	{
		auto& GraphResources = View.GraphResources;
		DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.ComposeLighting");
		const auto& Logical = View.Logical;
		auto& Resolved = View.Resolved;
		const auto& PreparedView = *Logical.PreparedView;
		const auto& Options = Family.Options;
		const bool bDeferredSceneColor = FamilyPipelineState.UsesDeferredSceneColor();
		auto& Telemetry = View.Observation.Telemetry;
		const FPreparedVolumetricCloud* VolumetricCloud =
			PreparedView.VolumetricCloud ? &*PreparedView.VolumetricCloud : nullptr;
		const FResolvedVolumetricCloud* ResolvedCloud =
			Resolved.Scene.VolumetricCloud ? &*Resolved.Scene.VolumetricCloud : nullptr;
		for (size_t I = 0; I < PreparedView.DirectionalShadows.size(); ++I)
		{
			const auto& Shadow = PreparedView.DirectionalShadows[I];
			auto& Resources = Resolved.Scene.DirectionalShadows[I];
			const auto Depth = AddDirectionalShadowPasses(Graph, {.ShadowRecord = Shadow, .View = View.GetShaderParameters(),
				.Shadow = Resources, .SceneUniformBuffer = Resolved.Scene.SceneUniformBuffer});
			if (Depth)
			{
				auto& Bindings = GraphResources.DirectionalVisibility[Shadow.Light];
				Bindings.Shadow = CreateDeferredShadowParameters(Graph, Depth, Resources.Target.Sampler.GetReference());
				const auto Lighting = BuildViewLightingUniform(Shadow.Light, View, Shadow.View, Resources.Target.Layout);
				Bindings.Lighting = Commands.CreateUniformBufferRange(&Lighting, sizeof(Lighting));
			}
		}
		const auto AmbientOcclusionOutput =
			AddAmbientOcclusionPasses(Graph, Commands, { .View = View,
				.GBuffer = View.GBufferOutput,
				.Allocator = SharedResources.RDGAllocator,
				.FullscreenGeometry = SharedResources.FullscreenGeometry,
				.Telemetry = Telemetry,
				.Extent = SceneTextures.Extent,
				.Prepared = Resolved.Scene.AmbientOcclusion});
		for (size_t I = 0; I < PreparedView.DirectionalShadows.size(); ++I)
		{
			const auto& Shadow = PreparedView.DirectionalShadows[I];
			if (!Resolved.Scene.DirectionalShadows[I].IsEnabled()) continue;
			const auto Contact = AddContactShadowVisibilityPasses(Graph, Commands, { .View = View,
				.Shadow = Shadow, .Prepared = Resolved.Scene.ContactShadow, .Telemetry = Telemetry,
				.Allocator = SharedResources.RDGAllocator,
				.FullscreenGeometry = SharedResources.FullscreenGeometry,
				.GBuffer = View.GBufferOutput,
				.Extent = SceneTextures.Extent});
			if (Contact.Visibility)
				GraphResources.DirectionalVisibility[Shadow.Light].Contact = Graph.CreateSRV(Contact.Visibility,
					{ERHITextureAspect::Color, 0, 1, 0, 1});
		}
		FRDGTextureRef DebugShadowMap = nullptr;
		if (VolumetricCloud && ResolvedCloud && Resolved.Scene.VolumetricCloudPasses.Shadow)
		{
			for (const auto* Light : View.AtmosphereLights)
			{
				if (!FViewInfo::CastsCloudShadow(Light)) continue;
				const auto Output = AddVolumetricCloudShadowPasses(Graph, Commands, {
					.View = View, .Cloud = *VolumetricCloud, .LightDirection = -FVector3f(Light->GetData().Direction),
					.Allocator = SharedResources.RDGAllocator,
					.Renderer = SharedResources.VolumetricCloudShadowRenderer,
					.Resolved = *ResolvedCloud, .Telemetry = Telemetry,
					.Density = GraphResources.CloudDensity,
					.Prepared = *Resolved.Scene.VolumetricCloudPasses.Shadow});
				if (!Output.Visibility) continue;
				auto& Bindings = GraphResources.DirectionalVisibility[Light];
				Bindings.CloudProjection = Output.Projection;
				Bindings.Cloud = Graph.CreateSRV(Output.Visibility,
					{ERHITextureAspect::Color, 0, 1, 0, 1});
				if (!DebugShadowMap) DebugShadowMap = Output.Visibility;
			}
		}
		SetupSharedBasePassParameters(Graph, Commands, View, SharedResources, bDeferredSceneColor);
		View.DeferredOutput =
			AddDeferredDirectionalLightingPasses(Graph, Commands, { .View = View,
				.Options = Options, .AmbientOcclusion = AmbientOcclusionOutput,
				.FullscreenGeometry = SharedResources.FullscreenGeometry, .LightingResources = SharedResources.DeferredLighting,
				.Telemetry = Telemetry, .Extent = SceneTextures.Extent});
		// A failed view must not leave partial scene color passes in the family graph.
		if (bDeferredSceneColor)
		{
			if (!DeferredLighting::HasValidLightingInputs(View, SceneTextures))
			{
				View.SceneResult = ERenderViewResult::RendererResourcesUnavailable;
				return;
			}
			View.Observation.SceneColorTiming.SetupDeferred();
		}
		const FSceneGeometryRecordInputs GeometryInputs{View, PreparedView.Receiver};
		const auto BaseSceneOutput = AddBaseScenePass(Graph, { .Record = GeometryInputs,
			.SceneTextures = SceneTextures, .bLoadSceneTextures = FamilyPipelineState.bFamilyOutput,
			.StaticMeshes = SharedResources.StaticMeshRenderer,
			.Resolved = Resolved.Scene,
			.bDeferredSceneColor = bDeferredSceneColor});
		if (!BaseSceneOutput)
		{
			View.SceneResult = BaseSceneOutput.error();
			return;
		}
		if (bDeferredSceneColor)
		{
			DeferredLighting::AddFullscreenLightingPass(Graph, Commands, View, SceneTextures,
				SharedResources.FullscreenGeometry, SharedResources.DeferredLighting);
			DeferredLighting::AddLightVolumePass(Graph, Commands, View, SceneTextures,
				SortedLightSet, SharedResources.DeferredLighting);
		}
		View.SceneColorOutput = AddVolumetricCloudPasses(Graph, {
			.View = View, .Commands = Commands, .Cloud = VolumetricCloud,
			.Allocator = SharedResources.RDGAllocator, .Renderer = SharedResources.VolumetricCloudRenderer,
			.Resolved = ResolvedCloud, .Telemetry = Telemetry,
			.Temporal = View.Transaction.Temporal, .ViewState = View.Transaction.ViewState,
			.Density = GraphResources.CloudDensity, .Prepared = Resolved.Scene.VolumetricCloudPasses.Spatial,
			.BaseScene = *BaseSceneOutput, .DebugShadowMap = DebugShadowMap,
			.Extent = SceneTextures.Extent});
		AddSingleLayerWaterPasses(Graph, Commands, View, SharedResources.FullscreenGeometry, SceneTextures.Extent);
		AddSceneColorPasses(Graph, { .Record = GeometryInputs,
			.BaseScene = View.SceneColorOutput,
			.StaticMeshes = SharedResources.StaticMeshRenderer,
			.Resolved = Resolved.Scene, .Telemetry = Telemetry,
			.bDeferredSceneColor = bDeferredSceneColor});
	}

	auto FSceneRenderer::AddOutputPasses(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, FViewInfo& View) -> void
	{
		auto SceneColor = View.SceneColorOutput;
		for (const auto& Extension : Family.GetViewExtensions())
		{
			auto& Color = SceneColor.Color.Texture;
			const auto Next = Extension->PrePostProcessPass_RenderThread(Graph, View, Color, SceneColor.Depth);
			if (Next == Color) continue;
			const auto Desc = Graph.GetTextureDesc(Next);
			requiref(Desc && Desc->Extent == Color->Desc.Extent && Desc->Format == Color->Desc.Format
				&& Desc->Dimension == Color->Desc.Dimension && Desc->NumSamples == Color->Desc.NumSamples
				&& EnumHasAllFlags(Desc->Flags, ETextureCreateFlags::ShaderResource),
				"View extension must return a compatible scene color from this graph");
			Color = Next;
		}
		AddPostProcessPasses(Graph, Commands, { .View = View, .GBufferDebugMode = Family.Options.GBufferDebugMode, .SceneColor = SceneColor,
			.GBuffer = View.GBufferOutput, .IsolatedLighting = View.DeferredOutput.IsolatedLighting,
			.bDisplayIsolatedLighting = Family.Options.GroundTruthAmbientOcclusionDebugMode != EGroundTruthAmbientOcclusionDebugMode::Disabled,
			.FullscreenGeometry = SharedResources.FullscreenGeometry,
			.Telemetry = View.Observation.Telemetry,
			.Output = GetOutputTexture(),
			.Extent = SceneTextures.Extent,
			.bGBufferDebug = View.PipelineState.bGBufferDebug,
			.Extensions = Family.GetViewExtensions(),
			.Draw = std::move(View.Resolved.Scene.PostProcess)});
		AddEditorAssistancePasses(Graph, { .View = View,
			.Prepared = View.Logical.EditorAssistance, .Output = GetOutputTexture(),
			.Renderer = SharedResources.EditorAssistanceRenderer,
			.SceneDepth = SceneTextures.Depth});
	}

	auto FSceneRenderer::CreateSceneTextures(FRDGBuilder& Graph, FSceneTextureExtent Extent) -> FSceneTextures
	{
		const auto Descs = PostProcess::DescribeSceneTargets(Extent.Width, Extent.Height);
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
			FRHITexture* Texture) -> FRDGTextureRef {
			if (!Texture) return {};
			return Graph.RegisterExternalTexture(FTextureRHIRef(Texture), Name,
				ERHIAccess::GraphicsShaderRead,
				ERHIAccess::GraphicsShaderRead);
		};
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
			SharedResources.DefaultTextures.Get_RenderThread(EDefaultTexture::White));
		GraphResources.DefaultShadowDepth = ImportPersistentTexture(
			"Scene.Default.ShadowDepth", SharedResources.DefaultTextures.GetShadowDepth_RenderThread());
	}

} // namespace Durin
