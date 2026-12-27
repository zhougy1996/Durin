#pragma once

#include "CoreMinimal.h"

#include "EngineAPI.h"
#include "DObject/ObjectPtr.h"

#include "Redirector.gen.h"

namespace Durin
{
	// Persists an old package identity as one hard reference to its canonical asset.
	DCLASS(AsyncConstruct, AsyncRestore)
	class DAssetRedirector final : public DObject
	{
		GENERATED_BODY()
	public:
		ENGINE_API explicit DAssetRedirector(const FObjectInitializer& ObjectInitializer);

		auto GetDestinationObject() const -> DObject* { return DestinationObject.Get(); }

		ENGINE_API auto SetDestinationObject(DObject* Object) -> void;

	private:
		DPROPERTY()
		TObjectPtr<DObject> DestinationObject;
	};
}
