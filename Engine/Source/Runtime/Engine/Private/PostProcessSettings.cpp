#include "PostProcessSettings.h"
#include "Rendering/SceneInterface.h"
#include "SceneViewStateReference.h"
#include "Threading/RunnableThread.h"
#include "Engine/World.h"
#include "Materials/MaterialInstance.h"
#include "Materials/MaterialShaderMap.h"
#include "Materials/Material.h"
#include "Materials/MaterialRenderProxy.h"

namespace Durin
{
	void FSceneView::ApplyPostProcessing(const FSceneViewInitOptions& Options)
	{
		CheckGameThread();
		bApplyingPostProcessing = true;
		if (State) State->OnStartPostProcessing(Options.PostProcessWorld);
		auto& Nodes = Settings.PostProcess.Materials;
		auto Explicit = std::exchange(Nodes, {});
		if (Options.PostProcessWorld)
			Options.PostProcessWorld->AddPostProcessingSettings(ViewLocation, *this);
		if (Options.CameraPostProcessSettings)
			OverridePostProcessSettings(*Options.CameraPostProcessSettings, Options.CameraPostProcessBlendWeight);
		Nodes.append_range(Explicit);
		bApplyingPostProcessing = false;
	}


	FPostProcessMaterialNode::FPostProcessMaterialNode(DMaterialInterface& Material)
		: Owner(&Material)
	{
		// Named overwrite preserves the object key and can reuse the proxy address.
		static uint64 NextBindingId = 1;
		if (auto* Proxy = Material.GetRenderProxy())
		{
			if (!Proxy->ViewBindingId) Proxy->ViewBindingId = NextBindingId++;
			BindingId = Proxy->ViewBindingId;
		}
	}

	FPostProcessMaterialNode::FPostProcessMaterialNode(DMaterialInterface& Material, ERHIFeatureLevel InLevel, EMaterialQualityLevel InQuality)
		: FPostProcessMaterialNode(Material)
	{
		Level = InLevel;
		Quality = InQuality;
	}

	auto FPostProcessMaterialNode::GetMaterial_GameThread() const -> DMaterialInterface*
	{
		auto* Material = Cast<DMaterialInterface>(Owner.Get());
		auto* Proxy = Material ? Material->RenderProxy.get() : nullptr;
		return Proxy && BindingId && Proxy->ViewBindingId == BindingId ? Material : nullptr;
	}

	auto FPostProcessMaterialNode::GetBinding_GameThread(const FSceneView* View) const -> FMaterialRenderBinding*
	{
		auto* Material = GetMaterial_GameThread();
		if (!Material) return nullptr;
		if (Quality) return Material->GetRenderBinding(*Level, *Quality);
		if (View && View->MaterialQualityOverride)
			return Material->GetRenderBinding(View->GetFeatureLevel(), *View->MaterialQualityOverride);
		return Material->GetRenderBinding(FSceneInterface::GetDefaultFeatureLevel());
	}

	void FSceneView::ResolvePostProcessMaterials_GameThread()
	{
		ConfigureBufferVisualizationSettings();
		PostProcessMaterials.clear();
		for (const auto& Node : Settings.PostProcess.Materials)
		{
			if (auto* Binding = Node.GetBinding_GameThread(this))
				PostProcessMaterials.push_back({Binding, Node.Location, Node.Priority});
		}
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
		if (!(Weight > 0.f) || !std::isfinite(Weight)) return;
		Weight = std::min(Weight, 1.f);
		auto& EV = Settings.PostProcess.ExposureEV;
		if (Src.bOverride_ExposureEV && std::isfinite(Src.ExposureEV)) EV = std::lerp(EV, Src.ExposureEV, Weight);
		if (!bAllowBlendables) return;
		for (const auto& Entry : Src.WeightedBlendables)
		{
			auto* Object = Entry.Object.Get();
			if (!Object || !(Entry.Weight > 0.f) || !std::isfinite(Entry.Weight)) continue;
			Object->OverrideBlendableSettings(*this, Weight * std::min(Entry.Weight, 1.f));
		}
	}

	static auto FindExistingBlendablePostProcessNode(FSceneView& View, const DMaterialInterface& Source,
		const DMaterial& Base) -> DMaterialInstanceDynamic*
	{
		const auto& Properties = Source.GetStaticProperties();
		const auto Program = Source.GetGameThreadShaderMap();
		for (const auto& Node : View.Settings.PostProcess.Materials)
		{
			if (!Node.bIsBlendable || Node.Location != Properties.BlendableLocation ||
				Node.Priority != Properties.BlendablePriority) continue;
			auto* MID = Cast<DMaterialInstanceDynamic>(Node.GetMaterial_GameThread());
			if (!MID || MID->GetMaterial() != &Base) continue;
			const auto Existing = MID->GetGameThreadShaderMap();
			if (FMaterialShaderMap::CanBlendPostProcessPrograms(Program.get(), Existing.get()))
				return MID;
		}
		return nullptr;
	}

	auto DMaterialInterface::OverrideBlendableSettings(FSceneView& View, float Weight) -> void
	{
		const auto* Base = GetMaterial();
		if (!(Weight > 0.f) || !Base || Base->GetDomain() != EMaterialDomain::PostProcess) return;
		const auto Quality = View.MaterialQualityOverride;
		if (!Quality) CacheResourceShadersForRendering();
		const auto& Properties = GetStaticProperties();
		const auto Append = [&](DMaterialInterface& Material, bool bBlendable) {
			FPostProcessMaterialNode Node = Quality
				? FPostProcessMaterialNode(Material, View.GetFeatureLevel(), *Quality)
				: FPostProcessMaterialNode(Material);
			if (!Node.GetMaterial_GameThread()) return false;
			Node.Location = Properties.BlendableLocation;
			Node.Priority = Properties.BlendablePriority;
			Node.bIsBlendable = bBlendable;
			View.Settings.PostProcess.Materials.push_back(Node);
			return true;
		};

		if (View.bApplyingPostProcessing && View.State)
		{
			if (Properties.bIsBlendable)
				if (auto* Dest = FindExistingBlendablePostProcessNode(View, *this, *Base))
				{
					if (this == Base || Dest->InterpolateMaterialInstanceParams(*Dest, *this, Weight)) return;
					// The previous result remains valid. Preserve this source as a separate draw.
					Append(*this, false);
					return;
				}

			if (auto* MID = View.State->GetReusableMID(*this))
			{
				const bool bFade = Weight < 1.f && this != Base;
				const bool bReady = bFade ? MID->InterpolateMaterialInstanceParams(*Base, *this, Weight)
					: MID->CopyScalarAndVectorParameters(*this);
				if (bReady && Append(*MID, Properties.bIsBlendable)) return;
			}
		}
		Append(*this, false);
	}
}
