#pragma once

#include "CoreMinimal.h"

namespace Durin
{
	struct FRDGParametersMetadata;

	template<typename ParameterStruct>
	concept CRDGParameters = requires
	{
		{ ParameterStruct::GetRDGParametersMetadata() }
			-> std::same_as<const FRDGParametersMetadata*>;
	};

	struct FRDGParameterLayout;
	template<CRDGParameters T>
	auto GetRDGParameterLayout() -> const FRDGParameterLayout*;
}
