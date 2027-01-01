#include "Workspace/WorkspaceShell.h"
#include "Styling/MonaCoreStyle.h"

#include "Window/GenericWindow.h"
#include "Framework/Application/SlateApplication.h"
#include "Panels/MConsole.h"
#include "Panels/MActivityHistory.h"
#include "Docking/MDockingArea.h"
#include "Workspace/BrowserDock.h"
#include "EditorIcons.h"
#include "EditorToolbar.h"
#include "Styling/MonaBrush.h"
#include "Editor/EditorEngine.h"
#include "Notifications/Notification.h"
#include "Misc/Paths.h"
#include "Workspace/DockSettings.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Toolkits/AssetEditorToolkit.h"
#include "Widgets/MLabel.h"
#include "Widgets/MModalLayer.h"
#include "Widgets/MonaAttribute.h"
#include "Widgets/MWindow.h"
#include "Widgets/MWidgetDrawer.h"
#include "Widgets/StatusBar.h"
#include "Toolkits/ToolkitHost.h"

namespace Durin::MainFrame
{
	namespace
	{
		auto InsetWorkspace(const std::shared_ptr<MWidget>& Content, float BottomInset) -> std::shared_ptr<MWidget>
		{
			auto Frame = MNew<MEditorStrip>({.Role = "MenuBar"});
			Frame->AddSlot({.Content = Content, .Placement = FMonaBoxSize::Fill(), .Layout = {.Padding = {5, 0, 5, BottomInset}}});
			return Frame;
		}

		class MLevelTabIcon final : public MImage
		{
		public:
			MLevelTabIcon() { OnStyleChanged(); }
		private:
			auto ApplyStyle(const FMonaBrush& Style) -> void
			{
				SetBrush(EditorIcon(EEditorIcon::Level, Style.Tint));
			}

		protected:
			auto OnStyleChanged() -> void override
			{
				ApplyStyle(MonaCoreStyle::Resolve(GetStyleSet()).GetWidgetStyle<FMonaBrush>("InfoMark"));
			}
		};
	}

	FWorkspaceShell::~FWorkspaceShell()
	{
		if (auto Session = Workspace.lock()) Session->SetPanelOpener({});
		GlobalTabs.reset();
		ConsoleWindow.Close();
		if (Frame && Frame->IsMounted())
		{
			Windows.Primary->SetActivationHandler({});
			Windows.Primary->SetContent({});
			if (Windows.Primary->IsRetainedSurface())
				Mona::FSlateApplication::Get().SetSurfaceDefaultFocus(Windows.Primary, {});
		}
	}

