#pragma once

#include "CoreMinimal.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/StrongObjectPtr.h"

namespace Durin::Testing
{
	template<class T> auto MakeGraphExpression(FGuid Id = FGuid::NewGuid()) -> TStrongObjectPtr<T>
	{
		TStrongObjectPtr<T> Expression(NewObject<T>());
		Expression->Id = Id;
		return Expression;
	}
}
