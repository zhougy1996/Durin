#include "Renderers/SceneRenderer.h"
#include "IRendererModule.h"
#include "SceneViewExtension.h"
#include "Rendering/PrimitiveDrawInterface.h"
#include "Resources/RendererResources.h"
#include "Renderers/SceneViewState.h"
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
#include "Renderers/InstanceCulling.h"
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
			const std::span Views(Family.GetViews());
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
		FamilyPipelineState(BuildFamilyPipelineState(InFamily, InOutput)),
		GPUSceneDynamicContext(Scene ? Scene->GPUScene : nullptr), Views(InFamily.GetViews().size())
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
		const uint64 AttributeRanges = GPUSceneDynamicContext.GetAttributeUploadRanges();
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

	auto FSceneRenderer::Render(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, FInstanceCullingManager& InstanceCullingManager,
		FInstanceCullingCapture* Capture) -> bool
	{
		if (!FamilyPipelineState.SceneColorRoute) return false;
		const auto AuthoringSink = RendererSamples::SceneGraphAuthoring.Get();
		const uint64 AuthoringStarted = AuthoringSink ? FTime::Nanoseconds() : 0;
		check(!OutputTexture);
		ConfigureGraph(Graph);
		SceneTextures = CreateSceneTextures(Graph, {Output.GetSizeX(), Output.GetSizeY()});
		if (FamilyPipelineState.bFamilyOutput && !PostProcess::AddFamilyClearPass(Graph, Commands, SharedResources.FullscreenGeometry, Views, SceneTextures.Color, SceneTextures.Depth))
			return false;
		OutputTexture = Graph.RegisterExternalTexture(FTextureRHIRef(&Output), "Scene.Output",
			FamilyPipelineState.bFamilyOutput ? ERHIAccess::Tracked : ERHIAccess::Discard,
			FamilyPipelineState.bPresentOutput ? ERHIAccess::Present : ERHIAccess::GraphicsShaderRead);

		const auto& Extensions = Family.GetViewExtensions();
		for (const auto& Extension : Extensions) Extension->PreRenderViewFamily_RenderThread(Graph, Family);

		const auto WaterData = SharedResources.GetWaterData(Graph, Scene);
		for (auto& View : Views)
		{
			View.ViewUniformBuffer = CreateViewUniformBuffer(Graph, View, EMaterialViewMode::Scene, WaterData);
			if (!View.ViewUniformBuffer.operator->()) return false;
		}
		if (FamilyPipelineState.UsesDeferredSceneColor())
		{
			if (FamilyPipelineState.bFamilyOutput) Graph.SetNameScope({});
			SceneTextures.GBuffer = CreateGBufferTextures(Graph, SceneTextures.Extent);
		}

		const auto CaptureForView = [Capture](size_t Index) { return Index == 0 ? Capture : nullptr; };
		const auto SetViewScope = [&](size_t Index) {
			if (FamilyPipelineState.bFamilyOutput) Graph.SetNameScope(std::format("View[{}]", Index));
			Graph.SetDrawCounter(Views[Index].DrawCounter);
		};

		InstanceCullingManager.BeginDeferredCulling(Family.Options.bEnableAsyncCompute);
		for (size_t Index = 0; Index < Views.size(); ++Index)
		{
			auto& View = Views[Index];
			SetViewScope(Index);
			for (const auto& Extension : Extensions) Extension->PreRenderView_RenderThread(Graph, View);
			if (!AddLightGridPass(Graph, View, SortedLights)) return false;
			AddBasePasses(Graph, Commands, Index, CaptureForView(Index));
			if (View.GBufferOutput.Textures)
				for (const auto& Extension : Extensions)
					Extension->PostRenderBasePass_RenderThread(Graph, View, View.GBufferOutput);
			if (FamilyPipelineState.UsesDeferredSceneColor() && !View.GBufferOutput.Textures)
				View.SceneResult = ERenderViewResult::RendererResourcesUnavailable;
		}

		if (FamilyPipelineState.bFamilyOutput) Graph.SetNameScope({});
		InstanceCullingManager.BeginDeferredCulling(Family.Options.bEnableAsyncCompute);
		for (size_t Index = 0; Index < Views.size(); ++Index)
		{
			auto& View = Views[Index];
			SetViewScope(Index);
			if (View.SceneResult != ERenderViewResult::Success) continue;
			if (!AddLightingPasses(Graph, Commands, View, SortedLights, CaptureForView(Index))) return false;
		}

		for (size_t Index = 0; Index < Views.size(); ++Index)
		{
			SetViewScope(Index);
			auto& View = Views[Index];
			if (View.SceneResult != ERenderViewResult::Success) continue;
			if (!AddOutputPasses(Graph, Commands, View, static_cast<uint32>(Index))) return false;
			for (const auto& Extension : Extensions) Extension->PostRenderView_RenderThread(Graph, View, OutputTexture);
		}
		Graph.SetDrawCounter(nullptr);
		if (FamilyPipelineState.bFamilyOutput) Graph.SetNameScope({});
		for (const auto& Extension : Extensions) Extension->PostRenderViewFamily_RenderThread(Graph, Family, OutputTexture);
		if (AuthoringSink) AuthoringSink(FTime::Nanoseconds() - AuthoringStarted);
		return true;
	}

	auto FSceneRenderer::AddBasePasses(FRDGBuilder& Graph, FRHICommandListImmediate& Commands,
		size_t ViewIndex, FInstanceCullingCapture* Capture) -> void
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.ComposeBasePass");
		auto& View = Views[ViewIndex];
		FGBufferFeedback* Feedback = nullptr;
		if (SceneTextures.GBuffer && (View.Visibility.PendingTests || Capture))
		{
			Feedback = Graph.AllocObject<FGBufferFeedback>();
			Feedback->Capture = Capture;
		}
		View.GBufferOutput = AddGBufferPasses(Graph, { .View = View, .ViewUniform = View.GetShaderParameters(),
			.SceneUniform = SceneUniforms.GetBuffer(Graph),
			.MeshPasses = View.MeshPasses,
			.SceneTextures = SceneTextures, .bLoadSceneTextures = FamilyPipelineState.bFamilyOutput,
			.bLoadColors = ViewIndex != 0, .Feedback = Feedback});
		if (Feedback && View.Visibility.PendingTests && View.ViewState)
			View.ViewState->HZBOcclusionTester.Submit(Graph, Commands, View.GBufferOutput,
				*Feedback, std::move(View.Visibility.PendingTests));
	}

	auto FSceneRenderer::AddLightingPasses(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, FViewInfo& View,
		const FSortedLightSetSceneInfo& SortedLightSet, FInstanceCullingCapture* Capture) -> bool
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.ComposeLighting");
		const bool bDeferredSceneColor = FamilyPipelineState.UsesDeferredSceneColor();
		const auto SceneUniform = SceneUniforms.GetBuffer(Graph);
		auto& Geometry = SharedResources.FullscreenGeometry;
		FDeferredDirectionalLightingPassResources PassLighting;
		if (bDeferredSceneColor) PassLighting.Reflections = Reflections.get();
		for (auto& Shadow : View.DirectionalShadows)
		{
			if (!Shadow.HasAtlas()) continue;
			const auto Depth = AddDirectionalShadowPasses(Graph, {.View = View.GetShaderParameters(),
				.Shadow = Shadow, .SceneUniformBuffer = SceneUniform});
			if (!Depth) return false;
			auto& Bindings = PassLighting.DirectionalVisibility[Shadow.Light];
			Bindings.Shadow = CreateDeferredShadowParameters(Graph, Depth, Shadow.Target.Sampler.GetReference());
			if (bDeferredSceneColor)
			{
				const auto Lighting = BuildViewLightingUniform(View, Shadow);
				Bindings.Lighting = Commands.CreateUniformBufferRange(&Lighting, sizeof(Lighting));
			}
		}
		FAmbientOcclusionGraphOutput AmbientOcclusionOutput;
		std::optional<FVolumetricCloudView> Cloud;
		if (bDeferredSceneColor)
		{
			if (!DeferredLighting::PrepareResources(Commands, Geometry, SharedResources.DeferredLighting,
				View.NumStandardDeferredLights() != 0)) return false;
			AmbientOcclusionOutput = AddAmbientOcclusionPasses(Graph, Commands, {
				.View = View, .GBuffer = View.GBufferOutput,
				.FullscreenGeometry = Geometry, .Extent = SceneTextures.Extent});
			std::shared_ptr<const FPreparedContactShadow> ContactShadow;
			for (const auto& Shadow : View.DirectionalShadows)
			{
				if (!Shadow.HasAtlas() || Shadow.ContactShadowLength <= 0.0f) continue;
				if (!ContactShadow)
				{
					ContactShadow = PrepareContactShadow_RenderThread(Commands, Geometry, View, SceneTextures.Extent);
					if (!ContactShadow) break;
				}
				const auto Contact = AddContactShadowVisibilityPasses(Graph, Commands, {
					.View = View, .Shadow = Shadow, .Prepared = ContactShadow, .ExecutionRoute = View.ContactShadowRoute,
					.FullscreenGeometry = Geometry,
					.GBuffer = View.GBufferOutput, .Extent = SceneTextures.Extent});
				if (Contact.Visibility)
					PassLighting.DirectionalVisibility[Shadow.Light].Contact = Graph.CreateSRV(Contact.Visibility,
						{ERHITextureAspect::Color, 0, 1, 0, 1});
			}
			Cloud = PrepareVolumetricCloudView(Commands, *Scene, View, SharedResources,
				SceneTextures.Extent, Family.Options.bAllowVolumetricCloudCompute);
		}
		const auto Density = Cloud ? Cloud->ImportDensity(Graph) : FCloudDensityReads{};
		FRDGTextureRef DebugShadowMap = nullptr;
		if (Cloud && Cloud->Shadow)
		{
			for (const auto* Light : View.AtmosphereLights)
			{
				if (!FViewInfo::CastsCloudShadow(Light)) continue;
				const auto Output = AddVolumetricCloudShadowPasses(Graph, Commands, {
					.View = View, .Cloud = *Cloud, .LightDirection = -FVector3f(Light->GetData().Direction),
					.Allocator = SharedResources.RDGAllocator,
					.Renderer = SharedResources.VolumetricCloudShadowRenderer,
					.Statistics = View.CloudStatistics, .Density = Density});
				if (!Output.Visibility) continue;
				auto& Bindings = PassLighting.DirectionalVisibility[Light];
				Bindings.CloudProjection = Output.Projection;
				Bindings.Cloud = Graph.CreateSRV(Output.Visibility,
					{ERHITextureAspect::Color, 0, 1, 0, 1});
				if (!DebugShadowMap) DebugShadowMap = Output.Visibility;
			}
		}
		TRDGUniformBufferRef<FBasePassUniformParameters> BasePass;
		if (!SetupSharedBasePassParameters(Graph, Commands, View, PassLighting, BasePass))
		{
			View.SceneResult = ERenderViewResult::RendererResourcesUnavailable;
			return true;
		}
		// A failed view must not leave partial scene color passes in the family graph.
		if (bDeferredSceneColor)
		{
			SetupDeferredLightingInputs(Graph, View, AmbientOcclusionOutput, SharedResources, PassLighting);
			if (!DeferredLighting::HasValidLightingInputs(View, SceneTextures, PassLighting))
			{
				View.SceneResult = ERenderViewResult::RendererResourcesUnavailable;
				return true;
			}
			View.AmbientOcclusion = PassLighting.Composition.GroundTruthAmbientOcclusionResolved->Texture;
		}
		View.SceneColorTiming.Setup(bDeferredSceneColor);
		const auto ViewUniform = View.GetShaderParameters();
		const auto BaseSceneOutput = AddBaseScenePass(Graph, { .View = View, .ViewUniform = ViewUniform,
			.SceneUniform = SceneUniform, .BasePass = BasePass, .Timing = View.SceneColorTiming,
			.SceneTextures = SceneTextures, .bLoadSceneTextures = FamilyPipelineState.bFamilyOutput,
			.StaticMeshes = SharedResources.StaticMeshRenderer,
			.MeshPasses = View.MeshPasses,
			.bDeferredSceneColor = bDeferredSceneColor, .Capture = Capture});
		if (!BaseSceneOutput)
		{
			View.SceneResult = BaseSceneOutput.error();
			return true;
		}
		if (!bDeferredSceneColor)
		{
			View.SceneColorOutput = *BaseSceneOutput;
			return true;
		}
		DeferredLighting::AddFullscreenLightingPass(Graph, Commands, View, SceneTextures,
			Geometry, SharedResources.DeferredLighting, PassLighting);
		DeferredLighting::AddLightVolumePass(Graph, Commands, View, SceneTextures,
			SortedLightSet, SharedResources.DeferredLighting, PassLighting.Composition.GBuffer);
		View.SceneColorOutput = AddVolumetricCloudPasses(Graph, {
			.View = View, .Commands = Commands, .Cloud = Cloud ? &*Cloud : nullptr,
			.Allocator = SharedResources.RDGAllocator, .Renderer = SharedResources.VolumetricCloudRenderer,
			.Statistics = View.CloudStatistics, .Temporal = View.CloudTemporal, .ViewState = View.ViewState,
			.Density = Density, .BaseScene = *BaseSceneOutput, .DebugShadowMap = DebugShadowMap,
			.Extent = SceneTextures.Extent});
		if (!AddSingleLayerWaterPasses(Graph, Commands, Geometry, {
			.View = View, .ViewUniform = ViewUniform, .SceneUniform = SceneUniform, .BasePass = BasePass,
			.MeshPasses = View.MeshPasses, .SceneColor = View.SceneColorOutput, .Extent = SceneTextures.Extent,
			.bEnableReflections = Family.Options.bEnableWaterReflections && SkyLighting,
			.Lighting = PassLighting.Composition.Lighting})) return false;
		return AddSceneColorPasses(Graph, { .View = View, .ViewUniform = ViewUniform,
			.SceneUniform = SceneUniform, .BasePass = BasePass, .BaseScene = View.SceneColorOutput,
			.StaticMeshes = SharedResources.StaticMeshRenderer, .MeshPasses = View.MeshPasses});
	}

	auto FSceneRenderer::AddOutputPasses(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, FViewInfo& View, uint32 ViewIndex) -> bool
	{
		const auto Load = ViewIndex ? EPostProcessOutputLoad::Load
			: FamilyPipelineState.bFamilyOutput ? EPostProcessOutputLoad::ClearFamily : EPostProcessOutputLoad::ClearView;
		FPreparedPostProcess Draw;
		if (!PostProcess::Prepare(Commands, SharedResources.FullscreenGeometry, SharedResources.PostProcess,
			View, Scene, Output.GetFormat(), Load, Draw)) return false;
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
		AddPostProcessPasses(Graph, Commands, { .View = View, .SceneColor = SceneColor,
			.GBuffer = View.GBufferOutput, .AmbientOcclusion = View.AmbientOcclusion,
			.FullscreenGeometry = SharedResources.FullscreenGeometry,
			.Output = OutputTexture,
			.Extensions = Family.GetViewExtensions(),
			.ViewIndex = ViewIndex, .Draw = std::move(Draw)});
		AddEditorAssistancePasses(Graph, Commands, { .View = View, .Output = OutputTexture,
			.Renderer = SharedResources.EditorAssistanceRenderer,
			.SceneDepth = SceneTextures.Depth});
		return true;
	}

	auto FSceneRenderer::CreateSceneTextures(FRDGBuilder& Graph, FSceneTextureExtent Extent) -> FSceneTextures
	{
		const auto Descs = PostProcess::DescribeSceneTargets(Extent.Width, Extent.Height);
		const auto Tag = static_cast<uint32>(ERDGAllocationObservation::Scene);
		return {.Extent = Extent, .Color = Graph.CreateTexture({.Texture = Descs[0], .ObservationTag = Tag}, "Scene.Color"),
			.Depth = Graph.CreateTexture({.Texture = Descs[1], .ObservationTag = Tag}, "Scene.Depth")};
	}

} // namespace Durin
