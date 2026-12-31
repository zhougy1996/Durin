#pragma once

#include "CoreMinimal.h"
#include "DerivedDataValue.h"
#include "Serialization/CompactBinary.h"

namespace Durin::DerivedData::Private
{
	// Match Find() in one pass. Each schema supplies a fixed list of names.
	template<size_t N>
	auto ReadRecordFields(FCbObjectView Object, const std::string_view (&Names)[N]) -> std::array<FCbFieldView, N>
	{
		std::array<FCbFieldView, N> Fields{};
		for (auto Field : Object)
		{
			const auto Name = Field.GetName();
			for (size_t I = 0; I < N; ++I)
			{
				if (Name != Names[I]) continue;
				if (!Fields[I].IsValid()) Fields[I] = Field;
				break;
			}
		}
		return Fields;
	}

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
