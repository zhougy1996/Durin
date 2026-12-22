#pragma once

#include "CoreMinimal.h"
#include "DObject/ObjectMacros.h"
#include "DObject/ObjectPtr.h"
#include "EngineAPI.h"
#include "SceneView.h"
#include "PostProcessSettings.gen.h"

namespace Durin
{
	class DMaterialInterface;

	DSTRUCT()
	struct FWeightedBlendable
	{
		GENERATED_BODY()

		DPROPERTY(Edit, ClampMin = "0", ClampMax = "1")
		float Weight = 1.f;
		DPROPERTY(Edit, DisplayName = "Material")
		TObjectPtr<DMaterialInterface> Object;
	};

	DSTRUCT()
	struct FPostProcessSettings
	{
		GENERATED_BODY()

		DPROPERTY(Edit, DisplayName = "Override Exposure EV")
		bool bOverride_ExposureEV = false;
		DPROPERTY(Edit, DisplayName = "Exposure EV")
		float ExposureEV = 0.f;
		DPROPERTY(Edit, DisplayName = "Post Process Materials")
		std::vector<FWeightedBlendable> WeightedBlendables;

		ENGINE_API auto AddBlendable(DMaterialInterface* Object, float Weight = 1.f) -> void;
		ENGINE_API auto RemoveBlendable(DMaterialInterface* Object) -> void;
	};
}
