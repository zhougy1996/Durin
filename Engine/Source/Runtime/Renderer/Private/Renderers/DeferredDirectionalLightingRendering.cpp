#include "Renderers/DeferredDirectionalLightingRendering.h"
#include "RDG/RDG.h"
#include "Renderers/SceneTextureGroupParameters.h"
#include "Renderers/VolumetricCloudRendering.h"
#include "Renderers/SceneRenderTelemetry.h"
#include "Renderers/DirectionalShadowRenderer.h"
#include "Renderers/RendererRDGAllocator.h"
#include "Resources/DefaultTextureResources.h"

#include "Renderers/SceneRendererProfiling.h"
#include "Profiling/Profiling.h"
#include "RHICommandList.h"
#include "RenderingThread.h"
#include "Resources/RenderTargetLayouts.h"
#include "SceneView.h"

namespace Durin
{
#define DURIN_TEXTURE(Field)                                               \
	MakeRDGTextureReadMetadata<FParameters, decltype(FParameters::Field)>( \
		#Field, offsetof(FParameters, Field)                               \
	)
#define DURIN_DEFINE_METADATA(TypeName, ...)                                       \
	auto TypeName::GetRDGParametersMetadata() -> const FRDGParametersMetadata*     \
	{                                                                              \
		using FParameters = TypeName;                                              \
		static const std::array Members = {__VA_ARGS__};                           \
		static const auto Metadata = MakeInlineRDGParametersMetadata<FParameters>( \
			#TypeName, Members                                                     \
		);                                                                         \
		return &Metadata;                                                          \
	}

	DURIN_DEFINE_METADATA(FDeferredDirectionalLightingPassResources, MakeRDGBufferAccessMetadata<FParameters, decltype(FParameters::LocalLights)>("LocalLights", offsetof(FParameters, LocalLights)), DURIN_TEXTURE(DirectionalShadow), DURIN_TEXTURE(GBuffer), DURIN_TEXTURE(BasePassColor), DURIN_TEXTURE(ModelData), DURIN_TEXTURE(SceneDepth), MakeRDGNestedParameterMemberMetadata<FParameters, decltype(FParameters::AmbientOcclusion)>("AmbientOcclusion", offsetof(FParameters, AmbientOcclusion), FAmbientOcclusionLightingParameters::GetRDGParametersMetadata()), DURIN_TEXTURE(ContactVisibility), DURIN_TEXTURE(CloudShadowVisibility), DURIN_TEXTURE(DefaultWhite), DURIN_TEXTURE(DefaultShadowArray), DURIN_TEXTURE(EnvironmentIrradiance), DURIN_TEXTURE(EnvironmentPrefiltered), DURIN_TEXTURE(EnvironmentBrdfLut));

	DURIN_DEFINE_METADATA(FDeferredLightingInputParameters, MakeRDGValueParameterMemberMetadata<FParameters, decltype(FParameters::DirectionalShadow), FDirectionalShadowPassResult>("DirectionalShadow", offsetof(FParameters, DirectionalShadow)), MakeRDGValueParameterMemberMetadata<FParameters, decltype(FParameters::GBufferCompletion), FGBufferPassResult>("GBufferCompletion", offsetof(FParameters, GBufferCompletion)), MakeRDGValueParameterMemberMetadata<FParameters, decltype(FParameters::AmbientOcclusion), FGroundTruthAmbientOcclusionPassResult>("AmbientOcclusion", offsetof(FParameters, AmbientOcclusion)), MakeRDGValueParameterMemberMetadata<FParameters, decltype(FParameters::ContactShadow), FContactShadowVisibilityPassResult>("ContactShadow", offsetof(FParameters, ContactShadow)), MakeRDGValueParameterMemberMetadata<FParameters, decltype(FParameters::CloudShadow), FVolumetricCloudShadowPassResult>("CloudShadow", offsetof(FParameters, CloudShadow)), MakeRDGNestedParameterMemberMetadata<FParameters, decltype(FParameters::Resources)>("Resources", offsetof(FParameters, Resources), FDeferredDirectionalLightingPassResources::GetRDGParametersMetadata()));

