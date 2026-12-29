#include "PluginManagementWindow.h"
#include "Misc/Clipboard.h"
#include "Misc/StringHelper.h"
#include "Project/Project.h"
#include "Widgets/MControls.h"

namespace Durin::MainFrame
{
    auto FPluginManagementWindow::Open(std::function<void(std::string)> RequestRestart) -> std::shared_ptr<MWidget>
    {
        const auto Weak = weak_from_this();
        auto Root = std::make_shared<MVerticalBox>();
        auto Header = std::make_shared<MHorizontalBox>();
        Header->AddChild(std::make_shared<MLabel>("Plugins for next start", &FMonaStyles::Heading), FMonaBoxSize::Fill());
        Summary = std::make_shared<MLabel>("", &FMonaStyles::Status);
        Header->AddChild(Summary);
        Root->AddChild(Header, {}, {.Padding = {12, 8, 12, 4}});

        auto Tools = std::make_shared<MHorizontalBox>();
        Tools->AddChild(std::make_shared<MLabel>("Search"), {}, {.Vertical = EMonaAlign::Center});
        Search = std::make_shared<MEditableText>("", MEditableText::FCommit{});
        Search->SetReadOnly(TAttribute<bool>::CreateWeak(Weak, [](auto& View) { return !View.Session; }, true));
        Search->SetToolTipText("Filter by plugin name or ID");
        Search->SetOnTextChanged([Weak](std::string_view) {
            if (auto View = Weak.lock()) View->ApplyFilter();
        });
        Tools->AddChild(Search, FMonaBoxSize::Fill(), {.Padding = {8, 0, 8, 0}});
        auto Refresh = MNew<MButton>({.Caption = "Refresh", .OnClick = [Weak] {
            if (auto View = Weak.lock()) View->Reload();
        }});
        Refresh->SetToolTipText("Rescan plugins and discard unsaved changes.");
        Tools->AddChild(Refresh);
        Root->AddChild(Tools, {}, {.Padding = {12, 0, 12, 6}});
        List = std::make_shared<MSizeBox>();
        Root->AddChild(List, FMonaBoxSize::Fill(), {.Padding = {12, 0, 12, 0}});

        auto Message = std::make_shared<MHorizontalBox>();
        Notice = std::make_shared<MEllipsisLabel>("", &FMonaStyles::Alert);
        Message->AddChild(Notice, FMonaBoxSize::Fill(), {.Vertical = EMonaAlign::Center});
        Copy = MNew<MButton>({.Caption = "Copy diagnostic", .OnClick = [Weak] {
            if (auto View = Weak.lock()) Clipboard::Copy(View->Diagnostic);
        }});
        Message->AddChild(Copy);
        Root->AddChild(Message, {}, {.Padding = {12, 4, 12, 0}});

        auto Actions = std::make_shared<MHorizontalBox>();
        Status = std::make_shared<MEllipsisLabel>("", &FMonaStyles::Status);
        Actions->AddChild(Status, FMonaBoxSize::Fill(), {.Vertical = EMonaAlign::Center});
        Save = MNew<MButton>({.Caption = "Save", .OnClick = [Weak] {
            if (auto View = Weak.lock(); View && View->Session)
            {
                View->Session->Save(View->Error);
                View->Update();
            }
        }});
        Save->SetStyleRole(&FMonaStyles::Primary);
        Cancel = MNew<MButton>({.Caption = "Cancel", .OnClick = [Weak] {
            if (auto View = Weak.lock(); View && View->Session)
            {
                View->Session->Revert(View->Error);
                View->Update();
            }
        }});
        Restart = MNew<MButton>({.Caption = "Restart editor...", .OnClick = [Weak, RequestRestart = std::move(RequestRestart)] {
            if (auto View = Weak.lock())
                if (auto Project = View->CheckRestartReady()) RequestRestart(std::move(*Project));
        }});
        Actions->AddChild(Save);
        Actions->AddChild(Cancel, {}, {.Padding = {6, 0, 6, 0}});
        Actions->AddChild(Restart);
        Root->AddChild(Actions, {}, {.Padding = {12, 6, 12, 10}});
        Reload();
        return Root;
    }

