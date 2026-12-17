#pragma once

#include "CoreMinimal.h"
#include "ProjectsAPI.h"
#include "Plugins/PluginResolution.h"
#include "Misc/MountPaths.h"
#include "Misc/AppConfig.h"

namespace Durin
{
    struct FPluginShaderRoot
    {
        std::string VirtualRoot;
        std::filesystem::path SourceDirectory;
    };
    struct FPluginResources
    {
        std::vector<FMountPoint> ContentMounts;
        std::vector<FPluginShaderRoot> ShaderRoots;
        std::vector<std::filesystem::path> ConfigDirectories;
    };
    // Read-only preparation; output is published only after all roots validate.
    PROJECTS_API auto ResolvePluginResources(const FPluginResolution& Selection,
        FPluginResources& OutResources, std::string& OutReason) -> bool;
    // Admit independent usable closures; failed plugins remain requested on disk.
    PROJECTS_API auto ResolveAvailablePlugins(const FPluginResolveRequest& Request,
        const FPluginBuildIdentity& Identity, const std::filesystem::path& Inventory,
        FPluginResolution& OutSelection, std::vector<FAdmittedPluginBinary>& OutBinaries,
        FPluginResources& OutResources, std::vector<std::string>& OutDiagnostics, std::string& OutReason) -> bool;
    // Frozen at process admission, independent of pending descriptor edits.
    PROJECTS_API auto GetActivePluginResources() -> const FPluginResources&;
    // Publish the runtime variant's application settings once after plugin admission.
    PROJECTS_API auto LoadRuntimeAppConfig(std::string& OutReason) -> bool;
    PROJECTS_API auto LoadRuntimeAppConfig(const std::filesystem::path& Defaults,
        const std::filesystem::path& UserConfig, std::string& OutReason) -> bool;
    struct FProjectInfo;
    PROJECTS_API auto GetProjectConfigPath(const FProjectInfo& Project) -> std::filesystem::path;
    // Explicit disk read for startup, refresh and offline tools. Writes target only the authored file.
    PROJECTS_API auto LoadProjectConfig(const std::filesystem::path& File)
        -> std::expected<std::shared_ptr<const FYamlDocument>, FConfigLoadError>;
}
