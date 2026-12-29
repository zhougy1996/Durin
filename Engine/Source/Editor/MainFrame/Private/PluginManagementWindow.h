#pragma once
#include "CoreMinimal.h"
#include "Plugins/PluginManagement.h"

namespace Durin
{
    class MButton;
    class MEditableText;
    class MLabel;
    class MScrollBox;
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
        auto Open(std::function<void(std::string)> RequestRestart) -> std::shared_ptr<MWidget>;
        auto ConfirmLeave() -> bool;
        auto CheckRestartReady() -> std::optional<std::string>;

    private:
        struct FRow
        {
            std::shared_ptr<MWidget> Card, Warning;
            std::shared_ptr<MLabel> State;
            std::string Keywords;
        };
        struct FFilter
        {
            std::shared_ptr<MButton> Button;
            std::shared_ptr<MLabel> Count;
            bool (*Matches)(const FPluginManagementRow&);
        };
        FContext GetContext;
        std::optional<FPluginEditSession> Session;
        std::shared_ptr<MEditableText> Search;
        std::shared_ptr<MSizeBox> List;
        std::shared_ptr<MScrollBox> Scroll;
        std::vector<FRow> Rows;
        std::vector<FFilter> Filters;
        size_t Selected = 0;
        std::shared_ptr<MLabel> Summary, Empty, Status, Notice;
        std::shared_ptr<MButton> Save, Revert, Restart, Copy;
        std::string Error, Diagnostic;
        auto SaveChanges() -> bool;
        auto Reload() -> void;
        auto Update() -> void;
        auto ApplyFilter(bool ResetScroll) -> void;
    };
}
