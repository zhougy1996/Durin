#include "Misc/RuntimePaths.h"
#include "Engine/ProjectGameSettings.h"

#include "Actors/GameMode.h"
#include "Engine/World.h"
#include "DObject/DObjectGlobals.h"
#include "Misc/FileHelper.h"
#include "Project/Project.h"
#include "Modules/ModuleManager.h"
#include "Yaml/Yaml.h"
#include "Plugins/PluginResources.h"

namespace Durin
{
	namespace
	{
		constexpr std::string_view SettingsRoute = "Configs/Project.yaml:Game";

		auto Failure(EProjectGameSettingsError Error, std::string Message) -> FProjectGameSettingsResult
		{
			return {Error, std::move(Message)};
		}

		auto LoadDocument(const std::filesystem::path& File, FYamlDocument& Document) -> FProjectGameSettingsResult
		{
			if (const auto Loaded = Document.LoadFromFile(File); !Loaded)
			{
				if (const auto* FileError = std::get_if<FFileSystemError>(&Loaded.error().Cause))
				{
					if (FileError->NativeError == std::errc::no_such_file_or_directory) return {};
					return Failure(EProjectGameSettingsError::IoError, std::format("Could not read project game settings '{}': {}", File.generic_string(), FileError->GetMessage()));
				}
				return Failure(EProjectGameSettingsError::MalformedYaml, std::format("Project game settings '{}' are malformed: {}", File.generic_string(), Loaded.error().ToString()));
			}
			if (!Document.GetRootView().IsMap())
				return Failure(EProjectGameSettingsError::InvalidRoot, std::format("Project game settings '{}' must contain a YAML map at the root.", File.generic_string()));
			return {};
		}

		auto ReadOptionalScalar(const FYamlNodeView& Section, std::string_view Key, std::string& OutValue) -> bool
		{
			const FYamlNodeView Value = Section.GetView(Key);
			if (!Value.IsValid())
			{
				OutValue.clear();
				return true;
			}
			return Value.GetValue(OutValue);
		}
	}

	FProjectGameSettingsStore::FProjectGameSettingsStore(std::filesystem::path InSettingsFile)
		: SettingsFile(std::move(InSettingsFile))
	{
	}

	auto FProjectGameSettingsStore::ForProject(const FProjectInfo& Project) -> FProjectGameSettingsStore
	{
		return FProjectGameSettingsStore(RuntimePathBinding("ProjectConfig").empty() ? std::filesystem::path(Project.ProjectDir) / "Configs" / "Project.yaml" : std::filesystem::path(RuntimePathBinding("ProjectConfig")));
	}

	auto FProjectGameSettingsStore::Load(FProjectGameSettings& OutSettings) const -> FProjectGameSettingsResult
	{
		OutSettings = {};
		OutSettings.SettingsFile = SettingsFile.generic_string();
		FYamlDocument Document;
		std::string LoadError;
        FProjectGameSettingsResult Result = LoadDocument(SettingsFile, Document);
        if (!Result) return Result;
        if (!LoadProjectConfig(SettingsFile, Document, LoadError)) return Failure(EProjectGameSettingsError::MalformedYaml, LoadError);
		if (!Result || !Document.IsValid()) return Result;
		const FYamlNodeView Game = Document.GetRootView().GetView("Game");
		if (!Game.IsValid()) return {};
		if (!Game.IsMap())
			return Failure(EProjectGameSettingsError::InvalidGameSection, std::format("{} must be a YAML map.", SettingsRoute));
		if (!ReadOptionalScalar(Game, "DefaultData", OutSettings.DefaultData)
			|| !ReadOptionalScalar(Game, "DefaultLevel", OutSettings.DefaultLevel)
			|| !ReadOptionalScalar(Game, "NativeModule", OutSettings.NativeModule)
			|| !ReadOptionalScalar(Game, "GameModeClass", OutSettings.GameModeClass))
		{
			return Failure(EProjectGameSettingsError::InvalidScalar,
				std::format("{}.DefaultLevel, {}.NativeModule, and {}.GameModeClass must be YAML scalars; Game.DefaultData must be a YAML scalar.",
					SettingsRoute, SettingsRoute, SettingsRoute));
		}
		if (OutSettings.NativeModule.empty() != OutSettings.GameModeClass.empty())
		{
			return Failure(EProjectGameSettingsError::IncompleteNativeGameplayPair,
				std::format("{} requires both Game.NativeModule and Game.GameModeClass; module='{}', class='{}'.",
					SettingsRoute, OutSettings.NativeModule, OutSettings.GameModeClass));
		}
		return {};
	}

