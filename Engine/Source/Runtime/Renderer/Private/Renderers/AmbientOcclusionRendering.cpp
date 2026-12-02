#include "Renderers/AmbientOcclusionRendering.h"
#include "RDG/RDG.h"
#include "Renderers/DeferredDirectionalLightingRenderer.h"
#include "Renderers/SceneTextureGroupParameters.h"
#include "Renderers/SceneRenderTelemetry.h"
#include "Renderers/GroundTruthAmbientOcclusionRenderer.h"
#include "Renderers/RendererRDGAllocator.h"

#include "Renderers/SceneRendererProfiling.h"
#include "Profiling/Profiling.h"
#include "RHICommandList.h"
#include "RenderingThread.h"
#include "Resources/RenderTargetLayouts.h"
#include "SceneView.h"

namespace Durin
{
	auto FAmbientOcclusionLightingParameters::GetRDGParametersMetadata() -> const FRDGParametersMetadata*
	{
		using P = FAmbientOcclusionLightingParameters;
		static const std::array Members{
			MakeRDGTextureReadMetadata<P, decltype(P::Filtered)>("Filtered", offsetof(P, Filtered)),
			MakeRDGTextureReadMetadata<P, decltype(P::RawDiagnostic)>("RawDiagnostic", offsetof(P, RawDiagnostic)),
			MakeRDGTextureReadMetadata<P, decltype(P::Resolved)>("Resolved", offsetof(P, Resolved)),
			MakeRDGTextureReadMetadata<P, decltype(P::Selector)>("Selector", offsetof(P, Selector))};
		static const auto Metadata = MakeInlineRDGParametersMetadata<P>("FAmbientOcclusionLightingParameters", Members);
		return &Metadata;
	}

	auto FAmbientOcclusionLightingParameters::Resolve(const FRDGParameterResolver& Resolver,
		const FGroundTruthAmbientOcclusionPassResult& Result, FRHITexture* White) const -> FAmbientOcclusionLightingTextures
	{
		if (!Result.IsComplete() || !Filtered) return {White, White, White, White};
		auto* FilteredTexture = Resolver.GetTexture(Filtered);
		return {
			.Raw = Result.bRawDiagnosticUsesScratch ? Resolver.GetTexture(RawDiagnostic) : FilteredTexture,
			.Filtered = FilteredTexture,
			.Resolved = Resolved ? Resolver.GetTexture(Resolved) : FilteredTexture,
			.Selector = Selector ? Resolver.GetTexture(Selector) : White,
			.bEnabled = true,
			.bHalfResolution = Resolved.has_value()
		};
	}

	auto FAmbientOcclusionPassResources::GetRDGParametersMetadata()
		-> const FRDGParametersMetadata*
	{
		using FParameters = FAmbientOcclusionPassResources;
		static const std::array Members = {
			MakeRDGTextureReadMetadata<FParameters,
				decltype(FParameters::GBuffer)>("GBuffer", offsetof(FParameters, GBuffer)),
			MakeRDGTextureReadMetadata<FParameters,
				decltype(FParameters::SceneDepth)>("SceneDepth", offsetof(FParameters, SceneDepth)),
			MakeRDGManagedTextureMetadata<FParameters, decltype(FParameters::AmbientOcclusionManaged)>(
				"AmbientOcclusionManaged",
				offsetof(FParameters, AmbientOcclusionManaged),
				ERHIAccess::GraphicsShaderRead,
				true,
				ERHIAccess::GraphicsShaderRead)};
		static const auto Metadata = MakeInlineRDGParametersMetadata<
			FParameters>("FAmbientOcclusionPassResources", Members);
		return &Metadata;
	}

	auto FAmbientOcclusionPassParameters::GetRDGParametersMetadata()
		-> const FRDGParametersMetadata*
	{
		using FParameters = FAmbientOcclusionPassParameters;
		static const std::array Members = {
			MakeRDGValueParameterMemberMetadata<FParameters,
				decltype(FParameters::GBufferCompletion), FGBufferPassResult>(
					"GBufferCompletion", offsetof(FParameters, GBufferCompletion)),
			MakeRDGValueParameterMemberMetadata<FParameters,
				decltype(FParameters::Completion),
				FGroundTruthAmbientOcclusionPassResult>("Completion",
					offsetof(FParameters, Completion)),
			MakeRDGNestedParameterMemberMetadata<FParameters,
				decltype(FParameters::Resources)>("Resources",
					offsetof(FParameters, Resources),
					FAmbientOcclusionPassResources::GetRDGParametersMetadata())};
		static const auto Metadata = MakeInlineRDGParametersMetadata<
			FParameters>("FAmbientOcclusionPassParameters", Members);
		return &Metadata;
	}

