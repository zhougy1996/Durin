#include "Client/ViewportClient.h"
#include "IRendererModule.h"
#include "Materials/MaterialInterface.h"

namespace Durin
{
	FViewportClient::~FViewportClient() = default;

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
		FSceneViewInitOptions Options(Family);
		if (!CalcSceneViewInitOptions(Width, Height, Options)) return false;
		OutView = FSceneView(std::move(Options));
		OutView.SetViewRectangle(OutView.UnconstrainedViewRect == FSceneViewRect{}
			? FSceneViewRect{0, 0, Width, Height} : OutView.UnconstrainedViewRect);
		return true;
	}

	auto FViewportClient::CalcSceneViewInitOptions(uint32 Width, uint32 Height, FSceneViewInitOptions& OutView) const -> bool
	{
		return false;
	}
}
