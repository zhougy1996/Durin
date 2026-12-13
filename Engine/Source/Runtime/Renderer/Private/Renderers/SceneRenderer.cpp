#include "Renderers/SceneRenderer.h"
#include "IRendererModule.h"
#include "SceneViewExtension.h"
#include "Rendering/PrimitiveDrawInterface.h"
#include "Renderers/SceneRenderTelemetry.h"
#include "Resources/RendererResources.h"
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
#include "Renderers/PostProcessPasses.h"
#include "Renderers/SceneColorRendering.h"
#include "Renderers/SceneEnvironment.h"
#include "Renderers/MeshPassProcessor.h"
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

		FWaterPassUniformBufferRef WaterDataUniformBuffer;
		const auto UsesWaterData = [](const FResolvedStaticMeshView& Meshes) {
			return std::ranges::any_of(Meshes.MeshDrawCommandPasses, [](const auto& Pass) {
				return Pass && Pass->UsesWaterData();
			});
		};
		FGBufferFamilyLayout GBufferLayout;
		for (size_t Index = 0; Index < Views.size(); ++Index)
		{
			auto& View = Views[Index];
			auto& Resources = View.Resolved.Scene;
			Resources.SceneUniformBuffer = SceneUniformBuffer;
			if (UsesWaterData(Resources.Receiver.StaticMeshes)
				|| (Resources.DirectionalShadow && std::ranges::any_of(Resources.DirectionalShadow->StaticMeshes, UsesWaterData)))
			{
				if (!WaterDataUniformBuffer.operator->()) WaterDataUniformBuffer = CreateWaterDataUniformBuffer(Graph, Scene);
				Resources.WaterDataUniformBuffer = WaterDataUniformBuffer;
			}
			View.ViewUniformBuffer = CreateViewUniformBuffer(Graph, View, View.Settings.Mode.RenderMode == ERenderMode::Lit);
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
			if (View.SceneResult == ERenderViewResult::Success) AddLightingPasses(Graph, Commands, View);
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
		auto& Lighting = Resolved.Scene.Lighting;
		if (Lighting.LocalBuffer)
		{
			const auto Range = Lighting.GetLocalRange();
			const bool bUpload = Lighting.LocalLightGrid.BufferBytes != 0;
			const auto Buffer = Graph.RegisterExternalBuffer(Lighting.LocalBuffer,
				bUpload ? "Scene.LocalLights" : "Scene.EmptyLocalLights",
				bUpload ? ERHIAccess::None : ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
			if (bUpload)
			{
				Graph.QueueBufferUploadOwned(Buffer, Range.Offset, std::move(Lighting.LocalLightGrid.Upload));
				AddLightGridPass(Graph, Buffer, Lighting);
				Telemetry.View.Lighting.LocalRecordUploadBytes = Lighting.PackedLocalLights.Records.size() * sizeof(FForwardLocalLightUniform);
			}
			Lighting.BasePass.LocalLights = Graph.CreateSRV(Buffer, Range.Offset, Range.Size);
		}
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
				.Renderer = SharedResources.DirectionalShadowRenderer,
				.Resolved = Resolved.Scene});
		const auto AmbientOcclusionOutput =
			AddAmbientOcclusionPasses(Graph, Commands, { .View = View,
				.GBuffer = View.GBufferOutput,
				.Allocator = SharedResources.RDGAllocator,
				.FullscreenGeometry = SharedResources.FullscreenGeometry,
				.Telemetry = Telemetry,
				.Extent = SceneTextures.Extent,
				.Prepared = Resolved.Scene.AmbientOcclusion});
		const auto ContactShadowOutput =
			AddContactShadowVisibilityPasses(Graph, Commands, { .View = View,
				.Shadow = DirectionalShadow,
				.Resolved = Resolved.Scene, .Telemetry = Telemetry,
				.Allocator = SharedResources.RDGAllocator,
				.FullscreenGeometry = SharedResources.FullscreenGeometry,
				.GBuffer = View.GBufferOutput,
				.Extent = SceneTextures.Extent});
		const auto CloudShadowOutput =
			AddVolumetricCloudShadowPasses(Graph, Commands, {
				.Record = {View, VolumetricCloud},
				.GBuffer = View.GBufferOutput,
				.Allocator = SharedResources.RDGAllocator,
				.Renderer = SharedResources.VolumetricCloudShadowRenderer,
				.Resolved = ResolvedCloud, .Telemetry = Telemetry,
				.SceneTextures = SceneTextures,
				.Density = GraphResources.CloudDensity,
				.Prepared = Resolved.Scene.VolumetricCloudPasses.Shadow});
		auto& Lighting = Resolved.Scene.Lighting;
		const auto& Meshes = Resolved.Scene.Receiver.StaticMeshes;
		const bool bMeshLighting = std::ranges::any_of(Meshes.MeshDrawCommandPasses, [](const auto& Pass) {
			return Pass && Pass->UsesBasePassUniformBuffer();
		});
		FSceneEnvironmentInputs SceneEnvironment;
		if (bMeshLighting || bDeferredSceneColor || Logical.Requirements.bIsolatedDeferred || Resolved.Scene.WaterReflection)
			SceneEnvironment = ImportSceneEnvironment(Graph, Meshes.Environment.get(), SharedResources.DefaultTextures);
		auto& BasePass = Lighting.BasePass;
		if (bMeshLighting)
		{
			auto* FallbackSampler = SharedResources.SurfaceMaterials.GetFallbackSampler_RenderThread();
			const auto Sky = CreateDeferredEnvironmentParameters(Graph, SceneEnvironment);
			BasePass.EnvironmentIrradiance = Sky.EnvironmentIrradiance;
			BasePass.EnvironmentPrefiltered = Sky.EnvironmentPrefiltered;
			BasePass.EnvironmentBrdfLut = Sky.EnvironmentBrdfLut;
			BasePass.EnvironmentSampler = Sky.EnvironmentSampler ? Sky.EnvironmentSampler : FallbackSampler;
			const auto Shadow = CreateDeferredShadowParameters(Graph, DirectionalShadowOutput, GraphResources.DefaultShadowArray,
				SharedResources.DirectionalShadowRenderer.GetSampler_RenderThread(), FallbackSampler);
			BasePass.DirectionalShadowTexture = Shadow.Bindings.DirectionalShadowTexture;
			BasePass.DirectionalShadowSampler = Shadow.Bindings.DirectionalShadowSampler;
		}
		// Fullscreen lighting and reflection shaders consume only the constants.
		if (bDeferredSceneColor || Logical.Requirements.bIsolatedDeferred || Resolved.Scene.WaterReflection)
			Lighting.UniformBuffer = Commands.CreateUniformBufferRange(&BasePass.Lighting, sizeof(BasePass.Lighting));

		View.DeferredOutput =
			AddDeferredDirectionalLightingPasses(Graph, Commands, { .View = View,
				.Options = Options, .DirectionalShadow = DirectionalShadowOutput,
				.GBuffer = View.GBufferOutput, .AmbientOcclusion = AmbientOcclusionOutput,
				.ContactShadow = ContactShadowOutput, .CloudShadow = CloudShadowOutput,
				.DirectionalShadowRenderer = SharedResources.DirectionalShadowRenderer,
				.FullscreenGeometry = SharedResources.FullscreenGeometry, .LightingResources = SharedResources.DeferredLighting,
				.Resolved = Resolved.Scene, .Telemetry = Telemetry,
				.DefaultWhite = GraphResources.DefaultWhite,
				.DefaultShadowArray = GraphResources.DefaultShadowArray,
				.Environment = SceneEnvironment,
				.Extent = SceneTextures.Extent,
				.bIsolated = Logical.Requirements.bIsolatedDeferred});
		const FSceneGeometryRecordInputs GeometryInputs{
			View, Environment, PreparedView.Receiver};
		const auto BaseSceneOutput = AddBaseScenePasses(Graph, Commands, { .Record = GeometryInputs,
			.Deferred = View.DeferredOutput, .SceneTextures = SceneTextures,
			.bLoadSceneTextures = FamilyPipelineState.bFamilyOutput,
			.FullscreenGeometry = SharedResources.FullscreenGeometry, .LightingResources = SharedResources.DeferredLighting,
			.StaticMeshes = SharedResources.StaticMeshRenderer,
			.SkyBox = SharedResources.SkydomeMeshPass,
			.Resolved = Resolved.Scene,
			.bDeferredSceneColor = bDeferredSceneColor});
		if (!BaseSceneOutput)
		{
			View.SceneResult = BaseSceneOutput.error();
			return;
		}
		View.SceneColorOutput = AddVolumetricCloudPasses(Graph, {
			.View = View, .Commands = Commands, .Cloud = VolumetricCloud,
			.Allocator = SharedResources.RDGAllocator, .Renderer = SharedResources.VolumetricCloudRenderer,
			.Resolved = ResolvedCloud, .Telemetry = Telemetry,
			.Temporal = View.Transaction.Temporal, .ViewState = View.Transaction.ViewState,
			.Density = GraphResources.CloudDensity, .Prepared = Resolved.Scene.VolumetricCloudPasses.Spatial,
			.BaseScene = *BaseSceneOutput, .CloudShadow = CloudShadowOutput,
			.Extent = SceneTextures.Extent});
		AddSingleLayerWaterPasses(Graph, Commands, View,
			View.SceneColorOutput, Resolved.Scene, SharedResources.FullscreenGeometry,
			SceneEnvironment, SceneTextures.Extent);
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
		GraphResources.DefaultShadowArray = ImportPersistentTexture(
			"Scene.Default.ShadowArray", SharedResources.DefaultTextures.GetArray_RenderThread());
	}

} // namespace Durin
