#include "Workspace/WorkspaceShell.h"

#include "Window/GenericWindow.h"
#include "Application/MonaApplication.h"
#include "Panels/MConsole.h"
#include "Panels/MActivityHistory.h"
#include "Docking/MDockingArea.h"
#include "ContentBrowser/ContentBrowserTool.h"
#include "EditorIcons.h"
#include "EditorToolbar.h"
#include "Styling/MonaBrush.h"
#include "Styling/MonaStyle.h"
#include "Editor/EditorEngine.h"
#include "Notifications/Notification.h"
#include "Misc/Paths.h"
#include "Workspace/DockSettings.h"
#include "Workspace/LevelDockProfile.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Toolkits/AssetEditorToolkit.h"
#include "Widgets/MControls.h"
#include "Widgets/MIconButton.h"
#include "Widgets/MonaAttribute.h"
#include "Widgets/MWindow.h"
#include "Widgets/MWidgetDrawer.h"
#include "Widgets/StatusBar.h"
#include "Toolkits/ToolkitHost.h"

namespace Durin::MainFrame
{
	namespace
	{
		const Dock::FKey BrowserKey{"Host", "Content Browser"};
		const Dock::FKey LevelKey{"Host", LevelEditor::LevelRootKey};

		auto InsetWorkspace(const std::shared_ptr<MWidget>& Content) -> std::shared_ptr<MWidget>
		{
			auto Frame = std::make_shared<MEditorStrip>(&FMonaStyles::MenuBar);
			Frame->AddChild(Content, FMonaBoxSize::Fill(), {.Padding = {5, 0, 5, 5}});
			return Frame;
		}

		class MLevelTabIcon final : public TMonaStyled<MImage, &FMonaStyles::InfoMark>
		{
		public:
			MLevelTabIcon() { InitializeStyle({}); }
		private:
			auto ApplyStyle(const FMonaBrush& Style) -> void override
			{
				SetBrush(EditorIcon(EEditorIcon::Level, Style.Tint));
			}
		};
	}

	FWorkspaceShell::~FWorkspaceShell()
	{
		if (auto Session = Workspace.lock()) Session->SetPanelOpener({});
		if (HostTabs) HostTabs->Unmount();
		if (LevelTabs) LevelTabs->Unmount();
		ConsoleWindow.Close();
		if (Frame && Frame->IsMounted())
		{
			Windows.Primary->SetActivationHandler({});
			Windows.Primary->SetContent({});
			if (Windows.Primary->IsRetainedSurface())
				Mona::FMonaApplication::Get().SetSurfaceDefaultFocus(Windows.Primary, {});
		}
	}

	auto FWorkspaceShell::Activate() const -> bool
	{
		auto Owner = Toolkit.lock();
		auto* Editors = Owner ? Owner->GetAssetEditorSubsystem() : nullptr;
		return Editors && Editors->ActivateAssetToolkit(*Owner);
	}

