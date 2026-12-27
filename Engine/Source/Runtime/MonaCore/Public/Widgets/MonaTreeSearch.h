#pragma once

#include "Misc/StringHelper.h"

namespace Durin
{
	// The model filters full strings. Labels use the same byte offsets before clipping to caret stops.
	struct FMonaTreeSearch
	{
		enum class EMatch { None, Name, Type };

		[[nodiscard]] static auto Find(std::string_view Text, std::string_view Query) -> size_t
		{
			if (Query.empty() || Query.size() > Text.size()) return std::string_view::npos;
			const auto It = std::search(Text.begin(), Text.end(), Query.begin(), Query.end(), [](char A, char B) {
				return StringUtils::ToLowerAscii(A) == StringUtils::ToLowerAscii(B);
			});
			return It == Text.end() ? std::string_view::npos : size_t(It - Text.begin());
		}

		// An empty query has no direct hits. Callers show the unfiltered hierarchy.
		[[nodiscard]] static auto Match(std::string_view Name, std::string_view Type, std::string_view Query) -> EMatch
		{
			if (Find(Name, Query) != std::string_view::npos) return EMatch::Name;
			return Find(Type, Query) != std::string_view::npos ? EMatch::Type : EMatch::None;
		}
	};
}
