#pragma once
#include "CoreMinimal.h"
#include "ProjectsAPI.h"
#include "Plugins/PluginResources.h"

namespace Durin
{
    class FJsonDocument;
    class FJsonNodeView;

    struct FGameCookTarget
    {
        std::string Project, Platform, Architecture, Configuration, ToolchainABI;
        PROJECTS_API auto MatchesTarget(FJsonNodeView Snapshot) const -> bool;
    };
    // Decode one completed launcher receipt. No source workspace or Editor host is needed.
    PROJECTS_API auto DecodeGameCookReceipt(FJsonNodeView Receipt, std::string_view EngineVersion)
        -> std::expected<FGameCookTarget, std::string>;
    // An absent receipt requires an explicit Game configuration.
    PROJECTS_API auto ResolveGameCookTarget(std::string_view Platform, std::string_view Configuration,
        const std::optional<std::filesystem::path>& Receipt) -> std::expected<FGameCookTarget, std::string>;
    // Detached source metadata/configuration captured before offline Cook discovery.
    PROJECTS_API auto CaptureGameCookInputs(std::string_view Platform, const FGameCookTarget& Target, FJsonDocument& OutInputs, std::string& OutReason) -> bool;
    // Projects the captured source evidence to the minimal, independently versioned runtime bindings.
    PROJECTS_API auto MakeRuntimeCookSnapshot(FJsonNodeView Evidence, FJsonDocument& OutSnapshot, std::string& OutReason) -> bool;
    PROJECTS_API auto PluginFileSha256(const std::filesystem::path& File) -> std::string;
    // No source descriptors or workspace access; publishes outputs only after full admission.
    PROJECTS_API auto ReadPluginRuntimeInventory(const std::filesystem::path& File, std::string_view ProjectFile,
        const FPluginBuildIdentity& Host, FPluginResolution& OutSelection,
        std::vector<FAdmittedPluginBinary>& OutBinaries, FPluginResources& OutResources, std::string& OutReason) -> bool;
}
