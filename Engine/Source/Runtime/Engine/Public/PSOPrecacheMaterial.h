#pragma once

#include "CoreMinimal.h"
#include "EngineAPI.h"
#include "DObject/ObjectKey.h"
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
		FPSOPrecacheVertexFactoryData VertexFactoryData;
		FPSOPrecacheParams PrecachePSOParams;
		EPSOPrecachePriority Priority = EPSOPrecachePriority::Medium;
		ERHIFeatureLevel FeatureLevel = ERHIFeatureLevel::SM5;
		FSceneRenderPreparationConfig PreparationConfig;
		ENGINE_API static auto FromMaterial(const DMaterialInterface& Owner, ERHIFeatureLevel Level,
			EMaterialQualityLevel Quality = GetMaterialQualityLevel())
			-> std::optional<FMaterialPSOPrecacheParams>;
	};

	enum class EMaterialPSOPrecacheState : uint8 { Pending, Ready, Failed, Canceled, Stale };
	using FMaterialPSOAdmission = std::expected<FMaterialPSOPrecacheRequestID, std::string>;

	using FPSOCollectorResult = std::expected<void, std::string>;
	using FMaterialPSOCollector = std::function<FPSOCollectorResult(
		const FMaterialPSOPrecacheParams&, FPSOPrecacheDataArray&)>;

	class FMaterialPSORequestManager
	{
	public:
		ENGINE_API static auto Get() -> FMaterialPSORequestManager&;
		// Renderer opens once at startup. Standalone tests without Renderer use version zero.
		ENGINE_API auto Open(uint64 ConfigVersion) -> void;
		FMaterialPSORequestManager(const FMaterialPSORequestManager&) = delete;
		auto operator=(const FMaterialPSORequestManager&) -> FMaterialPSORequestManager& = delete;
		// Collect once on the game thread. Pump observes outstanding native work on the render thread.
		ENGINE_API auto PrecachePSOs(FMaterialPSOPrecacheParams Params, const FMaterialPSOCollector& Collect) -> FMaterialPSOAdmission;
		ENGINE_API auto GetState(FMaterialPSOPrecacheRequestID Id) const -> EMaterialPSOPrecacheState;
		ENGINE_API auto GetDiagnostic(FMaterialPSOPrecacheRequestID Id) const -> std::string;
		ENGINE_API auto BoostPriority(FMaterialPSOPrecacheRequestID Id, EPSOPrecachePriority Priority) -> void;
		ENGINE_API auto Pump() -> void;
		ENGINE_API auto Invalidate() -> void;
		// Publish currentness on the GameThread; retire resources later on the render thread.
		ENGINE_API auto SetPreparationConfigVersion(uint64 Version) -> void;
		ENGINE_API auto InvalidateOutdatedPreparationConfigs() -> void;
		// Close before backend/module shutdown, on the resource-owning thread.
		ENGINE_API auto Close() -> void;
		ENGINE_API auto GetPendingRequestCount() const -> size_t;
	private:
		friend class FPSOPrecacheComponentData;
		friend struct FMaterial;
		friend class DPrimitiveComponent;
		auto WaitForRequests(FObjectKey Owner, std::span<const FMaterialPSOPrecacheRequestID> IDs) -> void;
		auto StopWaiting(FObjectKey Owner, std::span<const FMaterialPSOPrecacheRequestID> IDs) -> void;
		auto TakeCompletions(std::unordered_set<FObjectKey>& Owners) -> bool;
		FMaterialPSORequestManager();
		~FMaterialPSORequestManager();
		auto ReleaseMaterial(FMaterial& Material) -> bool;
		auto CheckRequests(std::span<const FMaterialPSOPrecacheRequestID> IDs,
			EPSOPrecachePriority Priority = EPSOPrecachePriority::NotSet) -> EMaterialPSOPrecacheState;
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
		// Append every applicable initializer; an inapplicable pass contributes no entries.
		virtual auto CollectPSOInitializers(const FMaterialPSOPrecacheParams& Params,
			FPSOPrecacheDataArray& Out) -> FPSOCollectorResult = 0;
	};
	using PSOCollectorCreateFunction = std::unique_ptr<IPSOCollector> (*)(ERHIFeatureLevel);
	class FPSOCollectorCreateManager
	{
	public:
		static constexpr int32 MaxPSOCollectorCount = 64;
		ENGINE_API static auto GetCreateFunction(EShadingPath ShadingPath, int32 Index) -> PSOCollectorCreateFunction;
		ENGINE_API static auto GetIndex(EShadingPath ShadingPath, std::string_view Name) -> int32;
		// Borrowed names and copied create functions require quiescent users at module removal.
		ENGINE_API static auto GetName(EShadingPath ShadingPath, int32 Index) -> std::string_view;
		ENGINE_API static auto GetPSOCollectorCount(EShadingPath ShadingPath) -> int32;
	};
	class FRegisterPSOCollectorCreateFunction
	{
	public:
		ENGINE_API FRegisterPSOCollectorCreateFunction(PSOCollectorCreateFunction Create, EShadingPath ShadingPath, std::string_view Name);
		ENGINE_API ~FRegisterPSOCollectorCreateFunction();
		FRegisterPSOCollectorCreateFunction(const FRegisterPSOCollectorCreateFunction&) = delete;
		auto operator=(const FRegisterPSOCollectorCreateFunction&) -> FRegisterPSOCollectorCreateFunction& = delete;
		auto IsRegistered() const -> bool { return Index >= 0; }
		auto GetIndex() const -> int32 { return Index; }
	private:
		PSOCollectorCreateFunction Create;
		EShadingPath ShadingPath;
		int32 Index = -1;
	};
}
