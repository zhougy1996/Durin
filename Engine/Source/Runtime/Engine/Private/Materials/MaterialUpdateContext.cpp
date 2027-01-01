#include "Materials/MaterialUpdateContext.h"

#include "Components/PrimitiveComponent.h"
#include "PSOPrecacheComponent.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialInstance.h"
#include "Materials/ObjectCacheContext.h"
#include "DObject/ObjectLifecycle.h"
#include "RenderingThread.h"
#if DURIN_WITH_EDITOR
#include "EditorSupportDelegates.h"
#endif

namespace Durin
{
#if DURIN_WITH_EDITOR
	void FMaterialUpdateContext::Update(std::span<DMaterialInterface* const> Roots, EChange Change)
	{
		if (Roots.empty()) return;
		const auto Family = FObjectCacheContext{}.GetMaterialsAffectedByMaterials(Roots);
		std::unordered_set<DMaterialInterface*> Pending(Family.begin(), Family.end());
		Pending.insert(Roots.begin(), Roots.end()); // Explicit roots can still be private during load.
		std::vector<DMaterialInterface*> Ordered;
		Ordered.reserve(Pending.size());
		while (!Pending.empty())
		{
			const auto Begin = Ordered.size();
			for (auto* Owner = *Pending.begin(); Pending.erase(Owner) && IsValid(Owner); Owner = Owner->GetParent())
				Ordered.push_back(Owner);
			std::ranges::reverse(std::span(Ordered).subspan(Begin));
		}
		for (auto* Owner : Ordered)
		{
			if (Change == EChange::Source)
				if (auto* Instance = Cast<DMaterialInstance>(Owner)) Instance->RefreshParameterBindings();
			// An inactive property on the root can affect a descendant's permutation.
			if (Change != EChange::InheritedProperties || !std::ranges::contains(Roots, Owner))
				Owner->UpdateMaterialCompilation();
		}
		Refresh(Ordered);
	}
#endif

	void FMaterialUpdateContext::PropagateShaderChanges(const std::unordered_set<DMaterialInterface*>& Owners)
	{
		if (Owners.empty() || !IsRenderingThreadRunning()) return;
		if (IsComponentPSOPrecachingEnabled())
			for (auto* Primitive : FObjectCacheContext::GetPrimitivesUsingShaderOwners(Owners))
				Primitive->RefreshMaterialPSOs();
#if DURIN_WITH_EDITOR
		FEditorSupportDelegates::RedrawAllViewports.Broadcast();
#endif
	}

	void FMaterialUpdateContext::Refresh(std::span<DMaterialInterface* const> Materials)
	{
		if (Materials.empty()) return;
		DMaterialInterface::RefreshRenderProxies(Materials);
		if (IsRenderingThreadRunning() && IsComponentPSOPrecachingEnabled())
			for (auto* Primitive : FObjectCacheContext::GetPrimitivesUsingMaterials({Materials.begin(), Materials.end()}))
				Primitive->RefreshMaterialPSOs();
	}
}
