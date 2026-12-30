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
        auto Root = MNew<MVerticalBox>({});
        auto Header = MNew<MHorizontalBox>({});
        Header->AddSlot({.Content = MNew<MLabel>({.Text = "Plugins", .Role = &FMonaStyles::Heading}), .Layout = {.Vertical = EMonaAlign::Center}});
        Summary = MNew<MEllipsisLabel>({.Text = "", .Role = &FMonaStyles::Caption});
        Header->AddSlot({.Content = Summary, .Placement = FMonaBoxSize::Fill(), .Layout = {.Padding = {10, 0, 8, 0}, .Vertical = EMonaAlign::Center}});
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
        Header->AddSlot({.Content = SearchBox, .Placement = {.Limits = {240, 320}}, .Layout = {.Padding = {0, 0, 8, 0}}});
        Header->AddSlot({.Content = MakeActionButton(EEditorIcon::Reset, "Refresh", [Weak] {
            Mona::FSlateApplication::Get().Defer([Weak] {
                if (auto View = Weak.lock(); View && View->ConfirmLeave()) View->Reload();
            });
        })});
        Root->AddSlot({.Content = Header, .Layout = {.Padding = {16, 12, 16, 12}}});

        auto Panes = MNew<MEditorStrip>({.Role = &FMonaStyles::MenuBar});
        auto Sidebar = MNew<MVerticalBox>({});
        Sidebar->AddSlot({.Content = MNew<MLabel>({.Text = "Filters", .Role = &FMonaStyles::Caption}), .Layout = {.Padding = {10, 2, 0, 8}}});
        const auto AddFilter = [&](const char* Name, bool (*Matches)(const FPluginManagementRow&)) {
            auto Content = MNew<MHorizontalBox>({});
            Content->AddSlot({.Content = MNew<MLabel>({.Text = Name}), .Placement = FMonaBoxSize::Fill()});
            auto Count = MNew<MLabel>({.Text = "0"});
            Content->AddSlot({.Content = Count});
            auto Button = MNew<MButton>({.OnClick = [Weak, Index = Filters.size()] {
                if (auto View = Weak.lock())
                {
                    View->Selected = Index;
                    View->ApplyFilter(true);
                }
            }, .Content = Content, .Layout = {.Padding = {10, 4, 10, 4}}});
            Button->SetName(FName(Name));
            Sidebar->AddSlot({.Content = Button, .Layout = {.Padding = {0, 0, 0, 3}}});
            Filters.push_back({Button, Count, Matches});
        };
        Filters.clear();
        AddFilter("All plugins", [](const auto&) { return true; });
        AddFilter("Enabled", [](const auto& Row) { return Row.bRequested; });
        AddFilter("Disabled", [](const auto& Row) { return !Row.bRequested; });
        AddFilter("Pending restart", [](const auto& Row) { return Row.bActive != Row.bNextStart; });
        AddFilter("Issues", HasIssue);
        auto Rail = MNew<MEditorStrip>({.Role = &FMonaStyles::ToolBar, .SquareCorners = true});
        auto FilterScroll = MNew<MScrollBox>({});
        FilterScroll->AddSlot({.Content = Sidebar});
        Rail->AddSlot({.Content = FilterScroll, .Placement = FMonaBoxSize::Fill(), .Layout = {.Padding = {8, 12, 8, 8}}});
        Panes->AddSlot({.Content = Rail, .Placement = {.Limits = {194, 210}}});
        List = MNew<MSizeBox>({});
        Panes->AddSlot({.Content = List, .Placement = FMonaBoxSize::Fill(), .Layout = {.Padding = {12, 12, 12, 6}}});
        Root->AddSlot({.Content = Panes, .Placement = FMonaBoxSize::Fill()});
        Root->AddSlot({.Content = MNew<MSeparator>({}), .Placement = {.Limits = {1, 1}}});
        auto Message = MNew<MHorizontalBox>({});
        Notice = MNew<MEllipsisLabel>({.Text = "", .Role = &FMonaStyles::Alert});
        Message->AddSlot({.Content = Notice, .Placement = FMonaBoxSize::Fill(), .Layout = {.Vertical = EMonaAlign::Center}});
        Copy = MNew<MButton>({.Caption = "Copy diagnostic", .OnClick = [Weak] {
            if (auto View = Weak.lock()) Clipboard::Copy(View->Diagnostic);
        }});
        Message->AddSlot({.Content = Copy});
        Root->AddSlot({.Content = Message, .Layout = {.Padding = {12, 4, 12, 0}}});

        auto Actions = MNew<MHorizontalBox>({});
        Status = MNew<MEllipsisLabel>({.Text = "", .Role = &FMonaStyles::Status});
        Actions->AddSlot({.Content = Status, .Placement = FMonaBoxSize::Fill(), .Layout = {.Vertical = EMonaAlign::Center}});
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
        Actions->AddSlot({.Content = Revert});
        Actions->AddSlot({.Content = Save, .Layout = {.Padding = {6, 0, 6, 0}}});
        Actions->AddSlot({.Content = Restart});
        Root->AddSlot({.Content = Actions, .Layout = {.Padding = {16, 8, 16, 12}}});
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
            Scroll = MNew<MScrollBox>({});
            auto Cards = MNew<MVerticalBox>({});
            Scroll->AddSlot({.Content = Cards});
            for (const auto& Row : Session->GetRows())
            {
                auto Text = MNew<MVerticalBox>({});
                const auto Details = PluginDetails(Row.Info);
                Text->AddSlot({.Content = MNew<MEllipsisLabel>({.Text = Row.Info.DisplayName, .Role = &FMonaStyles::Heading})});
                Text->AddSlot({.Content = MNew<MEllipsisLabel>({.Text = Details, .Role = &FMonaStyles::Caption})});
                if (Row.bRequired) Text->AddSlot({.Content = MNew<MLabel>({.Text = "Required by project", .Role = &FMonaStyles::Status})});
                auto States = MNew<MVerticalBox>({});
                States->AddSlot({.Content = MNew<MLabel>({.Text = Row.bActive ? "Running" : "Not running",
                    .Role = Row.bActive ? &FMonaStyles::Label : &FMonaStyles::Caption})});
                auto Next = MNew<MHorizontalBox>({});
                auto Warning = MNew<MEditorIcon>({.Icon = EEditorIcon::Warning});
                Warning->SetStyleRole(&FMonaStyles::Alert);
                Next->AddSlot({.Content = Warning, .Layout = {.Padding = {0, 0, 4, 0}, .Vertical = EMonaAlign::Center}});
                auto State = MNew<MWrappedLabel>({.Text = ""});
                Next->AddSlot({.Content = State, .Placement = FMonaBoxSize::Fill()});
                States->AddSlot({.Content = Next});
                auto Content = MNew<MHorizontalBox>({});
                Content->AddSlot({.Content = MNew<MEditorIcon>({.Icon = EEditorIcon::Grid}),
                    .Layout = {.Padding = {4, 0, 10, 0}, .Vertical = EMonaAlign::Center}});
                Content->AddSlot({.Content = Text, .Placement = FMonaBoxSize::Fill(), .Layout = {.Padding = {0, 0, 8, 0}, .Vertical = EMonaAlign::Center}});
                Content->AddSlot({.Content = States, .Placement = {.Limits = {182, 210}}, .Layout = {.Vertical = EMonaAlign::Center}});
                auto Requested = TAttribute<std::optional<bool>>::CreateWeak(weak_from_this(),
                    [Index = Rows.size()](auto& View) -> std::optional<bool> {
                        if (!View.Session || Index >= View.Session->GetRows().size()) return {};
                        return View.Session->GetRows()[Index].bRequested;
                    });
                auto Check = MNew<MCheckBox>({.Content = Content, .IsChecked = std::move(Requested),
                    .OnChanged = [Weak = weak_from_this(), Source = std::weak_ptr(Scroll), Id = Row.Info.Id](bool Enabled) {
                        auto View = Weak.lock();
                        if (!View || Source.expired()) return;
                        View->Session->SetEnabled(Id, Enabled, View->Error);
                        View->Update();
                    }});
                Check->SetEnabled(!Row.bRequired);
                auto Card = MNew<MBorder>({});
                Card->SetContent(Check, {.Padding = {10, 9, 10, 9}});
                Cards->AddSlot({.Content = Card, .Layout = {.Padding = {0, 0, 0, 6}}});
                Rows.push_back({Card, Warning, State, StringUtils::FoldAscii(Row.Info.DisplayName + " " + Details)});
            }
            Empty = MNew<MWrappedLabel>({.Text = "", .Role = &FMonaStyles::Status});
            Scroll->AddSlot({.Content = Empty});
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
