#pragma once

#include "CoreMinimal.h"
#include "EngineAPI.h"
#include "Tasks/Task.h"
#include "Materials/MaterialTypes.h"
#include "PSOPrecache.h"
#include "RHIFeatureLevel.h"
#include "SceneRenderPreparationConfig.h"

namespace Durin
{
	class DMaterialInterface;
	struct FMaterial;

	// Keep the resource alive through collection without retaining the asset or proxy.
	struct FMaterialPSOPrecacheParams
	{
		std::shared_ptr<const FMaterial> Material;
		FMaterialDrawPolicy DrawPolicy;
		ENGINE_API auto GetDrawProperties() const -> FMaterialStaticProperties;
		FPSOPrecacheVertexFactoryData VertexFactoryData;
		FPSOPrecacheParams PrecachePSOParams;
		EPSOPrecachePriority Priority = EPSOPrecachePriority::Medium;
		ERHIFeatureLevel FeatureLevel = ERHIFeatureLevel::SM5;
		FSceneRenderPreparationConfig PreparationConfig;
		ENGINE_API static auto FromMaterial(const DMaterialInterface& Owner, ERHIFeatureLevel Level,
			EMaterialQualityLevel Quality = GetMaterialQualityLevel())
			-> std::optional<FMaterialPSOPrecacheParams>;
	};

	class FMaterialPSORequestManager
	{
	public:
		ENGINE_API static auto Get() -> FMaterialPSORequestManager&;
		// Renderer opens once with its initial preparation configuration.
		ENGINE_API auto Open(uint64 ConfigVersion) -> void;
		FMaterialPSORequestManager(const FMaterialPSORequestManager&) = delete;
		auto operator=(const FMaterialPSORequestManager&) -> FMaterialPSORequestManager& = delete;
		// Collect once on the game thread.
		ENGINE_API auto PrecachePSOs(const FMaterialPSOPrecacheParams& Params,
			std::vector<Tasks::FTask>& OutCompileEvents) -> FMaterialPSOPrecacheRequestID;
		ENGINE_API auto BoostPriority(std::span<const FMaterialPSOPrecacheRequestID> IDs, EPSOPrecachePriority Priority) -> void;
		ENGINE_API auto Invalidate() -> void;
		// Publish currentness on the GameThread; retire resources later on the render thread.
		ENGINE_API auto SetPreparationConfigVersion(uint64 Version) -> void;
		ENGINE_API auto InvalidateOutdatedPreparationConfigs() -> void;
		// Close before backend/module shutdown, on the resource-owning thread.
		ENGINE_API auto Close() -> void;
	private:
		friend struct FMaterial;
		FMaterialPSORequestManager();
		~FMaterialPSORequestManager();
		auto ReleaseMaterial(FMaterial& Material) -> void;
		struct FState;
		std::unique_ptr<FState> State;
	};
	// Desktop Forward and Hybrid use Deferred; material FeatureLevel is independent.
	enum class EShadingPath : uint8 { Mobile, Deferred, Num };
	class IPSOCollector
	{
	public:
		explicit IPSOCollector(int32 InPSOCollectorIndex = -1) : PSOCollectorIndex(InPSOCollectorIndex) {}
		virtual ~IPSOCollector() = default;
		int32 PSOCollectorIndex;
		// Append applicable initializers and supply their validation metadata when known.
		virtual auto CollectPSOInitializers(const FMaterialPSOPrecacheParams& Params,
			FPSOPrecacheDataArray& Out) -> void = 0;
	};
	using PSOCollectorCreateFunction = std::unique_ptr<IPSOCollector> (*)();
	class FPSOCollectorCreateManager
	{
	public:
		static constexpr int32 MaxPSOCollectorCount = 64;
		ENGINE_API static auto GetCreateFunction(EShadingPath ShadingPath, int32 Index) -> PSOCollectorCreateFunction;
		ENGINE_API static auto GetPSOCollectorCount(EShadingPath ShadingPath) -> int32;
	};
	// Register once at module startup. Stop all readers before
	// module removal. Cleared slots stay reserved for the life of the process.
	class FRegisterPSOCollectorCreateFunction
	{
	public:
		ENGINE_API FRegisterPSOCollectorCreateFunction(PSOCollectorCreateFunction Create, EShadingPath ShadingPath);
		ENGINE_API ~FRegisterPSOCollectorCreateFunction();
		FRegisterPSOCollectorCreateFunction(const FRegisterPSOCollectorCreateFunction&) = delete;
		auto operator=(const FRegisterPSOCollectorCreateFunction&) -> FRegisterPSOCollectorCreateFunction& = delete;
		auto GetIndex() const -> int32 { return Index; }
	private:
		EShadingPath ShadingPath;
		int32 Index;
	};
}
