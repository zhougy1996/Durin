#include "StaticMesh/StaticMeshMaterialBinding.h"

#include "StaticMesh/MaterialOverrideValidation.h"

namespace Durin
{
	auto FormatStaticMeshMaterialOverrideError(const FStaticMeshMaterialOverrideError& Error,
		std::string_view ConsumerName) -> std::string
	{
		switch (Error.Code)
		{
		case EStaticMeshMaterialOverrideError::None: return {};
		case EStaticMeshMaterialOverrideError::TooManySlots:
			return std::format("A {} contains {} positional material entries, exceeding the limit of {}.",
				ConsumerName, Error.ActualCount, Error.MaximumCount);
		case EStaticMeshMaterialOverrideError::IncompatibleObject:
			return std::format("A {} contains an incompatible object at material index {}.", ConsumerName, Error.Index);
		}
		return {};
	}

	auto ValidateStaticMeshMaterialOverrides(
		std::span<const TObjectPtr<DMaterialInterface>> Overrides) -> std::expected<void, FStaticMeshMaterialOverrideError>
	{
		return Private::ValidateMaterialOverrideElements(Overrides.size(), [&](uint64 Index) {
			return reinterpret_cast<DObject*>(Overrides[Index].Get());
		});
	}
}
