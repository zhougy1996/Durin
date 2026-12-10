#include "Renderers/SceneRenderTelemetry.h"

#include "Renderers/StaticMeshRenderPreparation.h"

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

	auto BuildSceneViewStatistics(const FViewRenderTelemetry& Telemetry)
		-> FSceneViewStatistics
	{
		FSceneViewStatistics Result;
		Result.Visibility.SubmittedPrimitives = Telemetry.Visibility.SubmittedPrimitives;
		Result.Visibility.VisiblePrimitives = Telemetry.Visibility.VisiblePrimitives;
		Result.StaticMesh.Primitives = Telemetry.StaticMesh.PreparedStaticMeshPrimitives;
		Result.SplineMesh.Primitives = Telemetry.SplineMesh.PreparedSplineMeshPrimitives;

		Result.SplineMesh.Triangles = Telemetry.SplineMesh.PreparedSplineMeshTriangles;
		Result.StaticMesh.Triangles = Telemetry.StaticMesh.PreparedStaticMeshTriangles
									  - std::min(Telemetry.StaticMesh.PreparedStaticMeshTriangles, Telemetry.SplineMesh.PreparedSplineMeshTriangles);
		Result.Summary.Triangles = AddSaturated(
			Result.StaticMesh.Triangles, Result.SplineMesh.Triangles
		);
		Result.Shadow.Triangles = Telemetry.DirectionalShadow.ShadowPreparedTriangles;

		// Receiver native submissions already include GBuffer and forward/translucent draws.
		Result.StaticMesh.DrawCalls = Telemetry.StaticMesh.NativeDrawSubmissions;
		Result.Shadow.DrawCalls = Telemetry.DirectionalShadow.ShadowNativeDrawSubmissions;
		Result.Lights.Directional = Telemetry.Lighting.SelectedDirectionalLights;
		Result.Lights.Point = Telemetry.Lighting.SelectedPointLights;
		Result.Lights.Spot = Telemetry.Lighting.SelectedSpotLights;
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
		Telemetry.StaticMesh.VisibleStaticMeshCandidates = StaticMeshes.VisibleLocalCandidates;
		Telemetry.StaticMesh.DrawDescriptionReuses = StaticMeshes.DrawDescriptionReuses;
		Telemetry.StaticMesh.DrawDescriptionBuilds = StaticMeshes.DrawDescriptionBuilds;
		Telemetry.StaticMesh.RejectedStaticMeshPrimitives = StaticMeshes.RejectedPrimitives
												- std::min(StaticMeshes.RejectedPrimitives, StaticMeshes.RejectedSplinePrimitives);
		Telemetry.SplineMesh.VisibleSplineMeshCandidates = StaticMeshes.VisibleSplineCandidates;
		Telemetry.SplineMesh.RejectedSplineMeshPrimitives = StaticMeshes.RejectedSplinePrimitives;
		Telemetry.SplineMesh.PreparedSplineMeshSections = StaticMeshes.PreparedSplineSections;
		Telemetry.SplineMesh.RetainedSplineMeshDeformationBytes = StaticMeshes.RetainedSplineDeformationBytes;
		Telemetry.SplineMesh.AcceptedSplineMeshDynamicUpdates = StaticMeshes.AcceptedSplineDynamicUpdates;
		Telemetry.StaticMesh.PreparedStaticMeshSections = StaticMeshes.SelectedSections;
		Telemetry.StaticMesh.StaticMeshProjectedSizeFallbacks =
			StaticMeshes.ProjectedSizeFallbacks;
		Telemetry.StaticMesh.StaticMeshResourceFallbacks = StaticMeshes.ResourceFallbacks;
		Telemetry.StaticMesh.RequestedStaticMeshLODHistogram =
			StaticMeshes.RequestedLODHistogram;
		Telemetry.StaticMesh.SelectedStaticMeshLODHistogram =
			StaticMeshes.SelectedLODHistogram;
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
		Telemetry.StaticMesh.StaticMeshPipelineTransitions =
			StaticMeshes.PipelineTransitions;
		Telemetry.StaticMesh.StaticMeshMaterialTransitions =
			StaticMeshes.MaterialTransitions;
		Telemetry.StaticMesh.StaticMeshVertexFactoryTransitions =
			StaticMeshes.VertexFactoryTransitions;
		Telemetry.StaticMesh.StaticMeshGeometryTransitions =
			StaticMeshes.GeometryTransitions;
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
		Telemetry.StaticMesh.SurfaceMaterialPreparations = Resolved.Observations.SurfaceMaterialPreparations;
		Telemetry.StaticMesh.PreparedSurfaceBindingBatches = Resolved.Observations.PreparedSurfaceBindingBatches;
	}

	auto FSceneTelemetryPublication::Commit(const FPreparedStaticMeshView& StaticMeshes, const FResolvedStaticMeshView& Resolved) -> void
	{
		if (bCommitted) return;
		bCommitted = true;
		const auto Sink = GViewRenderTelemetrySink.load(std::memory_order_acquire);
		if (!OutStatistics && !Sink) return;

		auto& View = Telemetry.View;
		View.StaticMesh.PreparedStaticMeshPrimitives = StaticMeshes.PreparedLocalPrimitives;
		View.SplineMesh.PreparedSplineMeshPrimitives = StaticMeshes.PreparedSplinePrimitives;
		View.StaticMesh.PreparedStaticMeshTriangles = StaticMeshes.SelectedTriangles;
		View.SplineMesh.PreparedSplineMeshTriangles = StaticMeshes.PreparedSplineTriangles;
		View.StaticMesh.NativeDrawSubmissions = Resolved.Observations.NativeDrawSubmissions;
		if (Sink)
		{
			ReduceDetailedStaticMeshTelemetry(StaticMeshes, Resolved, View);
			Sink(View);
		}
		if (OutStatistics)
			*OutStatistics = BuildSceneViewStatistics(View);
	}
} // namespace Durin
