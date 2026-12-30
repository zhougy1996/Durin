#pragma once

#include "CoreMinimal.h"
#include "Misc/Build.h"

#if DURIN_WITH_EDITORONLY_DATA
#include "EngineAPI.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialGraphPresentation.h"
#include "Materials/MaterialProperties.h"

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

	// Historical comparisons use authored identities, independent of managed object lifetime.
	struct FMaterialOutputBindings
	{
		struct FPropertyBinding
		{
			FGuid Source;
			int32 OutputIndex;
			bool UseConstant;
			std::vector<float> Constant;
			auto operator==(const FPropertyBinding&) const -> bool = default;
		};
		bool UseMaterialAttributes = false;
		FGuid AttributeSource;
		int32 AttributeOutputIndex = 0;
		std::vector<FPropertyBinding> Properties;
		auto operator==(const FMaterialOutputBindings&) const -> bool = default;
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
