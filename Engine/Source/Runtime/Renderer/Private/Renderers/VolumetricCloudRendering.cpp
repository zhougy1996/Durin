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
	DEFINE_RDG_PARAMETERS(FVolumetricCloudSpatialPassResources)
	DEFINE_RDG_PARAMETERS(FVolumetricCloudSpatialPassParameters)
	DEFINE_RDG_PARAMETERS(FCloudTemporalPassParameters)
	DEFINE_RDG_PARAMETERS(FVolumetricCloudCompositePassResources)
	DEFINE_RDG_PARAMETERS(FVolumetricCloudCompositePassParameters)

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
			FRDGTextureRef Texture = nullptr;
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
			FVolumetricCloudRenderer& VolumetricCloudRenderer;
			FRendererQualificationPolicy Qualification;
			FSceneRenderTelemetry& Telemetry;
			const FResolvedVolumetricCloud* ResolvedCloud;
			FSceneViewTemporalContext& TemporalContext;

			auto RenderVolumetricCloudSpatial_RenderThread(
				FRHICommandListImmediate&, const FVolumetricCloudRecordInputs&,
				const FVolumetricCloudSpatialRenderer::FRouteDecision&,
				const FVolumetricCloudRenderer::FTargets*,
				const FVolumetricCloudRenderer::FComputeTargets*, const FVolumetricCloudRenderer::FTextureBindings&)
				-> FVolumetricCloudSpatialPassResult;
		};

		struct FCloudCompositeRecorder final
		{
			FRendererRDGAllocator& RDGAllocator;
			FVolumetricCloudRenderer& VolumetricCloudRenderer;
			FSceneRenderTelemetry& Telemetry;
			bool bFailComposite = false;

			auto RenderVolumetricCloudComposite_RenderThread(
				FRHICommandListImmediate&, const FSceneView&,
				const FCloudTemporalPassResult&, FPassShaderTexture, const FVolumetricCloudRenderer::FTargets&, FPassShaderTexture, FPassShaderTexture,
				FPassShaderTexture) -> FSceneColorPassResult;
		};
	} // namespace

	auto DescribeCloudDensityReads(const FCloudDensityInputs& Density, const FRHITexture* BaseDensity,
		const FRHITexture* DetailDensity, const FRHITexture* Weather) -> FCloudDensityReads
	{
		const auto DescribeRead = [](FRDGTextureRef Handle, const FRHITexture* Texture)
			-> FRDGTextureParameter {
			if (!Handle || !Texture) return {};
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
		FCloudSpatialRecorder Recorder{Inputs.Renderer, Inputs.Qualification, Inputs.Telemetry, Inputs.Resolved, Inputs.Temporal};
		const FVolumetricCloudRecordInputs RecordInputs{Inputs.View, Inputs.Cloud};
		const auto Prepared = Inputs.Prepared.value_or(FPreparedCloudSpatial{});
		auto PreparedCloudDecision = Prepared.Decision;
		if (PreparedCloudDecision.Route != ECloudRoute::Disabled
			&& (!DensityReads.BaseDensity.Texture || !DensityReads.DetailDensity.Texture || !DensityReads.Weather.Texture
				|| !Inputs.Resolved || !Inputs.Resolved->DensitySampler || !Inputs.BaseScene.Depth))
		{
			PreparedCloudDecision = {ECloudRoute::Disabled, FVolumetricCloudRenderer::ERouteReason::InvalidInputs};
		}
		const auto PreparedCloudRoute = PreparedCloudDecision.Route;
		FRDGTextureRef SpatialTexture = nullptr;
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
			Parameters,
			[Recorder, RecordInputs, PreparedCloudDecision,
				bCompute](
				FRHICommandListImmediate& Commands,
				const FVolumetricCloudSpatialPassParameters& PassParameters,
				const FRDGParameterResolver& Resolver) mutable {
				std::optional<FVolumetricCloudRenderer::FTargets> FragmentTargets;
				if (PassParameters.Resources.CloudFragmentOutput.Texture)
					FragmentTargets = {.Cloud = Resolver.GetColorAttachment(PassParameters.Resources.CloudFragmentOutput).Texture};
				std::optional<FVolumetricCloudRenderer::FComputeTargets> ComputeTargets;
				if (PassParameters.Resources.CloudComputeOutput.Texture)
					ComputeTargets = {.Cloud = Resolver.GetTexture(PassParameters.Resources.CloudComputeOutput),
						.GraphOutput = &PassParameters.Resources.CloudComputeOutput};
				const auto& Resources = PassParameters.Resources;
				const FVolumetricCloudRenderer::FTextureBindings Textures{
					.BaseDensity = FPassShaderTexture::FromPass(bCompute ? Resources.CloudBaseDensityCompute : Resources.CloudBaseDensity),
					.DetailDensity = FPassShaderTexture::FromPass(bCompute ? Resources.CloudDetailDensityCompute : Resources.CloudDetailDensity),
					.Weather = FPassShaderTexture::FromPass(bCompute ? Resources.CloudWeatherCompute : Resources.CloudWeather),
					.SceneDepth = FPassShaderTexture::FromPass(bCompute ? Resources.SceneDepthCompute : Resources.SceneDepth),
					.DensitySampler = Recorder.ResolvedCloud ? Recorder.ResolvedCloud->DensitySampler : nullptr};
				const FVolumetricCloudTimingQuerySink TimingSink =
					GetVolumetricCloudTimingQuerySink();
				TScopedRendererGPUTimingQuery Timing(Commands, TimingSink);
				Resolver.WriteValue(PassParameters.Completion) =
					Recorder.RenderVolumetricCloudSpatial_RenderThread(
						Commands,
						RecordInputs, PreparedCloudDecision,
						FragmentTargets ? &*FragmentTargets : nullptr,
						ComputeTargets ? &*ComputeTargets : nullptr,
						Textures);
				Timing.Commit();
			});
		// Keep route diagnostics when there are no spatial targets.
		if (PreparedCloudRoute == ECloudRoute::Disabled)
			Graph.MarkPassRoot(SpatialPass, "cloud-request-failure-diagnostics");
		return {.Completion = VolumetricCloudSpatialCompletion,
			.Route = PreparedCloudRoute,
			.Texture = SpatialTexture};
	}

	struct FCloudTemporalGraphOutput
	{
		TRDGValueHandle<FCloudTemporalPassResult> Completion;
		FRDGTextureRef History = nullptr;
	};

	static auto AddCloudTemporalPass(FRDGBuilder& Graph, const FVolumetricCloudPassInputs& Inputs,
		const FCloudSpatialGraphOutput& Spatial) -> FCloudTemporalGraphOutput
	{
		const FRHITextureSubresourceRange Range{ERHITextureAspect::Color, 0, 1, 0, 1};
		const auto Quality = CanonicalizeVolumetricCloudQuality(Inputs.View.Settings.VolumetricCloud.Quality);
		const auto Policy = FVolumetricCloudSpatialRenderer::ResolveQualityPolicy(Quality);
		const auto Key = Inputs.Cloud ? Inputs.Cloud->HistoryKey : 0;
		const bool bReady = Inputs.Prepared->bTemporalReady && Inputs.ViewState;
		const auto Completion = Graph.CreateValue<FCloudTemporalPassResult>("Scene.CloudTemporalResult", "cloud-temporal-result");
		auto Parameters = Graph.AllocParameters<FCloudTemporalPassParameters>();
		Parameters->BaseScene = {Inputs.BaseScene.Completion};
		Parameters->Spatial = {Spatial.Completion};
		Parameters->Completion = {Completion};
		Parameters->CurrentCloud = {Spatial.Texture, Range};
		FRDGTextureRef Candidate = nullptr;
		if (bReady && !Policy.IsFullResolution() && Policy.HistoryWeight > 0.0f)
		{
			const auto& History = Inputs.ViewState->GetVolumetricCloudHistory();
			const auto [Width, Height] = Inputs.Prepared->Extent;
			if (Inputs.Temporal.bHistoryValid && History.CanReproject(
				FVolumetricCloudSpatialRenderer::CalculatePolicyKey(Quality), Key, Width, Height))
				Parameters->PreviousCloud = {Graph.RegisterExternalTexture(History.CommittedTexture, "Scene.CloudPreviousHistory",
					ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead), Range};
			const auto Target = FVolumetricCloudRenderer::PrepareHistoryCandidate(History.SpareTexture, Width, Height);
			if (Target)
			{
				Candidate = Graph.RegisterExternalTexture(Target, "Scene.CloudHistoryCandidate",
					Target == History.SpareTexture ? ERHIAccess::GraphicsShaderRead : ERHIAccess::Discard, ERHIAccess::GraphicsShaderRead);
				Parameters->Candidate = {Candidate, Range};
			}
		}
		const auto TemporalPass = Graph.AddPass(VolumetricCloudTemporalPassName, ERDGPassType::Graphics, Parameters,
			[&Renderer = Inputs.Renderer, &View = Inputs.View, &Telemetry = Inputs.Telemetry.View.VolumetricCloud,
			 &Context = Inputs.Temporal, State = Inputs.ViewState, Cloud = Inputs.Cloud, Quality, Key, bReady, Route = Spatial.Route]
			(FRHICommandListImmediate& Commands, const FCloudTemporalPassParameters& P, const FRDGParameterResolver& Resolver) {
				auto& Result = Resolver.WriteValue(P.Completion);
				if (!Resolver.ReadValue(P.BaseScene).IsSuccess()) return;
				const auto& SpatialResult = Resolver.ReadValue(P.Spatial);
				Result.bSpatialValid = SpatialResult.Status == EScenePassStatus::Complete && SpatialResult.Route == Route;
				Telemetry.VolumetricCloudHistoryBytes = 0;
				if (!Result.bSpatialValid || !bReady) return;
				const FVolumetricCloudRenderer::FTemporalPassTargets Targets{
					.Candidate = P.Candidate.Texture ? Resolver.GetColorAttachment(P.Candidate).Texture : nullptr,
					.PreviousCloud = FPassShaderTexture::FromPass(P.PreviousCloud)};
				const auto Temporal = Renderer.ReconstructTemporal_RenderThread(Commands, {
					.CurrentCloud = FPassShaderTexture::FromPass(P.CurrentCloud), .View = &View, .TemporalContext = &Context,
					.ViewState = State, .Parameters = Cloud ? Cloud->Parameters : FVolumetricCloudRenderer::FParameters{},
					.QualityTier = Quality, .CloudHistoryKey = Key, .GraphTargets = &Targets});
				Result.bUseHistoryOutput = Targets.Candidate && Temporal.Cloud.External == Targets.Candidate.GetReference();
				Result.bCandidatePublished = Temporal.bCandidatePublished;
				Result.bHistoryAccepted = Temporal.bHistoryAccepted;
				Telemetry.VolumetricCloudHistoryBytes = Temporal.HistoryBytes;
				if (Temporal.bCandidatePublished) ++Telemetry.VolumetricCloudTemporalDraws;
				if (Temporal.bHistoryAccepted) ++Telemetry.VolumetricCloudHistoryAccepted;
				else if (Temporal.bCandidatePublished) ++Telemetry.VolumetricCloudHistoryRejected;
			});
		// History is committed by reconstruction even if the view bypasses composite.
		if (Candidate || (bReady && (Policy.IsFullResolution() || Policy.HistoryWeight <= 0.0f)))
			Graph.MarkPassRoot(TemporalPass, "cloud-view-history");
		return {Completion, Candidate};
	}

	static auto AddCloudCompositePass(FRDGBuilder& Graph, const FVolumetricCloudPassInputs& Inputs,
		const FCloudSpatialGraphOutput& Spatial) -> FSceneColorGraphOutput
	{
		if (Spatial.Route == ECloudRoute::Disabled)
			return Inputs.BaseScene;
		const bool bCanComposite = Inputs.BaseScene.Color.Texture && Inputs.View.ViewRect.Width
			&& Inputs.View.ViewRect.Height && !Inputs.Qualification.bFailCloudComposite;
		if (!bCanComposite && !(Inputs.Prepared->bTemporalReady && Inputs.ViewState))
			return Inputs.BaseScene;
		const auto Temporal = AddCloudTemporalPass(Graph, Inputs, Spatial);
		if (!bCanComposite) return Inputs.BaseScene;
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
			Inputs.Qualification.bFailCloudCompositeRecording};
		const auto VolumetricCloudCompletion = Graph.CreateValue<
			FSceneColorPassResult>("Scene.VolumetricCloudValue",
				"scene-color-result");
		auto Parameters = Graph.AllocParameters<
			FVolumetricCloudCompositePassParameters>();
		Parameters->BaseScene = {.Value = Inputs.BaseScene.Completion};
		Parameters->Temporal = {.Value = Temporal.Completion};
		Parameters->Resources.HistoryOutput = {Temporal.History, {ERHITextureAspect::Color, 0, 1, 0, 1}};
		Parameters->Completion = {.Value = VolumetricCloudCompletion};
		Parameters->Resources.SceneColor = {Inputs.BaseScene.Color.Texture,
			{ERHITextureAspect::Color, 0, 1, 0, 1}};
		Parameters->Resources.SceneDepth = {Inputs.BaseScene.Depth,
			{ERHITextureAspect::Depth, 0, 1, 0, 1}};
		if (Inputs.CloudShadow.Visibility)
		{
			Parameters->Resources.CloudShadowVisibility = {
				Inputs.CloudShadow.Visibility,
				{ERHITextureAspect::Color, 0, 1, 0, 1}};
		}
		Parameters->Resources.SpatialCloud = {Spatial.Texture, {ERHITextureAspect::Color, 0, 1, 0, 1}};
		Parameters->Resources.CloudCompositeOutput = {
			CompositeTexture,
			{ERHITextureAspect::Color, 0, 1, 0, 1}};
		(void)Graph.AddPass(VolumetricCloudCompositePassName, ERDGPassType::Graphics, Parameters,
			[Recorder, &View = Inputs.View](
				FRHICommandListImmediate& Commands,
				const FVolumetricCloudCompositePassParameters& PassParameters,
				const FRDGParameterResolver& Resolver) mutable {
				auto& Result = Resolver.WriteValue(PassParameters.Completion);
				Result = Resolver.ReadValue(PassParameters.BaseScene);
				if (!Result.IsSuccess()) return;
				const auto& Resources = PassParameters.Resources;
				const auto& TemporalResult = Resolver.ReadValue(PassParameters.Temporal);
				const FVolumetricCloudRenderer::FTargets Targets{Resolver.GetColorAttachment(Resources.CloudCompositeOutput).Texture};
				Result = Recorder.RenderVolumetricCloudComposite_RenderThread(Commands, View, TemporalResult,
					TemporalResult.bSpatialValid ? FPassShaderTexture::FromPass(TemporalResult.bUseHistoryOutput
						? Resources.HistoryOutput : Resources.SpatialCloud) : FPassShaderTexture{},
					Targets, FPassShaderTexture::FromPass(Resources.SceneColor), FPassShaderTexture::FromPass(Resources.SceneDepth),
					FPassShaderTexture::FromPass(Resources.CloudShadowVisibility));
			});
		auto Output = Inputs.BaseScene;
		Output.Color.Texture = CompositeTexture;
		Output.Completion = VolumetricCloudCompletion;
		return Output;
	}

	auto AddVolumetricCloudPasses(FRDGBuilder& Graph, const FVolumetricCloudPassInputs& Inputs) -> FSceneColorGraphOutput
	{
		auto DensityReads = Inputs.Cloud && Inputs.Resolved
			? DescribeCloudDensityReads(Inputs.Density, Inputs.Cloud->Textures.BaseDensity,
				Inputs.Cloud->Textures.DetailDensity, Inputs.Resolved->Weather)
			: FCloudDensityReads{};
		if (Inputs.Qualification.bOmitCloudSpatialDensity) DensityReads.BaseDensity = {};
		const auto Spatial = AddCloudSpatialPass(Graph, Inputs, DensityReads);
		return AddCloudCompositePass(Graph, Inputs, Spatial);
	}

	auto FCloudSpatialRecorder::RenderVolumetricCloudSpatial_RenderThread(
		FRHICommandListImmediate& CommandList,
		const FVolumetricCloudRecordInputs& Inputs,
		const FVolumetricCloudSpatialRenderer::FRouteDecision& PreparedRoute,
		const FVolumetricCloudRenderer::FTargets* FragmentTargets,
		const FVolumetricCloudRenderer::FComputeTargets* ComputeTargets,
		const FVolumetricCloudRenderer::FTextureBindings& Textures
	) -> FVolumetricCloudSpatialPassResult
	{
		check(IsInRenderingThread());
		check(!CommandList.IsInsideRenderPass());
		const FSceneView& View = Inputs.View;
		const auto DepthExtent = Textures.SceneDepth.GetExtent();
		const uint32 Width = DepthExtent.x;
		const uint32 Height = DepthExtent.y;
		const FPreparedVolumetricCloud* Cloud = Inputs.Cloud;
		const bool bInputsPresent = Cloud && Textures.HasRequiredInputs() && Textures.Weather;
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
		const FVolumetricCloudRenderer::FRenderResult Result =
			VolumetricCloudRenderer.Render_RenderThread(CommandList, FragmentTargets,
				ComputeTargets, {.bRequested = Cloud != nullptr, .Textures = Textures,
					.Parameters = Cloud != nullptr ? Cloud->Parameters
						: FVolumetricCloudRenderer::FParameters{}, .View = &View,
					.QualityTier = QualityTier,
					.SuccessfulSequence = TemporalContext.SuccessfulSequence,
					.Width = CloudExtent.Width, .Height = CloudExtent.Height,
					.OutputWidth = Width, .OutputHeight = Height},
			{.PreparedRoute = PreparedRoute});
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
		const FSceneView& View,
		const FCloudTemporalPassResult& Temporal,
		FPassShaderTexture Cloud,
		const FVolumetricCloudRenderer::FTargets& CompositeTargets,
		FPassShaderTexture SceneColor,
		FPassShaderTexture Depth,
		FPassShaderTexture VolumetricCloudShadowVisibility
	) -> FSceneColorPassResult
	{
		check(IsInRenderingThread());
		check(!CommandList.IsInsideRenderPass());
		auto& ViewTelemetry = Telemetry.View;
		FRHITexture* Composite = !bFailComposite && Cloud
			? VolumetricCloudRenderer.Composite_RenderThread(
				CommandList,
				CompositeTargets,
				SceneColor, Cloud, Depth,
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
		if (VolumetricCloudRenderer.CopySceneColor_RenderThread(CommandList, CompositeTargets, SceneColor))
		{
			++ViewTelemetry.VolumetricCloud.VolumetricCloudFallbackCopies;
			return {.Result = ERenderViewResult::Success};
		}
		return {};
	}
} // namespace Durin