    auto FPluginManagementWindow::Reload() -> void
    {
        FPluginManagementContext Context;
        FPluginEditSession Candidate;
        if (GetContext(Context, Error) && Candidate.Open(std::move(Context), Error))
        {
            Session = std::move(Candidate);
            Error.clear();
            Rows.clear();
            auto Scroll = std::make_shared<MScrollBox>();
            for (const auto& Row : Session->GetRows())
            {
                auto Text = std::make_shared<MVerticalBox>();
                Text->AddChild(std::make_shared<MWrappedLabel>(Row.Info.DisplayName, &FMonaStyles::Heading));
                auto State = std::make_shared<MWrappedLabel>("");
                Text->AddChild(State);
                auto Requested = TAttribute<std::optional<bool>>::CreateWeak(weak_from_this(),
                    [Index = Rows.size()](auto& View) -> std::optional<bool> {
                        if (!View.Session || Index >= View.Session->GetRows().size()) return {};
                        return View.Session->GetRows()[Index].bRequested;
                    });
                auto Check = MCheckBox::Create(Text, std::move(Requested),
                    [Weak = weak_from_this(), Source = std::weak_ptr(Scroll), Id = Row.Info.Id](bool Enabled) {
                        auto View = Weak.lock();
                        if (!View || Source.expired()) return;
                        View->Session->SetEnabled(Id, Enabled, View->Error);
                        View->Update();
                    });
                Check->SetEnabled(!Row.bRequired);
                Scroll->AddChild(Check);
                Rows.push_back({Check, State, StringUtils::FoldAscii(Row.Info.DisplayName + " " + Row.Info.Id)});
            }
            Empty = std::make_shared<MLabel>("", &FMonaStyles::Status);
            Scroll->AddChild(Empty);
            List->SetContent(Scroll);
        }
        Update();
    }

    auto FPluginManagementWindow::ApplyFilter() -> void
    {
        if (!Session) return;
        const auto Key = StringUtils::FoldAscii(Search->GetCurrentText());
        size_t Visible = 0;
        for (auto& Row : Rows)
        {
            const bool Match = Row.Keywords.find(Key) != std::string::npos;
            Row.Check->SetCollapsed(!Match);
            if (Match) ++Visible;
        }
        Empty->SetCollapsed(Visible != 0);
        Empty->SetText(Rows.empty() ? "No plugins found. Use Refresh to scan again." : "No matching plugins.");
    }

    auto FPluginManagementWindow::Update() -> void
    {
        const bool Dirty = Session && Session->IsDirty();
        const bool Valid = Session && Session->IsSelectionValid();
        Save->SetEnabled(Dirty && Valid);
        Cancel->SetEnabled(Session && (Dirty || !Error.empty()));
        Restart->SetEnabled(Valid && !Dirty && Session->RequiresRestart());
        Diagnostic = Error;
        if (Diagnostic.empty() && Session)
            Diagnostic = Valid ? Session->GetBuildError() : Session->GetValidationError();
        Notice->SetText(Diagnostic);
        Notice->SetCollapsed(Diagnostic.empty());
        Copy->SetCollapsed(Diagnostic.empty());
        if (!Session) return;
        Status->SetText(Dirty ? "Unsaved changes" : Session->RequiresRestart() ? "Restart required" : "No restart needed");
        size_t Selected = 0;
        for (size_t I = 0; I < Rows.size(); ++I)
        {
            const auto& Row = Session->GetRows()[I];
            auto& Widgets = Rows[I];
            if (Row.bRequested) ++Selected;
            const bool Missing = Row.bNextStart && !Row.bBuildAvailable;
            std::string State = Row.bRequired ? "Required by project  ·  " : "";
            State += Row.bActive ? "Running" : "Not running";
            if (Row.bRequested && !Row.bNextStart) State += "  ·  " + Row.Reason;
            else if (Missing) State += "  ·  Will be skipped on restart";
            else if (Row.bNextStart != Row.bActive)
                State += Row.bNextStart ? "  ·  Enabled after restart" : "  ·  Disabled after restart";
            Widgets.State->SetText(State);
            Widgets.State->SetStyleRole(Missing || !Row.Reason.empty() ? &FMonaStyles::Alert : &FMonaStyles::Status);
            Widgets.Check->SetToolTipText(Row.Info.Id + "  " + Row.Info.Version + "\n" + State
                + (Row.Availability.empty() ? "" : "\n" + Row.Availability));
        }
        Summary->SetText(std::format("{} {}  ·  {} selected", Rows.size(), Rows.size() == 1 ? "plugin" : "plugins", Selected));
        ApplyFilter();
    }

    auto FPluginManagementWindow::CheckRestartReady() -> std::optional<std::string>
    {
        std::optional<std::string> Target;
        const auto* Project = GetCurrentProject();
        if (!Session || !Project || Session->GetProjectFile() != std::filesystem::path(Project->ProjectFile))
            Error = "The active project changed. Refresh before restarting.";
        else if (Session->IsSelectionValid() && Session->RequiresRestart() && Session->CheckRestartReady(Error))
            Target = Project->ProjectFile;
        Update();
        return Target;
    }
}
