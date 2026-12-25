#pragma once

#include "CoreMinimal.h"

namespace Durin
{
	class DStructBase;
	class FProperty;
}

namespace Durin::PropertyEditor
{
	// No result means invalid syntax, an unavailable operand or incompatible types.
	auto EvaluateEditCondition(std::string_view Expression, const DStructBase& Type,
		const void* Container, const FProperty& Field) -> std::optional<bool>;
}
