#pragma once

#include "CoreMinimal.h"
#include "RendererAPI.h"
#include "GPUScene.h"
#include "Rendering/MeshBatch.h"
#include "Rendering/PrimitiveCustomData.h"
#include "PrimitiveSceneShaderData.h"
#include "InstanceUniformShaderParameters.h"
#include "RDG/RDG.h"

namespace Durin
{
	class FPrimitiveSceneInfo;
	class FGPUSceneDynamicContext;
	// Owned by the author of a single scene graph, including standalone captures.
	class FSceneUniformBuffer
	{
	public:
		auto Set(const FGPUScene& Scene) -> void
		{
			require(!GPUScene);
			GPUScene = &Scene;
		}
		auto IsFor(const FGPUScene& Scene) const -> bool { return GPUScene == &Scene; }
		RENDERER_API auto GetBuffer(FRDGBuilder& GraphBuilder) -> TRDGUniformBufferRef<FGPUSceneResourceParameters>;
	private:
		friend struct FSceneUniformBufferTestAccess;
		const FGPUScene* GPUScene = nullptr;
		TRDGUniformBufferRef<FGPUSceneResourceParameters> Buffer;
	};

	struct FGPUScenePrimitiveData
	{
		uint32 InstanceId = INDEX_NONE_U32;
		std::shared_ptr<const FMeshInstanceRuns> Runs;
		auto HasInstanceId() const -> bool { return InstanceId != INDEX_NONE_U32; }
		auto GetRunInstanceCount() const -> uint32 { return Runs ? Runs->NumInstances : 0; }
		auto FitsInstanceCount(uint32 Count) const -> bool
		{
			return InstanceId < Count && (!Runs || std::ranges::all_of(Runs->Runs, [this, Count](const auto& Run) {
				return uint64(InstanceId) + Run.FirstRelativeInstance + Run.NumInstances <= Count;
			}));
		}
	};

	struct FDynamicPrimitiveShaderData
	{
		FMatrix LocalToWorld{1.0};
		FBox WorldBounds;
		FPrimitiveCustomData CustomPrimitiveData;
		FPrimitiveCustomData CustomInstanceData;
	};

	// Only the submission owns allocations. Passes copy IDs and retain immutable relative runs.
	struct FGPUSceneView
	{
		FGPUSceneDynamicContext* Context = nullptr;
		uint64 PersistentRevision = 0;
		uint32 FirstDynamicInstance = 0;
		uint32 NumDynamicInstances = 0;

		RENDERER_API auto GetPersistentInstance(const FPrimitiveSceneInfo& Info, const FMeshBatch& Mesh) const -> FGPUScenePrimitiveData;
		RENDERER_API auto MatchesSubmission(const FGPUSceneDynamicContext& Expected) const -> bool;
		RENDERER_API auto Bind(FGPUSceneDynamicContext& Submission, uint64 Revision,
			std::span<const FDynamicPrimitiveShaderData> Dynamic) -> bool;
	};
	// A submission-scoped upload owner for dynamic/unpublished mesh facts. Scene
	// members reuse persistent attributes; ID lists belong to this submission.
	class FGPUSceneDynamicContext
	{
	public:
		RENDERER_API explicit FGPUSceneDynamicContext(std::shared_ptr<FGPUScene> InGPUScene = {});
		RENDERER_API ~FGPUSceneDynamicContext();
		FGPUSceneDynamicContext(const FGPUSceneDynamicContext&) = delete;
		auto operator=(const FGPUSceneDynamicContext&) -> FGPUSceneDynamicContext& = delete;
		RENDERER_API auto RegisterGraphUse(const FRDGBuilder& Graph) -> bool;
		RENDERER_API auto UploadInstanceIds(FRDGBuilder& Graph, std::span<const uint32> Ids) -> FRDGBufferRef;
		auto GetAttributeUploadRanges() const -> uint32 { return PendingUpdate.UploadRanges; }
		auto GetGPUScene() const -> FGPUScene& { return *GPUScene; }
		auto IsUsingPersistentGPUScene() const -> bool { return !bStandaloneScene; }
		RENDERER_API auto Upload(FRDGBuilder& Graph) -> bool;

	private:
		friend struct FGPUSceneView;
		uint64 BoundRevision = 0;
		std::shared_ptr<FGPUScene> GPUScene;
		std::vector<FGPUSceneDynamicAllocation> Allocations;
		bool bStandaloneScene = false;
		enum class ECollectionState : uint8 { Empty, Collecting, Frozen };
		ECollectionState CollectionState = ECollectionState::Empty;
		FGPUSceneUpdateResult PendingUpdate;
		std::vector<std::pair<FRDGPassHandle, uint32>> InstanceIdUploads;
	};

}
