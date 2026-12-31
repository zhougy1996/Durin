#pragma once

#include "CoreMinimal.h"

namespace Durin::DerivedData::Private
{
	inline auto BuildErrorText(std::string Text) -> std::string
	{
		if (Text.empty()) return "Build failed.";
		Text.resize(std::min<size_t>(Text.size(), 4096));
		std::replace(Text.begin(), Text.end(), '\0', '?');
		return Text;
	}

	inline auto IsBuildValueIdentifier(std::string_view Id) -> bool
	{
		if (Id.empty() || Id.size() > 96) return false;
		return std::ranges::all_of(Id, [](unsigned char C) {
			return (C >= 'a' && C <= 'z') || (C >= 'A' && C <= 'Z')
				|| (C >= '0' && C <= '9') || C == '.' || C == '/' || C == '_' || C == '-';
		});
	}
}
