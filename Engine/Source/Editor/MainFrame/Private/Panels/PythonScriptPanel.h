#pragma once
#include "CoreMinimal.h"
#include "PythonRuntime.h"
#include "ContentBrowser/ContentBrowserContracts.h"

namespace Durin { class DEditorEngine; class MWidget; }
namespace Durin::MainFrame
{
    // GameThread presenter; jobs retain only the editor's detached tool endpoint.
    class FPythonScriptPanel final
    {
    public:
        explicit FPythonScriptPanel(DEditorEngine& Editor);
        FPythonScriptPanel(const FPythonScriptPanel&) = delete;
        auto operator=(const FPythonScriptPanel&) -> FPythonScriptPanel& = delete;
        auto RunFile(const std::filesystem::path& Script) -> bool;
        auto Tick() -> void;
        auto TakeOpenRequest() -> bool { return std::exchange(OpenRequested, false); }
        auto GetContent() -> std::shared_ptr<MWidget>;
        auto ReleaseContent() -> void { View.reset(); }
    private:
        friend struct FPythonScriptPanelTestAccess;
        auto ObserveStartupScript() -> void;
        auto PollJob() -> void;
        auto Cancel() -> void;
        auto Run() -> bool;
        auto IsBusy() const -> bool;
        DEditorEngine& Editor;
        struct FView;
        std::shared_ptr<FView> View;
        std::string Path;
        uint64 Job = 0;
        bool CancelRequested = false;
        bool bStartupScriptObserved = false;
        std::string Message;
        std::optional<FPythonJobResult> Result;
        bool OpenRequested = false;
        ContentBrowser::FScopedExtensionRegistration BrowserAction;
    };
}
