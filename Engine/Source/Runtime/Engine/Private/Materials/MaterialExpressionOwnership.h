#pragma once

#include "CoreMinimal.h"

#if DURIN_WITH_EDITOR
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialProgramTypes.h"
#include "Materials/MaterialTypes.h"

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
	auto ReferencesFunction(const DMaterial& Root, const std::function<bool(DMaterialFunctionInterface*)>& Matches) -> bool;

	struct FParameterProjectionOptions
	{
		const FMaterialParameterDefinition* SharedParameter = nullptr;
		DMaterialFunction* Preview = nullptr;
		const FObjectReplacementMap* Replacements = nullptr;
		const DMaterialExpressionFunctionCall* ChangedCall = nullptr;
		DMaterialFunctionInterface* NewFunction = nullptr;
		std::unordered_map<FGuid, std::string>* SourcePaths = nullptr;
	};

	auto CollectParameterDefinitions(const DObject& Owner, const FMaterialExpressionCollection& Collection,
		FParameterProjectionOptions Options = {})
		-> std::expected<std::vector<FMaterialParameterDefinition>, FMaterialProgramDiagnostic>;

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
