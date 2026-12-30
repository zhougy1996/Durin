#include "Panels/PythonScriptPanel.h"
#include "Widgets/MListView.h"
#include "Misc/FilePath.h"
#include "DurinPythonModule.h"
#include "Editor/EditorEngine.h"
#include "Misc/Clipboard.h"
#include "Widgets/MControls.h"
#include "Widgets/MTableView.h"

namespace Durin::MainFrame
{
    namespace
    {
        auto PythonModule() -> FDurinPythonModule*
        { return static_cast<FDurinPythonModule*>(FModuleManager::Get().GetModule("DurinPython")); }
        constexpr const char* States[] = {"Queued", "Running", "Succeeded", "Failed", "Cancelled"};
    }
    FPythonScriptPanel::FPythonScriptPanel(DEditorEngine& InEditor, std::function<void()> InReveal)
        : Editor(InEditor), Reveal(std::move(InReveal))
    {
        BrowserAction = ContentBrowser::RegisterExtension({
            .Id = "MainFrame.RunPythonScript",
            .Label = "Run Python Script",
            .Category = ContentBrowser::EExtensionCategory::ContextMenu,
            .Mutation = ContentBrowser::EContentMutation::MutatesContent,
            .IsApplicable = [](const ContentBrowser::FExtensionContext& Context) {
                if (Context.Selection.size() != 1 || !Context.PrimaryItem
                    || (Context.PrimaryItem->IsFolder() || Context.PrimaryItem->IsAsset())
                    || Context.PrimaryItem->GetItemKey() != Context.Selection.front().GetItemKey()) return false;
                std::string PhysicalPath;
                if (!Context.PrimaryItem->GetItemPhysicalPath(PhysicalPath)) return false;
                auto Extension = FilePathFromUtf8(PhysicalPath).extension().string();
                for (char& C : Extension) if (C >= 'A' && C <= 'Z') C += 'a' - 'A';
                return Extension == ".py";
            },
            .Invoke = [this](const ContentBrowser::FExtensionInvocation& Invocation) {
                std::string PhysicalPath;
                if ((!Invocation.Context.PrimaryItem || !Invocation.Context.PrimaryItem->GetItemPhysicalPath(PhysicalPath)
                    || !RunFile(FilePathFromUtf8(PhysicalPath))) && Invocation.ReportError)
                    Invocation.ReportError(Message);
            },
        }, Message);
        if (!BrowserAction.IsValid()) DURIN_WARN("Python browser action registration failed: {}", Message);
        // Editor subsystems submit the startup job before the frame is created.
        auto* Module = PythonModule();
        if (!Module || Module->GetStartupScript().empty()) return;
        Job = Module->GetStartupJob();
        Message = Module->GetStartupError();
        const auto Text = Module->GetStartupScript().u8string();
        Path.assign(Text.begin(), Text.end());
        Reveal();
    }

    auto FPythonScriptPanel::IsBusy() const -> bool
    {
        return Job && (!Result || Result->State == EPythonJobState::Queued || Result->State == EPythonJobState::Running);
    }

    // Only the presenter owns this binding. Detached widgets retain no script authority.
    struct FPythonScriptPanel::FView : std::enable_shared_from_this<FView>
    {
        explicit FView(FPythonScriptPanel& InOwner) : Owner(InOwner) {}
        FPythonScriptPanel& Owner;
        std::shared_ptr<MVerticalBox> Root;
        std::shared_ptr<MEditableText> Input;
        std::shared_ptr<MButton> Run, Cancel, Copy;
        std::shared_ptr<MLabel> Status, Notice;
        std::shared_ptr<MListView<int32>> List;
        std::vector<std::string> Lines;
        size_t ErrorStart = 0;

