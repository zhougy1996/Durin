#include "PluginManagementWindow.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/EditorDecision.h"
#include "MainFrameButtons.h"
#include "Misc/Clipboard.h"
#include "Misc/StringHelper.h"
#include "Project/Project.h"
#include "Widgets/MControls.h"
#include "Widgets/MSearchBox.h"

namespace Durin::MainFrame
{
    namespace
    {
        auto MissingBuild(const FPluginManagementRow& Row) -> bool
        {
            return Row.bNextStart && !Row.bBuildAvailable;
        }

        auto HasIssue(const FPluginManagementRow& Row) -> bool
        {
            return !Row.bCompatible || !Row.Reason.empty() || MissingBuild(Row);
        }

        auto PluginDetails(const FPluginInfo& Info) -> std::string
        {
            std::string Text;
            const auto Add = [&](std::string_view Part) {
                if (!Text.empty()) Text += "  ·  ";
                Text += Part;
            };
            if (Info.Id != Info.DisplayName) Add(Info.Id);
            if (!Info.Version.empty() && Info.Version != "Unversioned") Add(Info.Version);
            const auto Append = [&](const char* Title, const std::vector<std::string>& Items) {
                if (Items.empty()) return;
                Add(Title);
                for (size_t I = 0; I < Items.size(); ++I)
                    Text += (I ? ", " : "") + Items[I];
            };
            Append("Requires ", Info.Dependencies);
            Append("Platforms: ", Info.Platforms);
            return Text.empty() ? Info.Version : Text;
        }

        auto NextStart(const FPluginManagementRow& Row) -> std::string
        {
            if (!Row.bCompatible) return Row.Info.DescriptorFile.empty() ? "Missing descriptor" : "Unsupported platform";
            if (!Row.Reason.empty()) return Row.Reason;
            if (MissingBuild(Row)) return "Missing build · Will be skipped";
            if (Row.bNextStart != Row.bActive) return Row.bNextStart ? "Enable on restart" : "Disable on restart";
            return Row.bNextStart ? "Stays enabled" : "Stays disabled";
        }
    }

    auto FPluginManagementWindow::Open(std::function<void(std::string)> RequestRestart) -> std::shared_ptr<MWidget>
    {
        const auto Weak = weak_from_this();
        auto Root = std::make_shared<MVerticalBox>();
        auto Header = std::make_shared<MHorizontalBox>();
        Header->AddChild(std::make_shared<MLabel>("Plugins", &FMonaStyles::Heading), {}, {.Vertical = EMonaAlign::Center});
        Summary = std::make_shared<MEllipsisLabel>("", &FMonaStyles::Caption);
        Header->AddChild(Summary, FMonaBoxSize::Fill(), {.Padding = {10, 0, 8, 0}, .Vertical = EMonaAlign::Center});
        auto SearchBox = MNew<MSearchBox>(MSearchBox::FArguments{}
            .SearchIcon(EditorIcon(EEditorIcon::Search)).ClearIcon(EditorIcon(EEditorIcon::Close))
            .HintText("Search plugins")
            .OnTextChanged([Weak](std::string_view) {
                if (auto View = Weak.lock()) View->ApplyFilter(true);
            }));
        Search = SearchBox->GetInput();
        Search->SetName("Search plugins");
        Search->SetKeepDraftOnFocusLoss(true);
        Search->SetToolTipText("Search by name, ID, version, dependency or platform");
        Header->AddChild(SearchBox, {.Limits = {240.f, 320.f}}, {.Padding = {0, 0, 8, 0}});
        Header->AddChild(MakeActionButton(EEditorIcon::Reset, "Refresh", [Weak] {
            Mona::FSlateApplication::Get().Defer([Weak] {
                if (auto View = Weak.lock(); View && View->ConfirmLeave()) View->Reload();
            });
        }));
        Root->AddChild(Header, {}, {.Padding = {16, 12, 16, 12}});

        auto Panes = std::make_shared<MEditorStrip>(&FMonaStyles::MenuBar);
        auto Sidebar = std::make_shared<MVerticalBox>();
        Sidebar->AddChild(std::make_shared<MLabel>("Filters", &FMonaStyles::Caption), {}, {.Padding = {10, 2, 0, 8}});
        const auto AddFilter = [&](const char* Name, bool (*Matches)(const FPluginManagementRow&)) {
            auto Content = std::make_shared<MHorizontalBox>();
            Content->AddChild(std::make_shared<MLabel>(Name), FMonaBoxSize::Fill());
            auto Count = std::make_shared<MLabel>("0");
            Content->AddChild(Count);
            auto Button = MNew<MButton>({.OnClick = [Weak, Index = Filters.size()] {
                if (auto View = Weak.lock())
                {
                    View->Selected = Index;
                    View->ApplyFilter(true);
                }
            }, .Content = Content, .Layout = {.Padding = {10, 4, 10, 4}}});
            Button->SetName(FName(Name));
            Sidebar->AddChild(Button, {}, {.Padding = {0, 0, 0, 3}});
            Filters.push_back({Button, Count, Matches});
        };
        Filters.clear();
        AddFilter("All plugins", [](const auto&) { return true; });
        AddFilter("Enabled", [](const auto& Row) { return Row.bRequested; });
        AddFilter("Disabled", [](const auto& Row) { return !Row.bRequested; });
        AddFilter("Pending restart", [](const auto& Row) { return Row.bActive != Row.bNextStart; });
        AddFilter("Issues", HasIssue);
        auto Rail = std::make_shared<MEditorStrip>(&FMonaStyles::ToolBar, true);
        auto FilterScroll = std::make_shared<MScrollBox>();
        FilterScroll->AddChild(Sidebar);
        Rail->AddChild(FilterScroll, FMonaBoxSize::Fill(), {.Padding = {8, 12, 8, 8}});
        Panes->AddChild(Rail, {.Limits = {194.f, 210.f}});
        List = std::make_shared<MSizeBox>();
        Panes->AddChild(List, FMonaBoxSize::Fill(), {.Padding = {12, 12, 12, 6}});
        Root->AddChild(Panes, FMonaBoxSize::Fill());
        Root->AddChild(std::make_shared<MSeparator>(), {.Limits = {1.f, 1.f}});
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
        Revert = MakeActionButton(EEditorIcon::Undo, "Revert Changes", [Weak] {
            if (auto View = Weak.lock(); View && View->Session)
            {
                View->Session->Revert(View->Error);
                View->Update();
            }
        });
        Save = MakeActionButton(EEditorIcon::Save, "Save", [Weak] {
            if (auto View = Weak.lock()) View->SaveChanges();
        });
        Restart = MakeActionButton(EEditorIcon::Reset, "Restart Editor...", [Weak, RequestRestart = std::move(RequestRestart)] {
            if (auto View = Weak.lock())
                if (auto Project = View->CheckRestartReady()) RequestRestart(std::move(*Project));
        });
        Actions->AddChild(Revert);
        Actions->AddChild(Save, {}, {.Padding = {6, 0, 6, 0}});
        Actions->AddChild(Restart);
        Root->AddChild(Actions, {}, {.Padding = {16, 8, 16, 12}});
        Reload();
        return Root;
    }

