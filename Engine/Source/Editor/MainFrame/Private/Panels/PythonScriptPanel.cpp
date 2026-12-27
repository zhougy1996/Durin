#include "Panels/PythonScriptPanel.h"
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
    FPythonScriptPanel::FPythonScriptPanel(DEditorEngine& InEditor) : Editor(InEditor)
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
        ObserveStartupScript();
    }
    auto FPythonScriptPanel::ObserveStartupScript() -> void
    {
        if (bStartupScriptObserved) return;
        auto* Module = PythonModule();
        if (!Module || Module->GetStartupScript().empty()) return;
        bStartupScriptObserved = true;
        if (Job) return;
        Job = Module->GetStartupJob();
        Message = Module->GetStartupError();
        const auto Text = Module->GetStartupScript().u8string();
        Path.assign(Text.begin(), Text.end());
        OpenRequested = true;
    }

    auto FPythonScriptPanel::IsBusy() const -> bool
    {
        return Job && (!Result || Result->State == EPythonJobState::Queued || Result->State == EPythonJobState::Running);
    }

    // Only the presenter owns this binding. Detached widgets retain no script authority.
    struct FPythonScriptPanel::FView
    {
        explicit FView(FPythonScriptPanel& InOwner) : Owner(InOwner) {}
        FPythonScriptPanel& Owner;
        std::shared_ptr<MVerticalBox> Root;
        std::shared_ptr<MEditableText> Input;
        std::shared_ptr<MButton> Run, Cancel, Copy;
        std::shared_ptr<MLabel> Status, Notice;
        std::shared_ptr<MListView> List;
        std::vector<std::string> Lines;
        size_t ErrorStart = 0;
        uint64 Displayed = 0;

        auto Refresh() -> void
        {
            const bool Busy = Owner.IsBusy();
            const bool Playing = Owner.Editor.IsPlaying();
            Input->SetReadOnly(Busy);
            const auto Text = Input->IsEditingText() ? Input->GetDraft() : std::string_view(Input->GetText());
            Run->SetEnabled(!Busy && !Playing && !Text.empty());
            Cancel->SetEnabled(Busy && !Owner.CancelRequested);
            Notice->SetText(Playing ? "Stop Play before running a script." : Owner.Message);
            Notice->SetCollapsed(Notice->GetText().empty());
            const auto& Result = Owner.Result;
            Status->SetText(Owner.CancelRequested && Busy ? "Cancelling" : Result
                ? States[static_cast<size_t>(Result->State)] : Busy ? "Queued" : "Ready");

            // Terminal output is immutable and bounded by the runtime. Realize only visible lines.
            const uint64 Completed = Busy ? 0 : Owner.Job;
            if (Displayed == Completed) return;
            Displayed = Completed;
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
            List->RefreshItems(static_cast<int32>(Lines.size()));
            List->SetScrollOffset(0);
            Copy->SetEnabled(!Lines.empty());
        }
    };

    auto FPythonScriptPanel::GetContent() -> std::shared_ptr<MWidget>
    {
        if (View) return View->Root;
        View = std::make_shared<FView>(*this);
        const auto Weak = std::weak_ptr(View);
        auto Root = View->Root = std::make_shared<MVerticalBox>();
        Root->AddChild(std::make_shared<MLabel>("Run a trusted Python script in this editor.", &FMonaStyles::Heading),
            {}, {.Padding = {10, 10, 10, 4}});
        auto Row = std::make_shared<MHorizontalBox>();
        Row->AddChild(std::make_shared<MLabel>("Script path"), {}, {.Padding = {0, 0, 6, 0}, .Vertical = EMonaAlign::Center});
        View->Input = std::make_shared<MEditableText>(Path, [Weak](const std::string& Value, EMonaTextCommit) {
            auto Current = Weak.lock();
            if (!Current || Current->Owner.IsBusy()) return false;
            Current->Owner.Path = Value;
            return true;
        });
        View->Input->SetToolTipText("Absolute path or path relative to the project directory");
        Row->AddChild(View->Input, FMonaBoxSize::Fill());
        View->Run = MButton::Create("Run", [Weak] {
            if (auto Current = Weak.lock()) Current->Owner.Run();
        });
        View->Run->SetStyleRole(&FMonaStyles::Primary);
        Row->AddChild(View->Run, {}, {.Padding = {8, 0, 4, 0}});
        View->Cancel = MButton::Create("Cancel", [Weak] {
            if (auto Current = Weak.lock()) Current->Owner.Cancel();
        });
        Row->AddChild(View->Cancel);
        Root->AddChild(Row, {}, {.Padding = {10, 4, 10, 8}});
        View->Notice = std::make_shared<MEllipsisLabel>("", &FMonaStyles::Alert);
        Root->AddChild(View->Notice, {}, {.Padding = {10, 0, 10, 4}});
        auto Header = std::make_shared<MHorizontalBox>();
        Header->AddChild(std::make_shared<MLabel>("Output", &FMonaStyles::Heading));
        View->Status = std::make_shared<MLabel>("", &FMonaStyles::Status);
        Header->AddChild(View->Status, FMonaBoxSize::Fill(), {.Padding = {8, 0, 0, 0}, .Vertical = EMonaAlign::Center});
        View->Copy = MButton::Create("Copy output", [Weak] {
            auto Current = Weak.lock();
            if (!Current || !Current->Owner.Result) return;
            const auto& Result = *Current->Owner.Result;
            auto Text = Result.Output;
            if (!Text.empty() && !Text.ends_with('\n') && !Result.Error.empty()) Text += '\n';
            if (!Clipboard::Copy(Text + Result.Error)) Current->Owner.Message = "Could not copy script output.";
        });
        View->Copy->SetEnabled(false);
        Header->AddChild(View->Copy);
        Root->AddChild(Header, {}, {.Padding = {10, 4, 10, 6}});
        View->List = std::make_shared<MListView>(26.f, [Weak](int32 Index, std::shared_ptr<MWidget>) -> std::shared_ptr<MWidget> {
            auto Current = Weak.lock();
            const auto I = static_cast<size_t>(Index);
            if (!Current || I >= Current->Lines.size()) return std::make_shared<MLabel>("");
            return std::make_shared<MEllipsisLabel>(Current->Lines[I],
                I >= Current->ErrorStart ? &FMonaStyles::ErrorText : &FMonaStyles::Label);
        });
        Root->AddChild(MTableView::Create(View->List), FMonaBoxSize::Fill(), {.Padding = {10, 0, 10, 10}});
        View->Refresh();
        return Root;
    }

    auto FPythonScriptPanel::RunFile(const std::filesystem::path& Script) -> bool
    {
        OpenRequested = true;
        if (IsBusy()) { Message = "A Python script is already running."; return false; }
        const auto Text = Script.u8string();
        Path.assign(Text.begin(), Text.end());
        if (View) View->Input->SetText(Path);
        return Run();
    }

    auto FPythonScriptPanel::Run() -> bool
    {
        if (IsBusy() || Editor.IsShutdownRequested()) return false;
        if (Editor.IsPlaying()) { Message = "Stop Play before running a script."; return false; }
        Job = 0;
        Result.reset();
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

    auto FPythonScriptPanel::PollJob() -> void
    {
        auto* Module = PythonModule();
        if (!Module) { Message = "Python runtime is unavailable."; Job = 0; Result.reset(); return; }
        auto Snapshot = Module->GetRuntime().GetJobResult(Job);
        if (!Snapshot) { Message = Snapshot.error(); Job = 0; Result.reset(); return; }
        Result = std::move(*Snapshot);
        if (!IsBusy())
        {
            Message.clear();
            DURIN_INFO("Python job {}: {}\n{}\n{}", Job, States[static_cast<size_t>(Result->State)], Result->Output, Result->Error);
        }
    }

    auto FPythonScriptPanel::Tick() -> void
    {
        ObserveStartupScript();
        if (IsBusy()) PollJob();
        if (View) View->Refresh();
    }
}
