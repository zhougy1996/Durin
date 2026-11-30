#include "Renderers/GBufferRendering.h"
#include "Renderers/SceneViewPreparation.h"
#include "Renderers/MeshPassProcessor.h"
#include "Renderers/GBufferDebugRenderer.h"
#include "RDG/RDG.h"
#include "Renderers/SceneTextureGroupParameters.h"

#include "Renderers/SceneRenderingService.h"
#include "Renderers/SceneRendererProfiling.h"
#include "Renderers/SceneRenderTelemetry.h"
#include "Profiling/Profiling.h"
#include "RHICommandList.h"
#include "RenderingThread.h"
#include "SceneView.h"
#include "Renderers/StaticMeshRenderPreparation.h"

namespace Durin
{

	namespace
	{
		auto RecordGBuffer_RenderThread(
			FRHICommandListImmediate& CommandList,
			const FSceneView& RenderView,
			const FPreparedReceiverGeometry& Receiver,
			FResolvedSceneResources& Resolved,
			FSceneRenderTelemetry& Telemetry,
			FStaticMeshRenderer& StaticMeshRenderer,
			FRHIRenderPassInfo& GBufferPassInfo,
			const FSceneViewRenderOptions& Options,
			uint32 Width,
			uint32 Height,
			bool bWantsIsolatedDeferred,
			const RendererPrivate::FMeshDrawCommandOverrideArgs& OverrideArgs
		)
			-> FGBufferPassResult;
	}

	auto FGBufferPassParameters::GetRDGParametersMetadata()
		-> const FRDGParametersMetadata*
	{
		static const std::array Members{
			MakeRDGValueParameterMemberMetadata<
				FGBufferPassParameters, decltype(Completion),
				FGBufferPassResult>("Completion",
					offsetof(FGBufferPassParameters, Completion)),
			MakeRDGColorAttachmentBindingMetadata<FGBufferPassParameters, decltype(Colors)>("Colors", offsetof(FGBufferPassParameters, Colors)),
			MakeRDGDepthStencilAttachmentBindingMetadata<FGBufferPassParameters, decltype(Depth)>("Depth", offsetof(FGBufferPassParameters, Depth)),
			MakeRDGNestedParameterMemberMetadata<FGBufferPassParameters, decltype(InstanceCulling)>("InstanceCulling", offsetof(FGBufferPassParameters, InstanceCulling), FInstanceCullingDrawParams::GetRDGParametersMetadata()),
		};
		static const auto Metadata =
			MakeInlineRDGParametersMetadata<FGBufferPassParameters>(
				"FGBufferPassParameters", Members);
		return &Metadata;
	}

	struct FGBufferCaptureParameters final
	{
		std::array<FRDGTextureParameter, 3> Colors;
		FRDGTextureParameter SceneColor, Depth;
		std::optional<FRDGTextureParameter> ModelData;

		static auto GetRDGParametersMetadata() -> const FRDGParametersMetadata*
		{
			using P = FGBufferCaptureParameters;
			static const std::array Members{
				MakeRDGTextureReadMetadata<P, decltype(Colors)>("Colors", offsetof(P, Colors)),
				MakeRDGTextureReadMetadata<P, decltype(SceneColor)>("SceneColor", offsetof(P, SceneColor)),
				MakeRDGTextureReadMetadata<P, decltype(Depth)>("Depth", offsetof(P, Depth)),
				MakeRDGTextureReadMetadata<P, decltype(ModelData)>("ModelData", offsetof(P, ModelData))
			};
			static const auto Metadata = MakeInlineRDGParametersMetadata<P>("FGBufferCaptureParameters", Members);
			return &Metadata;
		}
	};

