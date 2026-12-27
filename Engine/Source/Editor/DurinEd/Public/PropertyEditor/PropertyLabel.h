#pragma once

#include "CoreMinimal.h"
#include "DurinEdAPI.h"
#include "DObject/Property.h"

namespace Durin
{
	DURINED_API auto MakePropertyDisplayName(
		std::string_view PropertyName,
		DurinCodeGen::EPropertyGenFlags Kind,
		std::string_view ExplicitDisplayName = {}
	) -> std::string;
	DURINED_API auto MakePropertyLabel(const FProperty& Property, uint32 ArrayIndex = 0) -> std::string;
}
