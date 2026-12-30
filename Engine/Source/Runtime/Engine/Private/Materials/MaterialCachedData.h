#pragma once

#include "CoreMinimal.h"
#include "Materials/MaterialDiagnostic.h"
#include "Materials/MaterialParameters.h"
#if DURIN_WITH_EDITOR
#include "DObject/ObjectKey.h"
#include "DObject/WeakObjectPtr.h"
#include "Hash/XxHash.h"
#endif

namespace Durin
{
	struct FMaterialCachedExpressionData
	{
		std::vector<FMaterialParameterMetadata> Parameters;
#if DURIN_WITH_EDITOR
		// Indices survive adoption of a candidate into its owner. Function declarations have no local nodes.
		std::vector<std::vector<size_t>> LocalExpressions;
		struct FCollection
		{
			FWeakObjectPtr Owner;
			uint64 Schema, Defaults;
			std::string Path;
		};
		std::set<std::string> ShaderFunctions;
		FXxHash128 DependencyHash{};
		std::optional<FMaterialProgramDiagnostic> Error;
		struct FFunction
		{
			FObjectKey Owner;
			std::string AssetPath;
			FGuid StateId;
		};
		std::vector<FFunction> Functions;
		std::vector<FCollection> Collections;

		auto IsCurrent() const -> bool;
#endif
	};
}
