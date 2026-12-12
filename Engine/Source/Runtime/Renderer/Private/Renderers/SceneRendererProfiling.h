#pragma once

#include "Renderers/RendererProfilingSamples.h"

#include "CoreMinimal.h"

#include "RendererAPI.h"
#include "RDG/RDGDiagnostics.h"
#include "RHIResources.h"
#include "RHI.h"
#include "RHICommandList.h"

namespace Durin
{
	class FRHICommandListImmediate;
	class FRHITexture;
	struct FSceneRenderPlan;
	// Development-only recording failures exercise outcome propagation and abort.
	enum class ESceneRasterFailure : uint8
	{
		None,
		Forward,
		HybridBootstrap,
		ProductionDeferred,
		GBuffer,
	};
	enum class EGPUCullingFailure : uint8
	{
		None, ShaderUnavailable, PipelineUnavailable, MetadataBudget, CommandAdmission,
	};
	// Simulates asynchronous resource preparation for route admission regressions.
	enum class EScenePreparationPending : uint8
	{
		None, AmbientOcclusion, CloudComposite, CloudTemporal
	};
	enum class EWaterVolumeReadback : uint8 { None, ViewTransmission, BedTransmission, RefractionOffset, SurfaceNormal, MouthSurface };

	enum class ESceneResourceFailure : uint8
	{
		None, LocalLightAllocation, PostProcessMaterialPreparation, PostProcessMaterialView,
		CloudSpatialUniform, CloudTemporalUniform, CloudCompositeUniform
	};

	namespace RendererPrivate { enum class EMeshPipelinePass : uint8; }
	struct FMeshDrawRejection
	{
		RendererPrivate::EMeshPipelinePass Pass{};
		std::optional<uint64> Primitive;
	};

	struct FPendingMesh
	{
		uint64 Primitive;
		// An unset cascade targets the camera view.
		std::optional<uint32> ShadowCascade;
	};

	struct FRendererComparisonSettings
	{
		bool bForceClusteredLocalLights = false;
		bool bForceFragmentVolumetricCloud = false;
		bool bDisableWaterReflections = false;
	};

	struct FRendererFaultInjection
	{
		ESceneResourceFailure ResourceFailure = ESceneResourceFailure::None;
		EGPUCullingFailure GPUCullingFailure = EGPUCullingFailure::None;
		ESceneRasterFailure RasterFailure = ESceneRasterFailure::None;
		EScenePreparationPending PendingFeature = EScenePreparationPending::None;
		std::optional<FPendingMesh> PendingMesh;
		FMeshDrawRejection RejectDraw;

		auto ApplyPreparationPending(EScenePreparationPending Feature) const -> bool;
	};

	// The renderer snapshots these independent test inputs together at submission.
	struct FRendererQualificationPolicy
	{
		FRendererComparisonSettings Comparison;
		FRendererFaultInjection Faults;
		EWaterVolumeReadback WaterVolumeReadback = EWaterVolumeReadback::None;
		// Invoked synchronously after draw admission. The plan is borrowed only for this call.
		std::function<void(const FSceneRenderPlan&)> ObserveAdmittedDraws;
	};

	// Installs one render-thread qualification policy for the lexical duration
	// of a test/tool submission. The pipeline snapshots it for each view.
	class RENDERER_API FScopedRendererQualificationPolicy final
	{
	public:
		explicit FScopedRendererQualificationPolicy(
			FRendererQualificationPolicy Policy);
		~FScopedRendererQualificationPolicy();

		FScopedRendererQualificationPolicy(
			const FScopedRendererQualificationPolicy&) = delete;
		auto operator=(const FScopedRendererQualificationPolicy&)
			-> FScopedRendererQualificationPolicy& = delete;

	private:
		FRendererQualificationPolicy Previous;
	};

	template<typename TimingQuerySink>
	class TScopedRendererGPUTimingQuery final
	{
	public:
		TScopedRendererGPUTimingQuery(
			FRHICommandListImmediate& InCommandList, TimingQuerySink InSink)
			: CommandList(InCommandList), Sink(InSink)
		{
			if (Sink == nullptr || !ShouldSampleRHIGPUTiming()) return;
			Query = GDynamicRHI->RHICreateGPUTimingQuery();
			if (Query) CommandList.BeginGPUTimingQuery(Query);
		}
		~TScopedRendererGPUTimingQuery() { End(); }
		TScopedRendererGPUTimingQuery(
			const TScopedRendererGPUTimingQuery&) = delete;
		auto operator=(const TScopedRendererGPUTimingQuery&)
			-> TScopedRendererGPUTimingQuery& = delete;
		auto End() -> void
		{
			if (Query && !bEnded)
			{
				CommandList.EndGPUTimingQuery(Query);
				bEnded = true;
			}
		}
		auto Commit() -> void
		{
			if (!Query || bCommitted) return;
			End();
			Sink(Query);
			bCommitted = true;
		}

	private:
		FRHICommandListImmediate& CommandList;
		TimingQuerySink Sink;
		FGPUTimingQueryRHIRef Query;
		bool bEnded = false;
		bool bCommitted = false;
	};

	RENDERER_API auto GetRendererQualificationPolicy() -> FRendererQualificationPolicy;
	RENDERER_API auto PublishSceneRenderGraphDiagnostics(
		const FRDGBuilder& Graph,
		FRDGCapture* OutCapture = nullptr) -> void;
}
