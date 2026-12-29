#include "Renderers/VolumetricCloudRendering.h"
#include "Renderers/BaseSceneRendering.h"
#include "Renderers/ViewInfo.h"
#include "Renderers/VolumetricCloudScenePreparation.h"
#include "Resources/RendererResources.h"
#include "RHITextureReference.h"
#include "Scene.h"
#include "RDG/RDG.h"
#include "Renderers/SceneViewPreparation.h"
#include "Renderers/VolumetricCloudRenderer.h"

#include "DynamicRHI.h"
#include "RHICommandList.h"
#include "RenderingThread.h"
#include "Resources/TextureSubresourceRange.h"
#include "SceneView.h"

namespace Durin
{
	auto FVolumetricCloudView::ImportDensity(FRDGBuilder& Graph) const -> FCloudDensityReads
	{
		auto Import = [&](FRHITexture* Texture, std::string_view Name) -> FRDGTextureParameter {
			if (!Texture) return {};
			const auto Handle = Graph.RegisterExternalTexture(FTextureRHIRef(Texture), Name,
				ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
			return {Handle, GetFullTextureSubresourceRange(*Texture)};
		};
		return {Import(BaseDensity, "Scene.VolumetricCloud.BaseDensity"),
			Import(DetailDensity, "Scene.VolumetricCloud.DetailDensity"),
			Import(Weather, "Scene.VolumetricCloud.Weather")};
	}

	auto PrepareVolumetricCloudView(FRHICommandListImmediate& Commands, FScene& Scene, const FViewInfo& View,
		FRendererResources& Resources, FSceneTextureExtent OutputExtent, bool bAllowCompute)
		-> std::optional<FVolumetricCloudView>
	{
		FVolumetricCloudSceneSnapshot Snapshot;
		if (!Scene.GetActiveVolumetricCloud_RenderThread(Snapshot)) return {};
		const auto& Data = Snapshot.Desc.Data;
		const auto* Light = View.GetMainDirectionalLight();
		auto Resolve = [](const FRHITextureReferenceRef& Reference, ETextureDimension Dimension) -> FRHITexture* {
			if (!Reference || Reference->IsDefaultTexture()) return nullptr;
			auto* Texture = Reference->GetReferencedTexture_RenderThread();
			return Texture && Texture->GetDimension() == Dimension ? Texture : nullptr;
		};
		FVolumetricCloudView Cloud;
		Cloud.Parameters = BuildVolumetricCloudParameters(Data, Light);
		Cloud.HistoryKey = Snapshot.Desc.HistoryKey ^ CalculateVolumetricCloudLightingKey(Light);
		Cloud.BaseDensity = Resolve(Data.BaseDensityTexture, ETextureDimension::Texture3D);
		Cloud.DetailDensity = Resolve(Data.DetailDensityTexture, ETextureDimension::Texture3D);
		Cloud.Weather = Resolve(Data.WeatherTexture, ETextureDimension::Texture2D);
		if (!Cloud.Weather) Cloud.Weather = Resources.DefaultTextures.Get_RenderThread(EDefaultTexture::White);
		Cloud.DensitySampler = Resources.VolumetricCloudRenderer.EnsureDensitySampler_RenderThread();
		Cloud.PrepareRoutes(Commands, View, Resources.VolumetricCloudRenderer, Resources.VolumetricCloudShadowRenderer,
			OutputExtent, std::ranges::any_of(View.AtmosphereLights, FViewInfo::CastsCloudShadow), bAllowCompute);
		return Cloud;
	}

	auto FVolumetricCloudView::PrepareRoutes(FRHICommandListImmediate& Commands, const FSceneView& View,
		FVolumetricCloudRenderer& Renderer, FVolumetricCloudShadowRenderer& ShadowRenderer,
		FSceneTextureExtent OutputExtent, bool bHasCloudShadowLight, bool bAllowCompute) -> void
	{
		const auto [Width, Height] = OutputExtent;
		Shadow.reset();
		Spatial.reset();
		if (bHasCloudShadowLight)
			Shadow = ShadowRenderer.PrepareRoute_RenderThread(Commands,
				{.bRequested = true, .Parameters = Parameters, .View = &View,
				 .Width = FVolumetricCloudShadowRenderer::MapResolution,
				 .Height = FVolumetricCloudShadowRenderer::MapResolution}, true, bAllowCompute, nullptr);

		if (!BaseDensity || !DetailDensity || !Width || !Height
			|| !GDynamicRHI || !GDynamicRHI->RHIIsTextureSupported(Renderer.DescribeCompositeTarget(Width, Height)))
			return;
		auto& Pass = Spatial.emplace();
		const auto Quality = CanonicalizeVolumetricCloudQuality(View.Settings.VolumetricCloud.Quality);
		const auto Policy = FVolumetricCloudSpatialRenderer::ResolveQualityPolicy(Quality);
		Pass.Extent = FVolumetricCloudSpatialRenderer::CalculateScaledExtent(Width, Height, Policy);
		Pass.Decision = Renderer.PrepareRoute_RenderThread(Commands,
			{.bRequested = true, .Parameters = Parameters, .View = &View, .QualityTier = Quality,
			 .Width = Pass.Extent.Width, .Height = Pass.Extent.Height,
			 .OutputWidth = Width, .OutputHeight = Height}, true, bAllowCompute, nullptr);
		Pass.bCompositeReady = Renderer.EnsureCompositeResources_RenderThread(Commands);
		Pass.PolicyKey = FVolumetricCloudSpatialRenderer::CalculatePolicyKey(Quality);
		Pass.HistoryWeight = Policy.HistoryWeight;
		if (Policy.IsFullResolution() || Policy.HistoryWeight <= 0.f)
			Pass.Reconstruction = ECloudReconstruction::SpatialOnly;
		else if (Renderer.EnsureTemporalResources_RenderThread(Commands))
			Pass.Reconstruction = ECloudReconstruction::Temporal;
	}

	auto AddVolumetricCloudPasses(FRDGBuilder& Graph, const FVolumetricCloudPassInputs& Inputs) -> FSceneColorGraphOutput
	{
		const auto Spatial = Inputs.Renderer.AddSpatialPass(Graph, Inputs);
		if (!Spatial) return Inputs.BaseScene;
		const auto Temporal = Inputs.Renderer.AddTemporalPass(Graph, Inputs, Spatial);
		return Inputs.Renderer.AddCompositePass(Graph, Inputs, Temporal);
	}
} // namespace Durin
