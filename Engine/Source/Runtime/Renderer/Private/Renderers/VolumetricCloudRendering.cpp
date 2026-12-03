#include "Renderers/VolumetricCloudRendering.h"
#include "PipelineStateCache.h"
#include "PSOPrecache.h"
#include "RenderPipelineCreation.h"
#include "RDG/RDG.h"
#include "Renderers/BaseSceneRendering.h"
#include "Renderers/SceneRenderPlan.h"
#include "Renderers/SceneViewPreparation.h"
#include "Renderers/SceneViewState.h"
#include "Renderers/SceneRenderTelemetry.h"
#include "Renderers/RendererRDGAllocator.h"
#include "Renderers/VolumetricCloudRenderer.h"

#include "Renderers/SceneRendererProfiling.h"
#include "Profiling/Profiling.h"
#include "RHICommandList.h"
#include "RenderingThread.h"
#include "Resources/RenderTargetLayouts.h"
#include "Resources/TextureSubresourceRange.h"
#include "SceneView.h"

namespace Durin
{
	#define DURIN_MANAGED_TEXTURE(Field) \
		MakeRDGManagedTextureMetadata<FParameters, decltype(FParameters::Field)>( \
			#Field, offsetof(FParameters, Field), ERHIAccess::GraphicsShaderRead, true, ERHIAccess::GraphicsShaderRead)
	#define DURIN_DEFINE_METADATA(TypeName, ...) \
		auto TypeName::GetRDGParametersMetadata() -> const FRDGParametersMetadata* \
		{ using FParameters = TypeName; static const std::array Members = {__VA_ARGS__}; \
		static const auto Metadata = MakeInlineRDGParametersMetadata<FParameters>( \
			#TypeName, Members); return &Metadata; }
	#define DURIN_GRAPHICS_READ(Field) \
		MakeRDGTextureReadMetadata<FParameters, decltype(FParameters::Field)>( \
			#Field, offsetof(FParameters, Field))
	#define DURIN_COMPUTE_READ(Field) \
		MakeRDGTextureReadMetadata<FParameters, decltype(FParameters::Field), ERDGPassType::Compute>( \
			#Field, offsetof(FParameters, Field))

	DURIN_DEFINE_METADATA(FVolumetricCloudSpatialPassResources,
		DURIN_GRAPHICS_READ(SceneDepth), DURIN_COMPUTE_READ(SceneDepthCompute),
		DURIN_GRAPHICS_READ(CloudBaseDensity),
		DURIN_GRAPHICS_READ(CloudDetailDensity), DURIN_GRAPHICS_READ(CloudWeather),
		DURIN_COMPUTE_READ(CloudBaseDensityCompute),
		DURIN_COMPUTE_READ(CloudDetailDensityCompute),
		DURIN_COMPUTE_READ(CloudWeatherCompute),
		DURIN_MANAGED_TEXTURE(CloudFragmentOutput),
		MakeRDGComputeTextureWriteMetadata<FParameters, decltype(FParameters::CloudComputeOutput)>(
			"CloudComputeOutput", offsetof(FParameters, CloudComputeOutput)));
	DURIN_DEFINE_METADATA(FVolumetricCloudCompositePassResources,
		DURIN_GRAPHICS_READ(SceneColor), DURIN_GRAPHICS_READ(SceneDepth),
		DURIN_GRAPHICS_READ(CloudBaseDensity),
		DURIN_GRAPHICS_READ(CloudDetailDensity), DURIN_GRAPHICS_READ(CloudWeather),
		DURIN_GRAPHICS_READ(CloudShadowVisibility), DURIN_GRAPHICS_READ(CloudFragment),
		DURIN_GRAPHICS_READ(CloudCompute),
		DURIN_MANAGED_TEXTURE(CloudCompositeOutput));

	#define DURIN_VALUE(Field, Type) \
		MakeRDGValueParameterMemberMetadata<FParameters, \
			decltype(FParameters::Field), Type>(#Field, offsetof(FParameters, Field))
	#define DURIN_NESTED(Type) MakeRDGNestedParameterMemberMetadata<FParameters, \
		decltype(FParameters::Resources)>("Resources", offsetof(FParameters, Resources), \
			Type::GetRDGParametersMetadata())
	DURIN_DEFINE_METADATA(FVolumetricCloudSpatialPassParameters,
		DURIN_VALUE(BaseScene, FSceneColorPassResult),
		DURIN_VALUE(Completion, FVolumetricCloudSpatialPassResult),
		DURIN_NESTED(FVolumetricCloudSpatialPassResources));
	DURIN_DEFINE_METADATA(FVolumetricCloudCompositePassParameters,
		DURIN_VALUE(BaseScene, FSceneColorPassResult),
		DURIN_VALUE(Spatial, FVolumetricCloudSpatialPassResult),
		DURIN_VALUE(CloudShadow, FVolumetricCloudShadowPassResult),
		DURIN_VALUE(Completion, FSceneColorPassResult),
		DURIN_NESTED(FVolumetricCloudCompositePassResources));

	#undef DURIN_NESTED
	#undef DURIN_VALUE
	#undef DURIN_COMPUTE_READ
	#undef DURIN_GRAPHICS_READ
	#undef DURIN_DEFINE_METADATA
	#undef DURIN_MANAGED_TEXTURE

	namespace
	{
		using ECloudRoute = FVolumetricCloudRenderer::ERoute;

		struct FVolumetricCloudRecordInputs final
		{
			const FSceneView& View;
			const FPreparedVolumetricCloud* Cloud;
		};

		struct FCloudSpatialGraphOutput final
		{
			TRDGValueHandle<FVolumetricCloudSpatialPassResult> Completion;
			ECloudRoute Route = ECloudRoute::Disabled;
			FRDGTextureHandle Texture;
		};

		auto PrecacheCloudPipeline(const FPSOPrecacheData& Initializer, FName Name = {}) -> bool
		{
			std::shared_ptr<FPipelineState> Pipeline;
			if (Initializer.GetType() == FPSOPrecacheData::EType::Graphics)
				Pipeline = PipelineStateCache::PrecacheGraphicsPipelineState(Initializer.GetGraphicsInitializer(), Name);
			else
				Pipeline = PipelineStateCache::PrecacheComputePipelineState(Initializer.GetComputeInitializer(), Name);
			if (!Pipeline) return false;
			FRenderPipelinePreparationBatch::Add(Pipeline);
			const auto Status = Pipeline->GetState();
			return Status != ERHIPipelineState::Failed && Status != ERHIPipelineState::Canceled;
		}

		auto PrecacheCloudPipelines(std::span<const FPSOPrecacheData> Initializers, FName Name) -> bool
		{
			return std::ranges::all_of(Initializers, [Name](const FPSOPrecacheData& Initializer) {
				return PrecacheCloudPipeline(Initializer, Name);
			});
		}

		struct FCloudSpatialRecorder final
		{
			FRendererRDGAllocator& RDGAllocator;
			FVolumetricCloudRenderer& VolumetricCloudRenderer;
			FRendererQualificationPolicy Qualification;
			FSceneRenderTelemetry& Telemetry;
			const FResolvedVolumetricCloud* ResolvedCloud;
			FSceneViewTemporalContext& TemporalContext;
			FSceneViewState*& ViewState;

			auto RenderVolumetricCloudSpatial_RenderThread(
				FRHICommandListImmediate&, const FVolumetricCloudRecordInputs&,
				const FVolumetricCloudSpatialRenderer::FRouteDecision&,
				const FVolumetricCloudRenderer::FTargets*,
				const FVolumetricCloudRenderer::FComputeTargets*, FRHITexture*,
				FRHITexture*, FRHITexture*, FRHITexture*)
				-> FVolumetricCloudSpatialPassResult;
		};

		struct FCloudCompositeRecorder final
		{
			FRendererRDGAllocator& RDGAllocator;
			FVolumetricCloudRenderer& VolumetricCloudRenderer;
			FSceneRenderTelemetry& Telemetry;
			FSceneViewTemporalContext& TemporalContext;
			FSceneViewState*& ViewState;

			bool bTemporalReady = true;
			bool bFailComposite = false;

			auto RenderVolumetricCloudComposite_RenderThread(
				FRHICommandListImmediate&, const FVolumetricCloudRecordInputs&,
				const FVolumetricCloudSpatialPassResult&,
				const FVolumetricCloudRenderer::FTargets*,
				const FVolumetricCloudRenderer::FComputeTargets*,
				const FVolumetricCloudRenderer::FTargets*, FRHITexture*, FRHITexture*,
				FRHITexture*) -> FSceneColorPassResult;
		};
	} // namespace

	auto DescribeCloudDensityReads(const FCloudDensityInputs& Density, const FRHITexture* BaseDensity,
		const FRHITexture* DetailDensity, const FRHITexture* Weather) -> FCloudDensityReads
	{
		const auto DescribeRead = [](FRDGTextureHandle Handle, const FRHITexture* Texture)
			-> std::optional<FRDGTextureParameter> {
			if (!Handle || !Texture) return std::nullopt;
			return FRDGTextureParameter{Handle, GetFullTextureSubresourceRange(*Texture)};
		};
		return {
			.BaseDensity = DescribeRead(Density.BaseDensity, BaseDensity),
			.DetailDensity = DescribeRead(Density.DetailDensity, DetailDensity),
			.Weather = DescribeRead(Density.Weather, Weather)};
	}

	auto PrepareVolumetricCloudResources_RenderThread(FRHICommandListImmediate& Commands,
		const FVolumetricCloudPreparationInputs& Inputs, FViewResourcePreparation& Demand, FVolumetricCloudRenderer& Renderer,
		FVolumetricCloudShadowRenderer& ShadowRenderer) -> FPreparedVolumetricCloudPasses
	{
		if (!Inputs.bProductionDeferred || !Inputs.Cloud) return {};

		FPreparedVolumetricCloudPasses Prepared;
		const auto& View = Inputs.View;
		const auto& Cloud = *Inputs.Cloud;
		const auto [Width, Height] = Inputs.OutputExtent;
		const auto& Qualification = Inputs.Qualification;
		const bool bAllowCompute = !Qualification.bForceFragmentVolumetricCloud;
		FPSOPrecacheDataArray Initializers;
		auto* RouteInitializers = FRenderPipelinePreparationBatch::ShouldPrecachePipelines() ? &Initializers : nullptr;
		const auto PrecacheRoutePipelines = [&] {
			for (const auto& Initializer : Initializers)
				PrecacheCloudPipeline(Initializer);
			Initializers.clear();
		};
		if (!Inputs.DirectionalLights.empty())
		{
			// Keep a requested shadow's factor-one result when its inputs are unresolved.
			Prepared.Shadow.emplace();
			if (Inputs.Resolved)
				*Prepared.Shadow = ShadowRenderer.PrepareRoute_RenderThread(Commands,
					{.bRequested = true, .Parameters = Cloud.Parameters, .View = &View,
						.Width = Width, .Height = Height}, true, bAllowCompute, RouteInitializers);
			PrecacheRoutePipelines();
		}

		if (!Cloud.Textures.BaseDensity || !Cloud.Textures.DetailDensity) return Prepared;
		auto& Spatial = Prepared.Spatial.emplace();
		const auto Quality = CanonicalizeVolumetricCloudQuality(View.Settings.VolumetricCloud.Quality);
		const auto Policy = FVolumetricCloudSpatialRenderer::ResolveQualityPolicy(Quality);
		Spatial.Extent = FVolumetricCloudSpatialRenderer::CalculateScaledExtent(Width, Height, Policy);
		if (Inputs.Resolved)
			Spatial.Decision = Renderer.PrepareRoute_RenderThread(Commands,
				{.bRequested = true, .Parameters = Cloud.Parameters, .View = &View, .QualityTier = Quality,
					.Width = Spatial.Extent.Width, .Height = Spatial.Extent.Height,
					.OutputWidth = Width, .OutputHeight = Height}, true, bAllowCompute, RouteInitializers);
		PrecacheRoutePipelines();

		FViewResourcePreparation::FBatch Batch(Demand);
		bool bCompositeReady = !Qualification.ApplyPreparationPending(EScenePreparationPending::CloudComposite)
			&& Renderer.EnsureCompositeResources_RenderThread(Commands);
		if (bCompositeReady && Batch.IsPrecaching())
		{
			Renderer.CollectCompositePSOInitializers(Initializers);
			bCompositeReady = PrecacheCloudPipelines(Initializers, "VolumetricCloudCompositePipeline");
			Initializers.clear();
		}
		if (!Batch.Observe(bCompositeReady))
			Spatial.Decision.Route = ECloudRoute::Disabled;
		if (!Policy.IsFullResolution())
		{
			bool bTemporalReady = !Qualification.ApplyPreparationPending(EScenePreparationPending::CloudTemporal)
				&& Renderer.EnsureTemporalResources_RenderThread(Commands);
			if (bTemporalReady && Batch.IsPrecaching())
			{
				Renderer.CollectTemporalPSOInitializers(Initializers);
				bTemporalReady = PrecacheCloudPipelines(Initializers, "VolumetricCloudTemporalPipeline");
			}
			Spatial.bTemporalReady = Batch.Observe(bTemporalReady);
		}
		return Prepared;
	}

	static auto AddCloudSpatialPass(FRDGBuilder& Graph, const FVolumetricCloudPassInputs& Inputs,
		const FCloudDensityReads& DensityReads) -> FCloudSpatialGraphOutput
	{
		if (Inputs.Cloud == nullptr)
		{
			auto& Telemetry = Inputs.Telemetry.View.VolumetricCloud;
			++Telemetry.VolumetricCloudDisabledViews;
			++Telemetry.VolumetricCloudRouteReasons[static_cast<size_t>(
				FVolumetricCloudRenderer::ERouteReason::DisabledOrUnneeded)];
			return {};
		}
		FCloudSpatialRecorder Recorder{Inputs.Allocator, Inputs.Renderer,
			Inputs.Qualification, Inputs.Telemetry,
			Inputs.Resolved, Inputs.Temporal, Inputs.ViewState};
		const FVolumetricCloudRecordInputs RecordInputs{Inputs.View, Inputs.Cloud};
		const auto Prepared = Inputs.Prepared.value_or(FPreparedCloudSpatial{});
		const auto PreparedCloudDecision = Prepared.Decision;
		const auto PreparedCloudRoute = PreparedCloudDecision.Route;
		FRDGTextureHandle SpatialTexture;
		const auto VolumetricCloudSpatialCompletion = Graph.CreateValue<
			FVolumetricCloudSpatialPassResult>("Scene.VolumetricCloudSpatialValue",
				"volumetric-cloud-spatial-result");
		const auto [CloudWidth, CloudHeight] = Prepared.Extent;
		if (PreparedCloudRoute == ECloudRoute::Fragment)
			SpatialTexture = Graph.CreateTexture(
				FRDGTextureDesc{.Texture = FRHITextureCreateDesc::Create2D(
					"VolumetricCloudFragment", CloudWidth, CloudHeight,
					EPixelFormat::RGBA16_FLOAT)
					.SetFlags(ETextureCreateFlags::RenderTargetable
						| ETextureCreateFlags::ShaderResource
						| ETextureCreateFlags::SourceCopy
						| ETextureCreateFlags::CPUReadback)
					.SetClearValue(FClearValueBinding(0.0f, 0.0f, 0.0f, 1.0f)),
					.ObservationTag = static_cast<uint32>(
						ERDGAllocationObservation::VolumetricCloudFragment)},
				"Scene.VolumetricCloud.Fragment");
		else if (PreparedCloudRoute == ECloudRoute::Compute)
			SpatialTexture = Graph.CreateTexture(
				FRDGTextureDesc{.Texture = FRHITextureCreateDesc::Create2D(
					"VolumetricCloudCompute", CloudWidth, CloudHeight,
					EPixelFormat::RGBA16_FLOAT)
					.SetFlags(ETextureCreateFlags::Storage
						| ETextureCreateFlags::ShaderResource
						| ETextureCreateFlags::SourceCopy
						| ETextureCreateFlags::CPUReadback),
					.ObservationTag = static_cast<uint32>(
						ERDGAllocationObservation::VolumetricCloudCompute)},
				"Scene.VolumetricCloud.Compute");
		const bool bCompute = PreparedCloudRoute
			== ECloudRoute::Compute;
		auto Parameters = Graph.AllocParameters<
			FVolumetricCloudSpatialPassParameters>();
		Parameters->BaseScene = {.Value = Inputs.BaseScene.Completion};
		Parameters->Completion = {.Value = VolumetricCloudSpatialCompletion};
		if (bCompute)
		{
			Parameters->Resources.CloudBaseDensityCompute = DensityReads.BaseDensity;
			Parameters->Resources.CloudDetailDensityCompute = DensityReads.DetailDensity;
			Parameters->Resources.CloudWeatherCompute = DensityReads.Weather;
		}
		else
		{
			Parameters->Resources.CloudBaseDensity = DensityReads.BaseDensity;
			Parameters->Resources.CloudDetailDensity = DensityReads.DetailDensity;
			Parameters->Resources.CloudWeather = DensityReads.Weather;
		}
		if (PreparedCloudRoute != ECloudRoute::Disabled)
		{
			FRDGTextureParameter Depth{Inputs.BaseScene.Depth,
				{ERHITextureAspect::Depth, 0, 1, 0, 1}};
			if (bCompute) Parameters->Resources.SceneDepthCompute = Depth;
			else Parameters->Resources.SceneDepth = Depth;
		}
		if (PreparedCloudRoute == ECloudRoute::Fragment)
			Parameters->Resources.CloudFragmentOutput = {
				SpatialTexture,
				{ERHITextureAspect::Color, 0, 1, 0, 1}};
		else if (bCompute)
			Parameters->Resources.CloudComputeOutput = {
				SpatialTexture,
				{ERHITextureAspect::Color, 0, 1, 0, 1}};
		const auto SpatialPass = Graph.AddPass(VolumetricCloudSpatialPassName,
			bCompute ? ERDGPassType::Compute : ERDGPassType::Graphics,
			std::move(Parameters),
			[Recorder, RecordInputs, PreparedCloudDecision,
				PreparedCloudRoute](
				FRHICommandListImmediate& Commands,
				const FVolumetricCloudSpatialPassParameters& PassParameters,
				const FRDGParameterResolver& Resolver) mutable {
				std::optional<FVolumetricCloudRenderer::FTargets> FragmentTargets;
				if (PassParameters.Resources.CloudFragmentOutput)
					FragmentTargets = {.Cloud = Resolver.GetTexture(
						PassParameters.Resources.CloudFragmentOutput)};
				std::optional<FVolumetricCloudRenderer::FComputeTargets> ComputeTargets;
				if (PassParameters.Resources.CloudComputeOutput)
					ComputeTargets = {.Cloud = Resolver.GetTexture(
						PassParameters.Resources.CloudComputeOutput)};
				auto GetCloudInput = [&](const auto& Graphics, const auto& Compute) {
					FRHITexture* Texture = Resolver.GetTexture(Graphics);
					return Texture != nullptr ? Texture : Resolver.GetTexture(Compute);
				};
				const FVolumetricCloudTimingQuerySink TimingSink =
					GetVolumetricCloudTimingQuerySink();
				TScopedRendererGPUTimingQuery Timing(Commands, TimingSink);
				Resolver.WriteValue(PassParameters.Completion) =
					Recorder.RenderVolumetricCloudSpatial_RenderThread(
						Commands,
						RecordInputs, PreparedCloudDecision,
						FragmentTargets ? &*FragmentTargets : nullptr,
						ComputeTargets ? &*ComputeTargets : nullptr,
						GetCloudInput(PassParameters.Resources.CloudBaseDensity,
							PassParameters.Resources.CloudBaseDensityCompute),
						GetCloudInput(PassParameters.Resources.CloudDetailDensity,
							PassParameters.Resources.CloudDetailDensityCompute),
						GetCloudInput(PassParameters.Resources.CloudWeather,
							PassParameters.Resources.CloudWeatherCompute),
					PreparedCloudRoute != ECloudRoute::Disabled
							? GetCloudInput(PassParameters.Resources.SceneDepth,
								PassParameters.Resources.SceneDepthCompute) : nullptr);
				Timing.Commit();
			});
		// Keep route diagnostics when there are no spatial targets.
		if (PreparedCloudRoute == ECloudRoute::Disabled)
			Graph.MarkPassRoot(SpatialPass, "cloud-request-failure-diagnostics");
		return {.Completion = VolumetricCloudSpatialCompletion,
			.Route = PreparedCloudRoute,
			.Texture = SpatialTexture};
	}

	static auto AddCloudCompositePass(FRDGBuilder& Graph, const FVolumetricCloudPassInputs& Inputs,
		const FCloudDensityReads& DensityReads, const FCloudSpatialGraphOutput& Spatial) -> FSceneColorGraphOutput
	{
		if (Spatial.Route == ECloudRoute::Disabled)
			return Inputs.BaseScene;
		const auto [Width, Height] = Inputs.Extent;
		const auto CompositeTexture = Graph.CreateTexture(
			FRDGTextureDesc{.Texture = FRHITextureCreateDesc::Create2D(
				"VolumetricCloudComposite", Width, Height,
				EPixelFormat::RGBA16_FLOAT)
				.SetFlags(ETextureCreateFlags::RenderTargetable
					| ETextureCreateFlags::ShaderResource
					| ETextureCreateFlags::SourceCopy
					| ETextureCreateFlags::CPUReadback)
				.SetClearValue(FClearValueBinding(0.0f, 0.0f, 0.0f, 1.0f)),
				.ObservationTag = static_cast<uint32>(
					ERDGAllocationObservation::VolumetricCloudComposite)},
			"Scene.VolumetricCloud.Composite");
		FCloudCompositeRecorder Recorder{Inputs.Allocator, Inputs.Renderer, Inputs.Telemetry,
			Inputs.Temporal, Inputs.ViewState, Inputs.Prepared->bTemporalReady, Inputs.Qualification.bFailCloudComposite};
		const FVolumetricCloudRecordInputs RecordInputs{Inputs.View, Inputs.Cloud};
		const auto VolumetricCloudCompletion = Graph.CreateValue<
			FSceneColorPassResult>("Scene.VolumetricCloudValue",
				"scene-color-result");
		auto Parameters = Graph.AllocParameters<
			FVolumetricCloudCompositePassParameters>();
		Parameters->BaseScene = {.Value = Inputs.BaseScene.Completion};
		Parameters->Spatial = {.Value = Spatial.Completion};
		if (Inputs.CloudShadow.Completion)
			Parameters->CloudShadow = TRDGValueRead<FVolumetricCloudShadowPassResult>{
				.Value = Inputs.CloudShadow.Completion};
		Parameters->Completion = {.Value = VolumetricCloudCompletion};
		Parameters->Resources.SceneColor = {Inputs.BaseScene.Color.Texture,
			{ERHITextureAspect::Color, 0, 1, 0, 1}};
		Parameters->Resources.SceneDepth = {Inputs.BaseScene.Depth,
			{ERHITextureAspect::Depth, 0, 1, 0, 1}};
		Parameters->Resources.CloudBaseDensity = DensityReads.BaseDensity;
		Parameters->Resources.CloudDetailDensity = DensityReads.DetailDensity;
		Parameters->Resources.CloudWeather = DensityReads.Weather;
		if (Inputs.CloudShadow.Visibility)
			Parameters->Resources.CloudShadowVisibility = {
				Inputs.CloudShadow.Visibility,
				{ERHITextureAspect::Color, 0, 1, 0, 1}};
		if (Spatial.Route == ECloudRoute::Fragment)
			Parameters->Resources.CloudFragment = {
				Spatial.Texture,
				{ERHITextureAspect::Color, 0, 1, 0, 1}};
		else if (Spatial.Route == ECloudRoute::Compute)
			Parameters->Resources.CloudCompute = {
				Spatial.Texture,
				{ERHITextureAspect::Color, 0, 1, 0, 1}};
		Parameters->Resources.CloudCompositeOutput = {
			CompositeTexture,
			{ERHITextureAspect::Color, 0, 1, 0, 1}};
		(void)Graph.AddPass(VolumetricCloudCompositePassName, ERDGPassType::Graphics, std::move(Parameters),
			[Recorder, RecordInputs](
				FRHICommandListImmediate& Commands,
				const FVolumetricCloudCompositePassParameters& PassParameters,
				const FRDGParameterResolver& Resolver) mutable {
				std::optional<FVolumetricCloudRenderer::FTargets> FragmentTargets;
				if (PassParameters.Resources.CloudFragment)
					FragmentTargets = {.Cloud = Resolver.GetTexture(
						PassParameters.Resources.CloudFragment)};
				std::optional<FVolumetricCloudRenderer::FComputeTargets> ComputeTargets;
				if (PassParameters.Resources.CloudCompute)
					ComputeTargets = {.Cloud = Resolver.GetTexture(
						PassParameters.Resources.CloudCompute)};
				std::optional<FVolumetricCloudRenderer::FTargets> CompositeTargets;
				if (PassParameters.Resources.CloudCompositeOutput)
					CompositeTargets = {.Cloud = Resolver.GetTexture(
						PassParameters.Resources.CloudCompositeOutput)};
				const auto* Shadow = Resolver.ReadValue(PassParameters.CloudShadow);
				auto* ShadowVisibility = Shadow && Shadow->IsComplete()
					? Resolver.GetTexture(PassParameters.Resources.CloudShadowVisibility) : nullptr;
				auto& Result = Resolver.WriteValue(PassParameters.Completion);
				Result = Resolver.ReadValue(PassParameters.BaseScene);
				if (!Result.IsSuccess()) return;
				Result = Recorder.RenderVolumetricCloudComposite_RenderThread(
						Commands,
						RecordInputs,
						Resolver.ReadValue(PassParameters.Spatial),
						FragmentTargets ? &*FragmentTargets : nullptr,
						ComputeTargets ? &*ComputeTargets : nullptr,
						CompositeTargets ? &*CompositeTargets : nullptr,
						Resolver.GetTexture(PassParameters.Resources.SceneColor),
						Resolver.GetTexture(PassParameters.Resources.SceneDepth),
						ShadowVisibility);
			});
		auto Output = Inputs.BaseScene;
		Output.Color.Texture = CompositeTexture;
		Output.Completion = VolumetricCloudCompletion;
		return Output;
	}

	auto AddVolumetricCloudPasses(FRDGBuilder& Graph, const FVolumetricCloudPassInputs& Inputs) -> FSceneColorGraphOutput
	{
		const auto DensityReads = Inputs.Cloud && Inputs.Resolved
			? DescribeCloudDensityReads(Inputs.Density, Inputs.Cloud->Textures.BaseDensity,
				Inputs.Cloud->Textures.DetailDensity, Inputs.Resolved->Weather)
			: FCloudDensityReads{};
		const auto Spatial = AddCloudSpatialPass(Graph, Inputs, DensityReads);
		return AddCloudCompositePass(Graph, Inputs, DensityReads, Spatial);
	}

	auto FCloudSpatialRecorder::RenderVolumetricCloudSpatial_RenderThread(
		FRHICommandListImmediate& CommandList,
		const FVolumetricCloudRecordInputs& Inputs,
		const FVolumetricCloudSpatialRenderer::FRouteDecision& PreparedRoute,
		const FVolumetricCloudRenderer::FTargets* FragmentTargets,
		const FVolumetricCloudRenderer::FComputeTargets* ComputeTargets,
		FRHITexture* BaseDensity,
		FRHITexture* DetailDensity,
		FRHITexture* Weather,
		FRHITexture* Depth
	) -> FVolumetricCloudSpatialPassResult
	{
		check(IsInRenderingThread());
		check(!CommandList.IsInsideRenderPass());
		const FSceneView& View = Inputs.View;
		const uint32 Width = Depth != nullptr ? Depth->GetSizeX() : 0;
		const uint32 Height = Depth != nullptr ? Depth->GetSizeY() : 0;
		const FPreparedVolumetricCloud* Cloud = Inputs.Cloud;
		const bool bInputsPresent = Cloud != nullptr && ResolvedCloud != nullptr
									&& BaseDensity != nullptr
									&& DetailDensity != nullptr
									&& Weather != nullptr
									&& ResolvedCloud->DensitySampler != nullptr
									&& Depth != nullptr;
		const auto QualityTier = CanonicalizeVolumetricCloudQuality(
			View.Settings.VolumetricCloud.Quality);
		const auto Quality = FVolumetricCloudSpatialRenderer::ResolveQualityPolicy(
			QualityTier
		);
		const auto CloudExtent = FVolumetricCloudSpatialRenderer::CalculateScaledExtent(
			Width, Height, Quality
		);
		if (!bInputsPresent) FragmentTargets = nullptr;
		if (!bInputsPresent || Qualification.bForceFragmentVolumetricCloud)
			ComputeTargets = nullptr;
		FVolumetricCloudRenderer::FTextureBindings Textures;
		Textures.DensitySampler = ResolvedCloud ? ResolvedCloud->DensitySampler : nullptr;
		Textures.BaseDensity = BaseDensity;
		Textures.DetailDensity = DetailDensity;
		Textures.Weather = Weather;
		Textures.SceneDepth = Depth;
		const FVolumetricCloudRenderer::FRenderResult Result =
			VolumetricCloudRenderer.Render_RenderThread(CommandList, FragmentTargets,
				ComputeTargets, {.bRequested = Cloud != nullptr, .Textures = Textures,
					.Parameters = Cloud != nullptr ? Cloud->Parameters
						: FVolumetricCloudRenderer::FParameters{}, .View = &View,
					.QualityTier = QualityTier,
					.SuccessfulSequence = TemporalContext.SuccessfulSequence,
					.Width = CloudExtent.Width, .Height = CloudExtent.Height,
					.OutputWidth = Width, .OutputHeight = Height},
			{.PreparedRoute = PreparedRoute,
			 .bGraphManagedTextureAccess = true});
		auto& ViewTelemetry = Telemetry.View;
		const auto RouteIndex = static_cast<size_t>(Result.Counters.Reason);
		if (RouteIndex < ViewTelemetry.VolumetricCloud.VolumetricCloudRouteReasons.size())
			++ViewTelemetry.VolumetricCloud.VolumetricCloudRouteReasons[RouteIndex];
		ViewTelemetry.VolumetricCloud.VolumetricCloudDispatches += Result.Counters.Dispatches;
		ViewTelemetry.VolumetricCloud.VolumetricCloudDraws += Result.Counters.Draws;
		ViewTelemetry.VolumetricCloud.VolumetricCloudPrimarySamples += Result.Counters.PrimarySamples;
		ViewTelemetry.VolumetricCloud.VolumetricCloudLightSamples += Result.Counters.LightSamples;
		ViewTelemetry.VolumetricCloud.VolumetricCloudTargetWidth = Result.Counters.TargetWidth;
		ViewTelemetry.VolumetricCloud.VolumetricCloudTargetHeight = Result.Counters.TargetHeight;
		ViewTelemetry.VolumetricCloud.VolumetricCloudOutputWidth = Result.Counters.OutputWidth;
		ViewTelemetry.VolumetricCloud.VolumetricCloudOutputHeight = Result.Counters.OutputHeight;
		ViewTelemetry.VolumetricCloud.VolumetricCloudActiveBytes = Result.Counters.TargetBytes;
		if (Result.Counters.Route == ECloudRoute::Compute)
			++ViewTelemetry.VolumetricCloud.VolumetricCloudComputeViews;
		else if (Result.Counters.Route == ECloudRoute::Fragment)
			++ViewTelemetry.VolumetricCloud.VolumetricCloudFragmentViews;
		else
			++ViewTelemetry.VolumetricCloud.VolumetricCloudDisabledViews;
		return {
			.Status = Result.Cloud != nullptr
				? EScenePassStatus::Complete
				: (Cloud != nullptr ? EScenePassStatus::Failed
					: EScenePassStatus::NotRequested),
			.Route = Result.Counters.Route};
	}

	auto FCloudCompositeRecorder::RenderVolumetricCloudComposite_RenderThread(
		FRHICommandListImmediate& CommandList,
		const FVolumetricCloudRecordInputs& Inputs,
		const FVolumetricCloudSpatialPassResult& Spatial,
		const FVolumetricCloudRenderer::FTargets* FragmentTargets,
		const FVolumetricCloudRenderer::FComputeTargets* ComputeTargets,
		const FVolumetricCloudRenderer::FTargets* CompositeTargets,
		FRHITexture* SceneColor,
		FRHITexture* Depth,
		FRHITexture* VolumetricCloudShadowVisibility
	) -> FSceneColorPassResult
	{
		check(IsInRenderingThread());
		check(!CommandList.IsInsideRenderPass());
		const FSceneView& View = Inputs.View;
		const FPreparedVolumetricCloud* Cloud = Inputs.Cloud;
		const auto QualityTier = CanonicalizeVolumetricCloudQuality(
			View.Settings.VolumetricCloud.Quality);
		auto& ViewTelemetry = Telemetry.View;
		FRHITexture* CurrentCloud = Spatial.Route
				== ECloudRoute::Compute && ComputeTargets
			? ComputeTargets->Cloud.GetReference()
			: (Spatial.Route == ECloudRoute::Fragment
				&& FragmentTargets ? FragmentTargets->Cloud.GetReference() : nullptr);
		const FVolumetricCloudRenderer::FTemporalReconstructionResult Temporal =
			CurrentCloud != nullptr && bTemporalReady ? VolumetricCloudRenderer.ReconstructTemporal_RenderThread(
										  CommandList, {.CurrentCloud = CurrentCloud, .View = &View, .TemporalContext = &TemporalContext, .ViewState = ViewState, .Parameters = Cloud != nullptr ? Cloud->Parameters : FVolumetricCloudRenderer::FParameters{}, .QualityTier = QualityTier, .CloudHistoryKey = Cloud != nullptr ? Cloud->HistoryKey : 0}
									  ) :
									  FVolumetricCloudRenderer::FTemporalReconstructionResult{.Cloud = CurrentCloud};
		ViewTelemetry.VolumetricCloud.VolumetricCloudHistoryBytes = Temporal.HistoryBytes;
		if (Temporal.bCandidatePublished)
			++ViewTelemetry.VolumetricCloud.VolumetricCloudTemporalDraws;
		if (Temporal.bHistoryAccepted)
			++ViewTelemetry.VolumetricCloud.VolumetricCloudHistoryAccepted;
		else if (Temporal.bCandidatePublished)
			++ViewTelemetry.VolumetricCloud.VolumetricCloudHistoryRejected;
		FRHITexture* Composite = !bFailComposite && Temporal.Cloud != nullptr
			&& CompositeTargets != nullptr
			? VolumetricCloudRenderer.Composite_RenderThread(
				CommandList,
				*CompositeTargets,
				SceneColor, Temporal.Cloud, Depth,
				VolumetricCloudShadowVisibility,
				Temporal.bCandidatePublished,
				Temporal.bHistoryAccepted, View) :
			nullptr;
		ViewTelemetry.VolumetricCloud.VolumetricCloudRetainedBytes =
			RDGAllocator.GetObservedRetainedBytes_RenderThread(
				ERDGAllocationObservation::VolumetricCloudFragment)
			+ RDGAllocator.GetObservedRetainedBytes_RenderThread(
				ERDGAllocationObservation::VolumetricCloudCompute)
			+ RDGAllocator.GetObservedRetainedBytes_RenderThread(
				ERDGAllocationObservation::VolumetricCloudComposite);
		if (Composite != nullptr)
		{
			++ViewTelemetry.VolumetricCloud.VolumetricCloudEnabledViews;
			++ViewTelemetry.VolumetricCloud.VolumetricCloudCompositeDraws;
			return {.Result = ERenderViewResult::Success};
		}
		if (CompositeTargets && VolumetricCloudRenderer.CopySceneColor_RenderThread(CommandList, *CompositeTargets, SceneColor))
		{
			++ViewTelemetry.VolumetricCloud.VolumetricCloudFallbackCopies;
			return {.Result = ERenderViewResult::Success};
		}
		return {};
	}
} // namespace Durin
