#pragma once
#include "DObject/Package.h"

namespace Durin
{
	// Older assets have no stored state GUID. Include the saved package content so
	// distinct historical versions at the same object path cannot share a shader map.
	inline auto GetLegacyMaterialStateId(const DObject& Object) -> FGuid
	{
		FXxHash128Builder Builder;
		Builder.Update(Object.GetObjectPath());
		if (const auto* Package = Object.GetPackage()) Builder.UpdateValue(Package->GetDiskImageDigest());
		const auto Hash = Builder.Finalize();
		return {uint32(Hash.HashHigh >> 32), uint32(Hash.HashHigh), uint32(Hash.HashLow >> 32), uint32(Hash.HashLow)};
	}
}
