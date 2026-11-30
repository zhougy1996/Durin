#include "Renderers/VolumetricCloudRendering.h"
#include "RDG/RDG.h"
#include "Renderers/BaseSceneRendering.h"
#include "Renderers/ViewInfo.h"
#include "Renderers/SceneViewPreparation.h"
#include "Renderers/SceneRenderTelemetry.h"
#include "Renderers/RendererRDGAllocator.h"

#include "Renderers/SceneRendererProfiling.h"
#include "Profiling/Profiling.h"
#include "RHICommandList.h"
#include "RenderingThread.h"
#include "Resources/RenderTargetLayouts.h"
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

	DURIN_DEFINE_METADATA(FVolumetricCloudShadowPassResources,
		DURIN_GRAPHICS_READ(SceneDepth), DURIN_COMPUTE_READ(SceneDepthCompute),
		DURIN_GRAPHICS_READ(CloudBaseDensity),
		DURIN_GRAPHICS_READ(CloudDetailDensity), DURIN_GRAPHICS_READ(CloudWeather),
		DURIN_COMPUTE_READ(CloudBaseDensityCompute),
		DURIN_COMPUTE_READ(CloudDetailDensityCompute),
		DURIN_COMPUTE_READ(CloudWeatherCompute),
		DURIN_MANAGED_TEXTURE(CloudShadowFragmentOutput),
		MakeRDGComputeTextureWriteMetadata<FParameters, decltype(FParameters::CloudShadowComputeOutput)>(
			"CloudShadowComputeOutput", offsetof(FParameters, CloudShadowComputeOutput)));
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
		DURIN_GRAPHICS_READ(CloudShadowFragment),
		DURIN_GRAPHICS_READ(CloudShadowCompute), DURIN_GRAPHICS_READ(CloudFragment),
		DURIN_GRAPHICS_READ(CloudCompute),
		DURIN_MANAGED_TEXTURE(CloudCompositeOutput));

	#define DURIN_VALUE(Field, Type) \
		MakeRDGValueParameterMemberMetadata<FParameters, \
			decltype(FParameters::Field), Type>(#Field, offsetof(FParameters, Field))
	#define DURIN_NESTED(Type) MakeRDGNestedParameterMemberMetadata<FParameters, \
		decltype(FParameters::Resources)>("Resources", offsetof(FParameters, Resources), \
			Type::GetRDGParametersMetadata())
	DURIN_DEFINE_METADATA(FVolumetricCloudShadowPassParameters,
		DURIN_VALUE(GBufferCompletion, FGBufferPassResult),
		DURIN_VALUE(Completion, FVolumetricCloudShadowPassResult),
		DURIN_NESTED(FVolumetricCloudShadowPassResources));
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
		struct FCloudShadowRecorder final
		{
			FRendererRDGAllocator& RDGAllocator;
			FVolumetricCloudShadowRenderer& VolumetricCloudShadowRenderer;
			FRendererQualificationPolicy Qualification;
			FSceneRenderTelemetry& Telemetry;
			FResolvedSceneResources& ResolvedSceneResources;

			auto RenderVolumetricCloudShadows_RenderThread(
				FRHICommandListImmediate&, const FVolumetricCloudShadowRecordInputs&,
				const FVolumetricCloudShadowRenderer::FRouteDecision&,
				const FVolumetricCloudShadowRenderer::FTargets*,
				const FVolumetricCloudShadowRenderer::FComputeTargets*,
				FRHITexture*, FRHITexture*, FRHITexture*,
				FRHITexture*, uint32, uint32, bool)
				-> FVolumetricCloudShadowPassResult;
		};

		struct FCloudSpatialRecorder final
		{
			FRendererRDGAllocator& RDGAllocator;
			FVolumetricCloudRenderer& VolumetricCloudRenderer;
			FRendererQualificationPolicy Qualification;
			FSceneRenderTelemetry& Telemetry;
			FResolvedSceneResources& ResolvedSceneResources;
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

	void PrepareVolumetricCloudResources(FRHICommandListImmediate& Commands, FViewInfo& View,
		FViewResourcePreparation& Demand, FVolumetricCloudRenderer& Renderer, FVolumetricCloudShadowRenderer& ShadowRenderer)
	{
		auto& Shadow = View.Features.CloudShadow;
		auto& Spatial = View.Features.CloudSpatial;
		const auto& Cloud = View.Logical.PreparedView->VolumetricCloud;
		if (!Cloud || (!Shadow.IsEnabled() && !Spatial.IsEnabled())) return;

		const auto Width = View.Logical.Width;
		const auto Height = View.Logical.Height;
		const auto& Qualification = View.Logical.Qualification;
		const bool bAllowCompute = !Qualification.bForceFragmentVolumetricCloud;
		const bool bResolved = View.Resolved.Scene.VolumetricCloud.has_value();
		if (Shadow.IsEnabled() && bResolved)
			Shadow.Decision = ShadowRenderer.PrepareRoute_RenderThread(Commands,
				{.bRequested = true, .Parameters = Cloud->Parameters, .View = &View,
					.Width = Width, .Height = Height}, true, bAllowCompute);

		if (!Spatial.IsEnabled()) return;
		const auto Quality = CanonicalizeVolumetricCloudQuality(View.Settings.VolumetricCloud.Quality);
		const auto Policy = FVolumetricCloudSpatialRenderer::ResolveQualityPolicy(Quality);
		Spatial.Extent = FVolumetricCloudSpatialRenderer::CalculateScaledExtent(Width, Height, Policy);
		if (bResolved)
			Spatial.Decision = Renderer.PrepareRoute_RenderThread(Commands,
				{.bRequested = true, .Parameters = Cloud->Parameters, .View = &View, .QualityTier = Quality,
					.Width = Spatial.Extent.Width, .Height = Spatial.Extent.Height,
					.OutputWidth = Width, .OutputHeight = Height}, true, bAllowCompute);

		FViewResourcePreparation::FBatch Batch(Demand);
		if (!Batch.Observe(!Qualification.ApplyPreparationPending(EScenePreparationPending::CloudComposite)
			&& Renderer.EnsureCompositeResources_RenderThread(Commands)))
		{
			Spatial.Purposes = ESceneFeaturePurpose::None;
			Spatial.Decision.Route = FVolumetricCloudRenderer::ERoute::Disabled;
		}
		if (!Policy.IsFullResolution())
			Spatial.bTemporalReady = Batch.Observe(!Qualification.ApplyPreparationPending(EScenePreparationPending::CloudTemporal)
				&& Renderer.EnsureTemporalResources_RenderThread(Commands));
	}

	auto AddVolumetricCloudShadowPasses(
		FRDGBuilder& Graph, const FCloudShadowFeatureInputs& Inputs) -> FCloudShadowGraphOutput
	{
		if (!Inputs.Feature.HasPurpose(ESceneFeaturePurpose::Production)) return {};
		FCloudShadowRecorder Recorder{Inputs.Allocator, Inputs.Renderer,
			Inputs.Qualification, Inputs.Telemetry, Inputs.Resolved};
		const auto RecordInputs = Inputs.Record;
		const auto PreparedCloudShadowRoute = Inputs.Feature.Decision.Route;
		const auto PreparedCloudShadowDecision = Inputs.Feature.Decision;
		auto* CloudWeatherTexture = Inputs.Resolved.VolumetricCloud ? Inputs.Resolved.VolumetricCloud->Weather : nullptr;
		const auto [Width, Height] = Inputs.SceneTextures.Extent;
		std::optional<FRDGTextureHandle> VolumetricCloudShadowFragment;
		std::optional<FRDGTextureHandle> VolumetricCloudShadowCompute;
		const auto CloudShadowCompletion = Graph.CreateValue<
			FVolumetricCloudShadowPassResult>(
				"Scene.CloudShadowValue", "cloud-shadow-result");
		if (PreparedCloudShadowRoute
			== FVolumetricCloudShadowRenderer::ERoute::Fragment)
			VolumetricCloudShadowFragment = Graph.CreateTexture(
				FRDGTextureDesc{.Texture = FRHITextureCreateDesc::Create2D(
					"VolumetricCloudVisibility", Width, Height,
					EPixelFormat::R8_UNORM)
					.SetFlags(ETextureCreateFlags::RenderTargetable
						| ETextureCreateFlags::ShaderResource
						| ETextureCreateFlags::SourceCopy
						| ETextureCreateFlags::CPUReadback)
					.SetClearValue(FClearValueBinding(1.0f, 1.0f, 1.0f, 1.0f)),
					.ObservationTag = static_cast<uint32>(
						ERDGAllocationObservation::VolumetricCloudShadowFragment)},
				"Scene.VolumetricCloudShadow.Fragment");
		if (PreparedCloudShadowRoute
			== FVolumetricCloudShadowRenderer::ERoute::Compute)
			VolumetricCloudShadowCompute = Graph.CreateTexture(
				FRDGTextureDesc{.Texture = FRHITextureCreateDesc::Create2D(
					"VolumetricCloudVisibilityCompute", Width, Height,
					EPixelFormat::R8_UNORM)
					.SetFlags(ETextureCreateFlags::Storage
						| ETextureCreateFlags::ShaderResource
						| ETextureCreateFlags::SourceCopy
						| ETextureCreateFlags::CPUReadback),
					.ObservationTag = static_cast<uint32>(
						ERDGAllocationObservation::VolumetricCloudShadowCompute)},
				"Scene.VolumetricCloudShadow.Compute");
		const bool bCompute = PreparedCloudShadowRoute
			== FVolumetricCloudShadowRenderer::ERoute::Compute;
		auto Parameters = Graph.AllocParameters<
			FVolumetricCloudShadowPassParameters>();
		Parameters->GBufferCompletion = {.Value = *Inputs.GBuffer.Completion};
		Parameters->Completion = {.Value = CloudShadowCompletion};
		if (PreparedCloudShadowRoute
			!= FVolumetricCloudShadowRenderer::ERoute::FactorOne)
		{
			FRDGTextureParameter Depth{Inputs.SceneTextures.Depth,
				{ERHITextureAspect::Depth, 0, 1, 0, 1}};
			if (bCompute) Parameters->Resources.SceneDepthCompute = Depth;
			else Parameters->Resources.SceneDepth = Depth;
		}
		auto AssignCloudInput = [&](auto& Graphics, auto& Compute,
			const auto& Texture, FRHITexture* Physical) {
			if (!Texture || !Physical) return;
			FRDGTextureParameter Parameter{*Texture,
				{GetTextureAspects(Physical->GetFormat()), 0,
					Physical->GetNumMips(), 0, Physical->GetArraySize()}};
			if (bCompute) Compute = Parameter;
			else Graphics = Parameter;
		};
		if (Inputs.Resolved.VolumetricCloud && Inputs.Record.Cloud)
		{
			AssignCloudInput(Parameters->Resources.CloudBaseDensity,
				Parameters->Resources.CloudBaseDensityCompute,
				Inputs.Density.BaseDensity,
				Inputs.Record.Cloud->Textures.BaseDensity);
			AssignCloudInput(Parameters->Resources.CloudDetailDensity,
				Parameters->Resources.CloudDetailDensityCompute,
				Inputs.Density.DetailDensity,
				Inputs.Record.Cloud->Textures.DetailDensity);
			AssignCloudInput(Parameters->Resources.CloudWeather,
				Parameters->Resources.CloudWeatherCompute,
				Inputs.Density.Weather, CloudWeatherTexture);
		}
		if (VolumetricCloudShadowFragment)
			Parameters->Resources.CloudShadowFragmentOutput = {
				*VolumetricCloudShadowFragment,
				{ERHITextureAspect::Color, 0, 1, 0, 1}};
		if (VolumetricCloudShadowCompute)
			Parameters->Resources.CloudShadowComputeOutput = {
				*VolumetricCloudShadowCompute,
				{ERHITextureAspect::Color, 0, 1, 0, 1}};
		(void)Graph.AddPass(VolumetricCloudShadowPassName,
			bCompute ? ERDGPassType::Compute : ERDGPassType::Graphics,
			std::move(Parameters),
			[Recorder, RecordInputs, PreparedCloudShadowDecision,
				PreparedCloudShadowRoute, Width, Height](FRHICommandListImmediate& Commands,
				const FVolumetricCloudShadowPassParameters& PassParameters,
				const FRDGParameterResolver& Resolver) mutable {
				std::optional<FVolumetricCloudShadowRenderer::FTargets>
					FragmentTargets;
				if (PassParameters.Resources.CloudShadowFragmentOutput)
					FragmentTargets = {.Visibility = Resolver.GetTexture(
						PassParameters.Resources.CloudShadowFragmentOutput)};
				std::optional<FVolumetricCloudShadowRenderer::FComputeTargets>
					ComputeTargets;
				if (PassParameters.Resources.CloudShadowComputeOutput)
					ComputeTargets = {.Visibility = Resolver.GetTexture(
						PassParameters.Resources.CloudShadowComputeOutput)};
				FRHITexture* Depth = Resolver.GetTexture(
					PassParameters.Resources.SceneDepth);
				if (Depth == nullptr) Depth = Resolver.GetTexture(
					PassParameters.Resources.SceneDepthCompute);
				FRHITexture* SceneDepth = PreparedCloudShadowRoute
							!= FVolumetricCloudShadowRenderer::ERoute::FactorOne
						? Depth : nullptr;
				auto GetCloudInput = [&](const auto& Graphics, const auto& Compute) {
					FRHITexture* Texture = Resolver.GetTexture(Graphics);
					return Texture != nullptr ? Texture : Resolver.GetTexture(Compute);
				};
				Resolver.WriteValue(PassParameters.Completion) =
					Recorder.RenderVolumetricCloudShadows_RenderThread(
						Commands,
						RecordInputs, PreparedCloudShadowDecision,
						FragmentTargets ? &*FragmentTargets : nullptr,
						ComputeTargets ? &*ComputeTargets : nullptr,
						SceneDepth,
						GetCloudInput(PassParameters.Resources.CloudBaseDensity,
							PassParameters.Resources.CloudBaseDensityCompute),
						GetCloudInput(PassParameters.Resources.CloudDetailDensity,
							PassParameters.Resources.CloudDetailDensityCompute),
						GetCloudInput(PassParameters.Resources.CloudWeather,
							PassParameters.Resources.CloudWeatherCompute),
						Width, Height,
						Resolver.ReadValue(PassParameters.GBufferCompletion).IsComplete());
			});
		return {.Completion = CloudShadowCompletion,
			.Fragment = VolumetricCloudShadowFragment,
			.Compute = VolumetricCloudShadowCompute};
	}

	auto AddVolumetricCloudSpatialPasses(
		FRDGBuilder& Graph, const FCloudViewInputs& CloudView,
		const FCloudSpatialFeatureInputs& Inputs) -> FCloudSpatialGraphOutput
	{
		if (CloudView.Record.Cloud == nullptr)
		{
			auto& Telemetry = CloudView.Telemetry.View.VolumetricCloud;
			++Telemetry.VolumetricCloudDisabledViews;
			++Telemetry.VolumetricCloudRouteReasons[static_cast<size_t>(
				FVolumetricCloudRenderer::ERouteReason::DisabledOrUnneeded)];
			return {};
		}
		FCloudSpatialRecorder Recorder{CloudView.Allocator, CloudView.Renderer,
			Inputs.Qualification, CloudView.Telemetry,
			CloudView.Resolved, CloudView.Temporal, CloudView.ViewState};
		const auto RecordInputs = CloudView.Record;
		const auto PreparedCloudRoute = CloudView.Feature.Decision.Route;
		const auto PreparedCloudDecision = CloudView.Feature.Decision;
		auto* CloudWeatherTexture = CloudView.Resolved.VolumetricCloud ? CloudView.Resolved.VolumetricCloud->Weather : nullptr;
		const auto [Width, Height] = Inputs.Extent;
		std::optional<FRDGTextureHandle> VolumetricCloudFragment;
		std::optional<FRDGTextureHandle> VolumetricCloudCompute;
		std::optional<FRDGTextureHandle> VolumetricCloudComposite;
		const auto VolumetricCloudSpatialCompletion = Graph.CreateValue<
			FVolumetricCloudSpatialPassResult>("Scene.VolumetricCloudSpatialValue",
				"volumetric-cloud-spatial-result");
		const auto [CloudWidth, CloudHeight] = CloudView.Feature.Extent;
		if (PreparedCloudRoute == FVolumetricCloudRenderer::ERoute::Fragment)
			VolumetricCloudFragment = Graph.CreateTexture(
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
		if (PreparedCloudRoute == FVolumetricCloudRenderer::ERoute::Compute)
			VolumetricCloudCompute = Graph.CreateTexture(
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
		if (PreparedCloudRoute != FVolumetricCloudRenderer::ERoute::Disabled)
			VolumetricCloudComposite = Graph.CreateTexture(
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
		const bool bCompute = PreparedCloudRoute
			== FVolumetricCloudRenderer::ERoute::Compute;
		auto Parameters = Graph.AllocParameters<
			FVolumetricCloudSpatialPassParameters>();
		Parameters->BaseScene = {.Value = Inputs.BaseScene.Completion};
		Parameters->Completion = {.Value = VolumetricCloudSpatialCompletion};
		auto AssignCloudInput = [&](auto& Graphics, auto& Compute,
			const auto& Texture, FRHITexture* Physical) {
			if (!Texture || !Physical) return;
			FRDGTextureParameter Parameter{*Texture,
				{GetTextureAspects(Physical->GetFormat()), 0,
					Physical->GetNumMips(), 0, Physical->GetArraySize()}};
			if (bCompute) Compute = Parameter;
			else Graphics = Parameter;
		};
		if (CloudView.Resolved.VolumetricCloud && CloudView.Record.Cloud)
		{
			AssignCloudInput(Parameters->Resources.CloudBaseDensity,
				Parameters->Resources.CloudBaseDensityCompute,
				CloudView.Density.BaseDensity,
				CloudView.Record.Cloud->Textures.BaseDensity);
			AssignCloudInput(Parameters->Resources.CloudDetailDensity,
				Parameters->Resources.CloudDetailDensityCompute,
				CloudView.Density.DetailDensity,
				CloudView.Record.Cloud->Textures.DetailDensity);
			AssignCloudInput(Parameters->Resources.CloudWeather,
				Parameters->Resources.CloudWeatherCompute,
				CloudView.Density.Weather, CloudWeatherTexture);
		}
		if (PreparedCloudRoute != FVolumetricCloudRenderer::ERoute::Disabled)
		{
			FRDGTextureParameter Depth{Inputs.BaseScene.Depth,
				{ERHITextureAspect::Depth, 0, 1, 0, 1}};
			if (bCompute) Parameters->Resources.SceneDepthCompute = Depth;
			else Parameters->Resources.SceneDepth = Depth;
		}
		if (VolumetricCloudFragment)
			Parameters->Resources.CloudFragmentOutput = {
				*VolumetricCloudFragment,
				{ERHITextureAspect::Color, 0, 1, 0, 1}};
		if (VolumetricCloudCompute)
			Parameters->Resources.CloudComputeOutput = {
				*VolumetricCloudCompute,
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
					PreparedCloudRoute != FVolumetricCloudRenderer::ERoute::Disabled
							? GetCloudInput(PassParameters.Resources.SceneDepth,
								PassParameters.Resources.SceneDepthCompute) : nullptr);
				Timing.Commit();
			});
		// A requested but disabled route still publishes failure diagnostics.
		if (PreparedCloudRoute == FVolumetricCloudRenderer::ERoute::Disabled)
			Graph.MarkPassRoot(SpatialPass, "cloud-request-failure-diagnostics");
		return {.Completion = VolumetricCloudSpatialCompletion,
			.Fragment = VolumetricCloudFragment,
			.Compute = VolumetricCloudCompute,
			.Composite = VolumetricCloudComposite};
	}

	auto AddVolumetricCloudCompositePasses(
		FRDGBuilder& Graph, const FCloudViewInputs& CloudView,
		const FCloudCompositeFeatureInputs& Inputs) -> FSceneColorGraphOutput
	{
		FCloudCompositeRecorder Recorder{CloudView.Allocator, CloudView.Renderer,
			CloudView.Telemetry, CloudView.Temporal, CloudView.ViewState, CloudView.Feature.bTemporalReady, Inputs.bFailComposite};
		const auto RecordInputs = CloudView.Record;
		auto* CloudWeatherTexture = CloudView.Resolved.VolumetricCloud ? CloudView.Resolved.VolumetricCloud->Weather : nullptr;
		if (CloudView.Feature.Decision.Route
			== FVolumetricCloudRenderer::ERoute::Disabled) return Inputs.BaseScene;
		const auto VolumetricCloudCompletion = Graph.CreateValue<
			FSceneColorPassResult>("Scene.VolumetricCloudValue",
				"scene-color-result");
		auto Parameters = Graph.AllocParameters<
			FVolumetricCloudCompositePassParameters>();
		Parameters->BaseScene = {.Value = Inputs.BaseScene.Completion};
		Parameters->Spatial = {.Value = *Inputs.Spatial.Completion};
		if (Inputs.CloudShadow.Completion)
			Parameters->CloudShadow = TRDGValueRead<FVolumetricCloudShadowPassResult>{
				.Value = *Inputs.CloudShadow.Completion};
		Parameters->Completion = {.Value = VolumetricCloudCompletion};
		Parameters->Resources.SceneColor = {Inputs.BaseScene.Color.Texture,
			{ERHITextureAspect::Color, 0, 1, 0, 1}};
		Parameters->Resources.SceneDepth = {Inputs.BaseScene.Depth,
			{ERHITextureAspect::Depth, 0, 1, 0, 1}};
		auto AssignCloudInput = [](auto& Parameter, const auto& Texture,
			FRHITexture* Physical) {
			if (!Texture || !Physical) return;
			Parameter = FRDGTextureParameter{*Texture,
				{GetTextureAspects(Physical->GetFormat()), 0,
					Physical->GetNumMips(), 0, Physical->GetArraySize()}};
		};
		if (CloudView.Resolved.VolumetricCloud && CloudView.Record.Cloud)
		{
			AssignCloudInput(Parameters->Resources.CloudBaseDensity,
				CloudView.Density.BaseDensity,
				CloudView.Record.Cloud->Textures.BaseDensity);
			AssignCloudInput(Parameters->Resources.CloudDetailDensity,
				CloudView.Density.DetailDensity,
				CloudView.Record.Cloud->Textures.DetailDensity);
			AssignCloudInput(Parameters->Resources.CloudWeather,
				CloudView.Density.Weather, CloudWeatherTexture);
		}
		if (Inputs.CloudShadow.Fragment)
			Parameters->Resources.CloudShadowFragment = {
				*Inputs.CloudShadow.Fragment,
				{ERHITextureAspect::Color, 0, 1, 0, 1}};
		if (Inputs.CloudShadow.Compute)
			Parameters->Resources.CloudShadowCompute = {
				*Inputs.CloudShadow.Compute,
				{ERHITextureAspect::Color, 0, 1, 0, 1}};
		if (Inputs.Spatial.Fragment)
			Parameters->Resources.CloudFragment = {
				*Inputs.Spatial.Fragment,
				{ERHITextureAspect::Color, 0, 1, 0, 1}};
		if (Inputs.Spatial.Compute)
			Parameters->Resources.CloudCompute = {
				*Inputs.Spatial.Compute,
				{ERHITextureAspect::Color, 0, 1, 0, 1}};
		if (Inputs.Spatial.Composite)
			Parameters->Resources.CloudCompositeOutput = {
				*Inputs.Spatial.Composite,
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
				FRHITexture* ShadowVisibility = nullptr;
				const auto* CloudShadowValue = Resolver.ReadValue(PassParameters.CloudShadow);
				const auto CloudShadowResult = CloudShadowValue
					? *CloudShadowValue : FVolumetricCloudShadowPassResult{};
				if (CloudShadowResult.Route
					== EVolumetricCloudShadowPassRoute::Compute
					&& PassParameters.Resources.CloudShadowCompute)
					ShadowVisibility = Resolver.GetTexture(
						PassParameters.Resources.CloudShadowCompute);
				else if (CloudShadowResult.Route
					== EVolumetricCloudShadowPassRoute::Fragment
					&& PassParameters.Resources.CloudShadowFragment)
					ShadowVisibility = Resolver.GetTexture(
						PassParameters.Resources.CloudShadowFragment);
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
		Output.Color.Texture = *Inputs.Spatial.Composite;
		Output.Completion = VolumetricCloudCompletion;
		return Output;
	}

	auto FCloudShadowRecorder::RenderVolumetricCloudShadows_RenderThread(
		FRHICommandListImmediate& CommandList,
		const FVolumetricCloudShadowRecordInputs& Inputs,
		const FVolumetricCloudShadowRenderer::FRouteDecision& PreparedRoute,
		const FVolumetricCloudShadowRenderer::FTargets* FragmentTargets,
		const FVolumetricCloudShadowRenderer::FComputeTargets* ComputeTargets,
		FRHITexture* SceneDepth,
		FRHITexture* BaseDensity,
		FRHITexture* DetailDensity,
		FRHITexture* Weather,
		uint32 Width,
		uint32 Height,
		bool bGBufferComplete
	) -> FVolumetricCloudShadowPassResult
	{
		FVolumetricCloudShadowPassResult PassResult;
		const FPreparedVolumetricCloud* Cloud = Inputs.Cloud;
		const FResolvedVolumetricCloud* ResolvedCloud =
			ResolvedSceneResources.VolumetricCloud
				? &*ResolvedSceneResources.VolumetricCloud : nullptr;
		const bool bInputsReady = bGBufferComplete
								&& Cloud != nullptr && ResolvedCloud != nullptr
								&& !Inputs.Lighting.Lights.Directional.empty()
								&& Cloud->Textures.BaseDensity
								&& Cloud->Textures.DetailDensity
								&& ResolvedCloud->DensitySampler
								&& SceneDepth;
		if (!bInputsReady) return PassResult;
		PassResult.Status = EScenePassStatus::Failed;
		const bool bForceFragment =
			Qualification.bForceFragmentVolumetricCloud;
		if (bForceFragment) ComputeTargets = nullptr;
		const auto QualityTier = CanonicalizeVolumetricCloudQuality(
			Inputs.View.Settings.VolumetricCloud.Quality);
		const auto Result = VolumetricCloudShadowRenderer.Render_RenderThread(
			CommandList, FragmentTargets, ComputeTargets,
			{.bRequested = true,
				 .BaseDensity = BaseDensity,
				 .DetailDensity = DetailDensity,
			 .Weather = Weather,
			 .SceneDepth = SceneDepth,
				 .DensitySampler = ResolvedCloud->DensitySampler,
			 .Parameters = Cloud->Parameters,
				 .View = &Inputs.View,
			 .QualityTier = QualityTier,
			 .Width = Width,
			 .Height = Height},
			{.PreparedRoute = PreparedRoute,
			 .bGraphManagedTextureAccess = true}
		);
		auto& ViewTelemetry = Telemetry.View;
		const size_t ReasonIndex = static_cast<size_t>(Result.Reason);
		if (ReasonIndex < ViewTelemetry.VolumetricCloud.VolumetricCloudShadowRouteReasons.size())
			++ViewTelemetry.VolumetricCloud.VolumetricCloudShadowRouteReasons[ReasonIndex];
		ViewTelemetry.VolumetricCloud.VolumetricCloudShadowRetainedBytes =
			RDGAllocator.GetObservedRetainedBytes_RenderThread(
				ERDGAllocationObservation::VolumetricCloudShadowFragment)
			+ RDGAllocator.GetObservedRetainedBytes_RenderThread(
				ERDGAllocationObservation::VolumetricCloudShadowCompute);
		if (!Result.Visibility)
		{
			++ViewTelemetry.VolumetricCloud.VolumetricCloudShadowFactorOneViews;
			return PassResult;
		}
		PassResult.Status = EScenePassStatus::Complete;
		PassResult.Route = Result.Route
			== FVolumetricCloudShadowRenderer::ERoute::Compute
			? EVolumetricCloudShadowPassRoute::Compute
			: EVolumetricCloudShadowPassRoute::Fragment;
		ViewTelemetry.VolumetricCloud.VolumetricCloudShadowActiveBytes = Result.TargetBytes;
		ViewTelemetry.VolumetricCloud.VolumetricCloudShadowSamples = static_cast<uint64>(Width)
												* Height * Result.SampleCount;
		++ViewTelemetry.VolumetricCloud.VolumetricCloudShadowEnabledViews;
		if (Result.Route == FVolumetricCloudShadowRenderer::ERoute::Compute)
		{
			++ViewTelemetry.VolumetricCloud.VolumetricCloudShadowComputeViews;
			++ViewTelemetry.VolumetricCloud.VolumetricCloudShadowDispatches;
		}
		else
		{
			++ViewTelemetry.VolumetricCloud.VolumetricCloudShadowFragmentViews;
			++ViewTelemetry.VolumetricCloud.VolumetricCloudShadowDraws;
		}
		return PassResult;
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
		const FResolvedVolumetricCloud* ResolvedCloud =
			ResolvedSceneResources.VolumetricCloud
				? &*ResolvedSceneResources.VolumetricCloud : nullptr;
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
		if (Result.Counters.Route == FVolumetricCloudRenderer::ERoute::Compute)
			++ViewTelemetry.VolumetricCloud.VolumetricCloudComputeViews;
		else if (Result.Counters.Route == FVolumetricCloudRenderer::ERoute::Fragment)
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
				== FVolumetricCloudRenderer::ERoute::Compute && ComputeTargets
			? ComputeTargets->Cloud.GetReference()
			: (Spatial.Route == FVolumetricCloudRenderer::ERoute::Fragment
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