    auto FPluginManagementWindow::SaveChanges() -> bool
    {
        const bool Saved = Session && Session->Save(Error);
        Update();
        return Saved;
    }

    auto FPluginManagementWindow::ConfirmLeave() -> bool
    {
        if (!Session || !Session->IsDirty()) return true;
        const bool Valid = Session->IsSelectionValid();
        const auto Choice = ShowEditorDecision("Unsaved plugin changes",
            Valid ? "Save plugin changes before continuing?" : "Resolve plugin errors before saving, or discard changes.",
            Valid ? "Save" : "", "Discard");
        return Choice == EEditorDecision::Secondary || (Choice == EEditorDecision::Primary && Valid && SaveChanges());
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
            Scroll = std::make_shared<MScrollBox>();
            auto Cards = std::make_shared<MVerticalBox>();
            Scroll->AddChild(Cards);
            for (const auto& Row : Session->GetRows())
            {
                auto Text = std::make_shared<MVerticalBox>();
                const auto Details = PluginDetails(Row.Info);
                Text->AddChild(std::make_shared<MEllipsisLabel>(Row.Info.DisplayName, &FMonaStyles::Heading));
                Text->AddChild(std::make_shared<MEllipsisLabel>(Details, &FMonaStyles::Caption));
                if (Row.bRequired) Text->AddChild(std::make_shared<MLabel>("Required by project", &FMonaStyles::Status));
                auto States = std::make_shared<MVerticalBox>();
                States->AddChild(std::make_shared<MLabel>(Row.bActive ? "Running" : "Not running",
                    Row.bActive ? &FMonaStyles::Label : &FMonaStyles::Caption));
                auto Next = std::make_shared<MHorizontalBox>();
                auto Warning = std::make_shared<MEditorIcon>(EEditorIcon::Warning);
                Warning->SetStyleRole(&FMonaStyles::Alert);
                Next->AddChild(Warning, {}, {.Padding = {0, 0, 4, 0}, .Vertical = EMonaAlign::Center});
                auto State = std::make_shared<MWrappedLabel>("");
                Next->AddChild(State, FMonaBoxSize::Fill());
                States->AddChild(Next);
                auto Content = std::make_shared<MHorizontalBox>();
                Content->AddChild(std::make_shared<MEditorIcon>(EEditorIcon::Grid), {},
                    {.Padding = {4, 0, 10, 0}, .Vertical = EMonaAlign::Center});
                Content->AddChild(Text, FMonaBoxSize::Fill(), {.Padding = {0, 0, 8, 0}, .Vertical = EMonaAlign::Center});
                Content->AddChild(States, {.Limits = {182.f, 210.f}}, {.Vertical = EMonaAlign::Center});
                auto Requested = TAttribute<std::optional<bool>>::CreateWeak(weak_from_this(),
                    [Index = Rows.size()](auto& View) -> std::optional<bool> {
                        if (!View.Session || Index >= View.Session->GetRows().size()) return {};
                        return View.Session->GetRows()[Index].bRequested;
                    });
                auto Check = MCheckBox::Create(Content, std::move(Requested),
                    [Weak = weak_from_this(), Source = std::weak_ptr(Scroll), Id = Row.Info.Id](bool Enabled) {
                        auto View = Weak.lock();
                        if (!View || Source.expired()) return;
                        View->Session->SetEnabled(Id, Enabled, View->Error);
                        View->Update();
                    });
                Check->SetEnabled(!Row.bRequired);
                auto Card = std::make_shared<MBorder>();
                Card->SetContent(Check, {.Padding = {10, 9, 10, 9}});
                Cards->AddChild(Card, {}, {.Padding = {0, 0, 0, 6}});
                Rows.push_back({Card, Warning, State, StringUtils::FoldAscii(Row.Info.DisplayName + " " + Details)});
            }
            Empty = std::make_shared<MWrappedLabel>("", &FMonaStyles::Status);
            Scroll->AddChild(Empty);
            List->SetContent(Scroll);
        }
        Update();
    }

    auto FPluginManagementWindow::ApplyFilter(bool ResetScroll) -> void
    {
        const auto Key = StringUtils::FoldAscii(Search->GetCurrentText());
        std::vector<size_t> Counts(Filters.size());
        for (size_t I = 0; I < Rows.size(); ++I)
        {
            const auto& Row = Session->GetRows()[I];
            const bool Match = Rows[I].Keywords.find(Key) != std::string::npos;
            for (size_t J = 0; J < Filters.size(); ++J)
                if (Match && Filters[J].Matches(Row)) ++Counts[J];
            Rows[I].Card->SetCollapsed(!Match || !Filters[Selected].Matches(Row));
        }
        for (size_t J = 0; J < Filters.size(); ++J)
        {
            Filters[J].Count->SetText(std::to_string(Counts[J]));
            Filters[J].Button->SetStyleRole(J == Selected ? &FMonaStyles::Primary : &FMonaStyles::Tool);
        }
        if (!Session) return;
        Summary->SetText(std::format("{} of {} shown", Counts[Selected], Rows.size()));
        Empty->SetCollapsed(Counts[Selected] != 0);
        Empty->SetText(Rows.empty() ? "No plugins found. Use Refresh to scan again." : "No matches. Try another filter or search.");
        if (ResetScroll) Scroll->ScrollBy(-Scroll->GetOffset());
    }

    auto FPluginManagementWindow::Update() -> void
    {
        const bool Dirty = Session && Session->IsDirty();
        const bool Valid = Session && Session->IsSelectionValid();
        const bool Ready = Valid && !Dirty && Session->RequiresRestart();
        Save->SetEnabled(Dirty && Valid);
        Revert->SetEnabled(Dirty);
        Restart->SetEnabled(Ready);
        Save->SetStyleRole(Dirty && Valid ? &FMonaStyles::Primary : &FMonaStyles::Button);
        Restart->SetStyleRole(Ready ? &FMonaStyles::Primary : &FMonaStyles::Button);
        Diagnostic = Error;
        if (Diagnostic.empty() && Session)
            Diagnostic = Valid ? Session->GetBuildError() : Session->GetValidationError();
        Notice->SetText(Diagnostic);
        Notice->SetToolTipText(Diagnostic);
        Notice->SetCollapsed(Diagnostic.empty());
        Copy->SetCollapsed(Diagnostic.empty());
        ApplyFilter(false);
        if (!Session) return;
        Status->SetText(Dirty ? "Unsaved changes" : !Valid ? "Invalid selection" : Ready ? "Restart required" : "No restart needed");
        Status->SetStyleRole(Dirty || !Valid || Ready ? &FMonaStyles::Alert : &FMonaStyles::Caption);
        for (size_t I = 0; I < Rows.size(); ++I)
        {
            const auto& Row = Session->GetRows()[I];
            auto& Widgets = Rows[I];
            const auto State = NextStart(Row);
            Widgets.Warning->SetCollapsed(!HasIssue(Row));
            Widgets.State->SetText(State);
            Widgets.State->SetStyleRole(HasIssue(Row) || Row.bActive != Row.bNextStart ? &FMonaStyles::Alert : &FMonaStyles::Caption);
            Widgets.Card->SetToolTipText(Row.Info.DisplayName + "\n" + PluginDetails(Row.Info) + "\n" + State
                + (Row.Availability.empty() ? "" : "\n" + Row.Availability));
        }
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
