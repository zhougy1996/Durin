#include "PostProcessSettings.h"
#include "Materials/Material.h"
#include "Materials/MaterialRenderProxy.h"

namespace Durin
{
	auto MakePostProcessMaterialNode(DMaterialInterface& Material, FMaterialRenderProxyRef Proxy) -> FPostProcessMaterialNode
	{
		if (!Proxy)
		{
			Material.CacheResourceShadersForRendering();
			Proxy = Material.GetRenderProxy();
		}
		auto* Pointer = Proxy.GetReference();
		if (!Pointer) return {};
		// Copies of view settings share one intrusive proxy reference.
		return {std::shared_ptr<FMaterialRenderProxy>(std::make_shared<FMaterialRenderProxyRef>(std::move(Proxy)), Pointer)};
	}

	auto FPostProcessSettings::AddBlendable(DMaterialInterface* Object, float Weight) -> void
	{
		if (!Object || !std::isfinite(Weight)) return;
		for (auto& Entry : WeightedBlendables)
			if (Entry.Object.Get() == Object)
			{
				Entry.Weight = Weight;
				return;
			}
		auto& Entry = WeightedBlendables.emplace_back();
		Entry.Object = Object;
		Entry.Weight = Weight;
	}

	auto FPostProcessSettings::RemoveBlendable(DMaterialInterface* Object) -> void
	{
		std::erase_if(WeightedBlendables, [Object](const auto& Entry) { return Entry.Object.Get() == Object; });
	}

	auto FSceneView::OverridePostProcessSettings(const FPostProcessSettings& Src, float Weight, bool bAllowBlendables) -> void
	{
		if (!bAllowBlendables || !(Weight > 0.f) || !std::isfinite(Weight)) return;
		for (const auto& Entry : Src.WeightedBlendables)
		{
			auto* Object = Entry.Object.Get();
			if (!Object || !(Entry.Weight > 0.f) || !std::isfinite(Entry.Weight)) continue;
			const auto* Base = Object->GetMaterial();
			if (!Base || Base->GetDomain() != EMaterialDomain::PostProcess) continue;
			auto Node = MakePostProcessMaterialNode(*Object, {});
			if (Node.Material) Settings.PostProcess.Materials.push_back(std::move(Node));
		}
	}
}
