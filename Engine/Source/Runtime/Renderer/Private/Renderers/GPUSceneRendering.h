#pragma once

#include "CoreMinimal.h"
#include "RendererAPI.h"
#include "GPUSceneParameters.h"
#include "GPUScene.h"
#include "PrimitiveSceneShaderData.h"
#include "InstanceUniformShaderParameters.h"
#include "RDG/RDG.h"

namespace Durin
{
	class FGPUSceneDynamicContext;
	// Owned by the author of a single scene graph, including standalone captures.
	class FSceneUniformBuffer
	{
	public:
		auto Set(const FGPUSceneResourceParameters& Parameters) -> void
		{
			require(!GPUScene);
			GPUScene = Parameters;
		}
		RENDERER_API auto GetBuffer(FRDGBuilder& GraphBuilder) -> TRDGUniformBufferRef<FGPUSceneResourceParameters>;
	private:
		std::optional<FGPUSceneResourceParameters> GPUScene;
		TRDGUniformBufferRef<FGPUSceneResourceParameters> Buffer;
	};

	struct FGPUSceneBufferSet
	{
		std::array<FBufferRHIRef, 3> SceneData;
		FBufferRHIRef InstanceIds;
		std::shared_ptr<FGPUSceneDynamicContext> DynamicContext;
		bool bStandaloneScene = false;
		RENDERER_API auto GetShaderParameters() const -> FGPUSceneShaderParameters;
	};
	struct FGPUSceneInstanceRange
	{
		uint32 FirstInstance;
		uint32 NumInstances;
	};
	struct FGPUScenePrimitiveData
	{
		std::shared_ptr<const FGPUSceneBufferSet> Buffers;
		uint32 InstanceId = INDEX_NONE_U32;
		uint32 InstanceIdOffset = INDEX_NONE_U32;
		std::vector<FGPUSceneInstanceRange> InstanceRanges;
		uint32 RangeInstanceCount = 0;
	};
	// Immutable logical record identity. Sharing this record explicitly reuses its allocation.
	struct FGPUSceneDynamicPrimitiveData
	{
		FMatrix LocalToWorld{1.0};
		FBox WorldBounds;
		FPrimitiveCustomData CustomPrimitiveData, CustomInstanceData;
	};
	// Only dynamic records need allocation. Indices address the final draw data directly.
	class FGPUScenePrimitiveCollector
	{
	public:
		auto Add(uint32 Index, std::shared_ptr<const FGPUSceneDynamicPrimitiveData> Record) -> void
		{
			Primitives.emplace_back(Index, std::move(Record));
		}
		auto Commit(FGPUSceneDynamicContext& Context, std::span<FGPUScenePrimitiveData> Results) const -> bool;
	private:
		std::vector<std::pair<uint32, std::shared_ptr<const FGPUSceneDynamicPrimitiveData>>> Primitives;
	};
	// A submission-scoped upload owner for dynamic/unpublished mesh facts. Scene
	// members reuse persistent attributes; ID lists belong to this submission.
	class FGPUSceneDynamicContext : public std::enable_shared_from_this<FGPUSceneDynamicContext>
	{
	public:
		RENDERER_API explicit FGPUSceneDynamicContext(std::shared_ptr<FGPUScene> InGPUScene = {});
		RENDERER_API ~FGPUSceneDynamicContext();
		FGPUSceneDynamicContext(const FGPUSceneDynamicContext&) = delete;
		auto operator=(const FGPUSceneDynamicContext&) -> FGPUSceneDynamicContext& = delete;
		RENDERER_API auto RegisterGraphUse(const FRDGBuilder& Graph) -> bool;
		RENDERER_API auto UploadInstanceIds(FRHICommandListImmediate& Commands, std::span<const uint32> Ids, FRDGBuilder* Graph = nullptr) -> FBufferRHIRef;
		auto GetInstanceIdsParameter(FRDGBuilder& Graph, const FBufferRHIRef& Buffer) const -> FRDGBufferParameter;
		auto GetAttributeUploadRanges() const -> uint32 { return PendingUpdate ? PendingUpdate->UploadRanges : 0; }
		auto GetGPUScene() const -> FGPUScene& { return *GPUScene; }
		auto IsUsingPersistentGPUScene() const -> bool { return !bStandaloneScene; }
		auto CommitPrimitives(std::span<FGPUScenePrimitiveData> Results, std::span<const uint32> Counts,
			const FGPUScenePrimitiveCollector& Dynamic, bool bNativeDraw) -> bool;
		RENDERER_API auto Upload(FRDGBuilder& Graph) -> bool;
		RENDERER_API auto UploadImmediate(FRHICommandListImmediate& Commands, FRDGResourceAllocator& Allocator) -> bool;

	private:
		friend class FGPUScenePrimitiveCollector;
		std::shared_ptr<FGPUScene> GPUScene;
		std::vector<FGPUSceneDynamicAllocation> Allocations;
		bool bStandaloneScene = false;
		std::map<std::shared_ptr<const FGPUSceneDynamicPrimitiveData>, uint32, std::owner_less<std::shared_ptr<const FGPUSceneDynamicPrimitiveData>>> DynamicInstances;
		std::vector<std::weak_ptr<FGPUSceneBufferSet>> PendingBufferSets;
		std::vector<uint32> InstanceIds;
		std::optional<FGPUSceneUpdateResult> PendingUpdate;
		std::vector<std::shared_ptr<FGPUSceneInstanceIdBuffer>> InstanceIdUploads;
	};

}
