#include "Renderers/SceneRenderTelemetry.h"

#include "Renderers/ForwardLighting.h"
#include "Renderers/ViewInfo.h"
#include "Renderers/SceneRenderGraphTypes.h"

namespace Durin
{
	namespace
	{
		std::atomic<FViewRenderTelemetrySink> GViewRenderTelemetrySink = nullptr;

		auto AddSaturated(uint64 A, uint64 B) -> uint64
		{
			return B > std::numeric_limits<uint64>::max() - A
				? std::numeric_limits<uint64>::max() : A + B;
		}
	}

	auto SetViewRenderTelemetrySink(FViewRenderTelemetrySink Sink) -> void
	{
		GViewRenderTelemetrySink.store(Sink, std::memory_order_release);
	}

	auto IsViewRenderTelemetryObserved() -> bool
	{
		return GViewRenderTelemetrySink.load(std::memory_order_acquire) != nullptr;
	}

	static auto BuildSceneViewStatistics(
		const FViewRenderTelemetry& Telemetry,
		const FPreparedStaticMeshView& Prepared,
		const FViewInfo& RenderView,
		const FSortedLightSetSceneInfo& SortedLightSet
	) -> FSceneViewStatistics
	{
		const auto& Resolved = RenderView.Resolved.Scene;
		FSceneViewStatistics Result;
		Result.Visibility = Telemetry.Visibility;
		Result.StaticMesh.Primitives = Prepared.PreparedLocalPrimitives;
		Result.SplineMesh.Primitives = Prepared.PreparedSplinePrimitives;

		Result.SplineMesh.Triangles = Prepared.PreparedSplineTriangles;
		Result.StaticMesh.Triangles = Prepared.SelectedTriangles
									  - std::min(Prepared.SelectedTriangles, Prepared.PreparedSplineTriangles);
		Result.Summary.Triangles = AddSaturated(
			Result.StaticMesh.Triangles, Result.SplineMesh.Triangles
		);
		Result.Shadow.Triangles = Telemetry.DirectionalShadow.ShadowPreparedTriangles;

		// Receiver native submissions already include GBuffer and forward/translucent draws.
		Result.StaticMesh.DrawCalls = Resolved.Receiver.StaticMeshes.Observations.NativeDrawSubmissions;
		Result.Shadow.DrawCalls = Telemetry.DirectionalShadow.ShadowNativeDrawSubmissions;
		Result.Lights.Directional = static_cast<uint32>(RenderView.VisibleDirectionalLights.size());
		for (const auto& Light : RenderView.GetVisibleLocalLights(SortedLightSet))
		{
			if (Light.SortKey == FSortedLightSceneInfo::ESortKey::Point) ++Result.Lights.Point;
			else ++Result.Lights.Spot;
		}
		Result.Shadow.Cascades = static_cast<uint32>(std::min<size_t>(
			Telemetry.DirectionalShadow.ShadowCascadeCount, std::numeric_limits<uint32>::max()
		));
		Result.Shadow.bEnabled = Telemetry.DirectionalShadow.ShadowValidReceiverViews != 0
								 && Telemetry.DirectionalShadow.ShadowCascadeCount != 0;
		if (Telemetry.ContactShadow.ContactShadowDispatches != 0)
			Result.Shadow.ContactRoute = EContactShadowExecutionRoute::Compute;
		else if (Telemetry.ContactShadow.ContactShadowDraws != 0)
			Result.Shadow.ContactRoute = EContactShadowExecutionRoute::Fragment;
		Result.Shadow.bContactEnabled = Result.Shadow.ContactRoute != EContactShadowExecutionRoute::None;
		auto& Cloud = Result.VolumetricCloud;
		Cloud.Quality = Telemetry.VolumetricCloud.VolumetricCloudQuality;
		Cloud.DebugMode = Telemetry.VolumetricCloud.VolumetricCloudDebugMode;
		Cloud.TargetWidth = Telemetry.VolumetricCloud.VolumetricCloudTargetWidth;
		Cloud.TargetHeight = Telemetry.VolumetricCloud.VolumetricCloudTargetHeight;
		Cloud.OutputWidth = Telemetry.VolumetricCloud.VolumetricCloudOutputWidth;
		Cloud.OutputHeight = Telemetry.VolumetricCloud.VolumetricCloudOutputHeight;
		Cloud.PrimarySamples = Telemetry.VolumetricCloud.VolumetricCloudPrimarySamples;
		Cloud.LightSamples = Telemetry.VolumetricCloud.VolumetricCloudLightSamples;
		Cloud.ShadowSamples = Telemetry.VolumetricCloud.VolumetricCloudShadowSamples;
		Cloud.ActiveBytes = Telemetry.VolumetricCloud.VolumetricCloudActiveBytes;
		Cloud.RetainedBytes = Telemetry.VolumetricCloud.VolumetricCloudRetainedBytes;
		Cloud.HistoryBytes = Telemetry.VolumetricCloud.VolumetricCloudHistoryBytes;
		Cloud.ShadowActiveBytes = Telemetry.VolumetricCloud.VolumetricCloudShadowActiveBytes;
		Cloud.ShadowRetainedBytes = Telemetry.VolumetricCloud.VolumetricCloudShadowRetainedBytes;
		Cloud.bEnabled = Telemetry.VolumetricCloud.VolumetricCloudCompositeDraws != 0;
		Cloud.bHistoryAvailable = Telemetry.VolumetricCloud.VolumetricCloudTemporalDraws != 0;
		Cloud.bHistoryAccepted = Telemetry.VolumetricCloud.VolumetricCloudHistoryAccepted != 0;
		if (Telemetry.VolumetricCloud.VolumetricCloudDispatches != 0)
			Cloud.Route = EVolumetricCloudExecutionRoute::Compute;
		else if (Telemetry.VolumetricCloud.VolumetricCloudDraws != 0)
			Cloud.Route = EVolumetricCloudExecutionRoute::Fragment;
		if (Telemetry.VolumetricCloud.VolumetricCloudShadowDispatches != 0)
			Cloud.ShadowRoute = EVolumetricCloudExecutionRoute::Compute;
		else if (Telemetry.VolumetricCloud.VolumetricCloudShadowDraws != 0)
			Cloud.ShadowRoute = EVolumetricCloudExecutionRoute::Fragment;
		for (size_t Index = 0; Index < Telemetry.VolumetricCloud.VolumetricCloudRouteReasons.size(); ++Index)
		{
			if (Telemetry.VolumetricCloud.VolumetricCloudRouteReasons[Index] == 0) continue;
			Cloud.Reason = Index <= static_cast<size_t>(
				EVolumetricCloudRouteReason::FragmentTargetUnavailable)
				? static_cast<EVolumetricCloudRouteReason>(Index)
				: EVolumetricCloudRouteReason::Unknown;
			break;
		}
		return Result;
	}

