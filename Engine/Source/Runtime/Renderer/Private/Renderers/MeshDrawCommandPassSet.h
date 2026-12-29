#pragma once

#include "CoreMinimal.h"

#include "RendererAPI.h"

#include "Renderers/MeshRenderPreparationCommon.h"
#include "Renderers/MeshPassTypes.h"
#include "RHIResources.h"
#include "SceneView.h"
#include "Renderers/GPUSceneRendering.h"

namespace Durin
{
	class FMeshBatchCollector;
	namespace RendererPrivate
	{
		struct FParallelMeshDrawCommandPass;
		struct FDynamicMeshCommandBuildContext;

		inline auto SelectMeshPassMaskForView(ERenderPreparationMode Mode, bool Deferred, bool Sky,
			EMeshBasePass Bucket, bool Water) -> uint64
		{
			using P = EMeshPipelinePass;
			if (Mode == ERenderPreparationMode::ShadowDepth) return MeshPassMask(P::ShadowDepth);
			if (Mode == ERenderPreparationMode::HitProxy) return MeshPassMask(P::HitProxy);
			if (Mode == ERenderPreparationMode::SkyCapture) return Sky ? MeshPassMask(P::Sky) : 0;
			if (Sky) return MeshPassMask(Deferred ? P::HybridSky : P::Sky);
			if (!Deferred) return MeshPassMask(P::Forward);
			if (Bucket == EMeshBasePass::Translucent) return MeshPassMask(P::SortedTranslucency);
			return Water ? MeshPassMask(P::SingleLayerWater) | MeshPassMask(P::SingleLayerWaterDepth)
				: MeshPassMask(P::GBuffer);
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
		RENDERER_API void WaitForPendingSetupTasks() const;
		uint64 LitMeshPassMask = 0;
		auto Find(RendererPrivate::EMeshPipelinePass Pass) -> RendererPrivate::FParallelMeshDrawCommandPass*
		{
			return Entries[static_cast<size_t>(Pass)].get();
		}
		FGPUSceneView GPUSceneView;
		// Draw commands borrow vertex and index buffers until recording completes.
		std::vector<std::shared_ptr<const FMeshBatchCollector>> DynamicCollectors;
		std::unique_ptr<RendererPrivate::FDynamicMeshCommandBuildContext, FMeshPassDeleter> DynamicCommands;
		// Drain pass tasks before releasing their batch inputs on early exits.
		std::array<FMeshPassPtr, RendererPrivate::MeshPassSlotCount> Entries;
	};

} // namespace Durin
