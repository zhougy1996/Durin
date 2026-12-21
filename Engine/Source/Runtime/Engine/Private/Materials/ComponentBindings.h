#pragma once

#include "CoreMinimal.h"

namespace Durin
{
	class DObject;
	class DPrimitiveComponent;

	namespace Private
	{
		// Consume synchronously during reference elimination or compatible overwrite.
		auto GetPrimitivesWithChangedBindings(std::span<DObject* const> Owners) -> std::unordered_set<DPrimitiveComponent*>;
	}
}
