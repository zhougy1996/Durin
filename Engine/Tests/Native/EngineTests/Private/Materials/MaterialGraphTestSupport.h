#pragma once

#include "DObject/Package.h"
#include "Materials/Material.h"
#include "Materials/MaterialExpression.h"

namespace Durin::Testing
{
	template<class T, class TOwner> auto FindExpression(const TOwner& Owner, FGuid Id) -> const T*
	{
		return Cast<T>(FindMaterialExpression(Owner.GetExpressionCollection().Expressions, Id));
	}

	inline auto MakeGraphMaterial(FName Name = NAME_None) -> DMaterial*
	{
		auto* Material = NewObject<DMaterial>(GetTransientPackage(), Name);
		Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
		return Material;
	}
}
