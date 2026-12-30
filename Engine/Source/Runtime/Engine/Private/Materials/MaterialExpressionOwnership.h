#pragma once

#include "CoreMinimal.h"

#if DURIN_WITH_EDITOR
#include "MaterialCachedData.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialDiagnostic.h"
#include "Materials/MaterialGraphPresentation.h"
#include "Materials/MaterialParameters.h"

namespace Durin
{
	class FObjectReplacementMap;
	class DMaterial;
	class DMaterialFunction;
	class DMaterialFunctionInterface;
	class DMaterialExpressionFunctionCall;
}

namespace Durin::Private
{
	struct FCachedExpressionDataOptions
	{
		const FMaterialParameterMetadata* SharedParameter = nullptr;
		DMaterialFunction* Preview = nullptr;
		const FObjectReplacementMap* Replacements = nullptr;
		const DMaterialExpressionFunctionCall* ChangedCall = nullptr;
		DMaterialFunctionInterface* NewFunction = nullptr;
	};

	auto BuildCachedExpressionData(const DObject& Owner, const FMaterialExpressionCollection& Collection,
		FCachedExpressionDataOptions Options = {})
		-> std::shared_ptr<FMaterialCachedExpressionData>;

	auto ValidateFunctionPorts(const FMaterialExpressionCollection& Collection) -> FMaterialProgramValidationResult;
	auto CollectExpressionLayout(const FMaterialExpressionCollection& Collection) -> FMaterialGraphPresentation;
	auto ApplyExpressionLayout(const FMaterialExpressionCollection& Collection, const FMaterialGraphPresentation& Presentation) -> bool;

	// Checks that the collection accounts for every expression child of this owner.
	auto ValidateExpressionOwnership(const DObject& Owner,
		const FMaterialExpressionCollection& Collection) -> std::expected<void, std::string>;

	// GameThread only. The caller validates declarations before applying.
	// Duplicates every candidate before changing ownership; failure leaves the
	// current collection intact. Revision and notification policy stays with the caller.
	auto ReplaceOwnedExpressions(DObject& Owner, FMaterialExpressionCollection& Collection,
		std::span<DMaterialExpression* const> Expressions, FMaterialRootInputs* Root = nullptr) -> FMaterialProgramValidationResult;
}
#endif
