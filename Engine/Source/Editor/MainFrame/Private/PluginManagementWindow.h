#pragma once
#include "CoreMinimal.h"
#include "Plugins/PluginManagement.h"

namespace Durin
{
    class MButton;
    class MCheckBox;
    class MEditableText;
    class MLabel;
    class MSizeBox;
    class MWidget;
}

namespace Durin::MainFrame
{
    class FPluginManagementWindow final : public std::enable_shared_from_this<FPluginManagementWindow>
    {
    public:
        using FContext = std::function<bool(FPluginManagementContext&, std::string&)>;
        explicit FPluginManagementWindow(FContext InContext = MakePluginManagementContext)
            : GetContext(std::move(InContext)) {}
        auto Open() -> std::shared_ptr<MWidget>;
        auto Tick() -> void;
        auto TakeRestartRequest() -> std::optional<std::string>;
        auto CheckRestartReady() -> std::optional<std::string>;

    private:
        struct FRow
        {
            std::shared_ptr<MCheckBox> Check;
            std::shared_ptr<MLabel> State;
            std::string Keywords;
        };
        FContext GetContext;
        std::optional<FPluginEditSession> Session;
        std::shared_ptr<MEditableText> Search;
        std::shared_ptr<MSizeBox> List;
        std::vector<FRow> Rows;
        std::shared_ptr<MLabel> Summary, Empty, Status, Notice;
        std::shared_ptr<MButton> Save, Cancel, Restart, Copy;
        std::string Filter, Error, Diagnostic;
        bool bRestartRequested = false;
        auto Reload() -> void;
        auto Update() -> void;
        auto ApplyFilter() -> void;
    };
}
