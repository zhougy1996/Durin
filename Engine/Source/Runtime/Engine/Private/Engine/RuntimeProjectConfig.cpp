#include "Engine/RuntimeProjectConfig.h"

#include "Engine/ProjectConfig.h"
#include "CoreGlobals.h"
#include "Plugins/PluginResources.h"
#include "Project/Project.h"
#include "Threading/RunnableThread.h"
#include "Yaml/Yaml.h"

namespace Durin
{
	namespace
	{
		struct FRuntimeProjectConfig
		{
			std::filesystem::path File;
			std::expected<FAssetManagerSettings, std::string> AssetManager;
			FCollisionSettings Collision;
			FParsedGameSettings Gameplay;
		};

		auto RuntimeConfig() -> FRuntimeProjectConfig&
		{
			static FRuntimeProjectConfig Config;
			return Config;
		}
	}

	auto FindRuntimeGameSettings(const std::filesystem::path& File) -> const FParsedGameSettings*
	{
		const auto& Config = RuntimeConfig();
		return !Config.File.empty() && Config.File == File ? &Config.Gameplay : nullptr;
	}

	auto ReloadProjectConfig(std::string& OutError) -> bool
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		OutError.clear();
		const auto* Project = GetCurrentProject();
		if (!Project)
		{
			RuntimeConfig() = {};
			return true;
		}
		FRuntimeProjectConfig Config;
		Config.File = GetProjectConfigPath(*Project);
		const auto Document = LoadProjectConfig(Config.File);
		if (!Document) { OutError = Document.error().Message; return false; }
		const auto Root = (*Document)->GetRootView();
		const auto Collision = ParseCollisionSettings(Root.GetView("Collision"), Config.File);
		if (!Collision) { OutError = Collision.error(); return false; }
		Config.Collision = *Collision;
		Config.AssetManager = ParseAssetManagerSettings(Root.GetView("AssetManager"), Config.File);
		Config.Gameplay = ParseGameAndMaps(**Document, Config.File);
		RuntimeConfig() = std::move(Config);
		return true;
	}

	auto GetGameSettings() -> const FGameSettings& { return RuntimeConfig().Gameplay.Game; }
	auto GetGameMapsSettings() -> const FGameMapsSettings& { return RuntimeConfig().Gameplay.Maps; }

	auto GetAssetManagerSettings() -> const std::expected<FAssetManagerSettings, std::string>&
	{
		return RuntimeConfig().AssetManager;
	}

	auto GetCollisionSettings() -> const FCollisionSettings& { return RuntimeConfig().Collision; }
}
