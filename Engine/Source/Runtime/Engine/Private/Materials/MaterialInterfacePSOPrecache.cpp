#include "Materials/MaterialInterface.h"

#include "CoreGlobals.h"
#include "Engine/Engine.h"
#include "IRendererModule.h"
#include "PSOPrecacheMaterial.h"
#include "RenderingThread.h"

namespace Durin
{
	auto DMaterialInterface::PrecachePSOs(ERHIFeatureLevel FeatureLevel,
		std::span<const FPSOPrecacheVertexFactoryData> VertexFactoryDataList, const FPSOPrecacheParams& PrecacheParams,
		EPSOPrecachePriority Priority, std::vector<FMaterialPSOPrecacheRequestID>& OutMaterialPSORequests,
		EMaterialQualityLevel Quality) -> std::vector<Tasks::FTask>
	{
		CheckGameThread();
		if (IsPendingKill() || VertexFactoryDataList.empty())
			return {};
		auto* Renderer = GEngine ? GEngine->GetRendererModule() : nullptr;
		if (!Renderer) return {};
		const auto Config = Renderer->GetSceneRenderPreparationConfig(FeatureLevel);
		if (!Config.Version) return {};
		auto Params = FMaterialPSOPrecacheParams::FromMaterial(*this, FeatureLevel, Quality);
		if (!Params) return {};
		Params->PreparationConfig = Config;
		Params->Priority = Priority;
		Params->PrecachePSOParams = PrecacheParams;
		std::vector<Tasks::FTask> Events;
		for (const auto& Factory : VertexFactoryDataList)
		{
			Params->VertexFactoryData = Factory;
			const auto Id = FMaterialPSORequestManager::Get().PrecachePSOs(*Params, Events);
			if (Id && !std::ranges::contains(OutMaterialPSORequests, Id))
				OutMaterialPSORequests.push_back(Id);
		}
		return Events;
	}
}