	static auto ReduceDetailedStaticMeshTelemetry(
		const FPreparedStaticMeshView& StaticMeshes,
		const FResolvedStaticMeshView& Resolved,
		FViewRenderTelemetry& Telemetry
	) -> void
	{
		Telemetry.StaticMesh.PreparedStaticMeshPrimitives = StaticMeshes.PreparedLocalPrimitives;
		Telemetry.SplineMesh.PreparedSplineMeshPrimitives = StaticMeshes.PreparedSplinePrimitives;
		Telemetry.StaticMesh.PreparedStaticMeshTriangles = StaticMeshes.SelectedTriangles;
		Telemetry.SplineMesh.PreparedSplineMeshTriangles = StaticMeshes.PreparedSplineTriangles;
		Telemetry.StaticMesh.NativeDrawSubmissions = Resolved.Observations.NativeDrawSubmissions;
		Telemetry.StaticMesh.VisibleStaticMeshCandidates = StaticMeshes.VisibleLocalCandidates;
		Telemetry.StaticMesh.DrawDescriptionReuses = StaticMeshes.DrawDescriptionReuses;
		Telemetry.StaticMesh.DrawDescriptionBuilds = StaticMeshes.DrawDescriptionBuilds;
		Telemetry.StaticMesh.RejectedStaticMeshPrimitives = StaticMeshes.RejectedPrimitives
												- std::min(StaticMeshes.RejectedPrimitives, StaticMeshes.RejectedSplinePrimitives);
		Telemetry.SplineMesh.VisibleSplineMeshCandidates = StaticMeshes.VisibleSplineCandidates;
		Telemetry.SplineMesh.RejectedSplineMeshPrimitives = StaticMeshes.RejectedSplinePrimitives;
		Telemetry.SplineMesh.PreparedSplineMeshSections = StaticMeshes.PreparedSplineSections;
		Telemetry.SplineMesh.AcceptedSplineMeshDynamicUpdates = StaticMeshes.AcceptedSplineDynamicUpdates;
		Telemetry.StaticMesh.PreparedStaticMeshSections = StaticMeshes.SelectedSections;
		Telemetry.StaticMesh.StaticMeshProjectedSizeFallbacks =
			StaticMeshes.ProjectedSizeFallbacks;
		Telemetry.StaticMesh.StaticMeshResourceFallbacks = StaticMeshes.ResourceFallbacks;
		Telemetry.StaticMesh.OpaqueStaticMeshSections = StaticMeshes.OpaqueSections;
		Telemetry.StaticMesh.MaskedStaticMeshSections = StaticMeshes.MaskedSections;
		Telemetry.StaticMesh.TranslucentStaticMeshSections =
			StaticMeshes.TranslucentSections;
		Telemetry.StaticMesh.OpaqueStaticMeshTriangles = StaticMeshes.OpaqueTriangles;
		Telemetry.StaticMesh.MaskedStaticMeshTriangles = StaticMeshes.MaskedTriangles;
		Telemetry.StaticMesh.TranslucentStaticMeshTriangles =
			StaticMeshes.TranslucentTriangles;
		Telemetry.StaticMesh.OpaqueStaticMeshStateGroups = StaticMeshes.OpaqueStateGroups;
		Telemetry.StaticMesh.MaskedStaticMeshStateGroups = StaticMeshes.MaskedStateGroups;
		Telemetry.StaticMesh.OpaqueStaticMeshInputStateGroups =
			StaticMeshes.OpaqueInputStateGroups;
		Telemetry.StaticMesh.MaskedStaticMeshInputStateGroups =
			StaticMeshes.MaskedInputStateGroups;
		Telemetry.StaticMesh.StaticMeshResourceAttemptedDraws =
			Resolved.Observations.ResourcePreparationAttemptedDraws;
		Telemetry.StaticMesh.StaticMeshResourceSuccessfulDraws =
			Resolved.Observations.ResourcePreparationSuccessfulDraws;
		Telemetry.StaticMesh.StaticMeshResourceRejectedDraws =
			Resolved.Observations.ResourcePreparationRejectedDraws;
		Telemetry.StaticMesh.StaticMeshAttemptedDraws = Resolved.Observations.AttemptedDraws;
		Telemetry.StaticMesh.StaticMeshSuccessfulDraws = Resolved.Observations.SuccessfulDraws;
		Telemetry.StaticMesh.StaticMeshRejectedDraws = Resolved.Observations.RejectedDraws;
		Telemetry.StaticMesh.PersistentCommandHits = Resolved.Observations.PersistentCommandHits;
		Telemetry.StaticMesh.PersistentCommandMisses = Resolved.Observations.PersistentCommandMisses;
		Telemetry.StaticMesh.PrimitiveUniformUploads = Resolved.Observations.PrimitiveUniformUploads;
	}

