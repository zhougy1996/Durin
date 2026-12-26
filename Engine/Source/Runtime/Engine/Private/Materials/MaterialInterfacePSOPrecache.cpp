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
		EPSOPrecachePriority Priority, std::vector<FMaterialPSOPrecacheRequest>& OutMaterialPSORequests) -> std::expected<void, std::string>
	{
		CheckGameThread();
		auto* Renderer = GEngine ? GEngine->GetRendererModule() : nullptr;
		if (!Renderer) return std::unexpected(std::string("Material PSO precache requires an initialized Renderer."));
		return PrecachePSOs(*Renderer, FeatureLevel, VertexFactoryDataList, PrecacheParams, Priority, OutMaterialPSORequests);
	}
	auto DMaterialInterface::PrecachePSOs(IRendererModule& Renderer, ERHIFeatureLevel FeatureLevel,
		std::span<const FPSOPrecacheVertexFactoryData> VertexFactoryDataList, const FPSOPrecacheParams& PrecacheParams,
		EPSOPrecachePriority Priority, std::vector<FMaterialPSOPrecacheRequest>& OutMaterialPSORequests,
		EMaterialQualityLevel Quality) -> std::expected<void, std::string>
	{
		CheckGameThread();
		if (IsPendingKill() || VertexFactoryDataList.empty())
			return std::unexpected(std::string("Material PSO precache requires a live material and a nonempty Vertex Factory list."));
		if (FeatureLevel > FSceneInterface::GetDefaultFeatureLevel()) return std::unexpected(std::string("Material PSO feature level exceeds RHI capability."));
		auto Params = FMaterialPSOPrecacheParams::FromMaterial(*this, FeatureLevel, Quality);
		if (!Params) return std::unexpected(std::string("Material PSO precache requires an accepted material program."));
		Params->Priority = Priority;
		Params->PrecachePSOParams = PrecacheParams;
		std::vector<FMaterialPSOPrecacheRequest> Requests;
		for (const auto& Factory : VertexFactoryDataList)
		{
			Params->VertexFactoryData = Factory;
			auto Request = Renderer.PrecacheMaterialPSOs(*Params);
			if (!Request.IsValid()) return std::unexpected(Request.GetDiagnostic());
			Requests.push_back(std::move(Request));
		}
		OutMaterialPSORequests = std::move(Requests);
		return {};
	}
}