	struct FBasePassDebugPassParameters final
	{
		TRDGValueRead<FGBufferPassResult> GBuffer;
		TRDGValueWrite<FGBufferPassResult> Completion;
		std::array<std::optional<FRDGTextureParameter>, 3> Textures;
		std::optional<FRDGTextureParameter> Seed;
		std::optional<FRDGTextureParameter> Depth;
		std::optional<FRDGColorAttachmentParameter> Output;
		static auto GetRDGParametersMetadata() -> const FRDGParametersMetadata*
		{
			using P = FBasePassDebugPassParameters;
			static const std::array Members{
				MakeRDGValueParameterMemberMetadata<P, decltype(GBuffer), FGBufferPassResult>("GBuffer", offsetof(P, GBuffer)),
				MakeRDGValueParameterMemberMetadata<P, decltype(Completion), FGBufferPassResult>("Completion", offsetof(P, Completion)),
				MakeRDGTextureReadMetadata<P, decltype(Textures)>("Textures", offsetof(P, Textures)),
				MakeRDGTextureReadMetadata<P, decltype(Seed)>("Seed", offsetof(P, Seed)),
				MakeRDGTextureReadMetadata<P, decltype(Depth)>("Depth", offsetof(P, Depth)),
				MakeRDGAttachmentMetadata<P, decltype(Output)>("Output", offsetof(P, Output), ERHIRenderTargetLoadAction::Clear, ERHIRenderTargetStoreAction::Store, ERHIAccess::GraphicsShaderRead)
			};
			static const auto Metadata = MakeInlineRDGParametersMetadata<P>("FBasePassDebugPassParameters", Members);
			return &Metadata;
		}
	};

