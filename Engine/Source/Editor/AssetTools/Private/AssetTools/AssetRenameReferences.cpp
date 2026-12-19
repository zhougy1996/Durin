#include "AssetTools/AssetRenameReferences.h"
#include "Misc/FileHelper.h"
#include "HAL/PlatformFile.h"
#include "Asset/AssetWriteErrors.h"
#include "Asset/RegistryOperations.h"
#include "Engine/GameMapsSettings.h"
#include "Engine/PrimaryDataAsset.h"
#include "Engine/Level.h"
#include "Engine/ProjectConfig.h"
#include "Engine/ProjectGameSettings.h"
#include "Project/Project.h"

namespace Durin::AssetToolsPrivate
{
	auto FProjectReferences::Read() -> std::expected<void, UnifiedError::FError>
	{
		const auto* Project = GetCurrentProject();
		if (!Project) return {};
		File = FProjectGameSettingsStore::ForProject(*Project).GetSettingsFile();
		std::error_code Error;
		if (!std::filesystem::exists(File, Error))
		{
			if (Error) return std::unexpected(UnifiedError::FError{AssetWriteErrors::IoError, Error.message()});
			return {};
		}
		auto Bytes = FFileHelper::LoadFileToArray(File);
		if (!Bytes) return std::unexpected(ToError(Bytes.error()));
		Original = std::move(*Bytes);
		const std::string_view Text(reinterpret_cast<const char*>(Original->data()), Original->size());
		if (auto Parsed = Document.Parse(Text); !Parsed)
			return std::unexpected(UnifiedError::FError{AssetWriteErrors::InvalidData, Parsed.error().Message});
		FProjectGameSettings Game;
		if (auto Result = FProjectGameSettingsStore::ReadGameSection(Document, Game); !Result)
			return std::unexpected(UnifiedError::FError{AssetWriteErrors::InvalidData, Result.Message});
		if (auto Result = DGameMapsSettings::ParseGameDefaultMap(Game, DefaultLevel); !Result)
			return std::unexpected(UnifiedError::FError{AssetWriteErrors::InvalidData, ToString(Result.error())});
		auto Data = FProjectGameSettingsStore::ParseGameDefaultData(Game.DefaultData);
		if (!Data) return std::unexpected(UnifiedError::FError{AssetWriteErrors::InvalidData, Data.error()});
		DefaultData = *Data;
		// Leave unrelated malformed editor settings untouched.
		if (auto Map = FProjectGameSettingsStore::ReadEditorMap(Document)) StartupMap = *Map;
		return {};
	}

	auto FProjectReferences::IsCurrent() const -> bool
	{
		const auto* Project = GetCurrentProject();
		if (!Project) return File.empty();
		if (File != FProjectGameSettingsStore::ForProject(*Project).GetSettingsFile()) return false;
		std::error_code Error;
		if (!Original) return !std::filesystem::exists(File, Error) && !Error;
		const auto Bytes = FFileHelper::LoadFileToArray(File);
		return Bytes && *Bytes == *Original;
	}

	auto FProjectReferences::Fixup(std::span<const FPackagePath> Packages, const FTopLevelAssetPath& Selected)
		-> std::optional<UnifiedError::FError>
	{
		std::optional<std::string> Level, Startup, Data;
		for (const auto& Path : Packages)
		{
			if (DefaultLevel != Path && StartupMap != Path) continue;
			const auto Resolution = ResolvePackagePathForOperation(Path);
			FSoftObjectPath World;
			if (!Resolution || Resolution.FinalPath == Path || !ResolveLevelPackage(Resolution.FinalPath, World)
				|| World.GetPackagePath() != Resolution.FinalPath)
				return UnifiedError::FError{AssetWriteErrors::InvalidData, "Project maps require a unique destination world."};
			if (DefaultLevel == Path) Level = Resolution.FinalPath.ToString();
			if (StartupMap == Path)
			{
				const auto* Project = GetCurrentProject();
				if (!Project || !DGameMapsSettings::IsInProjectMount(Project->MountRoot, Resolution.FinalPath))
					return UnifiedError::FError{AssetWriteErrors::InvalidData, "Editor.StartupMap is outside the project mount."};
				Startup = Resolution.FinalPath.ToString();
			}
		}
		if ((Selected.IsValid() && DefaultData.GetAssetPath() == Selected)
			|| std::ranges::contains(Packages, DefaultData.GetPackagePath()))
		{
			const auto Resolved = ResolveAssetObjectPathForOperation(DefaultData, {.ExpectedClass = DPrimaryDataAsset::StaticClass()});
			if (!Resolved || !Resolved.FinalAssetData || !Resolved.FinalPath.IsTopLevelAsset() || Resolved.FinalPath == DefaultData)
				return UnifiedError::FError{AssetWriteErrors::InvalidData, "Game.DefaultData requires an exact primary data asset."};
			Data = Resolved.FinalPath.ToString();
		}
		FByteBuffer Updated;
		if (Level || Startup || Data)
		{
			auto Result = FProjectGameSettingsStore::BuildReferenceUpdate(Document, Level, Startup, Data, Updated);
			if (!Result) return UnifiedError::FError{AssetWriteErrors::InvalidData, Result.Message};
		}
		if (!IsCurrent()) return UnifiedError::FError{AssetWriteErrors::StaleData, "Project.yaml changed during Fix Up."};
		if (Updated.empty())
		{
			// A previous write may have committed before the active config failed to reload.
			const auto& Maps = GetGameMapsSettings();
			const auto& ActiveData = GetGameSettings().DefaultData;
			if (!Original || (!std::ranges::contains(Packages, Maps.GameDefaultMap)
				&& !std::ranges::contains(Packages, Maps.EditorStartupMap)
				&& !std::ranges::contains(Packages, ActiveData.GetPackagePath())
				&& (!Selected.IsValid() || ActiveData.GetAssetPath() != Selected))) return {};
		}
		else
		{
			std::error_code Error;
			constexpr auto Writable = std::filesystem::perms::owner_write | std::filesystem::perms::group_write
				| std::filesystem::perms::others_write;
			if ((std::filesystem::status(File, Error).permissions() & Writable) == std::filesystem::perms::none || Error)
				return UnifiedError::FError{AssetWriteErrors::ReadOnlyMode, "Cannot write project settings."};
			if (auto Saved = FFileHelper::SaveArrayToFileAtomically(Updated, File); !Saved) return ToError(Saved.error());
			Original = std::move(Updated);
		}
		std::string Error;
		if (!ReloadProjectConfig(Error)) return UnifiedError::FError{AssetWriteErrors::InvalidData, Error};
		if (!IsCurrent()) return UnifiedError::FError{AssetWriteErrors::StaleData, "Project.yaml changed after Fix Up."};
		return {};
	}
}
