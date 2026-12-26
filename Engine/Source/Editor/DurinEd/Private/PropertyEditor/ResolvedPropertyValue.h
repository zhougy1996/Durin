#pragma once

#include "PropertyEditor/PropertyEditing.h"

namespace Durin
{
	// Resolves a reflected edit path to its current property storage.
	struct FResolvedPropertyValue
	{
		const FProperty* Property = nullptr;
		void* Container = nullptr;
		uint32 ArrayIndex = 0;
	};

	auto ResolveReflectedPropertyValue(const FPropertyEditTarget& Target,
		FResolvedPropertyValue& OutValue) -> std::expected<void, FPropertyEditPathError>;
}