	auto AcquireGBufferTextures(FRDGBuilder& Graph, FSceneTextures& SceneTextures, EGBufferLayout Layout) -> FGBufferViewBindings
	{
		const bool bNeedsModelData = Layout == EGBufferLayout::WithModelData;
		auto& Storage = SceneTextures.GBuffer;
		const auto [Width, Height] = SceneTextures.Extent;
		const auto Create = [&](const char* Name) {
			return Graph.CreateTexture({.Texture = FRHITextureCreateDesc::Create2D(Name, Width, Height, EPixelFormat::RGBA8_UNORM)
				.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy),
				.ObservationTag = static_cast<uint32>(ERDGAllocationObservation::GBuffer)}, Name);
		};
		const bool bLoadColors = Storage.has_value();
		if (!Storage)
			Storage.emplace(FGBufferTextureHandles{{Create("Scene.GBuffer.Material"), Create("Scene.GBuffer.Normals"), Create("Scene.GBuffer.Surface")}});
		const bool bLoadModelData = Storage->ModelData.has_value();
		if (bNeedsModelData && !bLoadModelData)
			Storage->ModelData = Create("Scene.GBuffer.ModelData");
		FGBufferViewBindings Bindings{*Storage, bLoadColors, bLoadModelData};
		if (!bNeedsModelData) Bindings.Textures.ModelData.reset();
		return Bindings;
	}

	auto AddGBufferPasses(
		FRDGBuilder& Graph, const FGBufferFeatureInputs& Inputs) -> FGBufferGraphOutput
	{
		const auto& Options = Inputs.Options;
		const auto [Width, Height] = Inputs.SceneTextures.Extent;
		if (!Inputs.Feature.IsEnabled()) return {.Depth = Inputs.SceneTextures.Depth, .BasePassColor = Inputs.SceneTextures.Color};
		// Factory classification belongs to the consuming feature, after final draw admission.
		auto& Meshes = Inputs.Resolved.Receiver.StaticMeshes;
		const auto& Prepared = Inputs.Receiver.StaticMeshes;
		Meshes.GBufferPassStats = Inputs.MeshDrawCommandStats.CreatePassStats({RendererPrivate::EMeshPipelinePass::GBuffer});
		Inputs.Telemetry.View.GBuffer.bDetailedDrawStats = Meshes.GBufferPassStats != nullptr;
		Meshes.GBufferSourceFamilies.assign(Meshes.GBufferPassStats ? Meshes.Draws.size() : 0, 0);
		Meshes.GBufferSkippedSources = {};
		for (uint32 Index = 0; Meshes.GBufferPassStats && Index < Prepared.GetNumSections(); ++Index)
		{
			const auto& Draw = Prepared.GetDraw(Index);
			const uint8 Family = Draw.Command->PipelineKey.VertexDomain == EVertexDeformationDomain::Spline ? 1 : 0;
			Meshes.GBufferSourceFamilies[Draw.ResolvedIndex] = Family;
			if (Index >= Prepared.Opaque.size() + Prepared.Masked.size()
				|| !RendererPrivate::FPassProcessorManager::GetMeshPassProcessor(EShadingPath::Deferred, RendererPrivate::EMeshPipelinePass::GBuffer)
					.IsMeshRelevant(Draw.Command->Material.PlanningPassIdentity, {}, Draw.Command->bSupportsGBuffer))
				++Meshes.GBufferSkippedSources[Family];
		}

		const bool bWantsIsolatedDeferred =
			Inputs.DeferredFeature.HasPurpose(ESceneFeaturePurpose::Debug)
			|| Inputs.DeferredFeature.HasPurpose(
				ESceneFeaturePurpose::Qualification);
		const auto& Bindings = Inputs.GBuffer.value();
		const auto& GBuffer = Bindings.Textures;
		const auto GBufferCompletion = Graph.CreateValue<FGBufferPassResult>(
			"Scene.GBufferValue", "gbuffer-result");
		const auto CullingMode = Inputs.Feature.InstanceCullingMode;
		const bool bUseGPUCulling = CullingMode == EInstanceCullingMode::Enabled;
		size_t OverflowCandidates = 0;
		FInstanceCullingAdmissionDiagnostics Admission;
        auto& CullingManager = Inputs.CullingManager;
        CullingManager.ResetViews();
		auto& MeshPass = Inputs.Resolved.Receiver.StaticMeshes.GetMeshDrawCommandPass({RendererPrivate::EMeshPipelinePass::GBuffer});
		bool bHasGPUCandidates = false;
		if (bUseGPUCulling)
		{
			const auto ViewId = CullingManager.RegisterView(Inputs.View, Inputs.Receiver.CullingFrustum);
			const auto Sources = RendererPrivate::BuildMeshDrawCommandCullingPayloads(Inputs.Receiver.StaticMeshes,
				Inputs.Resolved.Receiver.StaticMeshes, {RendererPrivate::EMeshPipelinePass::GBuffer});
			bHasGPUCandidates = MeshPass.SetupDrawCommands(CullingManager, ViewId, Sources,
				&OverflowCandidates, Inputs.Failure == EGPUCullingFailure::MetadataBudget ? 0 : FInstanceCullingContext::MaximumGeneratedBytes, &Admission);
		}
		auto* GPUCullingPlan = MeshPass.GetInstanceCullingContext();
		Inputs.Telemetry.View.GBuffer.GPUCullingPolicyDisabledViews += CullingMode == EInstanceCullingMode::Disabled ? 1u : 0u;
		Inputs.Telemetry.View.GBuffer.GPUCullingBelowThresholdCandidates += Admission.BelowThresholdCandidates;
		Inputs.Telemetry.View.GBuffer.GPUCullingIncompatibleCandidates += Admission.IncompatibleCandidates;
		Inputs.Telemetry.View.GBuffer.GPUCullingPreparationUnavailableCandidates += Admission.PreparationUnavailableCandidates;
		Inputs.Telemetry.View.GBuffer.GPUCullingOverflowCandidates +=
			OverflowCandidates;
		if (CullingMode != EInstanceCullingMode::Disabled) ++Inputs.Telemetry.View.GBuffer.GPUCullingRequestedViews;
		switch (CullingMode)
		{
		case EInstanceCullingMode::Unsupported: ++Inputs.Telemetry.View.GBuffer.GPUCullingUnsupportedViews; break;
		case EInstanceCullingMode::ResourcesUnavailable: ++Inputs.Telemetry.View.GBuffer.GPUCullingResourcesUnavailableViews; break;
		case EInstanceCullingMode::Enabled:
			if (!bHasGPUCandidates) ++Inputs.Telemetry.View.GBuffer.GPUCullingNoEligibleGroupViews;
			break;
		case EInstanceCullingMode::Disabled: break;
		}
        const bool bObserveVisibility = Inputs.MeshDrawCommandStats.CollectGPUVisibilityStats();
        const auto DrawParams = GPUCullingPlan
			? GPUCullingPlan->BuildRenderingCommands(Graph, Inputs.Telemetry.View.GBuffer, Options.bEnableAsyncCompute, bObserveVisibility, Inputs.Failure)
			: FInstanceCullingDrawParams{};

		auto Parameters = Graph.AllocParameters<FGBufferPassParameters>();
		Parameters->Completion = {GBufferCompletion};
		const auto ColorBinding = [](FRDGTextureHandle Texture, bool bLoad) {
			return FRDGColorAttachmentBinding{Texture, {ERHITextureAspect::Color, 0, 1, 0, 1},
				bLoad ? ERHIRenderTargetLoadAction::Load : ERHIRenderTargetLoadAction::Clear};
		};
		for (size_t Index = 0; Index < GBuffer.Colors.size(); ++Index)
			Parameters->Colors[Index] = ColorBinding(GBuffer.Colors[Index], Bindings.bLoadColors);
		Parameters->Colors[3] = ColorBinding(Inputs.SceneTextures.Color, Inputs.bLoadSceneTextures);
		if (GBuffer.ModelData) Parameters->Colors[4] = ColorBinding(*GBuffer.ModelData, Bindings.bLoadModelData);
		Parameters->Depth = {Inputs.SceneTextures.Depth, {ERHITextureAspect::Depth, 0, 1, 0, 1},
			Inputs.bLoadSceneTextures ? ERHIRenderTargetLoadAction::Load : ERHIRenderTargetLoadAction::Clear};
		Parameters->InstanceCulling = Inputs.Resolved.Receiver.StaticMeshes.GetInstanceCullingDrawParams(Graph, DrawParams);
		const auto GBufferPass = Graph.AddPass(GBufferPassName, ERDGPassType::Graphics,
			std::move(Parameters),
			[&StaticMeshes = Inputs.StaticMeshes,
				&Resolved = Inputs.Resolved,
				&Telemetry = Inputs.Telemetry,
				&View = Inputs.View, &Receiver = Inputs.Receiver, &Options,
				Width, Height, bWantsIsolatedDeferred](
				FRHICommandListImmediate& Commands,
				const FGBufferPassParameters& PassParameters,
				const FRDGParameterResolver& Resolver) {
				const auto Depth = Resolver.GetDepthStencilAttachment(PassParameters.Depth);
				FRHIRenderPassInfo Native{};
				auto& Layout = Native.RenderTargetLayout;
				Layout.NumColorRenderTargets = PassParameters.Colors[4] ? 5 : 4;
				for (uint32 Index = 0; Index < Layout.NumColorRenderTargets; ++Index)
				{
					const auto Attachment = Resolver.GetColorAttachment(PassParameters.Colors[Index]);
					if (!Attachment) break;
					Native.ColorRenderTargets[Index] = Attachment.Texture;
					Layout.ColorAttachments[Index].RenderTarget = MakeRDGAttachmentLayout(
						Attachment.Texture->GetFormat(), Attachment.Access, Attachment.LoadAction);
				}
				if (Depth)
				{
					Layout.bHasDepthStencil = true;
					Native.DepthStencilRenderTarget = Depth.Texture;
					Layout.DepthStencilAttachment = MakeRDGAttachmentLayout(Depth.Texture->GetFormat(), Depth.Access, Depth.LoadAction);
				}
				const auto OverrideArgs = GetMeshDrawCommandOverrideArgs(PassParameters.InstanceCulling, Resolver);
				Resolver.WriteValue(PassParameters.Completion) =
					RecordGBuffer_RenderThread(
						Commands, View, Receiver, Resolved, Telemetry,
						StaticMeshes, Native,
						Options, Width, Height,
						bWantsIsolatedDeferred, OverrideArgs
					);
			});
		if (bHasGPUCandidates && bObserveVisibility)
			Inputs.Telemetry.View.GBuffer.GPUCullingVisibility = Inputs.MeshDrawCommandStats.QueueDrawRDGIndirectArgsReadback(
				Graph, {RendererPrivate::EMeshPipelinePass::GBuffer}, *DrawParams.DrawIndirectArgsBuffer,
				static_cast<uint32>(GPUCullingPlan->GetCandidates().size()), GPUCullingPlan->GetArguments(), GBufferCompletion,
				[Plan = MeshPass.GetInstanceCullingContext()->shared_from_this()](const FGBufferPassResult& Result) {
					return Plan->IsCullingDispatched() && Result.IsComplete();
				});
		const auto Capture = GetGBufferCaptureSink();
		const auto CaptureModelData = GetGBufferModelDataCaptureSink();
		if (Capture || CaptureModelData)
		{
			auto Reads = Graph.AllocParameters<FGBufferCaptureParameters>();
			const FRHITextureSubresourceRange ColorRange{ERHITextureAspect::Color, 0, 1, 0, 1};
			for (size_t Index = 0; Index < GBuffer.Colors.size(); ++Index)
				Reads->Colors[Index] = {GBuffer.Colors[Index], ColorRange};
			Reads->SceneColor = {Inputs.SceneTextures.Color, ColorRange};
			Reads->Depth = {Inputs.SceneTextures.Depth, {ERHITextureAspect::Depth, 0, 1, 0, 1}};
			if (GBuffer.ModelData) Reads->ModelData = {*GBuffer.ModelData, ColorRange};
			const auto Pass = Graph.AddPass("Scene.CaptureGBuffer", ERDGPassType::Graphics, std::move(Reads),
				[Capture, CaptureModelData](FRHICommandListImmediate& Commands, const FGBufferCaptureParameters& P,
					const FRDGParameterResolver& Resolver) {
					if (Capture) Capture(Commands, Resolver.GetTexture(P.Colors[0]), Resolver.GetTexture(P.Colors[1]),
						Resolver.GetTexture(P.Colors[2]), Resolver.GetTexture(P.SceneColor), Resolver.GetTexture(P.Depth));
					if (CaptureModelData) CaptureModelData(Commands, Resolver.GetTexture(P.ModelData));
				});
			Graph.MarkPassRoot(Pass, "GBuffer capture");
		}
		if (GetGBufferTimingQuerySink())
			Graph.MarkPassRoot(GBufferPass, "GBuffer qualification observation");
		FGBufferGraphOutput Output{.Completion = GBufferCompletion, .Textures = GBuffer, .Depth = Inputs.SceneTextures.Depth, .BasePassColor = Inputs.SceneTextures.Color};
		if (Inputs.Options.GBufferDebugMode == EGBufferDebugMode::Emissive
			|| Inputs.Options.GBufferDebugMode == EGBufferDebugMode::MaterialInputs)
		{
			Output.BasePassDebug = Graph.CreateTexture({.Texture = FRHITextureCreateDesc::Create2D("Scene.BasePassDebug", Width, Height, EPixelFormat::RGBA16_FLOAT).SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy), .ObservationTag = static_cast<uint32>(ERDGAllocationObservation::GBufferDebug)}, "Scene.BasePassDebug");
			Output.BasePassDebugCompletion = Graph.CreateValue<FGBufferPassResult>("Scene.BasePassDebugValue", "gbuffer-result");
			auto Debug = Graph.AllocParameters<FBasePassDebugPassParameters>();
			Debug->GBuffer = {GBufferCompletion};
			Debug->Completion = {*Output.BasePassDebugCompletion};
			SceneTextureGroups::FillGBuffer(GBuffer, Debug->Textures);
			Debug->Seed = FRDGTextureParameter{Inputs.SceneTextures.Color, {ERHITextureAspect::Color, 0, 1, 0, 1}};
			Debug->Depth = FRDGTextureParameter{Inputs.SceneTextures.Depth, {ERHITextureAspect::Depth, 0, 1, 0, 1}};
			Debug->Output = FRDGColorAttachmentParameter{*Output.BasePassDebug, {ERHITextureAspect::Color, 0, 1, 0, 1}};
			(void)Graph.AddPass("Scene.BasePassDebug", ERDGPassType::Graphics, std::move(Debug), [&Renderer = Inputs.DebugRenderer, &View = Inputs.View, Width, Height, Mode = Inputs.Options.GBufferDebugMode](FRHICommandListImmediate& Commands, const FBasePassDebugPassParameters& P, const FRDGParameterResolver& Resolver) {
				auto& Result = Resolver.WriteValue(P.Completion);
				Result.Status = EScenePassStatus::Failed;
				if (!Resolver.ReadValue(P.GBuffer).IsComplete()) return;
				const auto G = SceneTextureGroups::ResolveGBuffer(Resolver, P.Textures);
				if (G && Renderer.Render_RenderThread(Commands, G->Material, G->Normals, G->Surface, Resolver.GetTexture(P.Seed), Resolver.GetTexture(P.Depth), Resolver.GetColorAttachment(P.Output).Texture, View, Mode, Width, Height)) Result.Status = EScenePassStatus::Complete;
			});
		}
		return Output;
	}

	namespace
	{
		auto RecordGBuffer_RenderThread(
			FRHICommandListImmediate& CommandList,
			const FSceneView& RenderView,
			const FPreparedReceiverGeometry& Receiver,
			FResolvedSceneResources& ResolvedSceneResources,
			FSceneRenderTelemetry& Telemetry,
			FStaticMeshRenderer& StaticMeshRenderer,
			FRHIRenderPassInfo& GBufferPassInfo,
			const FSceneViewRenderOptions& Options,
			uint32 Width,
			uint32 Height,
			bool bWantsIsolatedDeferred,
			const RendererPrivate::FMeshDrawCommandOverrideArgs& OverrideArgs
		) -> FGBufferPassResult
		{
			FGBufferPassResult Result;
			const auto Colors = std::span(GBufferPassInfo.ColorRenderTargets).first(GBufferPassInfo.RenderTargetLayout.NumColorRenderTargets);
			if (!GBufferPassInfo.DepthStencilRenderTarget || std::ranges::contains(Colors, nullptr))
			{
				Result.Status = EScenePassStatus::Failed;
				++Telemetry.View.GBuffer.GBufferUnavailableViews;
				if (bWantsIsolatedDeferred)
					++Telemetry.View.Deferred.DeferredDirectionalUnavailableViews;
				if (Options.GBufferDebugMode != EGBufferDebugMode::Disabled)
					++Telemetry.View.GBuffer.GBufferDebugFailures;
			}
			else
			{
				for (uint32 Index = 0; Index < GBufferPassInfo.RenderTargetLayout.NumColorRenderTargets; ++Index)
				{
					GBufferPassInfo.ColorClearValues[Index] =
						FClearValueBinding(0.0f, 0.0f, 0.0f, 0.0f);
				}
				GBufferPassInfo.ColorClearValues[3] = FClearValueBinding(RenderView.ClearColor.r, RenderView.ClearColor.g, RenderView.ClearColor.b, RenderView.ClearColor.a);
				GBufferPassInfo.DepthStencilClearValue = FClearValueBinding(
					RenderView.DepthConvention == ESceneDepthConvention::ReversedZ ? 0.0f : 1.0f,
					0u
				);
				const FGBufferTimingQuerySink GBufferTimingSink =
					GetGBufferTimingQuerySink();
				TScopedRendererGPUTimingQuery GBufferTiming(
					CommandList, GBufferTimingSink
				);
				CommandList.BeginRenderPass(
					GBufferPassInfo, "GBufferQualificationRenderPass"
				);
				RendererPrivate::SetViewportAndScissor(CommandList, RenderView.ViewRect);
				const FGeometryExecutionResult StaticResult = StaticMeshRenderer.ExecuteGBuffer_RenderThread(
					CommandList, ResolvedSceneResources.Receiver.StaticMeshes,
					RenderView,
					OverrideArgs
				);
				if (Options.bEnableGPUCulling)
				{
					const auto& Submissions = ResolvedSceneResources.Receiver.StaticMeshes.Observations;
					Telemetry.View.GBuffer.GPUCullingIndirectDraws += Submissions.GBufferIndirectSubmissions;
					Telemetry.View.GBuffer.GPUCullingDirectDraws += Submissions.GBufferLocalDirectSubmissions;
				}
				CommandList.EndRenderPass();
				Result.Status = StaticResult.bComplete ? EScenePassStatus::Complete : EScenePassStatus::Failed;
				Result.bRenderedGeometry = StaticResult.bRenderedGeometry;
				GBufferTiming.Commit();
				++Telemetry.View.GBuffer.GBufferEnabledViews;
				Telemetry.View.GBuffer.GBufferAttachmentBytes =
					FGBufferRenderer::CalculateTargetBytes(Width, Height, GBufferPassInfo.ColorRenderTargets[4] != nullptr);
				Telemetry.View.GBuffer.GBufferAttemptedDraws =
					ResolvedSceneResources.Receiver.StaticMeshes.Observations.GBufferAttemptedDraws;
				Telemetry.View.GBuffer.GBufferSuccessfulDraws =
					ResolvedSceneResources.Receiver.StaticMeshes.Observations.GBufferSuccessfulDraws;
				Telemetry.View.GBuffer.GBufferRejectedDraws =
					ResolvedSceneResources.Receiver.StaticMeshes.Observations.GBufferRejectedDraws;
				Telemetry.View.GBuffer.GBufferSkippedDraws =
					ResolvedSceneResources.Receiver.StaticMeshes.Observations.GBufferSkippedDraws;
				Telemetry.View.GBuffer.GBufferStaticMeshAttemptedDraws =
					ResolvedSceneResources.Receiver.StaticMeshes.Observations.GBufferLocalAttemptedDraws;
				Telemetry.View.GBuffer.GBufferStaticMeshSuccessfulDraws =
					ResolvedSceneResources.Receiver.StaticMeshes.Observations.GBufferLocalSuccessfulDraws;
				Telemetry.View.GBuffer.GBufferStaticMeshRejectedDraws =
					ResolvedSceneResources.Receiver.StaticMeshes.Observations.GBufferLocalRejectedDraws;
				Telemetry.View.GBuffer.GBufferStaticMeshSkippedDraws =
					ResolvedSceneResources.Receiver.StaticMeshes.Observations.GBufferLocalSkippedDraws;
				Telemetry.View.GBuffer.GBufferSplineMeshAttemptedDraws =
					ResolvedSceneResources.Receiver.StaticMeshes.Observations.GBufferSplineAttemptedDraws;
				Telemetry.View.GBuffer.GBufferSplineMeshSuccessfulDraws =
					ResolvedSceneResources.Receiver.StaticMeshes.Observations.GBufferSplineSuccessfulDraws;
				Telemetry.View.GBuffer.GBufferSplineMeshRejectedDraws =
					ResolvedSceneResources.Receiver.StaticMeshes.Observations.GBufferSplineRejectedDraws;
				Telemetry.View.GBuffer.GBufferSplineMeshSkippedDraws =
					ResolvedSceneResources.Receiver.StaticMeshes.Observations.GBufferSplineSkippedDraws;
			}
			return Result;
	}
	} // namespace
} // namespace Durin