	static auto ReduceShadowTelemetry(std::span<const FResolvedStaticMeshView> Cascades,
		FViewRenderTelemetry& Telemetry, bool bDetailed) -> void
	{
		for (uint32 CascadeIndex = 0; CascadeIndex < Cascades.size(); ++CascadeIndex)
		{
			const auto& Observations = Cascades[CascadeIndex].Observations;
			Telemetry.DirectionalShadow.ShadowNativeDrawSubmissions += Observations.NativeDrawSubmissions;
			if (!bDetailed) continue;
			Telemetry.DirectionalShadow.ShadowPrimitiveUniformUploads += Observations.PrimitiveUniformUploads;
			Telemetry.DirectionalShadow.ShadowPrimitiveUniformReuses += Observations.PrimitiveUniformReuses;
			Telemetry.DirectionalShadow.ShadowPersistentCommandHits += Observations.PersistentCommandHits;
			Telemetry.DirectionalShadow.ShadowPersistentCommandMisses += Observations.PersistentCommandMisses;
			auto& CascadeTelemetry = Telemetry.DirectionalShadow.ShadowCascades[CascadeIndex];
			CascadeTelemetry.AttemptedDraws += Observations.AttemptedDraws;
			CascadeTelemetry.SuccessfulDraws += Observations.SuccessfulDraws;
			CascadeTelemetry.RejectedDraws += Observations.RejectedDraws;
			Telemetry.DirectionalShadow.ShadowAttemptedDraws += Observations.AttemptedDraws;
			Telemetry.DirectionalShadow.ShadowSuccessfulDraws += Observations.SuccessfulDraws;
		}
		if (!bDetailed) return;
		Telemetry.DirectionalShadow.ShadowRejectedDraws =
			Telemetry.DirectionalShadow.ShadowAttemptedDraws
				- Telemetry.DirectionalShadow.ShadowSuccessfulDraws;
	}

