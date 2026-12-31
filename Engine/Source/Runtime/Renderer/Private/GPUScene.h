#pragma once

#include "Renderers/RendererUniformBufferSlots.h"
#include "CoreMinimal.h"
#include "Misc/EnumClassFlags.h"
#include "RendererAPI.h"
#include "InstanceUniformShaderParameters.h"
#include "RenderResource.h"
#include "RDG/RDGDefinitions.h"
#include "RDG/RDGParameters.h"

namespace Durin
{
	class FPrimitiveSceneInfo;
	class FGPUSceneDynamicContext;
	struct FShaderParametersMetadata;

	enum class EGPUSceneDirtyState : uint8
	{
		None = 0, Added = 1, Transform = 2, PrimitiveCustomData = 4,
		InstanceData = 8, Bounds = 16
	};
	ENUM_CLASS_FLAGS(EGPUSceneDirtyState)

	struct FGPUSceneResourceParameters
	{
#define GPU_SCENE_UNIFORM_PARAMETER(Name, Type, Binding, Optional) FRDGBufferSRVRef Name = nullptr;
#include "Material/GPUSceneUniformParameters.inl"
#undef GPU_SCENE_UNIFORM_PARAMETER
		uint32 GPUSceneNumAllocatedPrimitives = 0;
		uint32 GPUSceneNumAllocatedInstances = 0;

		static constexpr auto StaticSlot = RendererUniformSlots["Scene"];
		static constexpr auto GetUniformMembers()
		{
			using P = FGPUSceneResourceParameters;
			return std::array{
#define GPU_SCENE_UNIFORM_PARAMETER(Name, Type, Binding, Optional) RDG_MEMBER(P, Name),
#include "Material/GPUSceneUniformParameters.inl"
#undef GPU_SCENE_UNIFORM_PARAMETER
			};
		}

		RENDERER_API static auto GetStructMetadata() -> const FShaderParametersMetadata*;
	};

    struct FGPUSceneStatistics
    {
        uint64 CapacityBytes = 0;
        uint64 CPUPrimitiveUpdateVisits = 0;
        uint64 CPUInstanceTransformPacks = 0;
    };

	// Scene-owned source state survives ReleaseRHI; only GPU storage is reset.
	class FGPUScene final : public FRenderResource
	{
	public:
		RENDERER_API FGPUScene();
		RENDERER_API ~FGPUScene() override;
		RENDERER_API auto GetPrimitiveSceneInfo(FPersistentPrimitiveIndex PrimitiveIndex) const -> FPrimitiveSceneInfo*;
		RENDERER_API auto AddPrimitive(FPrimitiveSceneInfo& Info) -> void;
		RENDERER_API auto RemovePrimitive(FPrimitiveSceneInfo& Info) -> void;
		auto AddPrimitiveToUpdate(FPersistentPrimitiveIndex PrimitiveIndex, EGPUSceneDirtyState Dirty) -> void;
		auto QueueInstancePayload(FPersistentPrimitiveIndex PrimitiveIndex, uint32 RelativeId) -> void;
		auto QueueInstanceTransforms(FPersistentPrimitiveIndex PrimitiveIndex, std::vector<uint32> RelativeIds) -> void;
		auto UpdateCPUData() -> void;
		RENDERER_API auto Update(FRDGBuilder& Graph, FGPUSceneDynamicContext& Context)
			-> TRDGUniformBufferRef<FGPUSceneResourceParameters>;
		RENDERER_API auto ReleaseRHI() -> void override;
        RENDERER_API auto GetStatistics() const -> FGPUSceneStatistics;
		auto GetFriendlyName() const -> std::string override { return "GPUScene"; }
		auto IsInstanceActive(const FPrimitiveSceneInfo& Info, uint32 Id) const -> bool;
		RENDERER_API auto FindInstanceId(FPersistentPrimitiveIndex Primitive, FPrimitiveInstanceId StableInstanceId) const -> std::optional<uint32>;
	private:
		friend class FGPUScenePrimitiveCollector;
		friend class FGPUSceneDynamicContext;
		struct FState;
		std::unique_ptr<FState> State;
	};
}
