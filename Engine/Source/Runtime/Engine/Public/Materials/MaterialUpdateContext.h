#pragma once

#include "CoreMinimal.h"

namespace Durin
{
	class DMaterialInterface;

	// One structural edit. Resolve the family once and visit parents before children.
	class FMaterialUpdateContext final
	{
	public:
		bool Recompile = false;
		bool OnlyIfShaderChanged = false;
		bool RefreshBindings = false;
		bool ParentChanged = false;
		void Update(DMaterialInterface& Root) const;
		static void Refresh(std::span<DMaterialInterface* const> Materials);
	};
}