	auto FWorkspaceShell::Mount(std::shared_ptr<ContentBrowser::IRetainedBrowser> InBrowser, const std::shared_ptr<FAssetEditorToolkit>& Owner) -> bool
	{
		auto Session = std::dynamic_pointer_cast<IRetainedWorkspace>(Owner);
		if (!Session || !InBrowser || !Owner->IsEditorOpen() || HostTabs) return false;
		const auto Env = Dock::GetEnvironment(*Windows.Primary);
		const FFilePath Directory = FPaths::LaunchConfigsDir() + "MonaWorkspace";
		HostTabs = LoadDockLayout(Directory / "HostBrowser.dock", MakeHostDockProfile(), Env);
		LevelTabs = LoadDockLayout(Directory / "Level.dock", LevelEditor::MakeDockProfile(), Env);
		Toolkit = Owner;
		Workspace = Session;
		const auto Weak = weak_from_this();
		const auto& Profile = LevelTabs->GetProfile();
		for (const auto& Panel : Profile.Panels)
		{
			Providers.push_back(Spawners.Register(Profile.Scope, Panel, [Weak](const Dock::FKey& Key) -> std::shared_ptr<MWidget> {
				auto Shell = Weak.lock();
				if (!Shell) return {};
				auto Provider = Shell->Workspace.lock();
				return Provider ? Provider->PanelContent(Key) : nullptr;
			}));
		}

		auto BeginEdit = [WeakSession = Workspace](bool Detaching) -> Dock::FTabManager::FGuard {
			if (auto Live = WeakSession.lock()) return Live->BeginLayoutEdit(Detaching);
			return {};
		};
		if (!LevelTabs->Mount({
			.Resolve = [this](const Dock::FKey& Key) { return Spawners.GetOrSpawn(Key); },
			.ParentWindow = Windows.Primary,
			.DecorateWindow = [this](const auto& Area) { return DecorateLevelWindow(Area); },
			.BeginEdit = BeginEdit,
			.OnTabForegrounded = [Weak](const Dock::FKey& Key) {
				if (auto Self = Weak.lock())
				{
					Self->Preferred = Key;
					if (!Self->HasDialog()) Self->Focus(Key);
				}
			}
		}, Preferred)) return false;
		Browser = std::move(InBrowser);
		auto Content = BuildAreaContent(LevelTabs->GetPrimaryArea());
		LevelBody = Content.Level;
		auto CloseBrowser = [Weak] {
			auto Self = Weak.lock();
			return Self && Self->Drawers->RequestDismiss(Self->BrowserBody);
		};
		BrowserBody = std::make_shared<MWidgetDrawer>(CloseBrowser);
		auto Header = std::make_shared<MEditorStrip>(&FMonaStyles::ToolBar);
		Header->AddChild(std::make_shared<MEditorIcon>(EEditorIcon::Folder), {}, {.Padding = {7, 0, 4, 0}, .Vertical = EMonaAlign::Center});
		Header->AddChild(std::make_shared<MLabel>("Content Browser"), FMonaBoxSize::Fill(), {.Vertical = EMonaAlign::Center});
		Header->AddChild(MIconButton::Create(EditorIcon(EEditorIcon::WindowDock), "Dock in Layout", [Weak] {
			Mona::FMonaApplication::Get().Defer([Weak] {
				if (auto Self = Weak.lock(); Self && Self->ShowsBrowserDrawer()) Self->ToggleBrowserDock();
			});
		}), {}, {.Padding = {0, 3, 2, 3}});
		Header->AddChild(MIconButton::Create(EditorIcon(EEditorIcon::Close), "Close Content Browser", CloseBrowser),
			{}, {.Padding = {0, 3, 6, 3}});
		Header->SetCollapsed(TAttribute<bool>::CreateLambda([Weak] {
			auto Self = Weak.lock();
			return !Self || !Self->ShowsBrowserDrawer();
		}));
		BrowserBody->AddChild(Header);
		if (!BrowserBody->AddChild(Browser->Content(), FMonaBoxSize::Fill())) return false;
		if (!HostTabs->Mount({
			.Resolve = [this](const Dock::FKey& Key) { return Key == BrowserKey ? BrowserBody : LevelBody; },
			.MakeTabContent = [this](const Dock::FKey& Key) { return MakeHostTabContent(Key); },
			.bDocumentTabs = true,
			.BeginEdit = BeginEdit,
			.OnTabForegrounded = [Weak](const Dock::FKey& Key) {
				if (auto Self = Weak.lock())
				{
					if (Key == LevelKey) Self->Activate();
					else Self->RevealBrowser();
				}
			},
			.OnTabClosed = [Weak](const Dock::FKey& Key) {
				if (auto Self = Weak.lock(); Self && Key == BrowserKey)
					Self->Focus(Self->Preferred);
			}
		})) return false;
		auto Overlay = std::make_shared<MOverlay>();
		Overlay->AddChild(InsetWorkspace(HostTabs->GetPrimaryArea()));
		if (Toasts)
		{
			auto Stack = std::make_shared<MSizeBox>();
			Stack->SetConstraints({.Override = 420.f}, {});
			Stack->SetContent(Toasts);
			Overlay->AddChild(Stack, 2, {.Padding = {12, 12, 12, 12}, .Horizontal = EMonaAlign::End, .Vertical = EMonaAlign::End});
		}
		auto Primary = Windows.Primary;
		auto Body = std::make_shared<MVerticalBox>();
		Body->AddChild(Content.MenuBar);
		auto ToolkitHost = Owner->GetToolkitHost();
		if (!ToolkitHost) return false;
		auto StatusBar = MStatusBar::Create(ToolkitHost->GetStatusBarSource(), Owner->GetHistoryCommands().Actions);
		Drawers = MDrawerArea::Create(Overlay, StatusBar);
		Body->AddChild(Drawers, FMonaBoxSize::Fill());
		Frame = Body;
		Modal = std::make_shared<MModalLayer>();
		auto Root = std::make_shared<MOverlay>();
		Root->AddChild(Frame);
		Root->AddChild(Modal, 1);
		if (!Primary->SetContent(Root)) return false;
		Primary->SetActivationHandler([Weak] {
			auto Self = Weak.lock();
			return Self && Self->Activate();
		});
		Session->SetPanelOpener([Weak](std::string_view Panel) {
			if (auto Self = Weak.lock()) Self->Open(Panel);
		});
		Mona::FMonaApplication::Get().SetSurfaceDefaultFocus(Primary, FileMenu);
		return true;
	}

