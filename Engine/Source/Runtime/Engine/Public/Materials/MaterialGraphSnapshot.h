#pragma once

#include "CoreMinimal.h"
#include "Misc/Build.h"

#if DURIN_WITH_EDITORONLY_DATA
#include "EngineAPI.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialProgramTypes.h"
#include "Materials/MaterialTypes.h"

namespace Durin
{
	class DObject;
	struct FMaterialExpressionCollection;

	struct FMaterialGraphLayoutSnapshot
	{
		FMaterialGraphPresentation Presentation;
		std::pair<int32, int32> RootPosition;
		auto operator==(const FMaterialGraphLayoutSnapshot&) const -> bool = default;
	};

	struct FMaterialGraphSnapshot
	{
		FMaterialGraphLayoutSnapshot Layout;
		FMaterialStaticProperties Properties;
		EMaterialDomain Domain = EMaterialDomain::Surface;
		std::optional<FMaterialOutputBindings> RootInputs;
	};

	// Captures detached graph-wide data and returns the owner's collection for node capture.
	ENGINE_API auto CaptureMaterialGraphSnapshot(const DObject& Owner, FMaterialGraphSnapshot& Snapshot)
		-> const FMaterialExpressionCollection&;
}
#endif
