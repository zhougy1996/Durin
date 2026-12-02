#include "Materials/MaterialInterface.h"
#include "Asset/AssetCook.h"
#include "Asset/CookedPreparation.h"

namespace Durin
{
	namespace
	{
		constexpr const char* MaterialCookUnavailable = "Material Cook is unavailable during the material compiler refactor.";
	}

	auto DMaterialInterface::BeginCacheForCookedPlatformData(const ITargetPlatform* TargetPlatform) -> void
	{
		Super::BeginCacheForCookedPlatformData(TargetPlatform);
		FCookedPlatformData::Begin(*this, TargetPlatform, [this](FCookedPlatformData& Context) {
			if (!IsDynamicInstance()) Context.Result = {EObjectCookError::Preparation, MaterialCookUnavailable};
		});
	}

	auto DMaterialInterface::SerializeCooked(FArchive& Ar) -> void
	{
		if (IsDynamicInstance()) Super::SerializeCooked(Ar);
		else Ar.Fail(EArchiveFailureCode::UnsupportedTarget, MaterialCookUnavailable);
	}
}
