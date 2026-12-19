#pragma once

#include "CoreMinimal.h"

#include "EngineAPI.h"
#include "DObject/AssetPath.h"

namespace Durin
{
	class FYamlDocument;
	class DClass;
	class DWorld;
	class DGameMapsSettings;
	struct FProjectInfo;

	// Holds the single Engine-owned projection of the Configs/Project.yaml Game section.
	struct FProjectGameSettings
	{
		std::string SettingsFile;
		std::string DefaultLevel;
		std::string NativeModule;
		std::string GameModeClass;
		std::string DefaultData;

		auto HasNativeGameplay() const -> bool { return !NativeModule.empty() && !GameModeClass.empty(); }
	};

	enum class EProjectGameSettingsError : uint8
	{
		None,
		IoError,
		MalformedYaml,
		InvalidRoot,
		InvalidGameSection,
		InvalidScalar,
		IncompleteNativeGameplayPair,
		GameModeClassMissing,
		InvalidGameModeClass
	};

	struct FProjectGameSettingsResult
	{
		EProjectGameSettingsError Error = EProjectGameSettingsError::None;
		std::string Message;

		explicit operator bool() const { return Error == EProjectGameSettingsError::None; }
	};

	// Runtime projections. Asset resolution waits until the registry is available.
	struct FGameSettings
	{
		FName NativeModule;
		FName GameModeClass;
		FSoftObjectPath DefaultData;
		FProjectGameSettingsResult Result;
	};

	struct FGameMapsSettings
	{
		std::expected<FPackagePath, std::string> EditorStartupMap;
		std::expected<FPackagePath, std::string> GameDefaultMap;
	};

	// References remain valid until the next successful project config reload.
	ENGINE_API auto GetGameSettings() -> const FGameSettings&;
	ENGINE_API auto GetGameMapsSettings() -> const FGameMapsSettings&;

	// Parses and updates the authoritative Game section while preserving unrelated YAML settings.
	class FProjectGameSettingsStore
	{
	public:
		ENGINE_API explicit FProjectGameSettingsStore(std::filesystem::path InSettingsFile);
		ENGINE_API static auto ForProject(const FProjectInfo& Project) -> FProjectGameSettingsStore;

		ENGINE_API auto Load(FProjectGameSettings& OutSettings) const -> FProjectGameSettingsResult;
		// Editor mutations parse and update the same document whose bytes were fingerprinted.
		ENGINE_API static auto ReadGameSection(const FYamlDocument& Document, FProjectGameSettings& OutSettings)
			-> FProjectGameSettingsResult;
		ENGINE_API static auto ReadEditorMap(const FYamlDocument& Config) -> std::expected<FPackagePath, std::string>;
		ENGINE_API static auto ParseGameDefaultData(std::string_view Value) -> std::expected<FSoftObjectPath, std::string>;
		ENGINE_API static auto BuildReferenceUpdate(FYamlDocument& Document, std::optional<std::string_view> DefaultLevel,
			std::optional<std::string_view> StartupMap, std::optional<std::string_view> DefaultData, FByteBuffer& OutBytes) -> FProjectGameSettingsResult;
		ENGINE_API auto SaveDefaultLevel(std::string_view DefaultLevel) const -> FProjectGameSettingsResult;

		auto GetSettingsFile() const -> const std::filesystem::path& { return SettingsFile; }

	private:
		friend class DGameMapsSettings;
		auto SaveMapUpdate(std::optional<std::string_view> DefaultLevel, std::optional<std::string_view> StartupMap) const
			-> FProjectGameSettingsResult;
		std::filesystem::path SettingsFile;
	};

	struct FNativeGameModeResolution
	{
		FProjectGameSettingsResult Result;
		DClass* GameModeClass = nullptr;

		explicit operator bool() const { return static_cast<bool>(Result); }
		auto HasNativeGameplay() const -> bool { return GameModeClass != nullptr; }
	};

	ENGINE_API auto ResolveWorldGameMode(const DWorld& World, std::optional<DClass*> Override = {}) -> FNativeGameModeResolution;

	// Looks up the exact qualified class among types registered during project startup.
	ENGINE_API auto ResolveNativeGameMode(const FGameSettings& Settings) -> FNativeGameModeResolution;
}
