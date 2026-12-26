#include "EditorHostWindows.h"

#include "Application/MonaApplication.h"
#include "Editor/EditorWindowPresentation.h"
#include "MonaImGui.h"
#include "Rendering/MonaRenderer.h"
#include "EditorStyle.h"
#include "Viewport/ViewportClosePolicy.h"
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

	auto FEditorHostWindows::Initialize(std::shared_ptr<MWindow> Startup, std::string Title, FIntPoint Size,
		bool bMaximize) -> bool
	{
		auto& App = Mona::FMonaApplication::Get();
		if (!FEditorStyle::Get().Publish({})) return false;
		Primary = std::move(Startup);
		Tools = UseRetainedEditorRoot() ? std::make_shared<MWindow>() : Primary;
		Tools->SetTitle(Tools == Primary ? Title : Title + " - Editor Tools");
		Tools->ReshapeWindow({100, 100}, {static_cast<float>(Size.x), static_cast<float>(Size.y)});
		if (Tools != Primary)
		{
			Tools->SetWindowDecorationMode(EWindowDecorationMode::CustomTitleBar);
			if (!App.AddWindow(Tools, false)) return false;
			Primary->AddChildWindow(Tools);

			Primary->SetTitle(Title);
			Primary->ReshapeWindow({60, 60}, {static_cast<float>(Size.x), static_cast<float>(Size.y)});
			auto Content = std::make_shared<MVerticalBox>();
			Content->AddChild(std::make_shared<MLabel>(Title));
			auto Open = MButton::Create("Show Editor Tools", [Weak = std::weak_ptr<MWindow>(Tools)] {
				if (auto Window = Weak.lock()) Reveal(Window);
			});
			Content->AddChild(Open);
			if (!Primary->SetContent(Content) || !App.AttachNativeSurface(Primary, PrepareEditorSurfaceShaders)) return false;
			App.SetSurfaceStyleSource(Primary, FEditorStyle::Get().GetSource());
			StartupContent = Content;
			App.SetSurfaceDefaultFocus(Primary, Open);
		}
		if (bMaximize)
		{
			if (Primary != Tools) Primary->MaximizeWindow();
			Tools->MaximizeWindow();
		}
		if (!App.GetRenderer()->CreateViewport(Tools)) return false;
		MonaImGui::BindMainViewportToWindow(Tools);
		return MonaImGui::GetWindowForViewport(ImGui::GetMainViewport()->ID) == Tools;
	}

	auto FEditorHostWindows::Show() const -> void
	{
		if (Primary != Tools) Primary->ShowWindow();
		Tools->ShowWindow();
	}

	auto FEditorHostWindows::SetToolsDrawCallback(std::function<void()> Draw) -> bool
	{
		DrawTools = std::move(Draw);
		return Tools->SetImmediateDrawCallback(DrawTools);
	}

	auto FEditorHostWindows::HideTools() const -> void
	{
		if (Tools == Primary) return;
		Tools->SetImmediateDrawCallback({});
		Tools->HideWindow();
	}

	auto FEditorHostWindows::RevealTools() const -> void
	{
		if (Tools == Primary) return;
		if (!Tools->GetNativeWindow()->IsVisible() && !Tools->SetImmediateDrawCallback(DrawTools))
		{
			DURIN_ERROR("Cannot restore Editor Tools presentation.");
			return;
		}
		Reveal(Tools);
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
		if (Tools)
		{
			Tools->SetCloseRequestHandler({});
			Tools->SetImmediateDrawCallback({});
		}
	}
}