	auto FWorkspaceShell::ShowsBrowserDrawer() const -> bool
	{
		return Drawers && Drawers->IsOpen(BrowserBody);
	}

	auto FWorkspaceShell::ShowsConsoleDrawer() const -> bool
	{
		return Drawers && Drawers->IsOpen(ConsoleBody);
	}

	auto FWorkspaceShell::IsBrowserDocked() const -> bool
	{
		const auto* Area = HostTabs->FindArea(BrowserKey);
		return Area && Area->IsVisible(BrowserKey);
	}

	auto FWorkspaceShell::MakeHostTabContent(const Dock::FKey& Key) -> std::shared_ptr<MWidget>
	{
		if (Key != LevelKey) return {};
		auto Row = std::make_shared<MHorizontalBox>();
		Row->AddChild(std::make_shared<MLevelTabIcon>(), {},
			{.Padding = {2, 0, 2, 0}, .Vertical = EMonaAlign::Center});
		auto Label = std::make_shared<MEllipsisLabel>(TAttribute<std::string>::CreateLambda([Weak = Toolkit] {
			auto Owner = Weak.lock();
			return Owner ? Owner->GetEditorDisplayName() : std::string{};
		}));
		Row->AddChild(Label, FMonaBoxSize::Fill(), {.Vertical = EMonaAlign::Center});
		auto Title = std::make_shared<MSizeBox>();
		Title->SetConstraints({.Limits = {.Max = 240.f}}, {});
		Title->SetContent(Row);
		return Title;
	}

	auto FWorkspaceShell::InitializeTools(std::shared_ptr<MConsole> InConsole, DEditorEngine& Editor) -> void
	{
		Console = std::move(InConsole);
		ConsoleBody = std::make_shared<MWidgetDrawer>([Weak = weak_from_this()] {
			auto Self = Weak.lock();
			if (!Self) return false;
			if (!Self->ConsoleWindow.IsOpen()) return Self->Drawers->RequestDismiss(Self->ConsoleBody);
			Self->ConsoleWindow.RequestClose();
			return true;
		});
		ConsoleBody->AddChild(Console, FMonaBoxSize::Fill());
		Toasts = MActivityToasts::Create(Editor);
	}

	auto FWorkspaceShell::ToggleBrowserDrawer() -> void
	{
		if (ShowsBrowserDrawer()) Drawers->DismissDrawer();
		else RevealBrowser();
	}

	auto FWorkspaceShell::RevealBrowser() -> void
	{
		if (IsBrowserDocked())
		{
			if (!Drawers->DismissDrawer(false)) return;
			if (Windows.Primary->IsMinimized()) Windows.Primary->RestoreWindow();
			auto Native = Windows.Primary->GetNativeWindow();
			if (!Native->IsFocused()) Native->Focus();
		}
		else if (!Drawers->OpenDrawer(BrowserBody, [Weak = std::weak_ptr(Browser)] {
			auto View = Weak.lock();
			return View && View->CanYield();
		})) return;
		Browser->FocusSearch();
	}

	auto FWorkspaceShell::ToggleBrowserDock() -> void
	{
		if (!Browser->CanYield()) return;
		if (IsBrowserDocked())
		{
			HostTabs->CloseTab(BrowserKey);
			return;
		}
		const bool FromDrawer = ShowsBrowserDrawer();
		if (!Drawers->DismissDrawer(false)) return;
		if (!HostTabs->PlaceNode(BrowserKey, LevelKey, Dock::EDockDirection::Below, .4))
		{
			if (FromDrawer) RevealBrowser();
			DURIN_WARN("Could not dock the Content Browser.");
		}
	}