	auto FWorkspaceShell::LevelTabs() const -> std::shared_ptr<Dock::FTabManager>
	{
		return GlobalTabs->FindChild(LevelKey);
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
		if (!Session || !InBrowser || !Owner->IsEditorOpen() || GlobalTabs) return false;
		const auto Env = Dock::GetEnvironment(*Windows.Primary);
		const FFilePath Directory = FPaths::LaunchConfigsDir() + "MonaWorkspace";
		auto Host = std::make_shared<Dock::FTabManager>(MakeHostDockProfile(), Env);
		GlobalTabs = Dock::FGlobalTabManager::Create(Host, Windows.Primary);
		auto Level = std::make_shared<Dock::FTabManager>(MakeLevelDockProfile(), Env);
		if (!GlobalTabs || !GlobalTabs->BindChild(LevelKey, Level)) return false;
		Toolkit = Owner;
		Workspace = Session;
		auto Overlay = MNew<MOverlay>({});
		auto ToolkitHost = Owner->GetToolkitHost();
		if (!ToolkitHost) return false;
		auto StatusBar = MNew<MStatusBar>({ToolkitHost->GetStatusBarSource(), Owner->GetHistoryCommands().Actions});
		Drawers = MNew<MDrawerArea>({Overlay, StatusBar});
		Browser = FBrowserDock::Create(GlobalTabs, Drawers, std::move(InBrowser));
		if (!Browser) return false;
		const auto Weak = weak_from_this();
		for (const auto& Panel : Host->GetProfile().Panels)
			Providers.push_back(Host->RegisterSpawner(Panel, [Weak](const Dock::FKey& Key) -> std::shared_ptr<MWidget> {
				auto Self = Weak.lock();
				if (!Self) return {};
				return Key == BrowserKey ? Self->Browser->Content() : Self->LevelBody;
			}));
		for (const auto& Panel : Level->GetProfile().Panels)
		{
			if (Panel.Role == Dock::ETabRole::Nomad) continue;
			Providers.push_back(Level->RegisterSpawner(Panel, [WeakSession = Workspace](const Dock::FKey& Key) {
				auto Provider = WeakSession.lock();
				return Provider ? Provider->PanelContent(Key) : nullptr;
			}));
		}
		if (std::ranges::contains(Providers, nullptr) || !LoadDockWorkspace(Directory, *GlobalTabs, Env)) return false;

		Dock::FTabManager::FMountArgs Args{
			.DecorateWindow = [this](const auto& Area) { return DecorateFloatingWindow(Area); },
			.BeginEdit = [Weak](bool Detaching) -> Dock::FTabManager::FGuard {
				auto Self = Weak.lock();
				auto Live = Self ? Self->Workspace.lock() : nullptr;
				if (!Live || !Self->Browser->CanYield()) return {};
				auto Edit = Live->BeginLayoutEdit(Detaching);
				if (!Edit) return {};
				return [Weak, Edit] {
					auto Shell = Weak.lock();
					return Shell && Shell->Browser->CanYield() && Edit();
				};
			},
			.OnTabForegrounded = [Weak](const Dock::FKey& Key) {
				auto Self = Weak.lock();
				if (!Self || Self->HasDialog()) return;
				if (Key == BrowserKey) return Self->Browser->Focus();
				if (Key != LevelKey) Self->Preferred = Key;
				Self->Focus(Self->Preferred);
			},
			.OnTabClosed = [Weak](const Dock::FKey& Key) {
				if (auto Self = Weak.lock(); Self && Key == BrowserKey) Self->Focus(Self->Preferred);
			}
		};
		if (!Level->Mount(Args)) return false;
		auto Content = BuildPrimaryContent();
		LevelBody = Content.Level;
		Args.MakeTabContent = [this](const Dock::FKey& Key) { return MakeHostTabContent(Key); };
		Args.bDocumentTabs = true;
		if (!Host->Mount(std::move(Args))) return false;
		Overlay->AddSlot({.Content = InsetWorkspace(Host->GetPrimaryArea(), 0)});
		if (Toasts)
		{
			auto Stack = MNew<MSizeBox>({.Width = {.Override = 420}, .Content = Toasts});
			Overlay->AddSlot({.Content = Stack, .Placement = 2, .Layout = {.Padding = {12, 12, 12, 12}, .Horizontal = EMonaAlign::End, .Vertical = EMonaAlign::End}});
		}
		auto Primary = Windows.Primary;
		auto Body = MNew<MVerticalBox>({});
		Body->AddSlot({.Content = Content.MenuBar});
		Body->AddSlot({.Content = Drawers, .Placement = FMonaBoxSize::Fill()});
		Frame = Body;
		Modal = MNew<MModalLayer>({});
		auto Root = MNew<MOverlay>({});
		Root->AddSlot({.Content = Frame});
		Root->AddSlot({.Content = Modal, .Placement = 1});
		if (!Primary->SetContent(Root)) return false;
		Primary->SetActivationHandler([Weak] {
			auto Self = Weak.lock();
			return Self && Self->Activate();
		});
		Session->SetPanelOpener([Weak](std::string_view Panel) {
			if (auto Self = Weak.lock()) Self->Open({Self->LevelTabs()->GetProfile().Scope, std::string(Panel)});
		});
		Mona::FSlateApplication::Get().SetSurfaceDefaultFocus(Primary, FileMenu);
		return true;
	}

	auto FWorkspaceShell::ShowsBrowserDrawer() const -> bool
	{
		return Browser && Browser->IsOpen();
	}

	auto FWorkspaceShell::ShowsConsoleDrawer() const -> bool
	{
		return Drawers && Drawers->IsOpen(ConsoleBody);
	}

	auto FWorkspaceShell::IsBrowserDocked() const -> bool
	{
		return Browser && Browser->IsDocked();
	}

