#include "Workspace/BrowserDock.h"

#include "Framework/Application/SlateApplication.h"
#include "ContentBrowser/ContentBrowserTool.h"
#include "Docking/GlobalTabManager.h"
#include "EditorIcons.h"
#include "EditorToolbar.h"
#include "Logging/LogMacros.h"
#include "Widgets/MControls.h"
#include "Widgets/MIconButton.h"
#include "Widgets/MWidgetDrawer.h"
#include "Widgets/MWindow.h"
#include "Workspace/DockSettings.h"

namespace Durin::MainFrame
{
	auto FBrowserDock::Create(const std::shared_ptr<Dock::FGlobalTabManager>& Session,
		std::shared_ptr<MDrawerArea> Drawers, std::shared_ptr<ContentBrowser::IRetainedBrowser> Browser)
		-> std::shared_ptr<FBrowserDock>
	{
		if (!Session || !Drawers || !Browser) return {};
		auto Dock = std::make_shared<FBrowserDock>();
		Dock->Global = Session;
		Dock->Drawers = std::move(Drawers);
		Dock->Browser = std::move(Browser);
		return Dock->Initialize() ? Dock : nullptr;
	}

	auto FBrowserDock::Initialize() -> bool
	{
		const auto Weak = weak_from_this();
		auto CloseBrowser = [Weak] {
			auto Self = Weak.lock();
			return Self && Self->Drawers->RequestDismiss(Self->Body);
		};
		Body = MNew<MWidgetDrawer>({CloseBrowser});
		auto Header = MNew<MEditorStrip>({.Role = &FMonaStyles::ToolBar});
		Header->AddSlot({.Content = MNew<MEditorIcon>({.Icon = EEditorIcon::Folder}), .Layout = {.Padding = {7, 0, 4, 0}, .Vertical = EMonaAlign::Center}});
		Header->AddSlot({.Content = MNew<MLabel>({.Text = "Content Browser"}), .Placement = FMonaBoxSize::Fill(), .Layout = {.Vertical = EMonaAlign::Center}});
		Header->AddSlot({.Content = MNew<MIconButton>({.Icon = EditorIcon(EEditorIcon::WindowDock), .Name = "Dock in Layout", .OnClick = [Weak] {
			Mona::FSlateApplication::Get().Defer([Weak] {
				if (auto Self = Weak.lock(); Self && Self->IsOpen()) Self->ToggleDock();
			});
		}}), .Layout = {.Padding = {0, 3, 2, 3}}});
		Header->AddSlot({.Content = MNew<MIconButton>({.Icon = EditorIcon(EEditorIcon::Close), .Name = "Close Content Browser", .OnClick = CloseBrowser}), .Layout = {.Padding = {0, 3, 6, 3}}});
		Header->SetCollapsed(TAttribute<bool>::CreateLambda([Weak] {
			auto Self = Weak.lock();
			return !Self || !Self->IsOpen();
		}));
		Body->AddSlot({.Content = Header});
		return Body->AddSlot({.Content = Browser->Content(), .Placement = FMonaBoxSize::Fill()});
	}

	auto FBrowserDock::Content() const -> std::shared_ptr<MWidget> { return Body; }
	auto FBrowserDock::IsOpen() const -> bool { return Drawers->IsOpen(Body); }
	auto FBrowserDock::CanYield() const -> bool { return Browser->CanYield(); }

	auto FBrowserDock::IsDocked() const -> bool
	{
		auto Session = Global.lock();
		return Session && Session->FindLiveTool(BrowserKey);
	}

	auto FBrowserDock::Focus() -> void
	{
		if (auto Window = Mona::FSlateApplication::FindWidgetWindow(Body))
		{
			Window->BringToFront();
			Browser->FocusSearch();
		}
	}

	auto FBrowserDock::Reveal() -> void
	{
		auto Session = Global.lock();
		if (!Session || !CanYield()) return;
		if (Session->FindLiveTool(BrowserKey))
		{
			// Invocation exposes the owning Major and dispatches the foreground callback.
			if (Drawers->DismissDrawer(false)) Session->GetRoot()->InvokeTab(BrowserKey);
		}
		else OpenDrawer();
	}

	auto FBrowserDock::OpenDrawer() -> void
	{
		if (Drawers->OpenDrawer(Body, [Weak = std::weak_ptr(Browser)] {
			auto View = Weak.lock();
			return View && View->CanYield();
		})) Browser->FocusSearch();
	}

	auto FBrowserDock::ToggleDock() -> void
	{
		auto Session = Global.lock();
		if (!Session || !CanYield()) return;
		if (auto Owner = Session->FindLiveTool(BrowserKey))
		{
			Owner->CloseTab(BrowserKey);
			return;
		}
		auto Active = Session->GetActiveChild();
		if (!Active || !Active->GetProfile().FindPanel(BrowserKey)) return;
		const bool FromDrawer = IsOpen();
		auto Previous = FromDrawer ? Body->GetFocusedDescendant() : nullptr;
		if (!Drawers->DismissDrawer(false)) return;
		if (Active->DockTool(BrowserKey, Dock::EDockDirection::Below, .4)) return;
		if (FromDrawer)
		{
			// A late veto can itself make the browser unable to yield.
			OpenDrawer();
			if (Previous && Previous->IsMounted()) Previous->RequestFocus();
		}
		DURIN_WARN("Could not dock the Content Browser.");
	}
}
