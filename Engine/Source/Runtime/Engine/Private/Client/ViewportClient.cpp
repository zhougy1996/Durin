#include "Client/ViewportClient.h"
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
			if (auto* Proxy = Node.GetProxy_GameThread()) Proxy->ActiveBindings.fetch_add(1, std::memory_order_relaxed);
		for (const auto& Node : Current)
			if (auto* Proxy = Node.GetProxy_GameThread()) Proxy->ActiveBindings.fetch_sub(1, std::memory_order_relaxed);
		Current = std::move(Nodes);
	}

	auto FViewportClient::SetViewSettings(const FSceneViewSettings& InSettings) -> void
	{
		if (&InSettings == &ViewSettings) return;
		const auto& Nodes = InSettings.PostProcess.Materials;
		const auto Resolve = &FPostProcessMaterialNode::GetProxy_GameThread;
		if (!std::ranges::equal(Nodes, ViewSettings.PostProcess.Materials, {}, Resolve, Resolve))
		{
			SetViewMaterials(Nodes);
			PostProcessMaterial.Reset();
		}
		ViewSettings = InSettings;
	}

	auto FViewportClient::SetPostProcessMaterial(DMaterialInterface* Material) -> void
	{
		if (Material)
		{
			Material->CacheResourceShadersForRendering();
			SetViewMaterials({FPostProcessMaterialNode(*Material)});
		}
		else SetViewMaterials({});
		PostProcessMaterial = Material;
	}

	auto FViewportClient::SetPostProcessMaterial(DMaterialInterface* Material, ERHIFeatureLevel Level, EMaterialQualityLevel Quality) -> void
	{
		if (!Material) return SetPostProcessMaterial(nullptr);
		SetViewMaterials({FPostProcessMaterialNode(*Material, Level, Quality)});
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
