#pragma once
#include "CoreMinimal.h"
#include "PythonRuntime.h"
#include "TickableEditorObject.h"
#include "ContentBrowser/ContentBrowserContracts.h"

namespace Durin { class DEditorEngine; class MWidget; }
namespace Durin::MainFrame
{
    // GameThread presenter; jobs retain only the editor's detached tool endpoint.
    class FPythonScriptPanel final : public FTickableEditorObject
    {
    public:
        FPythonScriptPanel(DEditorEngine& Editor, std::function<void()> Reveal);
        FPythonScriptPanel(const FPythonScriptPanel&) = delete;
        auto operator=(const FPythonScriptPanel&) -> FPythonScriptPanel& = delete;
        auto RunFile(const std::filesystem::path& Script) -> bool;
        auto GetContent() -> std::shared_ptr<MWidget>;
        auto ReleaseContent() -> void { View.reset(); }
    private:
        auto GetTickableEditor() const -> DEditorEngine* override { return &Editor; }
        auto IsTickable() const -> bool override { return IsBusy(); }
        auto Tick(float) noexcept -> void override;
        auto Cancel() -> void;
        auto Run() -> bool;
        auto IsBusy() const -> bool;
        DEditorEngine& Editor;
        struct FView;
        std::shared_ptr<FView> View;
        std::string Path;
        uint64 Job = 0;
        bool CancelRequested = false;
        std::function<void()> Reveal;
        std::string Message;
        std::optional<FPythonJobResult> Result;
        ContentBrowser::FScopedExtensionRegistration BrowserAction;
    };
}