	DURIN_DEFINE_METADATA(FDeferredDirectionalLightingPassParameters, MakeRDGNestedParameterMemberMetadata<FParameters, decltype(FParameters::Inputs)>("Inputs", offsetof(FParameters, Inputs), FDeferredLightingInputParameters::GetRDGParametersMetadata()), MakeRDGValueParameterMemberMetadata<FParameters, decltype(FParameters::Completion), FIsolatedDeferredPassResult>("Completion", offsetof(FParameters, Completion)), MakeRDGAttachmentMetadata<FParameters, decltype(FParameters::IsolatedDeferredOutput)>("IsolatedDeferredOutput", offsetof(FParameters, IsolatedDeferredOutput), ERHIRenderTargetLoadAction::Clear, ERHIRenderTargetStoreAction::Store, ERHIAccess::GraphicsShaderRead));

#undef DURIN_DEFINE_METADATA
#undef DURIN_TEXTURE

	namespace
	{
		struct FDeferredDirectionalLightingRecorder final
		{
			FDeferredDirectionalLightingRenderer& DeferredDirectionalLightingRenderer;
			FSceneRenderTelemetry& Telemetry;
			FResolvedSceneResources& ResolvedSceneResources;

			auto RenderIsolatedDeferred_RenderThread(
				FRHICommandListImmediate&,
				const FDeferredDirectionalLightingRenderer::FTargets*,
				const FDeferredDirectionalLightingRenderer::FRenderParameters&,
				const FSceneViewRenderOptions&,
				uint32,
				uint32
			)
				-> FIsolatedDeferredPassResult;
		};
	} // namespace

	auto AddDeferredDirectionalLightingPasses(
		FRDGBuilder& Graph, const FDeferredLightingFeatureInputs& Inputs
	)
		-> FDeferredLightingGraphOutput
	{
		FDeferredDirectionalLightingRecorder Recorder{
			Inputs.Renderer, Inputs.Telemetry, Inputs.Resolved
		};
		const auto& RecordView = Inputs.View;
		const auto& Options = Inputs.Options;
		auto* DirectionalShadowTexture =
			Inputs.DirectionalShadowRenderer.GetTexture_RenderThread();
		auto* EnvironmentSampler = Inputs.Environment.Sampler;
		const auto [Width, Height] = Inputs.Extent;
		const bool bIsolated = Inputs.Outputs.bIsolated;
		std::optional<FRDGTextureHandle> IsolatedDeferred;
		std::optional<TRDGValueHandle<FIsolatedDeferredPassResult>> DeferredDirectionalLightingCompletion;
		if (bIsolated)
			DeferredDirectionalLightingCompletion = Graph.CreateValue<FIsolatedDeferredPassResult>(
				"Scene.DeferredDirectionalLightingValue", "deferred-directional-lighting-result"
			);
		if (bIsolated)
			IsolatedDeferred = Graph.CreateTexture(
				FRDGTextureDesc{.Texture = FRHITextureCreateDesc::Create2D("DeferredDirectionalColor", Width, Height, EPixelFormat::RGBA16_FLOAT).SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy), .ObservationTag = static_cast<uint32>(ERDGAllocationObservation::DeferredDirectional)},
				"Scene.DeferredDirectionalLighting.Isolated"
			);
		auto Parameters = Graph.AllocParameters<
			FDeferredDirectionalLightingPassParameters>();
		Parameters->Inputs.Resources.LocalLights = Inputs.Resolved.Lighting.LocalRead;
		Parameters->Inputs.DirectionalShadow = {
			.Value = Inputs.DirectionalShadow.Completion
		};
		if (Inputs.GBuffer.Completion)
			Parameters->Inputs.GBufferCompletion = TRDGValueRead<FGBufferPassResult>{
				.Value = *Inputs.GBuffer.Completion
			};
		if (Inputs.AmbientOcclusion.Completion)
			Parameters->Inputs.AmbientOcclusion = TRDGValueRead<FGroundTruthAmbientOcclusionPassResult>{
				.Value = *Inputs.AmbientOcclusion.Completion
			};
		if (Inputs.ContactShadow.Completion)
			Parameters->Inputs.ContactShadow = TRDGValueRead<FContactShadowVisibilityPassResult>{
				.Value = *Inputs.ContactShadow.Completion
			};
		if (Inputs.CloudShadow.Completion)
			Parameters->Inputs.CloudShadow = TRDGValueRead<FVolumetricCloudShadowPassResult>{
				.Value = *Inputs.CloudShadow.Completion
			};
		if (DeferredDirectionalLightingCompletion)
			Parameters->Completion = {.Value = *DeferredDirectionalLightingCompletion};
		SceneTextureGroups::FPersistentTextureReads PersistentReads;
		PersistentReads.Assign(Parameters->Inputs.Resources.DirectionalShadow, Inputs.DirectionalShadow.Shadow, DirectionalShadowTexture);
		if (Inputs.GBuffer.Textures)
		{
			SceneTextureGroups::FillGBuffer(Inputs.GBuffer.Textures, Parameters->Inputs.Resources.GBuffer);
			Parameters->Inputs.Resources.SceneDepth = {Inputs.GBuffer.Depth, {ERHITextureAspect::Depth, 0, 1, 0, 1}};
		}
		Parameters->Inputs.Resources.AmbientOcclusion = Inputs.AmbientOcclusion.Lighting;
		if (Inputs.ContactShadow.Visibility)
			Parameters->Inputs.Resources.ContactVisibility = {
				*Inputs.ContactShadow.Visibility, {ERHITextureAspect::Color, 0, 1, 0, 1}};
		if (Inputs.CloudShadow.Visibility)
			Parameters->Inputs.Resources.CloudShadowVisibility = {
				*Inputs.CloudShadow.Visibility,
				{ERHITextureAspect::Color, 0, 1, 0, 1}
			};
		PersistentReads.Assign(Parameters->Inputs.Resources.DefaultWhite, Inputs.DefaultWhite, Inputs.DefaultTextures.Get_RenderThread(EDefaultTexture::White));
		PersistentReads.Assign(Parameters->Inputs.Resources.DefaultShadowArray, Inputs.DefaultShadowArray, Inputs.DefaultTextures.GetArray_RenderThread());
		PersistentReads.AssignEnvironment(Parameters->Inputs.Resources, Inputs.Environment);
		if (IsolatedDeferred)
			Parameters->IsolatedDeferredOutput = {
				*IsolatedDeferred,
				{ERHITextureAspect::Color, 0, 1, 0, 1}
			};

