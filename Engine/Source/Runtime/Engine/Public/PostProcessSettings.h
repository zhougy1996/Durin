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

		DPROPERTY(Edit)
		float Weight = 1.f;
		DPROPERTY(Edit)
		TObjectPtr<DMaterialInterface> Object;
	};

	DSTRUCT()
	struct FPostProcessSettings
	{
		GENERATED_BODY()

		DPROPERTY(Edit)
		std::vector<FWeightedBlendable> WeightedBlendables;

		ENGINE_API auto AddBlendable(DMaterialInterface* Object, float Weight = 1.f) -> void;
		ENGINE_API auto RemoveBlendable(DMaterialInterface* Object) -> void;
	};

	auto MakePostProcessMaterialNode(DMaterialInterface& Material, TRefCountPtr<FMaterialRenderProxy> Proxy)
		-> FPostProcessMaterialNode;
}
