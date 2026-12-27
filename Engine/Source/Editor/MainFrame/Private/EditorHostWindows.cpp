#include "EditorHostWindows.h"

#include "Application/MonaApplication.h"
#include "Editor/EditorWindowPresentation.h"
#include "EditorStyle.h"
#include "Window/GenericWindow.h"
#include "Widgets/MControls.h"
#include "Widgets/MWindow.h"

namespace Durin::MainFrame
{
	namespace
	{
		auto Reveal(const std::shared_ptr<MWindow>& Window) -> void
		{
			if (!Window->GetNativeWindow()->IsVisible()) Window->ShowWindow();
			if (Window->IsMinimized()) Window->RestoreWindow();
			Window->GetNativeWindow()->Focus();
		}
	}

	FEditorToolWindow::~FEditorToolWindow()
	{
		Close();
	}

	auto FEditorToolWindow::Open(const char* Title, const std::shared_ptr<MWidget>& Body,
		FVector2f Desired, FVector2f Minimum) -> bool
	{
		auto Focus = Mona::FMonaApplication::Get().GetFocusedWindow();
		if (!Window)
		{
			auto Panel = std::make_shared<MWindow>();
			Panel->SetTitle(Title);
			if (!MountEditorWindow(Panel, Body, Desired, Minimum)) return false;
			Panel->SetCloseRequestHandler([this] { RequestClose(); });
			Window = std::move(Panel);
		}
		if (Focus != Window->GetNativeWindow()) Previous = Focus;
		Reveal(Window);
		return true;
	}

	auto FEditorToolWindow::GetNativeHandle() const -> void*
	{
		return Window ? Window->GetNativeWindow()->GetOSNativeWindowHandle() : nullptr;
	}

	auto FEditorToolWindow::SettleClose() -> void
	{
		if (!bClosing) return;
		auto Target = Previous.lock();
		const bool Restore = Window && Window->GetNativeWindow()->IsFocused();
		Close();
		if (Restore && Target && Target->IsVisible() && !Target->IsMinimized()) Target->Focus();
	}

	auto FEditorToolWindow::Close() -> void
	{
		bClosing = false;
		if (!Window) return;
		Window->SetCloseRequestHandler({});
		Window->SetContent({});
		Window->HideWindow();
		Window->RequestDestroyWindow();
		Window.reset();
	}

	auto FEditorHostWindows::Initialize(std::shared_ptr<MWindow> Startup, std::string Title, FIntPoint Size,
		bool bMaximize) -> bool
	{
		auto& App = Mona::FMonaApplication::Get();
		if (!FEditorStyle::Get().Publish({})) return false;
		Primary = std::move(Startup);
		Primary->SetTitle(Title);
		Primary->ReshapeWindow({60, 60}, {static_cast<float>(Size.x), static_cast<float>(Size.y)});
		auto Content = std::make_shared<MLabel>("Loading editor...");
		if (!Primary->SetContent(Content) || !App.AttachNativeSurface(Primary, PrepareEditorSurfaceShaders)) return false;
		App.SetSurfaceStyleSource(Primary, FEditorStyle::Get().GetSource());
		if (bMaximize) Primary->MaximizeWindow();
		return true;
	}

	auto FEditorHostWindows::ResetHandlers() const -> void
	{
		FEditorStyle::Get().Shutdown();
		if (Primary)
		{
			Primary->SetCommandSource({});
			Primary->SetActivationHandler({});
			Primary->SetCloseRequestHandler({});
		}
	}
}
