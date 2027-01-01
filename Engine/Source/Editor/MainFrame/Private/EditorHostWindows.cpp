#include "EditorHostWindows.h"

#include "Framework/Application/SlateApplication.h"
#include "Editor/EditorWindowPresentation.h"
#include "EditorStyle.h"
#include "Window/GenericWindow.h"
#include "Widgets/MLabel.h"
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
		PendingClose.reset();
		auto Focus = Mona::FSlateApplication::Get().GetFocusedWindow();
		if (!Window)
		{
			auto Panel = MNew<MWindow>({});
			Panel->SetTitle(Title);
			if (!MountEditorWindow(Panel, Body, Desired, Minimum))
			{
				if (OnClosed) OnClosed();
				return false;
			}
			Panel->SetCloseRequestHandler([this] { RequestClose(); });
			Window = std::move(Panel);
		}
		else Window->SetTitle(Title);
		if (Focus != Window->GetNativeWindow()) Previous = Focus;
		Reveal(Window);
		return true;
	}

	auto FEditorToolWindow::RequestClose() -> void
	{
		if (!Window || PendingClose) return;
		PendingClose = std::make_shared<bool>();
		Mona::FSlateApplication::Get().Defer([this, Request = std::weak_ptr(PendingClose)] {
			if (Request.expired()) return;
			const bool Allowed = !CanClose || CanClose();
			if (Request.expired()) return;
			if (!Allowed)
			{
				PendingClose.reset();
				return;
			}
			auto Target = Previous.lock();
			const bool Restore = Window->GetNativeWindow()->IsFocused();
			Close();
			if (OnClosed) OnClosed();
			if (Restore && Target && Target->IsVisible() && !Target->IsMinimized()) Target->Focus();
		});
	}

	auto FEditorToolWindow::Close() -> void
	{
		PendingClose.reset();
		if (!Window) return;
		Window->SetCloseRequestHandler({});
		Window->SetContent({});
		Window->HideWindow();
		Window->RequestDestroyWindow();
		Window.reset();
	}

	auto FEditorHostWindows::Initialize(std::shared_ptr<MWindow> Startup, std::string Title, DEngine& Engine) -> bool
	{
		Settings.Load();
		ApplyDisplaySettings(Settings, &Engine);
		auto& App = Mona::FSlateApplication::Get();
		if (!FEditorStyle::Get().Publish({})) return false;
		Primary = std::move(Startup);
		Primary->SetTitle(Title);
		Primary->ReshapeWindow({60, 60}, {static_cast<float>(Settings.GetWindowWidth()), static_cast<float>(Settings.GetWindowHeight())});
		auto Content = MNew<MLabel>({.Text = "Loading editor..."});
		if (!Primary->SetContent(Content) || !App.AttachNativeSurface(Primary)) return false;
		App.SetAppStyleSource(FEditorStyle::Get().GetSource());
		if (!App.SetSurfaceStyleSource(Primary, App.GetAppStyleSource())) return false;
		if (Settings.IsWindowMaximized()) Primary->MaximizeWindow();
		Primary->SetMaximizedChangedHandler([this](bool Maximized) {
			if (!Primary->IsMinimized() && Settings.SetWindowMaximized(Maximized)) RequestPlacementSave();
		});
		Primary->SetGeometryChangedHandler([this] {
			if (Primary->IsMinimized() || Primary->IsMaximized()) return;
			const auto Size = Primary->GetWindowSize();
			if (Settings.SetWindowSize(static_cast<int32>(Size.x), static_cast<int32>(Size.y))) RequestPlacementSave();
		});
		ApplyAppearanceSettings(Settings);
		return true;
	}

	auto FEditorHostWindows::RequestPlacementSave() -> void
	{
		auto& App = Mona::FSlateApplication::Get();
		App.CancelDeferred(PendingPlacementSave);
		PendingPlacementSave = App.DeferAfter(std::chrono::milliseconds(500), [this] {
			PendingPlacementSave.Reset();
			Settings.Save();
		});
	}

	auto FEditorHostWindows::Shutdown() -> void
	{
		if (Mona::FSlateApplication::IsInitialized()) Mona::FSlateApplication::Get().SetAppStyleSource({});
		FEditorStyle::Get().Shutdown();
		if (Primary)
		{
			Primary->SetGeometryChangedHandler({});
			Primary->SetMaximizedChangedHandler({});
			if (PendingPlacementSave.IsValid())
			{
				if (Mona::FSlateApplication::IsInitialized()) Mona::FSlateApplication::Get().CancelDeferred(PendingPlacementSave);
				PendingPlacementSave.Reset();
				Settings.Save();
			}
			Primary->SetCommandSource({});
			Primary->SetActivationHandler({});
			Primary->SetCloseRequestHandler({});
		}
	}
}
