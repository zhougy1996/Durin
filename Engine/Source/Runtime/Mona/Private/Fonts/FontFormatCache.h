#pragma once

#include "CoreMinimal.h"
#include "Styling/MonaTextStyle.h"

namespace Durin::Mona
{
	// Line metrics and paint attributes apply to runs, not to the resolved face.
	template<typename T>
	class TFontFormatCache
	{
	public:
		auto Find(const FMonaTextStyle& Style) const -> const T*
		{
			for (const auto& Entry : Formats)
				if (Entry.Size == Style.FontSize && Entry.Weight == Style.Weight && Entry.Family == Style.Family)
					return std::addressof(Entry.Value);
			return nullptr;
		}

		auto Add(const FMonaTextStyle& Style, T Value) -> const T&
		{
			if (Formats.size() == 16) Formats.erase(Formats.begin());
			Formats.push_back({Style.Family, Style.FontSize, Style.Weight, std::move(Value)});
			return Formats.back().Value;
		}

	private:
		struct FFormat
		{
			std::string Family;
			float Size;
			uint16 Weight;
			T Value;
		};
		std::vector<FFormat> Formats;
	};
}