        auto Bind() -> void
        {
            const auto Weak = weak_from_this();
            Run->SetEnabled(TAttribute<bool>::CreateLambda([Weak] {
                auto V = Weak.lock();
                return V && !V->Owner.IsBusy() && !V->Owner.Editor.IsPlaying() && !V->Input->GetCurrentText().empty();
            }));
            Cancel->SetEnabled(TAttribute<bool>::CreateLambda([Weak] {
                auto V = Weak.lock();
                return V && V->Owner.IsBusy() && !V->Owner.CancelRequested;
            }));
            Notice->SetText(TAttribute<std::string>::CreateLambda([Weak]() -> std::string {
                auto V = Weak.lock();
                if (!V) return {};
                return V->Owner.Editor.IsPlaying() ? "Stop Play before running a script." : V->Owner.Message;
            }));
            Notice->SetCollapsed(TAttribute<bool>::CreateLambda([Weak] {
                auto V = Weak.lock();
                return !V || (!V->Owner.Editor.IsPlaying() && V->Owner.Message.empty());
            }));
            Status->SetText(TAttribute<std::string>::CreateLambda([Weak]() -> std::string {
                auto V = Weak.lock();
                if (!V) return {};
                const auto& Panel = V->Owner;
                if (Panel.CancelRequested && Panel.IsBusy()) return "Cancelling";
                if (Panel.Result) return States[static_cast<size_t>(Panel.Result->State)];
                return Panel.IsBusy() ? "Queued" : "Ready";
            }));
        }

        auto SetOutput() -> void
        {
            const auto* Result = !Owner.IsBusy() && Owner.Result ? &*Owner.Result : nullptr;
            Lines.clear();
            auto Append = [this](std::string_view Text) {
                while (!Text.empty())
                {
                    const auto End = Text.find('\n');
                    Lines.emplace_back(Text.substr(0, End));
                    if (End == Text.npos) break;
                    Text.remove_prefix(End + 1);
                }
            };
            if (Result) Append(Result->Output);
            ErrorStart = Lines.size();
            if (Result) Append(Result->Error);
            List->SetItemsSource({static_cast<int32>(Lines.size())});
            List->SetScrollOffset(0);
            Copy->SetEnabled(!Lines.empty());
        }
    };

    auto FPythonScriptPanel::GetContent() -> std::shared_ptr<MWidget>
    {
        if (View) return View->Root;
        View = std::make_shared<FView>(*this);
        const auto Weak = std::weak_ptr(View);
        auto Root = View->Root = MNew<MVerticalBox>({});
        Root->AddSlot({.Content = MNew<MLabel>({.Text = "Run a trusted Python script in this editor.", .Role = &FMonaStyles::Heading}), .Layout = {.Padding = {10, 10, 10, 4}}});
        auto Row = MNew<MHorizontalBox>({});
        Row->AddSlot({.Content = MNew<MLabel>({.Text = "Script path"}), .Layout = {.Padding = {0, 0, 6, 0}, .Vertical = EMonaAlign::Center}});
        auto BoundPath = TAttribute<std::string>::CreateWeak(Weak, [](auto& V) { return V.Owner.Path; });
        View->Input = MNew<MEditableText>({.Text = std::move(BoundPath), .OnCommit = [Weak](const std::string& Value, EMonaTextCommit) {
            auto Current = Weak.lock();
            if (!Current || Current->Owner.IsBusy()) return false;
            Current->Owner.Path = Value;
            return true;
        }});
        View->Input->SetReadOnly(TAttribute<bool>::CreateWeak(Weak, [](auto& V) { return V.Owner.IsBusy(); }, true));
        View->Input->SetToolTipText("Absolute path or path relative to the project directory");
        Row->AddSlot({.Content = View->Input, .Placement = FMonaBoxSize::Fill()});
        View->Run = MNew<MButton>({.Caption = "Run", .OnClick = [Weak] {
            if (auto Current = Weak.lock()) Current->Owner.Run();
        }});
        View->Run->SetStyleRole(&FMonaStyles::Primary);
        Row->AddSlot({.Content = View->Run, .Layout = {.Padding = {8, 0, 4, 0}}});
        View->Cancel = MNew<MButton>({.Caption = "Cancel", .OnClick = [Weak] {
            if (auto Current = Weak.lock()) Current->Owner.Cancel();
        }});
        Row->AddSlot({.Content = View->Cancel});
        Root->AddSlot({.Content = Row, .Layout = {.Padding = {10, 4, 10, 8}}});
        View->Notice = MNew<MEllipsisLabel>({.Text = "", .Role = &FMonaStyles::Alert});
        Root->AddSlot({.Content = View->Notice, .Layout = {.Padding = {10, 0, 10, 4}}});
        auto Header = MNew<MHorizontalBox>({});
        Header->AddSlot({.Content = MNew<MLabel>({.Text = "Output", .Role = &FMonaStyles::Heading})});
        View->Status = MNew<MLabel>({.Text = "", .Role = &FMonaStyles::Status});
        Header->AddSlot({.Content = View->Status, .Placement = FMonaBoxSize::Fill(), .Layout = {.Padding = {8, 0, 0, 0}, .Vertical = EMonaAlign::Center}});
        View->Copy = MNew<MButton>({.Caption = "Copy output", .OnClick = [Weak] {
            auto Current = Weak.lock();
            if (!Current || !Current->Owner.Result) return;
            const auto& Result = *Current->Owner.Result;
            auto Text = Result.Output;
            if (!Text.empty() && !Text.ends_with('\n') && !Result.Error.empty()) Text += '\n';
            if (!Clipboard::Copy(Text + Result.Error)) Current->Owner.Message = "Could not copy script output.";
        }});
        Header->AddSlot({.Content = View->Copy});
        Root->AddSlot({.Content = Header, .Layout = {.Padding = {10, 4, 10, 6}}});
        View->List = MNew<MListView<int32>>({.ItemHeight = 26, .OnGenerateRow = [Weak](int32 Index, const std::shared_ptr<MTableViewBase>&) -> std::shared_ptr<MWidget> {
            auto Current = Weak.lock();
            const auto I = static_cast<size_t>(Index);
            if (!Current || I >= Current->Lines.size()) return MNew<MLabel>({.Text = ""});
            return MNew<MEllipsisLabel>({.Text = Current->Lines[I],
                .Role = I >= Current->ErrorStart ? &FMonaStyles::ErrorText : &FMonaStyles::Label});
        }});
        Root->AddSlot({.Content = MNew<MTableView>({.Body = View->List}), .Placement = FMonaBoxSize::Fill(), .Layout = {.Padding = {10, 0, 10, 10}}});
        View->Bind();
        View->SetOutput();
        return Root;
    }

