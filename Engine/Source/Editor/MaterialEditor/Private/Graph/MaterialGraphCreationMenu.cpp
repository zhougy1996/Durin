#include "Graph/MaterialGraphCatalog.h"
#include "Misc/StringHelper.h"

namespace Durin::MaterialEditor
{
	auto RankCreationActions(std::span<const FMaterialGraphCreationAction> Actions, std::string_view Query,
		std::span<const std::string> Recent, size_t& RecentCount) -> std::vector<size_t>
	{
		std::vector<size_t> Results;
		const auto Needle = StringUtils::FoldAscii(Query);
		std::vector<uint8> Ranks(Actions.size(), 4);
		for (size_t Index = 0; Index < Actions.size(); ++Index)
		{
			const auto& Action = Actions[Index];
			auto& Match = Ranks[Index];
			if (Needle.empty()) Match = 3;
			else
			{
				const auto Test = [&](const std::string& Field) {
					const auto Text = StringUtils::FoldAscii(Field);
					if (Text == Needle) Match = std::min<uint8>(Match, 0);
					else if (Text.starts_with(Needle)) Match = std::min<uint8>(Match, 1);
					else if (Text.find(Needle) != std::string::npos) Match = std::min<uint8>(Match, 2);
				};
				Test(Action.Name); Test(Action.Category); Test(Action.Keywords);
				if (const auto* Entry = std::get_if<FMaterialGraphCatalogEntry>(&Action.Payload))
					for (const auto& Field : Entry->NormalizedSearchFields) Test(Field);
			}
			if (Match < 4) Results.push_back(Index);
		}
		std::stable_sort(Results.begin(), Results.end(),
			[&](size_t A, size_t B) { return Ranks[A] < Ranks[B]; });
		RecentCount = 0;
		if (Query.empty())
		{
			for (const auto& Key : Recent)
			{
				auto Found = std::ranges::find_if(Results, [&](size_t I) { return Actions[I].Id == Key; });
				if (Found == Results.end()) continue;
				std::rotate(Results.begin() + RecentCount, Found, Found + 1);
				++RecentCount;
			}
		}
		return Results;
	}
}
