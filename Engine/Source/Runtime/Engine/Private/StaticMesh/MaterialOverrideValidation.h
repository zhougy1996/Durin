#pragma once

#include "CoreMinimal.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MeshMaterialSlot.h"
#include "DObject/DObjectGlobals.h"
#include "StaticMesh/StaticMeshMaterialBinding.h"

namespace Durin::Private
{
	template<typename TGetObject>
	auto ValidateMaterialOverrideElements(uint64 Count, TGetObject GetObject)
		-> std::expected<void, FStaticMeshMaterialOverrideError>
	{
		if (Count > MaximumMeshMaterialSlots)
			return std::unexpected(FStaticMeshMaterialOverrideError{.Code = EStaticMeshMaterialOverrideError::TooManySlots,
				.ActualCount = Count, .MaximumCount = MaximumMeshMaterialSlots});
		for (uint64 Index = 0; Index < Count; ++Index)
		{
			auto* Object = GetObject(Index);
			if (Object && !Cast<DMaterialInterface>(Object))
				return std::unexpected(FStaticMeshMaterialOverrideError{.Code = EStaticMeshMaterialOverrideError::IncompatibleObject,
					.Index = Index, .ObjectPath = Object->GetObjectPath(),
					.ActualType = Object->GetClass()->GetQualifiedName().ToString()});
		}
		return {};
	}
}
