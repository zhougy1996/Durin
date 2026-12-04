#pragma once

#include "CoreMinimal.h"
#include "MaterialEditorAPI.h"
#include "DObject/Object.h"
#include "Materials/MaterialFunctionTypes.h"
#include "PropertyEditor/PropertyEditing.h"
#include "MaterialFunctionPortDetailsDraft.gen.h"

namespace Durin::MaterialEditor
{
	// Detached form storage. Applying it records the terminal through the graph command.
	DCLASS(NoClassDefaultObject)
	class DMaterialFunctionPortDetailsDraft : public DObject
	{
		GENERATED_BODY()
	public:
		explicit DMaterialFunctionPortDetailsDraft(const FObjectInitializer& Initializer) : Super(Initializer) {}

		DPROPERTY(Transient, NonTransactional)
		FMaterialFunctionPort Port;

		auto GetEditTarget() -> FPropertyEditTarget;
	};
}
