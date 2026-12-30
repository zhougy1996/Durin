#include "Materials/MaterialUpdateContext.h"

#include "Components/PrimitiveComponent.h"
#include "PSOPrecacheComponent.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialInstance.h"
#include "Materials/ObjectCacheContext.h"
#include "DObject/ObjectLifecycle.h"
#include "RenderingThread.h"

namespace Durin
{
	void FMaterialUpdateContext::Update(DMaterialInterface& Root) const
	{
		FObjectCacheContext Objects;
		const auto Family = Objects.GetMaterialsAffectedByMaterial(&Root);
		std::unordered_set<DMaterialInterface*> Pending(Family.begin(), Family.end());
		Pending.insert(&Root); // Explicit roots can still be private during load.
		std::vector<DMaterialInterface*> Ordered;
		Ordered.reserve(Pending.size());
		const auto Visit = [&](auto&& Self, DMaterialInterface* Owner) -> void {
			if (!Pending.erase(Owner) || !IsValid(Owner)) return;
			if (auto* Parent = Owner->GetParent()) Self(Self, Parent);
#if DURIN_WITH_EDITOR
			if (RefreshBindings && Owner != &Root)
				if (auto* Instance = Cast<DMaterialInstance>(Owner)) Instance->RefreshParameterBindings(ParentChanged);
			if (Recompile)
				Owner->InvalidateMaterialCompilation(OnlyIfShaderChanged && (Owner != &Root || Cast<DMaterialInstance>(Owner)));
#endif
			Ordered.push_back(Owner);
		};
		while (!Pending.empty()) Visit(Visit, *Pending.begin());
		Refresh(Ordered);
	}

	void FMaterialUpdateContext::Refresh(std::span<DMaterialInterface* const> Materials)
	{
		if (Materials.empty()) return;
		DMaterialInterface::RefreshRenderProxies(Materials);
		if (IsRenderingThreadRunning() && IsComponentPSOPrecachingEnabled())
			for (auto* Primitive : FObjectCacheContext{}.GetPrimitivesUsingMaterials({Materials.begin(), Materials.end()}))
				Primitive->RefreshMaterialPSOs();
	}
}
