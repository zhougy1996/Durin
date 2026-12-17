#pragma once

#include "CoreMinimal.h"
#include "Json/Json.h"

namespace Durin
{
	// The returned view borrows the generated backend document.
	inline auto SelectGameProduct(FJsonNodeView Backend, const std::string& Project,
		const std::string& Platform, std::string_view Configuration, std::string_view Preset,
		const std::vector<std::string>& AllowedPresets) -> std::expected<FJsonNodeView, std::string>
	{
		const auto Games = Backend.GetView("Games");
		if (!Games.IsArray())
			return std::unexpected("Missing generated Game product sets");
		const auto Selected = Backend.GetView("SelectedPreset").GetString();
		FJsonNodeView Match;
		for (size_t Index = 0; Index < Games.Num(); ++Index)
		{
			const auto Game = Games.GetView(Index);
			const auto Name = Game.GetView("Name").GetString();
			const auto Config = Game.GetView("Configuration").GetString();
			if (Config.empty() || Name.empty())
				return std::unexpected("Invalid generated Game product set");
			if ((!Configuration.empty() && Config != Configuration)
				|| (!Preset.empty() && Name != Preset)
				|| (!Selected.empty() && Name != Selected)
				|| (!AllowedPresets.empty() && std::ranges::find(AllowedPresets, Name) == AllowedPresets.end())
				|| Game.GetView("Project").GetString(Project) != Project
				|| !std::ranges::equal(Game.GetView("Platform").GetString(Platform), Platform,
					[](unsigned char A, unsigned char B) { return std::tolower(A) == std::tolower(B); }))
				continue;
			if (Match.IsValid())
				return std::unexpected("Backend requires one matching Game product set (ambiguous)");
			Match = Game;
		}
		if (!Match.IsValid())
			return std::unexpected("Backend requires one matching Game product set (none found)");
		return Match;
	}
}
