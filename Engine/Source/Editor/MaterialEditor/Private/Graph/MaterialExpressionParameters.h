#pragma once

#include "CoreMinimal.h"
#include "Materials/MaterialExpressionParameter.h"
#include "Materials/MaterialExpressionVector.h"
#include "MaterialGraphOperations.h"
#include "DObject/StrongObjectPtr.h"

namespace Durin::MaterialEditor::GraphEditInternals
{
	inline auto CanCreateExpression(const DMaterialExpression& Expression, const DObject* Owner, bool bCanOwnParameters) -> bool
	{
		return Expression.IsAllowedIn(Owner) && (bCanOwnParameters || !Cast<DMaterialExpressionParameter>(&Expression));
	}

	struct FParameterExpressionResult
	{
		TStrongObjectPtr<DMaterialExpressionParameter> Expression;
		std::string Message;
		explicit operator bool() const { return Expression.Get() != nullptr; }
	};
	MATERIALEDITOR_API auto MakeParameterExpression(const FMaterialParameterDefinition& Definition)
		-> FParameterExpressionResult;
	// Resolves a new/rebound node by name, or synchronizes an existing shared definition.
	// Live edits register synchronized peers before writing their shared definition.
	auto ResolveParameterExpression(DObject& Owner, std::span<const TObjectPtr<DMaterialExpression>> Expressions,
		DMaterialExpressionParameter& Parameter,
		const DMaterialExpressionParameter* Previous = nullptr, std::vector<DMaterialExpression*>* Peers = nullptr) -> FMaterialGraphCommandResult;
	inline auto GetPromotedParameterOutput(EMaterialProgramValueType Type) -> int32
	{
		return Type == EMaterialProgramValueType::Float4 ? 5 : 0;
	}

	inline auto MakeParameterRGMask(DMaterialExpressionParameter& Parameter,
		FGuid Id = FGuid::NewGuid()) -> TStrongObjectPtr<DMaterialExpressionComponentMask>
	{
		TStrongObjectPtr<DMaterialExpressionComponentMask> Mask(NewObject<DMaterialExpressionComponentMask>());
		Mask->Id = Id;
		Mask->Input = {&Parameter, 5};
		Mask->SetChannels({true, true, false, false});
		return Mask;
	}
}