    auto FPythonScriptPanel::RunFile(const std::filesystem::path& Script) -> bool
    {
        Reveal();
        if (IsBusy()) { Message = "A Python script is already running."; return false; }
        const auto Text = Script.u8string();
        Path.assign(Text.begin(), Text.end());
        return Run();
    }

    auto FPythonScriptPanel::Run() -> bool
    {
        if (IsBusy() || Editor.IsShutdownRequested()) return false;
        if (Editor.IsPlaying()) { Message = "Stop Play before running a script."; return false; }
        Job = 0;
        Result.reset();
        if (View) View->SetOutput();
        CancelRequested = false;
        if (Path.empty() || Path.size() > 4096 || Path.find('\0') != std::string::npos)
        { Message = "The script path is empty, too long or contains NUL."; return false; }
        auto* Module = FModuleManager::LoadModule<FDurinPythonModule>("DurinPython");
        if (!Module) { Message = "Python runtime is unavailable."; return false; }
        auto Submitted = Module->RunFileForEditor(Editor, FilePathFromUtf8(Path));
        if (!Submitted) { Message = Submitted.error(); DURIN_WARN("Python script admission failed: {}", Message); return false; }
        Job = *Submitted;
        Message.clear();
        return true;
    }

    auto FPythonScriptPanel::Cancel() -> void
    {
        if (!IsBusy() || CancelRequested) return;
        auto* Module = PythonModule();
        if (!Module) return;
        CancelRequested = Module->GetRuntime().CancelJob(Job);
    }

    auto FPythonScriptPanel::Tick(float) noexcept -> void
    {
        auto* Module = PythonModule();
        std::expected<FPythonJobResult, std::string> Snapshot = Module
            ? Module->GetRuntime().GetJobResult(Job)
            : std::unexpected(std::string("Python runtime is unavailable."));
        if (!Snapshot)
        {
            Message = Snapshot.error();
            Job = 0;
            Result.reset();
        }
        else
        {
            Result = std::move(*Snapshot);
            if (IsBusy()) return;
            Message.clear();
            DURIN_INFO("Python job {}: {}\n{}\n{}", Job, States[static_cast<size_t>(Result->State)], Result->Output, Result->Error);
        }
        if (View) View->SetOutput();
    }
}
