#include "Renderers/VolumetricCloudRendering.h"
#include "PipelineStateCache.h"
#include "PSOPrecache.h"
#include "RenderPipelineCreation.h"
#include "Renderers/BaseSceneRendering.h"
#include "Renderers/SceneRenderPlan.h"
#include "Renderers/SceneViewPreparation.h"
#include "Renderers/VolumetricCloudRenderer.h"

#include "Renderers/SceneRendererProfiling.h"
#include "RHICommandList.h"
#include "RenderingThread.h"
#include "Resources/TextureSubresourceRange.h"
#include "SceneView.h"

namespace Durin
{
	DEFINE_RDG_PARAMETERS(FVolumetricCloudSpatialPassParameters)
	DEFINE_RDG_PARAMETERS(FCloudTemporalPassParameters)
	DEFINE_RDG_PARAMETERS(FVolumetricCloudCompositePassParameters)

	namespace
	{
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
		Spatial.bCompositeReady = Batch.Observe(bCompositeReady);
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

	auto AddVolumetricCloudPasses(FRDGBuilder& Graph, const FVolumetricCloudPassInputs& Inputs) -> FSceneColorGraphOutput
	{
		auto DensityReads = Inputs.Cloud && Inputs.Resolved
			? DescribeCloudDensityReads(Inputs.Density, Inputs.Cloud->Textures.BaseDensity,
				Inputs.Cloud->Textures.DetailDensity, Inputs.Resolved->Weather)
			: FCloudDensityReads{};
		if (Inputs.Qualification.bOmitCloudSpatialDensity) DensityReads.BaseDensity = {};
		const auto Spatial = Inputs.Renderer.AddSpatialPass(Graph, Inputs, DensityReads);
		if (!Spatial) return Inputs.BaseScene;
		const auto Temporal = Inputs.Renderer.AddTemporalPass(Graph, Inputs, Spatial);
		return Inputs.Renderer.AddCompositePass(Graph, Inputs, Temporal);
	}
} // namespace Durin