	auto FSceneRenderTelemetry::Publish(const FSceneRenderPlan& Prepared, const FViewInfo& RenderView,
		const FSortedLightSetSceneInfo& SortedLightSet, FSceneViewStatistics* OutStatistics) -> void
	{
		const auto Sink = GViewRenderTelemetrySink.load(std::memory_order_acquire);

		if (!Sink && !OutStatistics) return;
		const auto& Resolved = RenderView.Resolved.Scene;
		for (size_t I = 0; I < Resolved.DirectionalShadows.size(); ++I)
		{
			const auto& Shadow = Resolved.DirectionalShadows[I];
			const auto& Plan = Prepared.DirectionalShadows[I];
			auto& Stats = View.DirectionalShadow;
			for (uint32 Index = 0; Index < Plan.View.CascadeCount; ++Index)
			{
				const auto& Meshes = Plan.StaticMeshes[Index];
				Stats.ShadowStaticSplinePrimitiveFactBuilds += Meshes.SharedPrimitiveFactBuilds;
				Stats.ShadowSelectedLODFactBuilds += Meshes.SelectedLODFactBuilds;
				Stats.ShadowStaticSplineSectionFactBuilds += Meshes.SharedSectionFactBuilds;
				auto& Cascade = Stats.ShadowCascades[Index];
				Cascade.PreparedStaticMeshCasters += Meshes.PreparedLocalPrimitives;
				Cascade.PreparedSplineMeshCasters += Meshes.PreparedSplinePrimitives;
				Cascade.PreparedTriangles += Meshes.SelectedTriangles;
				Stats.ShadowPreparedStaticMeshCasters += Meshes.PreparedLocalPrimitives;
				Stats.ShadowPreparedSplineMeshCasters += Meshes.PreparedSplinePrimitives;
				Stats.ShadowPreparedTriangles += Meshes.SelectedTriangles;
			}
			if (Shadow.IsEnabled())
				ReduceShadowTelemetry(std::span(Shadow.StaticMeshes).first(Prepared.DirectionalShadows[I].View.CascadeCount),
					View, Sink != nullptr);
		}
		if (Sink)
		{
			View.LocalRecordUploadBytes = Resolved.Lighting.NumGridLights * sizeof(FForwardLocalLightUniform);
			ReduceDetailedStaticMeshTelemetry(Prepared.Receiver.StaticMeshes, Resolved.Receiver.StaticMeshes, View);
			Sink(View);
		}
		if (OutStatistics)
			*OutStatistics = BuildSceneViewStatistics(View, Prepared.Receiver.StaticMeshes, RenderView, SortedLightSet);
	}
} // namespace Durin
