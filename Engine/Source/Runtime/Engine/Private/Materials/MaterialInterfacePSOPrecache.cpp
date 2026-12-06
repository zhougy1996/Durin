#include "Materials/MaterialInterface.h"
#include "Materials/MaterialShaderMap.h"

#include "CoreGlobals.h"
#include "Engine/Engine.h"
#include "IRendererModule.h"
#include "PSOPrecacheComponent.h"
#include "Rendering/SceneInterface.h"
#include "RenderingThread.h"

namespace Durin
{
	auto FMaterialPSOPrecacheParams::FromMaterial(const DMaterialInterface& Owner, ERHIFeatureLevel Level, EMaterialQualityLevel Quality)
		-> std::optional<FMaterialPSOPrecacheParams>
	{
		CheckGameThread();
		FMaterialPSOPrecacheParams Params;
		Params.ShaderMap = Owner.GetGameThreadShaderMap(Level, Quality);
		if (!Params.ShaderMap) return {};
		Params.FeatureLevel = Level;
		const auto Properties = Owner.GetMaterialResourceProperties(Level, Quality);
		const auto& Map = *Params.ShaderMap;
		Params.Material = {
			.ShaderMap = {.RenderLayout = Map.GetUniformExpressionSet().Layout.Identity, .ProgramIdentity = Map.ShaderMapId,
				.BlendMode = Properties.BlendMode, .ShadingModel = Properties.ShadingModel,
				.OpacityMaskThreshold = Properties.OpacityMaskThreshold},
			.bTwoSided = Properties.bTwoSided, .bIsSky = Properties.bIsSky, .DepthWritePolicy = Properties.DepthWritePolicy};
		return Params;
	}

	auto DMaterialInterface::PrecachePSOs(ERHIFeatureLevel FeatureLevel,
		std::span<const FPSOPrecacheVertexFactoryData> VertexFactoryDataList, const FPSOPrecacheParams& PrecacheParams,
		EPSOPrecachePriority Priority, std::vector<FMaterialPSOPrecacheRequestID>& OutMaterialPSORequestIDs) -> std::expected<void, std::string>
	{
		CheckGameThread();
		auto* Renderer = GEngine ? GEngine->GetRendererModule() : nullptr;
		if (!Renderer) return std::unexpected(std::string("Material PSO precache requires an initialized Renderer."));
		return PrecachePSOs(*Renderer, FeatureLevel, VertexFactoryDataList, PrecacheParams, Priority, OutMaterialPSORequestIDs);
	}
	auto DMaterialInterface::PrecachePSOs(IRendererModule& Renderer, ERHIFeatureLevel FeatureLevel,
		std::span<const FPSOPrecacheVertexFactoryData> VertexFactoryDataList, const FPSOPrecacheParams& PrecacheParams,
		EPSOPrecachePriority Priority, std::vector<FMaterialPSOPrecacheRequestID>& OutMaterialPSORequestIDs,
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
		std::vector<FMaterialPSOPrecacheRequestID> Requests;
		for (const auto& Factory : VertexFactoryDataList)
		{
			Params->VertexFactoryData = Factory;
			auto Request = Renderer.PrecacheMaterialPSOs(*Params);
			if (!Request.GetValue()) return std::unexpected(Request.GetDiagnostic());
			Requests.push_back(PSOPrecacheOwner.Observe(Request));
		}
		OutMaterialPSORequestIDs = std::move(Requests);
		return {};
	}
}