		const auto TextureHandle = [](const FRDGTextureParameter& Read) { return Read.Texture; };
		FDeferredLightingPolicy Policy{
			.PersistentAliases = {Inputs.DirectionalShadow.Shadow, Inputs.DefaultWhite, Inputs.DefaultShadowArray,
				Inputs.Environment.Irradiance.transform(TextureHandle), Inputs.Environment.Prefiltered.transform(TextureHandle),
				Inputs.Environment.BrdfLut.transform(TextureHandle)},
			.EnvironmentSampler = EnvironmentSampler,
			.DirectionalShadowSampler = Inputs.DirectionalShadowRenderer.GetSampler_RenderThread(),
			.bProduction = Inputs.Outputs.bSceneColor
		};
		if (Inputs.GBuffer.Textures && Inputs.GBuffer.Textures->ModelData)
			Parameters->Inputs.Resources.ModelData = FRDGTextureParameter{*Inputs.GBuffer.Textures->ModelData, {ERHITextureAspect::Color, 0, 1, 0, 1}};
		auto ProductionInputs = Parameters->Inputs;
		if (bIsolated) Parameters->Inputs.Resources.BasePassColor = FRDGTextureParameter{Inputs.GBuffer.BasePassColor,{ERHITextureAspect::Color,0,1,0,1}};
		if (!bIsolated)
			return {.Inputs = ProductionInputs, .Policy = Policy};
		(void)Graph.AddPass(DeferredDirectionalLightingPassName, ERDGPassType::Graphics, std::move(Parameters), [Recorder, RecordView = &RecordView, &Options, Width, Height, Policy](FRHICommandListImmediate& Commands, const FDeferredDirectionalLightingPassParameters& PassParameters, const FRDGParameterResolver& Resolver) mutable {
			auto& DeferredResult = Resolver.WriteValue(PassParameters.Completion);
			auto IsolatedPolicy = Policy;
			IsolatedPolicy.bProduction = false;
			const auto DeferredParameters = ResolveDeferredLightingParameters(Resolver, PassParameters.Inputs, IsolatedPolicy, *RecordView, Options, Recorder.ResolvedSceneResources.Lighting.UniformBuffer);
			if (DeferredParameters)
			{
				std::optional<FDeferredDirectionalLightingRenderer::FTargets>
					IsolatedTargets;
				if (PassParameters.IsolatedDeferredOutput)
					IsolatedTargets = {.Color = Resolver.GetColorAttachment(PassParameters.IsolatedDeferredOutput).Texture};
				DeferredResult = Recorder.RenderIsolatedDeferred_RenderThread(
					Commands, IsolatedTargets ? &*IsolatedTargets : nullptr,
					*DeferredParameters, Options, Width, Height
				);
			}
			else
			{
				++Recorder.Telemetry.View.Deferred.DeferredDirectionalUnavailableViews;
			}
		});
		return {.Completion = DeferredDirectionalLightingCompletion, .Inputs = ProductionInputs, .Policy = Policy, .Isolated = IsolatedDeferred};
	}

	auto ResolveDeferredLightingParameters(const FRDGParameterResolver& Resolver, const FDeferredLightingInputParameters& PassParameters, const FDeferredLightingPolicy& Policy, const FSceneView& RenderView, const FSceneViewRenderOptions& Options, const FRHIUniformBufferRange& Lighting)
		-> std::optional<FDeferredDirectionalLightingRenderer::FRenderParameters>
	{
		const auto& DirectionalShadow = Resolver.ReadValue(
			PassParameters.DirectionalShadow
		);
		const auto* GBufferValue = Resolver.ReadValue(
			PassParameters.GBufferCompletion
		);
		const auto GBuffer = GBufferValue ? *GBufferValue : FGBufferPassResult{};
		const auto* AmbientOcclusionValue = Resolver.ReadValue(PassParameters.AmbientOcclusion);
		const auto AmbientOcclusion = AmbientOcclusionValue ? *AmbientOcclusionValue : FGroundTruthAmbientOcclusionPassResult{};
		const auto* ContactShadowValue = Resolver.ReadValue(PassParameters.ContactShadow);
		const auto ContactShadow = ContactShadowValue ? *ContactShadowValue : FContactShadowVisibilityPassResult{};
		const auto* CloudShadowValue = Resolver.ReadValue(PassParameters.CloudShadow);
		const auto CloudShadow = CloudShadowValue ? *CloudShadowValue : FVolumetricCloudShadowPassResult{};
		return ResolveDeferredLightingResources(Resolver, PassParameters.Resources, {DirectionalShadow, GBuffer, AmbientOcclusion, ContactShadow, CloudShadow}, Policy, RenderView, Options, Lighting);
	}

	auto ResolveDeferredLightingResources(const FRDGParameterResolver& Resolver, const FDeferredDirectionalLightingPassResources& Resources, const FDeferredLightingOutcomes& Outcomes, const FDeferredLightingPolicy& Policy, const FSceneView& RenderView, const FSceneViewRenderOptions& Options, const FRHIUniformBufferRange& Lighting)
		-> std::optional<FDeferredDirectionalLightingRenderer::FRenderParameters>
	{
		const auto& [DirectionalShadow, GBuffer, AmbientOcclusion, ContactShadow, CloudShadow] = Outcomes;
		const auto GBufferTargets = SceneTextureGroups::ResolveGBuffer(
			Resolver, Resources.GBuffer
		);
		FRHITexture* SceneDepth = GBufferTargets ? Resolver.GetTexture(Resources.SceneDepth) : nullptr
		;
		const auto ResolvePersistent = [&](const std::optional<FRDGTextureHandle>& Handle) -> FRHITexture* {
			if (!Handle) return nullptr;
			for (const auto* Field : {&Resources.DirectionalShadow, &Resources.DefaultWhite, &Resources.DefaultShadowArray, &Resources.EnvironmentIrradiance, &Resources.EnvironmentPrefiltered, &Resources.EnvironmentBrdfLut})
				if (*Field && (*Field)->Texture == *Handle) return Resolver.GetTexture(*Field);
			return nullptr;
		};
		FRHITexture* DirectionalShadowTexture = ResolvePersistent(Policy.PersistentAliases.DirectionalShadow);
		FRHITexture* White = ResolvePersistent(Policy.PersistentAliases.White);

		if (!GBuffer.IsComplete() || !GBufferTargets) return std::nullopt;
		auto* ContactVisibility = ContactShadow.IsComplete() ? Resolver.GetTexture(Resources.ContactVisibility) : nullptr;
		auto* CloudShadowVisibility = CloudShadow.IsComplete() ? Resolver.GetTexture(Resources.CloudShadowVisibility) : nullptr;
		return FDeferredDirectionalLightingRenderer::FRenderParameters{
			.Material = GBufferTargets->Material,
			.Normals = GBufferTargets->Normals,
			.Surface = GBufferTargets->Surface,
			.BasePassColor = Resolver.GetTexture(Resources.BasePassColor),
			.ModelData = Resources.ModelData ? Resolver.GetTexture(Resources.ModelData) : GBufferTargets->Material.GetReference(),
			.Depth = SceneDepth,
			.EnvironmentIrradiance = ResolvePersistent(Policy.PersistentAliases.Irradiance),
			.EnvironmentPrefiltered = ResolvePersistent(Policy.PersistentAliases.Prefiltered),
			.EnvironmentBrdfLut = ResolvePersistent(Policy.PersistentAliases.BrdfLut),
			.EnvironmentSampler = Policy.EnvironmentSampler,
			.DirectionalShadowTexture = DirectionalShadow.IsComplete()
												&& DirectionalShadowTexture != nullptr ?
											DirectionalShadowTexture :
											ResolvePersistent(Policy.PersistentAliases.ShadowArray),
			.DirectionalShadowSampler = DirectionalShadow.IsComplete() ? Policy.DirectionalShadowSampler : nullptr,
			.AmbientOcclusion = Resources.AmbientOcclusion.Resolve(Resolver, AmbientOcclusion, White),
			.ContactVisibility = ContactVisibility ? ContactVisibility : White,
			.VolumetricCloudVisibility = CloudShadowVisibility ? CloudShadowVisibility : White,
			.Lighting = Lighting,
			.LocalLights = Resources.LocalLights ? FRHIStorageBufferRange{Resolver.GetBuffer(*Resources.LocalLights), 0, static_cast<uint32>(Resources.LocalLights->Size)} : FRHIStorageBufferRange{},
			.View = &RenderView,
			.DiagnosticMode = static_cast<uint32>(
				Policy.bProduction ? EDeferredDirectionalDebugMode::Disabled : Options.DeferredDirectionalDebugMode
			),
			.bContactVisibilityEnabled = ContactVisibility != nullptr,
			.bContactVisibilityDebug = ContactShadow.bDebug,
			.bVolumetricCloudVisibilityEnabled =
				CloudShadowVisibility != nullptr
		};
	}

	auto FDeferredDirectionalLightingRecorder::RenderIsolatedDeferred_RenderThread(
		FRHICommandListImmediate& CommandList,
		const FDeferredDirectionalLightingRenderer::FTargets* Targets,
		const FDeferredDirectionalLightingRenderer::FRenderParameters& DeferredParameters,
		const FSceneViewRenderOptions& Options,
		uint32 Width,
		uint32 Height
	) -> FIsolatedDeferredPassResult
	{
		FIsolatedDeferredPassResult Result;
		if (Targets == nullptr)
			++Telemetry.View.Deferred.DeferredDirectionalUnavailableViews;
		else
		{
			auto Parameters = DeferredParameters;
			Parameters.GroundTruthAmbientOcclusionDebugMode =
				static_cast<uint32>(
					Options.GroundTruthAmbientOcclusionDebugMode
				);
			const FDeferredDirectionalTimingQuerySink DeferredTimingSink =
				GetDeferredDirectionalTimingQuerySink();
			TScopedRendererGPUTimingQuery DeferredTiming(
				CommandList, DeferredTimingSink
			);
			const bool bRendered =
				DeferredDirectionalLightingRenderer.Render_RenderThread(
					CommandList, *Targets, Parameters
				);
			DeferredTiming.End();
			if (bRendered)
			{
				++Telemetry.View.Deferred.DeferredDirectionalEnabledViews;
				Telemetry.View.Deferred.DeferredDirectionalOutputBytes =
					FDeferredDirectionalLightingRenderer::
						CalculateTargetBytes(Width, Height);
				if (Options.DeferredDirectionalDebugMode
					!= EDeferredDirectionalDebugMode::Disabled)
				{
					++Telemetry.View.Deferred.DeferredDirectionalDebugViews;
				}
				DeferredTiming.Commit();
				const FDeferredDirectionalCaptureSink CaptureSink =
					GetDeferredDirectionalCaptureSink();
				if (CaptureSink != nullptr)
					CaptureSink(CommandList, Targets->Color);
				if (Options.GroundTruthAmbientOcclusionDebugMode
					!= EGroundTruthAmbientOcclusionDebugMode::Disabled)
				{
					Result.bOutputValid = true;
				}
			}
			else
			{
				++Telemetry.View.Deferred.DeferredDirectionalPassFailures;
			}
		}
		return Result;
	}
} // namespace Durin
