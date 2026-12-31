#include "PostProcessSettings.h"
#include "Rendering/SceneInterface.h"
#include "SceneViewStateReference.h"
#include "Threading/RunnableThread.h"
#include "Engine/World.h"
#include "Materials/MaterialInstance.h"
#include "Materials/MaterialShaderMap.h"
#include "Materials/Material.h"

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
	}

	auto FPostProcessMaterialNode::GetMaterial_GameThread() const -> DMaterialInterface*
	{
		return Cast<DMaterialInterface>(Owner.Get());
	}

	void FSceneView::ResolvePostProcessMaterials_GameThread()
	{
		ConfigureBufferVisualizationSettings();
		PostProcessMaterials.clear();
		for (const auto& Node : Settings.PostProcess.Materials)
		{
			if (auto* Material = Node.GetMaterial_GameThread())
				if (auto* Proxy = Material->GetRenderProxy())
					PostProcessMaterials.push_back({Proxy, Node.Location, Node.Priority});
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
		const FResolvedMaterialProperties& Resolved) -> DMaterialInstanceDynamic*
	{
		const auto& Properties = Resolved.Properties;
		const auto Program = Source.GetGameThreadShaderMap(View.GetFeatureLevel());
		for (const auto& Node : View.Settings.PostProcess.Materials)
		{
			if (!Node.bIsBlendable || Node.Location != Properties.BlendableLocation ||
				Node.Priority != Properties.BlendablePriority) continue;
			auto* MID = Cast<DMaterialInstanceDynamic>(Node.GetMaterial_GameThread());
			if (!MID || MID->GetMaterial() != Resolved.Root) continue;
			const auto Existing = MID->GetGameThreadShaderMap(View.GetFeatureLevel());
			if (FMaterialShaderMap::CanBlendPostProcessPrograms(Program.get(), Existing.get()))
				return MID;
		}
		return nullptr;
	}

	auto DMaterialInterface::OverrideBlendableSettings(FSceneView& View, float Weight) -> void
	{
		if (!(Weight > 0.f)) return;
		const auto Resolved = ResolveMaterialProperties(*this);
		if (!Resolved || Resolved->Root->GetDomain() != EMaterialDomain::PostProcess) return;
		const auto* Base = Resolved->Root;
		const auto& Properties = Resolved->Properties;
		const auto Append = [&](DMaterialInterface& Material, bool bBlendable) {
			FPostProcessMaterialNode Node(Material);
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
				if (auto* Dest = FindExistingBlendablePostProcessNode(View, *this, *Resolved))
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
