#pragma once

#include "CoreMinimal.h"

namespace Durin
{
	struct FShaderParametersMetadata;

	template<typename ParameterStruct>
	concept CRDGParameters = requires
	{
		{ ParameterStruct::GetStructMetadata() }
			-> std::same_as<const FShaderParametersMetadata*>;
	};

	struct FRDGParameterLayout;
	template<CRDGParameters T>
	auto GetRDGParameterLayout() -> const FRDGParameterLayout*;
}
