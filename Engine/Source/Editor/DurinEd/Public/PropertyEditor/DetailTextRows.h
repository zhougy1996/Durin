#pragma once

#include "CoreMinimal.h"
#include "DurinEdAPI.h"

namespace Durin
{
	class IDetailCategoryBuilder;

	// One searchable placement may report a variable number of read-only values.
	// A label uniquely identifies its field within the placement across updates.
	using FDetailTextSink = std::function<void(const char* Label, std::string_view Value)>;
	using FDetailTextReader = std::function<void(const FDetailTextSink&)>;

	DURINED_API auto AddDetailTextRows(IDetailCategoryBuilder& Category, std::string_view Keywords,
		FDetailTextReader Read, std::function<bool()> HasChanged = {}) -> void;

	// Compare cheap source state before formatting a potentially large diagnostic section.
	template<typename F>
	auto DetailTextChanges(F Capture) -> std::function<bool()>
	{
		return [Capture, Previous = std::optional<decltype(Capture())>{}]() mutable {
			auto Current = Capture();
			if (Previous && *Previous == Current) return false;
			Previous = std::move(Current);
			return true;
		};
	}
}