	auto FProjectGameSettingsStore::BuildDefaultLevelUpdate(
		std::string_view DefaultLevel,
		FByteBuffer& OutBytes) const -> FProjectGameSettingsResult
	{
		return BuildMapUpdate(DefaultLevel, std::nullopt, OutBytes);
	}

	auto FProjectGameSettingsStore::BuildMapUpdate(std::optional<std::string_view> DefaultLevel,
		std::optional<std::string_view> StartupMap, FByteBuffer& OutBytes) const -> FProjectGameSettingsResult
	{
		OutBytes.clear();
		FYamlDocument Document;
		FProjectGameSettingsResult Result = LoadDocument(SettingsFile, Document);
		if (!Result) return Result;
		if (DefaultLevel && Document.IsValid())
		{
			const FYamlNodeView ExistingGame = Document.GetRootView().GetView("Game");
			if (ExistingGame.IsValid())
			{
				if (!ExistingGame.IsMap())
					return Failure(EProjectGameSettingsError::InvalidGameSection, std::format("{} must be a YAML map.", SettingsRoute));
				std::string ExistingDefaultLevel;
				std::string ExistingNativeModule;
				std::string ExistingGameModeClass;
				if (!ReadOptionalScalar(ExistingGame, "DefaultLevel", ExistingDefaultLevel)
					|| !ReadOptionalScalar(ExistingGame, "NativeModule", ExistingNativeModule)
					|| !ReadOptionalScalar(ExistingGame, "GameModeClass", ExistingGameModeClass))
				{
					return Failure(EProjectGameSettingsError::InvalidScalar,
						std::format("{}.DefaultLevel, {}.NativeModule, and {}.GameModeClass must be YAML scalars; Game.DefaultData must be a YAML scalar.",
							SettingsRoute, SettingsRoute, SettingsRoute));
				}
				if (ExistingNativeModule.empty() != ExistingGameModeClass.empty())
				{
					return Failure(EProjectGameSettingsError::IncompleteNativeGameplayPair,
						std::format("{} requires both Game.NativeModule and Game.GameModeClass; module='{}', class='{}'.",
							SettingsRoute, ExistingNativeModule, ExistingGameModeClass));
				}
			}
		}
		FYamlNodeRef Root = Document.GetMutableRoot();
		Root.EnsureMap();
		if (DefaultLevel)
		{
			FYamlNodeRef Game = Root.GetRef("Game");
			if (!Game.IsValid()) Game = Root.AddMap("Game");
			Game.SetChildValue("DefaultLevel", *DefaultLevel);
		}
		if (StartupMap)
		{
			auto Editor = Root.GetRef("Editor");
			if (!Editor.IsValid()) Editor = Root.AddMap("Editor");
			else if (!Editor.IsMap())
				return Failure(EProjectGameSettingsError::InvalidScalar, "Configs/Project.yaml:Editor must be a YAML map.");
			Editor.SetChildValue("StartupMap", *StartupMap);
		}
		const std::string Serialized = Document.ToString();
		if (Serialized.empty()) return Failure(EProjectGameSettingsError::IoError, "Project game settings serialized to empty bytes.");
		const auto SerializedBytes = std::as_bytes(std::span(Serialized));
		OutBytes.assign(SerializedBytes.begin(), SerializedBytes.end());
		return {};
	}

	auto FProjectGameSettingsStore::SaveDefaultLevel(std::string_view DefaultLevel) const -> FProjectGameSettingsResult
	{
		return SaveMapUpdate(DefaultLevel, std::nullopt);
	}

