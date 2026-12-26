#pragma once

#include "CoreMinimal.h"
#include "DurinEdAPI.h"

namespace Durin
{
	class IDetailCategoryBuilder;

	// One searchable placement may report a variable number of read-only values.
	using FDetailTextSink = std::function<void(const char* Label, std::string_view Value)>;
	using FDetailTextReader = std::function<void(const FDetailTextSink&)>;

	DURINED_API auto AddDetailTextRows(IDetailCategoryBuilder& Category, std::string_view Keywords,
		FDetailTextReader Read) -> void;
}
