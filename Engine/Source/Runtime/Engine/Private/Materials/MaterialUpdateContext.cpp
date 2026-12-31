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
		while (!Pending.empty())
		{
			const auto Begin = Ordered.size();
			for (auto* Owner = *Pending.begin(); Pending.erase(Owner) && IsValid(Owner); Owner = Owner->GetParent())
				Ordered.push_back(Owner);
			std::ranges::reverse(std::span(Ordered).subspan(Begin));
		}
#if DURIN_WITH_EDITOR
		for (auto* Owner : Ordered)
		{
			if (RefreshBindings && Owner != &Root)
				if (auto* Instance = Cast<DMaterialInstance>(Owner)) Instance->RefreshParameterBindings();
			if (Recompile)
				Owner->InvalidateMaterialCompilation(OnlyIfShaderChanged);
		}
#endif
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
