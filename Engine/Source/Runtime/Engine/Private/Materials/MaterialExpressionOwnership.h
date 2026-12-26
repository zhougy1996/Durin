#pragma once

#include "CoreMinimal.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialProgramTypes.h"


namespace Durin::Private
{
#if DURIN_WITH_EDITORONLY_DATA
	auto ValidateFunctionStorage(std::span<DMaterialExpression* const> Expressions) -> FMaterialProgramValidationResult;
	auto CollectExpressionLayout(const FMaterialExpressionCollection& Collection) -> FMaterialGraphPresentation;
	auto ApplyExpressionLayout(const FMaterialExpressionCollection& Collection, const FMaterialGraphPresentation& Presentation) -> bool;
#endif

	// Checks that the collection accounts for every expression child of this owner.
	auto ValidateExpressionOwnership(const DObject& Owner,
		const FMaterialExpressionCollection& Collection) -> std::expected<void, std::string>;

	// GameThread only. The caller validates declarations before applying.
	// Duplicates every candidate before changing ownership; failure leaves the
	// current collection intact. Revision and notification policy stays with the caller.
	auto ReplaceOwnedExpressions(DObject& Owner, FMaterialExpressionCollection& Collection,
		std::span<DMaterialExpression* const> Expressions, FMaterialRootInputs* Root = nullptr) -> FMaterialProgramValidationResult;
}