	auto FWorkspaceShell::ToggleConsoleDrawer() -> void
	{
		if (ConsoleWindow.IsOpen()) OpenConsoleWindow();
		else if (ShowsConsoleDrawer()) Drawers->DismissDrawer();
		else if (Drawers->OpenDrawer(ConsoleBody)) Console->FocusInput();
	}

	auto FWorkspaceShell::OpenConsoleWindow() -> void
	{
		if (!Drawers->DismissDrawer(false)) return;
		if (ConsoleWindow.Open("Durin - Console", ConsoleBody)) Console->FocusInput();
		else if (GEditor) GEditor->GetNotificationManager().Post({.Type = ENotificationType::Warning, .Message = "Could not open Console."});
	}

	auto FWorkspaceShell::ResetHostLayout() -> void
	{
		if (!HostTabs->ResetLayout()) DURIN_WARN("Could not reset the host dock layout.");
	}

	auto FWorkspaceShell::ResetLevel() -> void
	{
		Mona::FMonaApplication::Get().Defer([Weak = weak_from_this()] {
			if (auto Self = Weak.lock()) Self->LevelTabs->ResetLayout();
		});
	}

	auto FWorkspaceShell::Open(std::string_view Panel) -> void
	{
		const Dock::FKey Key{LevelTabs->GetProfile().Scope, std::string(Panel)};
		Mona::FMonaApplication::Get().Defer([Weak = weak_from_this(), Key] {
			auto Self = Weak.lock();
			if (!Self) return;
			auto& Tabs = *Self->LevelTabs;
			if (auto Target = LevelEditor::FindDockTarget(Tabs, Key)) Tabs.OpenTab(Key, *Target);
			else Tabs.FloatTab(Key);
		});
	}

	auto FWorkspaceShell::DecorateLevelWindow(const std::shared_ptr<MDockingArea>& Area) -> std::shared_ptr<MWidget>
	{
		auto Window = Area->GetManagedWindow();
		Window->SetTitle(TAttribute<std::string>::CreateLambda([View = std::weak_ptr(Area)] {
			auto Live = View.lock();
			return Live && Live->HasSingleStack() ? "Durin - " + Live->GetFirstForegroundTab()->Panel : "Durin - Level";
		}));
		const auto Weak = weak_from_this();
		Window->SetActivationHandler([Weak] {
			auto Self = Weak.lock();
			return Self && Self->Activate();
		});
		Window->SetCommandSource([Weak] {
			auto Self = Weak.lock();
			return Self ? Self->Windows.Primary->GetCommandList() : nullptr;
		});
		auto Content = BuildAreaContent(Area);
		auto Body = std::make_shared<MVerticalBox>();
		Body->AddChild(Content.MenuBar);
		Body->AddChild(InsetWorkspace(Content.Level), FMonaBoxSize::Fill());
		return Body;
	}

	auto FWorkspaceShell::Focus(const Dock::FKey& Key) -> void
	{
		auto* Area = LevelTabs->FindArea(Key);
		if (!Area || !Area->IsVisible(Key)) return;
		auto Window = Area->GetManagedWindow();
		if (!Window) Window = Windows.Primary;
		if (Window->IsMinimized()) Window->RestoreWindow();
		if (!Window->GetNativeWindow()->IsFocused()) Window->GetNativeWindow()->Focus();
		if (auto Session = Workspace.lock(); Session && Area->Focus(Key)) Session->FocusPanel(Key.Panel);
	}

	auto FWorkspaceShell::Tick(float DeltaSeconds) -> void
	{
		// Outside clicks dismiss the layer before the next toolkit update.
		if (Dialog && Modal->IsCollapsed()) Dialog->bCancelled = true;
		auto Owner = Toolkit.lock();
		if (Owner && Owner->IsEditorOpen()) Owner->Tick(DeltaSeconds);
		auto Session = Workspace.lock();
		auto Next = Session ? Session->GetDialog() : nullptr;
		if (Next != Dialog)
		{
			if (Dialog && !Modal->IsCollapsed()) Modal->Close();
			Dialog = std::move(Next);
			if (Dialog)
			{
				auto Previous = Frame->GetFocusedDescendant();
				Modal->Open(Dialog->Content, Dialog->InitialFocus, Frame, Previous ? Previous : FileMenu);
			}
			Mona::FMonaApplication::Get().SetSurfaceDefaultFocus(Windows.Primary, Dialog ? Dialog->InitialFocus : FileMenu);
			if (Dialog) Windows.Primary->GetNativeWindow()->Focus();
		}
	}
}
