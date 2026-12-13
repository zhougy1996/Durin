#include "Client/ViewportClient.h"
#include "Materials/MaterialRenderProxy.h"
#include "Client/SceneViewport.h"
#include "IRendererModule.h"
#include "Materials/MaterialInterface.h"

namespace Durin
{
	FViewportClient::~FViewportClient() = default;

	auto FViewportClient::SetPostProcessMaterial(DMaterialInterface* Material) -> void
	{
		SetPostProcessMaterial(Material, {});
	}

	auto FViewportClient::SetPostProcessMaterial(DMaterialInterface* Material, FMaterialRenderProxyRef Proxy) -> void
	{
		PostProcessMaterial = Material;
		if (!Proxy && Material)
		{
			Material->CacheResourceShadersForRendering();
			Proxy = Material->GetRenderProxy();
		}
		auto* Pointer = Proxy.GetReference();
		ViewSettings.PostProcess.Material = Proxy ? std::shared_ptr<FMaterialRenderProxy>(Pointer,
			[Retained = std::move(Proxy)](FMaterialRenderProxy*) mutable { Retained = {}; }) : nullptr;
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
		if (Viewport) Options.bDiscardHistory |= Viewport->ConsumeHistoryReset();
		Options.Settings = GetViewSettings();
		AddSceneView(std::move(Options));
		return true;
	}

	auto FViewportClient::CalcSceneViewInitOptions(uint32 Width, uint32 Height, FSceneViewInitOptions& OutView) const -> bool
	{
		return false;
	}
}