	auto FProjectGameSettingsStore::SaveMapUpdate(std::optional<std::string_view> DefaultLevel,
		std::optional<std::string_view> StartupMap) const -> FProjectGameSettingsResult
	{
		FByteBuffer Bytes;
		FProjectGameSettingsResult Result = BuildMapUpdate(DefaultLevel, StartupMap, Bytes);
		if (!Result) return Result;
		if (auto PublicationError = FFileHelper::SaveArrayToFileAtomically(
				Bytes,
				SettingsFile); !PublicationError)
		{
			return Failure(EProjectGameSettingsError::IoError, std::format("Could not save project game settings: {}", PublicationError.error().GetMessage()));
		}
		return {};
	}

	auto ResolveWorldGameMode(const DWorld& World, std::optional<DClass*> Override) -> FNativeGameModeResolution
	{
		if (Override)
		{
			if (*Override && !CanConstructObjectOfClass(*Override, AGameMode::StaticClass()))
				return {{EProjectGameSettingsError::InvalidGameModeClass, "GameMode override must be a constructible AGameMode."}, nullptr};
			return {{}, *Override};
		}
		const FName MapClass = World.DefaultGameMode;
		DClass* Mode = MapClass.IsNone() ? nullptr : FindClassByQualifiedName(MapClass);
		if (!Mode)
		{
			FProjectGameSettings Settings;
			if (const auto* Project = GetCurrentProject())
			{
				if (auto Result = FProjectGameSettingsStore::ForProject(*Project).Load(Settings); !Result)
					return {std::move(Result), nullptr};
			}
			if (MapClass.IsNone()) return ResolveNativeGameMode(Settings);
			if (!Settings.NativeModule.empty() && !FModuleManager::Get().LoadModule(FName(Settings.NativeModule)))
				return {{EProjectGameSettingsError::ModuleLoadFailed,
					std::format("Could not load module '{}' for map GameMode '{}'.", Settings.NativeModule, MapClass.ToString())}, nullptr};
			Mode = FindClassByQualifiedName(MapClass);
		}
		if (!Mode || !CanConstructObjectOfClass(Mode, AGameMode::StaticClass()))
			return {{Mode ? EProjectGameSettingsError::InvalidGameModeClass : EProjectGameSettingsError::GameModeClassMissing,
				std::format("Map GameMode '{}' must name a registered, constructible AGameMode.", MapClass.ToString())}, nullptr};
		return {{}, Mode};
	}

	auto ResolveNativeGameMode(const FProjectGameSettings& Settings) -> FNativeGameModeResolution
	{
		const std::string Route = Settings.SettingsFile.empty()
			? std::string(SettingsRoute)
			: std::format("{}:Game", Settings.SettingsFile);
		if (Settings.NativeModule.empty() && Settings.GameModeClass.empty()) return {};
		if (Settings.NativeModule.empty() || Settings.GameModeClass.empty())
		{
			return {{EProjectGameSettingsError::IncompleteNativeGameplayPair,
				std::format("{} requires a complete native module/class pair; module='{}', class='{}'.",
					Route, Settings.NativeModule, Settings.GameModeClass)}, nullptr};
		}
		if (!FModuleManager::Get().LoadModule(FName(Settings.NativeModule)))
		{
			return {{EProjectGameSettingsError::ModuleLoadFailed,
				std::format("Could not load native gameplay module '{}' for class '{}' from {}.",
					Settings.NativeModule, Settings.GameModeClass, Route)}, nullptr};
		}
		DClass* GameModeClass = FindClassByQualifiedName(FName(Settings.GameModeClass));
		if (!GameModeClass)
		{
			return {{EProjectGameSettingsError::GameModeClassMissing,
				std::format("Native gameplay class '{}' was not registered after loading module '{}' from {}.",
					Settings.GameModeClass, Settings.NativeModule, Route)}, nullptr};
		}
		if (!CanConstructObjectOfClass(GameModeClass, AGameMode::StaticClass()))
		{
			return {{EProjectGameSettingsError::InvalidGameModeClass,
				std::format("Native gameplay class '{}' from module '{}' is not a constructible Durin::AGameMode ({}).",
					Settings.GameModeClass, Settings.NativeModule, Route)}, nullptr};
		}
		return {{}, GameModeClass};
	}
}