	namespace
	{
		auto RecordGroundTruthAmbientOcclusion(
			FRHICommandListImmediate& CommandList,
			const FSceneView& RenderView,
			const FGBufferRenderer::FTargets* GBufferTargets,
			FGroundTruthAmbientOcclusionRenderer::FTargets AmbientOcclusionTargets,
			FRHITexture* SceneDepth,
			const FSceneViewRenderOptions& Options,
			uint32 Width,
			uint32 Height,
			bool bGBufferComplete,
			FRendererRDGAllocator& RDGAllocator,
			FGroundTruthAmbientOcclusionRenderer& GroundTruthAmbientOcclusionRenderer,
			FSceneRenderTelemetry& Telemetry
		) -> FGroundTruthAmbientOcclusionPassResult;
	} // namespace

	auto AddAmbientOcclusionPasses(
		FRDGBuilder& Graph, const FAmbientOcclusionFeatureInputs& Inputs)
		-> FAmbientOcclusionGraphOutput
	{
		if (!Inputs.Feature.bEnabled) return {};
		auto* Allocator = &Inputs.Allocator;
		auto* Renderer = &Inputs.Renderer;
		auto* Telemetry = &Inputs.Telemetry;
		const auto& RecordView = Inputs.View;
		const auto& Options = Inputs.Options;
		const auto [Width, Height] = Inputs.Extent;
		const auto Quality = Inputs.Feature.Quality;
		const bool bHalfResolution = Quality == EGroundTruthAmbientOcclusionQuality::HalfResolution;
		const uint32 NativeWidth = bHalfResolution
			? FGroundTruthAmbientOcclusionRenderer::CalculateHalfExtent(Width) : Width;
		const uint32 NativeHeight = bHalfResolution
			? FGroundTruthAmbientOcclusionRenderer::CalculateHalfExtent(Height) : Height;
		const auto CreateTarget = [&](const char* AmbientOcclusionPassName, uint32 TargetWidth,
			uint32 TargetHeight, float ClearValue) {
			return Graph.CreateTexture(FRDGTextureDesc{.Texture =
				FRHITextureCreateDesc::Create2D(AmbientOcclusionPassName, TargetWidth, TargetHeight, EPixelFormat::R8_UNORM)
					.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource
						| ETextureCreateFlags::SourceCopy)
					.SetClearValue(FClearValueBinding(ClearValue, ClearValue, ClearValue, ClearValue)),
				.ObservationTag = static_cast<uint32>(ERDGAllocationObservation::GroundTruthAmbientOcclusion)},
				AmbientOcclusionPassName);
		};
		const auto AmbientOcclusionCompletion = Graph.CreateValue<FGroundTruthAmbientOcclusionPassResult>(
			"Scene.AmbientOcclusionValue", "ambient-occlusion-result");
		const FRHITextureSubresourceRange Range{ERHITextureAspect::Color, 0, 1, 0, 1};
		const auto Raw = CreateTarget("Scene.AmbientOcclusion.Raw", NativeWidth, NativeHeight, 1.0f);
		const auto Scratch = CreateTarget("Scene.AmbientOcclusion.Scratch", NativeWidth, NativeHeight, 1.0f);
		auto Parameters = Graph.AllocParameters<FAmbientOcclusionPassParameters>();
		auto& Targets = Parameters->Resources.AmbientOcclusionManaged;
		Targets[0] = {Raw, Range};
		Targets[1] = {Scratch, Range};
		FAmbientOcclusionLightingParameters Lighting;
		Lighting.Filtered = {Raw, Range};
		if (Options.GroundTruthAmbientOcclusionDebugMode == EGroundTruthAmbientOcclusionDebugMode::Raw)
			Lighting.RawDiagnostic = {Scratch, Range};
		if (bHalfResolution)
		{
			const auto Selector = CreateTarget("Scene.AmbientOcclusion.Selector", NativeWidth, NativeHeight, 0.0f);
			const auto Resolved = CreateTarget("Scene.AmbientOcclusion.Resolved", Width, Height, 1.0f);
			Targets[2] = {Selector, Range};
			Targets[3] = {Resolved, Range};
			Lighting.Selector = {Selector, Range};
			Lighting.Resolved = {Resolved, Range};
		}
		Parameters->GBufferCompletion = {.Value = *Inputs.GBuffer.Completion};
		Parameters->Completion = {.Value = AmbientOcclusionCompletion};
		if (Inputs.GBuffer.Textures)
		{
			SceneTextureGroups::FillGBuffer(Inputs.GBuffer.Textures,
				Parameters->Resources.GBuffer);
			Parameters->Resources.SceneDepth = {Inputs.GBuffer.Depth,
				{ERHITextureAspect::Depth, 0, 1, 0, 1}};
		}
		(void)Graph.AddPass(AmbientOcclusionPassName, ERDGPassType::Graphics, std::move(Parameters),
			[Allocator, Renderer, Telemetry, RecordView = &RecordView, Quality,
				&Options, Width, Height](
				FRHICommandListImmediate& Commands,
				const FAmbientOcclusionPassParameters& PassParameters,
				const FRDGParameterResolver& Resolver) {
				const auto GBufferTargets = SceneTextureGroups::ResolveGBuffer(
					Resolver, PassParameters.Resources.GBuffer);
				FRHITexture* SceneDepth = GBufferTargets
					? Resolver.GetTexture(PassParameters.Resources.SceneDepth) : nullptr;
				const auto& Managed = PassParameters.Resources.AmbientOcclusionManaged;
				const FGroundTruthAmbientOcclusionRenderer::FTargets AmbientOcclusionTargets{
					.Raw = SceneTextureGroups::ResolveTexture(Resolver, Managed[0]),
					.Scratch = SceneTextureGroups::ResolveTexture(Resolver, Managed[1]),
					.Selector = SceneTextureGroups::ResolveTexture(Resolver, Managed[2]),
					.Resolved = SceneTextureGroups::ResolveTexture(Resolver, Managed[3]),
					.Quality = Quality};
				Resolver.WriteValue(PassParameters.Completion) =
					RecordGroundTruthAmbientOcclusion(
						Commands, *RecordView,
						GBufferTargets ? &*GBufferTargets : nullptr,
						AmbientOcclusionTargets,
						SceneDepth, Options, Width, Height,
						Resolver.ReadValue(PassParameters.GBufferCompletion).IsComplete(),
						*Allocator, *Renderer, *Telemetry);
			});
		return {.Completion = AmbientOcclusionCompletion,
			.Lighting = Lighting};
	}

	namespace
	{
	auto RecordGroundTruthAmbientOcclusion(
		FRHICommandListImmediate& CommandList,
		const FSceneView& RenderView,
		const FGBufferRenderer::FTargets* GBufferTargets,
		FGroundTruthAmbientOcclusionRenderer::FTargets AmbientOcclusionTargets,
		FRHITexture* SceneDepth,
		const FSceneViewRenderOptions& Options,
		uint32 Width,
		uint32 Height,
		bool bGBufferComplete,
		FRendererRDGAllocator& RDGAllocator,
		FGroundTruthAmbientOcclusionRenderer& GroundTruthAmbientOcclusionRenderer,
		FSceneRenderTelemetry& Telemetry
	) -> FGroundTruthAmbientOcclusionPassResult
	{
		FGroundTruthAmbientOcclusionPassResult Result;
		++Telemetry.View.AmbientOcclusion.GroundTruthAmbientOcclusionAttemptedViews;
		Telemetry.View.AmbientOcclusion.GroundTruthAmbientOcclusionRetainedBytes =
			RDGAllocator.GetObservedRetainedBytes_RenderThread(
				ERDGAllocationObservation::GroundTruthAmbientOcclusion);
		if (!bGBufferComplete || GBufferTargets == nullptr)
		{
			Result.Status = EScenePassStatus::Failed;
			++Telemetry.View.AmbientOcclusion.GroundTruthAmbientOcclusionUnavailableViews;
		}
		else
		{
			const FGroundTruthAmbientOcclusionFeatureTimingQuerySink
				FeatureTimingSink =
					GetGroundTruthAmbientOcclusionFeatureTimingQuerySink();
			TScopedRendererGPUTimingQuery FeatureTiming(
				CommandList, FeatureTimingSink
			);
			const FGroundTruthAmbientOcclusionTimingQuerySink TimingSink =
				GetGroundTruthAmbientOcclusionTimingQuerySink();
			bool bRendered = false;
			{
				TScopedRendererGPUTimingQuery RawTiming(CommandList, TimingSink);
				bRendered =
					GroundTruthAmbientOcclusionRenderer.RenderRaw_RenderThread(
						CommandList, AmbientOcclusionTargets,
						GBufferTargets->Normals, GBufferTargets->Surface,
						SceneDepth, RenderView
					);
				if (bRendered)
					RawTiming.Commit();
			}
			if (bRendered)
			{
				const FGroundTruthAmbientOcclusionCaptureSink CaptureSink =
					GetGroundTruthAmbientOcclusionCaptureSink();
				if (CaptureSink != nullptr)
					CaptureSink(
						CommandList, AmbientOcclusionTargets.Raw, false
					);

				const FGroundTruthAmbientOcclusionFilterTimingQuerySink
					FilterTimingSink =
						GetGroundTruthAmbientOcclusionFilterTimingQuerySink();
				TScopedRendererGPUTimingQuery FilterTiming(
					CommandList, FilterTimingSink
				);
				const bool bFiltered =
					GroundTruthAmbientOcclusionRenderer.RenderFilter_RenderThread(
						CommandList, AmbientOcclusionTargets,
						GBufferTargets->Normals, GBufferTargets->Surface,
						SceneDepth, RenderView
					);
				FilterTiming.End();
				const FGroundTruthAmbientOcclusionResolveTimingQuerySink
					ResolveTimingSink =
						GetGroundTruthAmbientOcclusionResolveTimingQuerySink();
				bool bResolved = false;
				if (bFiltered)
				{
					TScopedRendererGPUTimingQuery ResolveTiming(
						CommandList, ResolveTimingSink
					);
					bResolved =
						GroundTruthAmbientOcclusionRenderer.RenderResolve_RenderThread(
							CommandList, AmbientOcclusionTargets,
							GBufferTargets->Normals, GBufferTargets->Surface,
							SceneDepth, RenderView
						);
					ResolveTiming.End();
					FeatureTiming.End();
					if (bResolved)
						ResolveTiming.Commit();
				}
				FeatureTiming.End();
				if (bResolved)
				{
					FeatureTiming.Commit();
					if (Options.GroundTruthAmbientOcclusionDebugMode
						== EGroundTruthAmbientOcclusionDebugMode::Raw)
					{
						std::swap(
							AmbientOcclusionTargets.Raw,
							AmbientOcclusionTargets.Scratch
						);
						const bool bRawDiagnosticRendered =
							GroundTruthAmbientOcclusionRenderer.RenderRaw_RenderThread(
								CommandList, AmbientOcclusionTargets,
								GBufferTargets->Normals,
								GBufferTargets->Surface,
								SceneDepth, RenderView
							);
						std::swap(
							AmbientOcclusionTargets.Raw,
							AmbientOcclusionTargets.Scratch
						);
						Result.bRawDiagnosticUsesScratch =
							bRawDiagnosticRendered;
					}
					Result.Status = EScenePassStatus::Complete;
					++Telemetry.View.AmbientOcclusion.GroundTruthAmbientOcclusionEnabledViews;
					if (AmbientOcclusionTargets.Quality
						== EGroundTruthAmbientOcclusionQuality::HalfResolution)
						++Telemetry.View.AmbientOcclusion.GroundTruthAmbientOcclusionHalfResolutionViews;
					else
						++Telemetry.View.AmbientOcclusion.GroundTruthAmbientOcclusionFullResolutionViews;
					Telemetry.View.AmbientOcclusion.GroundTruthAmbientOcclusionActiveBytes =
						FGroundTruthAmbientOcclusionRenderer::
							CalculateTargetBytes(Width, Height, AmbientOcclusionTargets.Quality);
					if (Options.GroundTruthAmbientOcclusionDebugMode
						!= EGroundTruthAmbientOcclusionDebugMode::Disabled)
					{
						++Telemetry.View.AmbientOcclusion.GroundTruthAmbientOcclusionDebugViews;
					}
					FilterTiming.Commit();
					if (CaptureSink != nullptr)
						CaptureSink(
							CommandList, AmbientOcclusionTargets.Raw, true
						);
				}
				else if (!bFiltered)
				{
					Result.Status = EScenePassStatus::Failed;
					++Telemetry.View.AmbientOcclusion.GroundTruthAmbientOcclusionFilterPassFailures;
				}
				else
				{
					Result.Status = EScenePassStatus::Failed;
					++Telemetry.View.AmbientOcclusion.GroundTruthAmbientOcclusionResolvePassFailures;
				}
			}
			else
			{
				Result.Status = EScenePassStatus::Failed;
				++Telemetry.View.AmbientOcclusion.GroundTruthAmbientOcclusionRawPassFailures;
			}
		}

		return Result;
	}
	} // namespace
} // namespace Durin