	auto FWorkspaceShell::MakeHostTabContent(const Dock::FKey& Key) -> std::shared_ptr<MWidget>
	{
		if (Key != LevelKey) return {};
		auto Row = MNew<MHorizontalBox>({});
		Row->AddSlot({.Content = std::make_shared<MLevelTabIcon>(),
			.Layout = {.Padding = {2, 0, 2, 0}, .Vertical = EMonaAlign::Center}});
		auto Label = MNew<MEllipsisLabel>({.Text = TAttribute<std::string>::CreateLambda([Weak = Toolkit] {
			auto Owner = Weak.lock();
			return Owner ? Owner->GetEditorDisplayName() : std::string{};
		})});
		Row->AddSlot({.Content = Label, .Placement = FMonaBoxSize::Fill(), .Layout = {.Vertical = EMonaAlign::Center}});
		auto Title = MNew<MSizeBox>({.Width = {.Limits = {.Max = 240}}, .Content = Row});
		return Title;
	}

	auto FWorkspaceShell::InitializeTools(std::shared_ptr<MConsole> InConsole, DEditorEngine& Editor) -> void
	{
		Console = std::move(InConsole);
		ConsoleBody = MNew<MWidgetDrawer>({[Weak = weak_from_this()] {
			auto Self = Weak.lock();
			if (!Self) return false;
			if (!Self->ConsoleWindow.IsOpen()) return Self->Drawers->RequestDismiss(Self->ConsoleBody);
			Self->ConsoleWindow.RequestClose();
			return true;
		}});
		ConsoleBody->AddSlot({.Content = Console, .Placement = FMonaBoxSize::Fill()});
		Toasts = MNew<MActivityToasts>({Editor});
	}

	auto FWorkspaceShell::ToggleBrowserDrawer() -> void
	{
		if (ShowsBrowserDrawer()) Drawers->DismissDrawer();
		else RevealBrowser();
	}

	auto FWorkspaceShell::RevealBrowser() -> void { Browser->Reveal(); }
	auto FWorkspaceShell::ToggleBrowserDock() -> void { Browser->ToggleDock(); }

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
		if (!GlobalTabs->GetRoot()->ResetLayout()) DURIN_WARN("Could not reset the host dock layout.");
	}

	auto FWorkspaceShell::ResetLevel() -> void
	{
		Mona::FSlateApplication::Get().Defer([Weak = weak_from_this()] {
			if (auto Self = Weak.lock()) Self->LevelTabs()->ResetLayout();
		});
	}

	auto FWorkspaceShell::Open(Dock::FKey Key) -> void
	{
		auto Current = LevelTabs()->CaptureProvider(Key);
		Mona::FSlateApplication::Get().Defer([Weak = weak_from_this(), Key = std::move(Key), Current] {
			if (auto Self = Weak.lock(); Self && Current && Current()) Self->LevelTabs()->InvokeTab(Key);
		});
	}

	auto FWorkspaceShell::DecorateFloatingWindow(const std::shared_ptr<MDockingArea>& Area) -> std::shared_ptr<MWidget>
	{
		auto Window = Area->GetManagedWindow();
		Window->SetTitle(TAttribute<std::string>::CreateLambda([View = std::weak_ptr(Area)] {
			auto Live = View.lock();
			return Live && Live->HasSingleStack() ? "Durin - " + Live->GetFirstForegroundTab()->Panel : "Durin";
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
		return InsetWorkspace(Area, 5);
	}

	auto FWorkspaceShell::Focus(Dock::FKey Key) -> void
	{
		auto Level = LevelTabs();
		auto* Area = Level->FindArea(Key);
		if (!Area || !Area->IsVisible(Key))
		{
			// Restore may have selected a different panel or closed the preferred one.
			Area = Level->GetPrimaryArea().get();
			const auto* First = Area ? Area->GetFirstForegroundTab() : nullptr;
			if (!First) return;
			Key = *First;
			if (Key == BrowserKey) return Browser->Focus();
		}
		auto Window = Level->WindowFor(Key);
		if (!Window) return;
		Window->BringToFront();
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
			Mona::FSlateApplication::Get().SetSurfaceDefaultFocus(Windows.Primary, Dialog ? Dialog->InitialFocus : FileMenu);
			if (Dialog) Windows.Primary->GetNativeWindow()->Focus();
		}
	}
}
