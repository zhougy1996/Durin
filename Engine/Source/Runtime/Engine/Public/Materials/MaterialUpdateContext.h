#pragma once

#include "CoreMinimal.h"

namespace Durin
{
	class DMaterialInterface;

	// Resolve affected families once and visit parents before children.
	class FMaterialUpdateContext final
	{
	public:
#if DURIN_WITH_EDITOR
		enum class EChange { Source, StaticParameters, InheritedProperties };
		static void Update(DMaterialInterface& Root, EChange Change)
		{
			DMaterialInterface* Roots[]{&Root};
			Update(Roots, Change);
		}
		static void Update(std::span<DMaterialInterface* const> Roots, EChange Change);
#endif
		static void PropagateShaderChanges(const std::unordered_set<DMaterialInterface*>& Owners);
		static void Refresh(std::span<DMaterialInterface* const> Materials);
	};
}
