#pragma once

#include "CoreMinimal.h"
#include "DerivedDataValue.h"
#include "Serialization/CompactBinary.h"

namespace Durin::DerivedData::Private
{
	// Use the same CB bounds for the record and its nested metadata.
	inline constexpr FCbLimits RecordCbLimits{.MaximumEncodedBytes = 8ull * 1024 * 1024, .MaximumDepth = 40, .MaximumFields = 700000};

	inline auto AddValue(std::vector<FValueWithId>& Values, FValueId Id, FValue Value) -> bool
	{
		if (Id.IsNull() || !Value.IsValid()) return false;
		const auto It = Values.empty() || Values.back().Id < Id
			? Values.end() : std::ranges::lower_bound(Values, Id, {}, &FValueWithId::Id);
		if (It != Values.end() && It->Id == Id) return false;
		Values.insert(It, FValueWithId{Id, std::move(Value)});
		return true;
	}
}
