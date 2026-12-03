#include "Editor/EditorStartup.h"

#include "DObject/AssetPath.h"
#include "Engine/Level.h"
#include "Misc/FileHelper.h"
#include "Misc/RuntimePaths.h"
#include "Plugins/PluginResources.h"
#include "Project/Project.h"
#include "Yaml/Yaml.h"

namespace Durin::EditorStartup
{
	namespace
	{
		auto GetProjectSettingsFile(const FProjectInfo& Project) -> std::filesystem::path
		{
			const auto RuntimeConfig = RuntimePathBinding("ProjectConfig");
			if (!RuntimeConfig.empty()) return RuntimeConfig;
			return std::filesystem::path(Project.ProjectDir) / "Configs" / "Project.yaml";
		}

		auto IsInProjectMount(const FProjectInfo& Project, const FPackagePath& Path) -> bool
		{
			if (Project.MountRoot.empty()) return false;
			std::string MountRoot = Project.MountRoot;
			if (!MountRoot.ends_with('/')) MountRoot += '/';
			return Path.GetView().starts_with(MountRoot);
		}
	}

	auto ResolveStartupLevel(const FProjectInfo& Project, FSoftObjectPath& OutPath, std::string& OutError) -> bool
	{
		OutPath = {};
		OutError.clear();
		FYamlDocument Document;
		if (!LoadProjectConfig(GetProjectSettingsFile(Project), Document, OutError)) return false;
		const auto Editor = Document.GetRootView().GetView("Editor");
		if (Editor.IsValid() && !Editor.IsMap())
		{
			OutError = "Configs/Project.yaml:Editor must be a YAML map.";
			return false;
		}
		const auto Value = Editor.GetView("StartupMap");
		if (!Value.IsValid()) return true;
		std::string StartupMap;
		if (!Value.GetValue(StartupMap))
		{
			OutError = "Configs/Project.yaml:Editor.StartupMap must be a YAML scalar.";
			return false;
		}
		if (StartupMap.empty()) return true;
		FPackagePath PackagePath;
		if (const auto Result = FPackagePath::TryCreateWithDiagnostic(StartupMap, PackagePath); !Result)
		{
			OutError = std::format("Editor startup map '{}' is invalid: {}", StartupMap, ToString(Result.error()));
			return false;
		}
		if (const auto Result = ResolveLevelPackage(PackagePath, OutPath); !Result)
		{
			OutError = std::format("Editor startup map '{}' is invalid: {}", StartupMap, Result.error());
			return false;
		}
		if (!IsInProjectMount(Project, OutPath.GetPackagePath()))
		{
			OutPath = {};
			OutError = "The editor startup map is outside the selected project mount.";
			return false;
		}
		return true;
	}

	auto SaveStartupLevel(const FProjectInfo& Project, const FSoftObjectPath& Path, std::string& OutError) -> bool
	{
		OutError.clear();
		const auto& PackagePath = Path.GetPackagePath();
		if (Path.IsValid())
		{
			if (!IsInProjectMount(Project, PackagePath))
			{
				OutError = "The editor startup map is outside the selected project mount.";
				return false;
			}
			FSoftObjectPath Resolved;
			if (const auto Result = ResolveLevelPackage(PackagePath, Resolved); !Result)
			{
				OutError = Result.error().ToString();
				return false;
			}
			if (Resolved != Path)
			{
				OutError = "Select the top-level World asset for this map package.";
				return false;
			}
		}
		const auto SettingsFile = GetProjectSettingsFile(Project);
		FYamlDocument Document;
		// Edit the project's own file so inherited settings stay in their original layers.
		if (const auto Loaded = Document.LoadFromFile(SettingsFile); !Loaded)
		{
			const auto* FileError = std::get_if<FFileSystemError>(&Loaded.error().Cause);
			if (!FileError || FileError->NativeError != std::errc::no_such_file_or_directory)
			{
				OutError = Loaded.error().ToString();
				return false;
			}
		}
		else if (!Document.GetRootView().IsMap())
		{
			OutError = "Configs/Project.yaml must contain a YAML map at the root.";
			return false;
		}
		auto Root = Document.GetMutableRoot();
		Root.EnsureMap();
		auto Editor = Root.GetRef("Editor");
		if (!Editor.IsValid()) Editor = Root.AddMap("Editor");
		else if (!Editor.IsMap())
		{
			OutError = "Configs/Project.yaml:Editor must be a YAML map.";
			return false;
		}
		Editor.SetChildValue("StartupMap", PackagePath.GetView());
		const auto Serialized = Document.ToString();
		if (Serialized.empty())
		{
			OutError = "Could not serialize project settings.";
			return false;
		}
		if (const auto Saved = FFileHelper::SaveArrayToFileAtomically(std::as_bytes(std::span(Serialized)), SettingsFile); !Saved)
		{
			OutError = Saved.error().GetMessage();
			return false;
		}
		return true;
	}
}
