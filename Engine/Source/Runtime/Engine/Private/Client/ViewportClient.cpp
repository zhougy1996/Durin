#include "Client/ViewportClient.h"
#include "PostProcessSettings.h"
#include "Materials/MaterialRenderProxy.h"
#include "Client/SceneViewport.h"
#include "IRendererModule.h"
#include "Materials/MaterialInterface.h"

namespace Durin
{
	FViewportClient::FViewportClient(const FViewportClient& Other)
	{
		*this = Other;
	}

	FViewportClient& FViewportClient::operator=(const FViewportClient& Other)
	{
		if (this != &Other)
		{
			SetViewSettings(Other.ViewSettings);
			PostProcessMaterial = Other.PostProcessMaterial;
		}
		return *this;
	}

	FViewportClient::~FViewportClient()
	{
		SetViewMaterials({});
	}

	void FViewportClient::SetViewMaterials(std::vector<FPostProcessMaterialNode> Nodes)
	{
		auto& Current = ViewSettings.PostProcess.Materials;
		for (const auto& Node : Nodes)
			if (Node.Material) Node.Material->ActiveBindings.fetch_add(1, std::memory_order_relaxed);
		for (const auto& Node : Current)
			if (Node.Material) Node.Material->ActiveBindings.fetch_sub(1, std::memory_order_relaxed);
		Current = std::move(Nodes);
	}

	auto FViewportClient::SetViewSettings(const FSceneViewSettings& InSettings) -> void
	{
		if (&InSettings == &ViewSettings) return;
		const auto& Nodes = InSettings.PostProcess.Materials;
		if (!std::ranges::equal(Nodes, ViewSettings.PostProcess.Materials, {}, &FPostProcessMaterialNode::Material, &FPostProcessMaterialNode::Material))
		{
			SetViewMaterials(Nodes);
			PostProcessMaterial.Reset();
		}
		ViewSettings = InSettings;
	}

	auto FViewportClient::SetPostProcessMaterial(DMaterialInterface* Material) -> void
	{
		SetPostProcessMaterial(Material, {});
	}

	auto FViewportClient::SetPostProcessMaterial(DMaterialInterface* Material, FMaterialRenderProxyRef Proxy) -> void
	{
		if (!Material)
		{
			SetViewMaterials({});
			PostProcessMaterial.Reset();
			return;
		}
		SetViewMaterials({MakePostProcessMaterialNode(*Material, std::move(Proxy))});
		PostProcessMaterial = Material;
	}

	auto FViewportClient::CalcSceneView(uint32 Width, uint32 Height, FSceneView& OutView) const -> bool
	{
		FSceneViewFamily Family;
		if (!CalcSceneViewFamily(Width, Height, nullptr, Family) || Family.GetViews().size() != 1) return false;
		OutView = std::move(Family.GetViews().front());
		OutView.SetViewRectangle(OutView.UnconstrainedViewRect == FSceneViewRect{}
			? FSceneViewRect{0, 0, Width, Height} : OutView.UnconstrainedViewRect);
		return true;
	}

	auto FViewportClient::CalcSceneViewFamily(uint32 Width, uint32 Height, const FSceneViewport* Viewport, FSceneViewFamily& Family) const -> bool
	{
		FSceneViewInitOptions Options(Family);
		if (Viewport) Options.ViewState = Viewport->GetViewStateId();
		if (!CalcSceneViewInitOptions(Width, Height, Options)) return false;
		Options.Settings = GetViewSettings();
		if (Viewport) Options.bDiscardHistory |= Viewport->ConsumeHistoryReset();
		AddSceneView(std::move(Options));
		return true;
	}

	auto FViewportClient::CalcSceneViewInitOptions(uint32 Width, uint32 Height, FSceneViewInitOptions& OutView) const -> bool
	{
		return false;
	}
}
