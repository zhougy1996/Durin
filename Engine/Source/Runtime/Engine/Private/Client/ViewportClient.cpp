#include "Client/ViewportClient.h"
#include "Materials/MaterialRenderProxy.h"
#include "Client/SceneViewport.h"
#include "IRendererModule.h"
#include "Materials/MaterialInterface.h"

namespace Durin
{
	FViewportClient::FViewportClient(const FViewportClient& Other)
		: PostProcessMaterial(Other.PostProcessMaterial)
	{
		SetViewSettings(Other.ViewSettings);
	}

	FViewportClient& FViewportClient::operator=(const FViewportClient& Other)
	{
		if (this != &Other)
		{
			PostProcessMaterial = Other.PostProcessMaterial;
			SetViewSettings(Other.ViewSettings);
		}
		return *this;
	}

	FViewportClient::~FViewportClient()
	{
		SetViewMaterial(nullptr);
	}

	void FViewportClient::SetViewMaterial(std::shared_ptr<FMaterialRenderProxy> Proxy)
	{
		auto& Current = ViewSettings.PostProcess.Material;
		if (Current == Proxy) return;
		if (Current) Current->ActiveBindings.fetch_sub(1, std::memory_order_relaxed);
		Current = std::move(Proxy);
		if (Current) Current->ActiveBindings.fetch_add(1, std::memory_order_relaxed);
	}

	auto FViewportClient::SetViewSettings(const FSceneViewSettings& InSettings) -> void
	{
		SetViewMaterial(InSettings.PostProcess.Material);
		ViewSettings = InSettings;
	}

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
		if (Proxy == ViewSettings.PostProcess.Material.get()) return;
		// RenderCore copies settings with an incomplete proxy type. All copies share one intrusive reference.
		auto* Pointer = Proxy.GetReference();
		SetViewMaterial(Pointer ? std::shared_ptr<FMaterialRenderProxy>(
			std::make_shared<FMaterialRenderProxyRef>(std::move(Proxy)), Pointer) : nullptr);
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
