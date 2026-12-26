#include "Materials/MaterialInterface.h"

#include "CoreGlobals.h"
#include "Engine/Engine.h"
#include "IRendererModule.h"
#include "PSOPrecacheMaterial.h"
#include "Rendering/SceneInterface.h"
#include "RenderingThread.h"

namespace Durin
{
	auto DMaterialInterface::PrecachePSOs(ERHIFeatureLevel FeatureLevel,
		std::span<const FPSOPrecacheVertexFactoryData> VertexFactoryDataList, const FPSOPrecacheParams& PrecacheParams,
		EPSOPrecachePriority Priority, std::vector<FMaterialPSOPrecacheRequestID>& OutMaterialPSORequests) -> void
	{
		CheckGameThread();
		auto* Renderer = GEngine ? GEngine->GetRendererModule() : nullptr;
		if (!Renderer) return;
		PrecachePSOs(*Renderer, FeatureLevel, VertexFactoryDataList, PrecacheParams, Priority, OutMaterialPSORequests);
	}
	auto DMaterialInterface::PrecachePSOs(IRendererModule& Renderer, ERHIFeatureLevel FeatureLevel,
		std::span<const FPSOPrecacheVertexFactoryData> VertexFactoryDataList, const FPSOPrecacheParams& PrecacheParams,
		EPSOPrecachePriority Priority, std::vector<FMaterialPSOPrecacheRequestID>& OutMaterialPSORequests,
		EMaterialQualityLevel Quality) -> void
	{
		CheckGameThread();
		if (IsPendingKill() || VertexFactoryDataList.empty())
			return;
		if (FeatureLevel > FSceneInterface::GetDefaultFeatureLevel()) return;
		auto Params = FMaterialPSOPrecacheParams::FromMaterial(*this, FeatureLevel, Quality);
		if (!Params) return;
		Params->Priority = Priority;
		Params->PrecachePSOParams = PrecacheParams;
		for (const auto& Factory : VertexFactoryDataList)
		{
			Params->VertexFactoryData = Factory;
			const auto Id = Renderer.PrecacheMaterialPSOs(*Params);
			if (Id && !std::ranges::contains(OutMaterialPSORequests, Id))
				OutMaterialPSORequests.push_back(Id);
		}
	}
}
