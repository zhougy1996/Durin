#pragma once

#include "CoreMinimal.h"
#include "RDG/RDGParameters.h"

#include "RendererAPI.h"

#include "Renderers/MeshRenderPreparationCommon.h"
#include "Renderers/MeshPipelineDescription.h"
#include "RHIResources.h"
#include "SceneView.h"
#include "Renderers/GPUSceneRendering.h"
#include "Renderers/InstanceCullingDrawParams.h"

namespace Durin
{
	namespace RendererPrivate
	{
		struct FParallelMeshDrawCommandPass;
		struct FDynamicMeshCommandBuildContext;

		inline auto SelectMeshPassForView(ERenderPreparationMode Mode, bool Deferred, bool Sky,
			EMeshBasePass Bucket, bool Water) -> EMeshPipelinePass
		{
			using P = EMeshPipelinePass;
			if (Mode == ERenderPreparationMode::ShadowDepth) return P::ShadowDepth;
			if (Mode == ERenderPreparationMode::HitProxy) return P::HitProxy;
			if (Mode == ERenderPreparationMode::SkyCapture) return P::Sky;
			if (Sky) return Deferred ? P::HybridSky : P::Sky;
			if (!Deferred) return P::Forward;
			if (Bucket == EMeshBasePass::Translucent) return P::SortedTranslucency;
			return Water ? P::SingleLayerWater : P::GBuffer;
		}
	}

	// Larger values draw first. View depth is signed along the engine's +X
	// camera axis and is independent of the projection's device-depth convention.
	inline auto ComputeTranslucentSortDepth(
		const FSceneView& View, const FVector3& WorldCenter) -> double
	{
		const auto Policy = View.Settings.Mode.TranslucentSortPolicy;
		constexpr double ProjectionKindEpsilon = 1.0e-12;
		const bool bOrthographic = std::abs(View.ProjectionMatrix[0][3]) <= ProjectionKindEpsilon
			&& std::abs(View.ProjectionMatrix[1][3]) <= ProjectionKindEpsilon
			&& std::abs(View.ProjectionMatrix[2][3]) <= ProjectionKindEpsilon
			&& std::abs(View.ProjectionMatrix[3][3]) > ProjectionKindEpsilon;
		if (Policy == ETranslucentSortPolicy::ViewDepth
			|| (Policy == ETranslucentSortPolicy::Projection && bOrthographic))
		{
			return (View.ViewMatrix * FVector4(WorldCenter, 1.0)).x;
		}
		const FVector3 Offset = WorldCenter - View.ViewLocation;
		return Math::Dot(Offset, Offset);
	}

	struct FStaticMeshRenderObservations
	{
		size_t VisibleLocalCandidates = 0;
		size_t VisibleSplineCandidates = 0;
		size_t PreparedLocalPrimitives = 0;
		size_t PreparedSplinePrimitives = 0;
		size_t RejectedSplinePrimitives = 0;
		size_t PreparedSplineSections = 0;
		size_t PreparedSplineTriangles = 0;
		size_t AcceptedSplineDynamicUpdates = 0;
		size_t RejectedPrimitives = 0;
		size_t ProjectedSizeFallbacks = 0;
		size_t ResourceFallbacks = 0;
		size_t SelectedSections = 0;
		size_t SelectedTriangles = 0;
		size_t OpaqueSections = 0;
		size_t MaskedSections = 0;
		size_t TranslucentSections = 0;
		size_t OpaqueTriangles = 0;
		size_t MaskedTriangles = 0;
		size_t TranslucentTriangles = 0;
		size_t Withheld = 0;
		size_t DynamicBuilds = 0;
		size_t PersistentCommandHits = 0;
		size_t PersistentCommandMisses = 0;
		size_t ResourcePreparationAttemptedDraws = 0;
		size_t ResourcePreparationSuccessfulDraws = 0;
		size_t ResourcePreparationRejectedDraws = 0;
		size_t AttemptedDraws = 0;
		size_t SuccessfulDraws = 0;
		size_t NativeDrawSubmissions = 0;
		size_t RejectedDraws = 0;
		size_t GBufferAttemptedDraws = 0;
		size_t GBufferSuccessfulDraws = 0;
		size_t GBufferRejectedDraws = 0;
		size_t GBufferLocalAttemptedDraws = 0;
		size_t GBufferLocalSuccessfulDraws = 0;
		size_t GBufferLocalDirectSubmissions = 0;
		size_t GBufferIndirectSubmissions = 0;
		size_t GBufferLocalRejectedDraws = 0;
		size_t GBufferLocalSkippedDraws = 0;
		size_t GBufferSplineAttemptedDraws = 0;
		size_t GBufferSplineSuccessfulDraws = 0;
		size_t GBufferSplineRejectedDraws = 0;
		size_t GBufferSplineSkippedDraws = 0;

		FRDGPassHandle GBufferPass;
		size_t GBufferExpectedDraws = 0;
		auto CanPublishGBufferFeedback(FRDGBuilder& Graph) const -> bool;
		auto HasCompleteGBufferDraws(size_t Expected) const -> bool
		{
			return Expected && !GBufferRejectedDraws && GBufferAttemptedDraws == Expected
				&& GBufferSuccessfulDraws == Expected;
		}
	};

	struct FSkyLightingGeneration;
	struct FMeshMaterialUniforms
	{
		FRHIUniformBufferRange Uniform;
		std::vector<FRHIUniformBufferRange> CollectionUniforms;
	};

	struct FMeshDrawCommandPassSet
	{
		struct FMeshPassDeleter
		{
			RENDERER_API auto operator()(RendererPrivate::FParallelMeshDrawCommandPass* Pass) const -> void;
			RENDERER_API auto operator()(RendererPrivate::FDynamicMeshCommandBuildContext* Work) const -> void;
		};
		using FMeshPassPtr = std::unique_ptr<RendererPrivate::FParallelMeshDrawCommandPass, FMeshPassDeleter>;
		RENDERER_API auto Get(RendererPrivate::EMeshPipelinePass Pass) -> RendererPrivate::FParallelMeshDrawCommandPass&;
		RENDERER_API auto Get(RendererPrivate::EMeshPipelinePass Pass) const -> const RendererPrivate::FParallelMeshDrawCommandPass&;
		void ReduceDynamicMeshStats();
		uint64 LitMeshPassMask = 0;
		RendererPrivate::FMeshDrawCommandPassStats* GBufferPassStats = nullptr;
		RENDERER_API auto UploadInstanceIds(FRDGBuilder& Graph, std::initializer_list<RendererPrivate::EMeshPipelinePass> Passes,
			FInstanceCullingDrawParams& Output) const -> bool;
		FGPUSceneView GPUSceneView;
		std::shared_ptr<const FSkyLightingGeneration> Environment;
		std::vector<std::shared_ptr<const struct FDynamicMeshElements>> DynamicMeshes;
		std::deque<FMeshMaterialUniforms> MaterialUniforms;
		FStaticMeshRenderObservations Observations;
		std::unique_ptr<RendererPrivate::FDynamicMeshCommandBuildContext, FMeshPassDeleter> DynamicCommands;
		// Drain pass tasks before releasing their batch and uniform inputs on early exits.
		std::array<FMeshPassPtr, RendererPrivate::MeshPassSlotCount> Entries;
	};

} // namespace Durin
