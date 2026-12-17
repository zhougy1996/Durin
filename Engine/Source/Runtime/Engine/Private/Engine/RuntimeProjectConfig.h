#pragma once

#include "Engine/ProjectGameSettings.h"
#include "Engine/AssetManagerTypes.h"
#include "Collision/CollisionTypes.h"

namespace Durin
{
	class FYamlDocument;
	class FYamlNodeView;

	struct FParsedGameSettings
	{
		FProjectGameSettings Source;
		FGameSettings Game;
		FGameMapsSettings Maps;
	};

	auto ParseGameAndMaps(const FYamlDocument& Document, const std::filesystem::path& File) -> FParsedGameSettings;
	auto FindRuntimeGameSettings(const std::filesystem::path& File) -> const FParsedGameSettings*;
	auto ParseAssetManagerSettings(FYamlNodeView Section, const std::filesystem::path& File)
		-> std::expected<FAssetManagerSettings, std::string>;
	auto ParseCollisionSettings(FYamlNodeView Section, const std::filesystem::path& File)
		-> std::expected<FCollisionSettings, std::string>;
	auto ReadGameMapsSettings(const FProjectInfo& Project) -> std::expected<FGameMapsSettings, std::string>;
}
