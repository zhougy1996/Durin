#include "PostProcessSettings.h"
#include "Materials/Material.h"
#include "Materials/MaterialRenderProxy.h"

namespace Durin
{
	FPostProcessMaterialNode::FPostProcessMaterialNode(DMaterialInterface& Material)
		: FPostProcessMaterialNode(Material, Material.GetRenderProxy()) {}

	FPostProcessMaterialNode::FPostProcessMaterialNode(DMaterialInterface& Material, ERHIFeatureLevel Level, EMaterialQualityLevel Quality)
		: FPostProcessMaterialNode(Material, Material.GetRenderProxy(Level, Quality)) {}

	FPostProcessMaterialNode::FPostProcessMaterialNode(DMaterialInterface& Material, FMaterialRenderProxy* Proxy)
		: Owner(&Material)
	{
		if (!Proxy) return;
		// Named overwrite preserves the object key and can reuse the proxy address.
		static uint64 NextBindingId = 1;
		for (auto& [Pinned, Entry] : Material.RenderProxies)
			if (Entry.Proxy.get() == Proxy)
			{
				if (!Entry.ViewBindingId) Entry.ViewBindingId = NextBindingId++;
				BindingId = Entry.ViewBindingId;
				return;
			}
	}

	auto FPostProcessMaterialNode::GetProxy_GameThread() const -> FMaterialRenderProxy*
	{
		const auto* Material = Cast<DMaterialInterface>(Owner.Get());
		if (!Material || !BindingId) return nullptr;
		for (const auto& [Pinned, Entry] : Material->RenderProxies)
			if (Entry.ViewBindingId == BindingId) return Entry.Proxy.get();
		return nullptr;
	}

	void FSceneView::ResolvePostProcessMaterials_GameThread()
	{
		PostProcessMaterials.clear();
		for (const auto& Node : Settings.PostProcess.Materials)
			if (auto* Proxy = Node.GetProxy_GameThread())
				PostProcessMaterials.push_back({Proxy, Node.Location, Node.Priority});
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
			Object->CacheResourceShadersForRendering();
			FPostProcessMaterialNode Node(*Object);
			if (Node.GetProxy_GameThread()) Settings.PostProcess.Materials.push_back(Node);
		}
	}
}
