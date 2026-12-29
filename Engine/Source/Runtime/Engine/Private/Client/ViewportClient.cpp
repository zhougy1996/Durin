#include "Client/ViewportClient.h"
#include "Materials/MaterialRenderProxy.h"
#include "Materials/MaterialInterface.h"
#include "Rendering/SceneInterface.h"
#include "Client/SceneViewport.h"
#include "IRendererModule.h"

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
		}
		return *this;
	}

	FViewportClient::~FViewportClient()
	{
		SetViewMaterials({});
	}

	void FViewportClient::RebindDefaultMaterials(EMaterialQualityLevel Previous)
	{
		const auto Level = FSceneInterface::GetDefaultFeatureLevel();
		for (const auto& Node : ViewSettings.PostProcess.Materials)
		{
			if (Node.Quality) continue;
			auto* Material = Node.GetMaterial_GameThread();
			if (!Material) continue;
			Material->GetRenderBinding(Level, Previous)->ChangeDemand(-1);
			Material->GetRenderBinding(Level)->ChangeDemand(1);
			Material->CacheResourceShadersForRendering(Level);
		}
	}

	void FViewportClient::SetViewMaterials(std::vector<FPostProcessMaterialNode> Nodes)
	{
		auto& Current = ViewSettings.PostProcess.Materials;
		if (Current.empty() && !Nodes.empty())
			OnDefaultMaterialQualityChanged().AddRaw(this, &FViewportClient::RebindDefaultMaterials);
		if (!Current.empty() && Nodes.empty())
			OnDefaultMaterialQualityChanged().RemoveAll(this);
		for (const auto& Node : Nodes)
			if (auto* Binding = Node.GetBinding_GameThread()) Binding->ChangeDemand(1);
		for (const auto& Node : Current)
			if (auto* Binding = Node.GetBinding_GameThread()) Binding->ChangeDemand(-1);
		Current = std::move(Nodes);
	}

	auto FViewportClient::SetViewSettings(const FSceneViewSettings& InSettings) -> void
	{
		if (&InSettings == &ViewSettings) return;
		const auto& Nodes = InSettings.PostProcess.Materials;
		const auto Resolve = [](const FPostProcessMaterialNode& Node) { return Node.GetBinding_GameThread(); };
		if (!std::ranges::equal(Nodes, ViewSettings.PostProcess.Materials, {}, Resolve, Resolve))
			SetViewMaterials(Nodes);
		ViewSettings = InSettings;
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
		if (!CalcSceneViewInitOptions(Width, Height, Options)) return false;
		if (Viewport) Options.State = Viewport->GetViewState();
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
