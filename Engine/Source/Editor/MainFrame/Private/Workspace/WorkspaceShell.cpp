#include "Workspace/WorkspaceShell.h"

#include "Application/MonaApplication.h"
#include "Panels/MConsole.h"
#include "Panels/MActivityHistory.h"
#include "Docking/MDockingArea.h"
#include "ContentBrowser/ContentBrowserTool.h"
#include "EditorStyle.h"
#include "EditorIcons.h"
#include "EditorToolbar.h"
#include "Styling/MonaBrush.h"
#include "Styling/MonaStyle.h"
#include "Editor/EditorEngine.h"
#include "Notifications/Notification.h"
#include "Editor/EditorWindowPresentation.h"
#include "Workspace/LevelDockProfile.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Toolkits/AssetEditorToolkit.h"
#include "Widgets/MControls.h"
#include "Widgets/MonaAttribute.h"
#include "Widgets/MWindow.h"
#include "Widgets/MWidgetDrawer.h"
#include "Widgets/StatusBar.h"
#include "Toolkits/ToolkitHost.h"

namespace Durin::MainFrame
{
	FWorkspaceShell::~FWorkspaceShell()
	{
		if (auto Session = Workspace.lock()) Session->SetPanelOpener({});
		ConsoleWindow.Close();
		for (const auto& Area : Areas) Retire(Area.Window);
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

	auto FWorkspaceShell::Mount(Dock::FTabManager& Host, std::shared_ptr<ContentBrowser::IRetainedBrowser> InBrowser, const std::shared_ptr<FAssetEditorToolkit>& Owner, const Dock::FEnvironment& Env) -> bool
	{
		auto Session = std::dynamic_pointer_cast<IRetainedWorkspace>(Owner);
		if (!Session || !InBrowser || !Owner->IsEditorOpen() || HostDock) return false;
		for (const auto& Display : Env.Displays)
			DURIN_INFO("Workspace display {} logical {} x {} scale {}.", Display.Id, Display.Width, Display.Height, Display.Scale);
		Toolkit = Owner;
		Workspace = Session;
		const auto Weak = weak_from_this();
		const auto& Profile = Level.GetProfile();
		for (const auto& Panel : Profile.Panels)
		{
			Providers.push_back(Spawners.Register(Profile.Scope, Panel, [Weak](const Dock::FKey& Key) -> std::shared_ptr<MWidget> {
				auto Shell = Weak.lock();
				if (!Shell) return {};
				auto Provider = Shell->Workspace.lock();
				return Provider ? Provider->PanelContent(Key) : nullptr;
			}));
		}

		LastExtent = Windows.Primary->GetWindowGeometryInScreen().GetLogicalSize();
		if (!Level.SelectForStartup(Preferred) || !PresentAreas(Level.GetLayout(), Env, LastExtent, Preferred, {}))
			return false;
		HostTabs = &Host;
		Browser = std::move(InBrowser);
		auto Content = BuildAreaContent(Env, Areas.front());
		LevelBody = Content.Level;
		HostDock = CreateHostArea();
		auto Overlay = std::make_shared<MOverlay>();
		Overlay->AddChild(HostDock);
		BrowserBody = std::make_shared<MWidgetDrawer>([Weak] {
			auto Self = Weak.lock();
			if (!Self || !Self->DrawerArea || Self->Browser->HasActiveDrag()) return false;
			Self->PendingDrawer = EDrawerRequest::Dismiss;
			return true;
		});
		DockButton = MButton::Create("Dock in Layout", [Weak] {
			if (auto Self = Weak.lock()) Self->PendingDrawer = EDrawerRequest::ToggleDock;
		});
		BrowserBody->AddChild(DockButton);
		if (!BrowserBody->AddChild(Browser->Content(), FMonaBoxSize::Fill())) return false;
		DrawerSlot = std::make_shared<MSizeBox>();
		DrawerSlot->SetCollapsed(true);
		auto Background = std::make_shared<MEditorStrip>(&FMonaStyles::MenuBar);
		Background->AddChild(DrawerSlot, FMonaBoxSize::Fill());
		Overlay->AddChild(Background, 1, {.Vertical = EMonaAlign::End});
		DockButton->SetCollapsed(true);
		if (Toasts)
		{
			auto Stack = std::make_shared<MSizeBox>();
			Stack->SetConstraints({.Override = 420.f}, {});
			Stack->SetContent(Toasts);
			Overlay->AddChild(Stack, 2, {.Padding = {12, 12, 12, 12}, .Horizontal = EMonaAlign::End, .Vertical = EMonaAlign::End});
		}
		if (!HostDock->SetLayout(Host.GetLayout().Areas.front().Root)) return false;
		auto Primary = Windows.Primary;
		auto Body = std::make_shared<MVerticalBox>();
		Body->AddChild(Content.MenuBar);
		Body->AddChild(Overlay, FMonaBoxSize::Fill());
		auto ToolkitHost = Owner->GetToolkitHost();
		if (!ToolkitHost) return false;
		StatusBar = MStatusBar::Create(ToolkitHost->GetStatusBarSource(), Owner->GetHistoryCommands().Actions);
		Body->AddChild(StatusBar);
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

	namespace
	{
		const Dock::FKey BrowserKey{"Host", "Content Browser"};
		const Dock::FKey LevelKey{"Host", LevelEditor::LevelRootKey};

		class MLevelTabIcon final : public TMonaStyled<MImage, &FMonaStyles::Caption>
		{
		public:
			MLevelTabIcon() { InitializeStyle({}); }
		private:
			auto ApplyStyle(const FMonaLabelStyle& Style) -> void override
			{
				SetBrush(EditorIcon(EEditorIcon::Level, Style.Text.Foreground));
			}
		};
	}

	auto FWorkspaceShell::ShowsConsoleDrawer() const -> bool
	{
		return DrawerSlot && ConsoleBody && ConsoleBody->GetParent() == DrawerSlot;
	}

	auto FWorkspaceShell::IsBrowserDocked() const -> bool
	{
		return HostDock && HostDock->IsVisible(BrowserKey);
	}

	auto FWorkspaceShell::CreateHostArea(bool Drawer) -> std::shared_ptr<MDockingArea>
	{
		return std::make_shared<MDockingArea>(HostTabs->GetProfile(),
			[this](const Dock::FKey& Key) { return Key == BrowserKey ? BrowserBody : LevelBody; },
			[Weak = weak_from_this(), Drawer](Dock::FEdit Edit) {
				auto Self = Weak.lock();
				if (!Self) return;
				if (Edit.Action == Dock::EAction::Focus)
				{
					if (Edit.Key == BrowserKey) Self->PendingDrawer = EDrawerRequest::Reveal;
					else Self->Activate();
				}
				else if (Drawer) Self->PendingDrawer = EDrawerRequest::Dismiss;
				else Self->HostEdit = std::move(Edit);
			}, MDockingArea::FDrop{}, [Weak = Toolkit](const Dock::FKey& Key) -> std::shared_ptr<MWidget> {
				if (Key != LevelKey) return {};
				auto Row = std::make_shared<MHorizontalBox>();
				Row->AddChild(std::make_shared<MLevelTabIcon>(), {},
					{.Padding = {2, 0, 2, 0}, .Vertical = EMonaAlign::Center});
				auto Label = std::make_shared<MEllipsisLabel>(TAttribute<std::string>::CreateLambda([Weak] {
					auto Owner = Weak.lock();
					return Owner ? Owner->GetEditorDisplayName() : std::string{};
				}));
				Row->AddChild(Label, FMonaBoxSize::Fill(), {.Vertical = EMonaAlign::Center});
				auto Title = std::make_shared<MSizeBox>();
				Title->SetConstraints({.Limits = {.Max = 240.f}}, {});
				Title->SetContent(Row);
				return Title;
			});
	}

	auto FWorkspaceShell::EditHost(const Dock::FEnvironment& Env, const Dock::FEdit& Edit) -> bool
	{
		if (!HostTabs->Apply(Env, Edit, [&](const Dock::FLayout& Layout) {
			const MDockingArea::FTransfer Changes[] = {
				{HostDock.get(), &Layout.Areas.front().Root}, {DrawerArea.get(), nullptr}
			};
			return MDockingArea::Transfer({Changes, DrawerArea ? 2u : 1u}, {});
		})) return false;
		if (DrawerArea) DrawerSlot->SetContent(nullptr);
		DrawerArea.reset();
		PreviousWindow.reset();
		BrowserBody->ClearReturnFocus();
		DrawerSlot->SetCollapsed(true);
		DockButton->SetCollapsed(true);
		return true;
	}

	auto FWorkspaceShell::InitializeTools(const std::shared_ptr<FConsoleSession>& Session, DEditorEngine& Editor) -> void
	{
		Console = MConsole::Create(Session);
		ConsoleBody = std::make_shared<MWidgetDrawer>([Weak = weak_from_this()] {
			auto Self = Weak.lock();
			if (!Self) return false;
			if (Self->ConsoleWindow.IsOpen()) Self->ConsoleWindow.RequestClose();
			else Self->PendingDrawer = EDrawerRequest::Dismiss;
			return true;
		});
		ConsoleBody->AddChild(Console, FMonaBoxSize::Fill());
		Toasts = std::make_shared<MActivityToasts>(Editor);
	}

	auto FWorkspaceShell::UpdateTools(EDrawerRequest Request, DEditorEngine& Editor,
		const std::function<Dock::FEnvironment()>& Environment) -> void
	{
		ConsoleWindow.SettleClose();
		const bool OpenWindow = Request == EDrawerRequest::ConsoleWindow
			|| (Request == EDrawerRequest::ToggleConsole && ConsoleWindow.IsOpen());
		UpdateDrawers(OpenWindow ? EDrawerRequest::SwitchTool : Request, Environment);
		if (OpenWindow)
		{
			if (ConsoleWindow.Open("Durin - Console", ConsoleBody)) Console->FocusInput();
			else Editor.GetNotificationManager().Post({.Type = ENotificationType::Warning, .Message = "Could not open Console."});
		}
		if (ShowsConsoleDrawer() || ShowsConsoleWindow()) Console->Refresh();
		if (Toasts) Toasts->Refresh();
	}

	auto FWorkspaceShell::UpdateDrawers(EDrawerRequest Request, const std::function<Dock::FEnvironment()>& Environment) -> void
	{
		using enum EDrawerRequest;
		const auto PendingAction = std::exchange(PendingDrawer, None);
		if (Request == None) Request = PendingAction;
		auto Edit = std::exchange(HostEdit, {});
		const auto Native = Windows.Primary->GetNativeWindow();
		bool FocusSearch = false;
		const bool ConsoleWasOpen = ShowsConsoleDrawer();
		if (!DrawerArea && !ConsoleWasOpen) BrowserBody->RememberFocus(*HostDock);
		const bool OpenConsole = Request == ToggleConsole && !ConsoleWasOpen;
		if (OpenConsole && DrawerArea && !Browser->CanYield()) Request = None;
		else if (Request == ToggleConsole) Request = ConsoleWasOpen ? Dismiss : SwitchTool;
		auto FinishDrawer = [&] {
			if (Request == ToggleBrowser || Request == Dismiss)
			{
				auto Previous = PreviousWindow.lock();
				if (Previous && Previous != Native && Previous->IsVisible()) Previous->Focus();
				else if (!BrowserBody->RestoreFocus(*HostDock)) Focus(Preferred);
			}
			PreviousWindow.reset();
			BrowserBody->ClearReturnFocus();
		};
		const bool LostFocus = !Native->IsFocused() || (!DrawerSlot->HasFocusWithin() && !StatusBar->IsChoosingDrawer());
		const bool SwitchingToBrowser = ConsoleWasOpen && (Request == ToggleBrowser || Request == Reveal) && !IsBrowserDocked();
		if (ConsoleWasOpen && (Request != None || Edit || LostFocus))
		{
			DrawerSlot->SetContent({});
			DrawerSlot->SetCollapsed(true);
			if (!SwitchingToBrowser) FinishDrawer();
		}
		if (Request == ToggleDock)
		{
			if (IsBrowserDocked()) Edit = Dock::FEdit{Dock::EAction::Hide, BrowserKey};
			else Edit = Dock::FEdit{Dock::EAction::Split, BrowserKey, LevelKey,
				false, Dock::EKind::Vertical, 0.4};
		}
		if (Edit)
		{
			if (!EditHost(Environment(), *Edit))
			{
				DURIN_WARN("Could not publish browser layout. Keeping previous presentation.");
				FocusSearch = DrawerArea != nullptr;
			}
			else if (!IsBrowserDocked()) Focus(Preferred);
			else FocusSearch = Edit->Action != Dock::EAction::Resize;
		}
		else if (DrawerArea && (Request == ToggleBrowser || Request == Dismiss || Request == SwitchTool ||
			(Request == None && Browser->CanYield() && LostFocus)))
		{
			const MDockingArea::FTransfer Close{DrawerArea.get(), nullptr};
			if (MDockingArea::Transfer({&Close, 1}, {}))
			{
				DrawerSlot->SetContent(nullptr);
				DrawerArea.reset();
				DrawerSlot->SetCollapsed(true);
				if (!OpenConsole) FinishDrawer();
			}
		}
		else if (Request == ToggleBrowser || Request == Reveal)
		{
			if (!IsBrowsing())
			{
				auto Next = CreateHostArea(true);
				if (Next->SetLayout(Dock::Stack(BrowserKey)) && DrawerSlot->SetContent(Next))
				{
					if (!SwitchingToBrowser) PreviousWindow = Mona::FMonaApplication::Get().GetFocusedWindow();
					DrawerArea = std::move(Next);
					DockButton->SetCollapsed(false);
					DrawerSlot->SetCollapsed(false);
				}
			}
			FocusSearch = IsBrowsing();
		}
		if (OpenConsole && !DrawerArea && !Edit && DrawerSlot->SetContent(ConsoleBody))
		{
			if (PreviousWindow.expired()) PreviousWindow = Mona::FMonaApplication::Get().GetFocusedWindow();
			DrawerSlot->SetCollapsed(false);
			if (Windows.Primary->IsMinimized()) Windows.Primary->RestoreWindow();
			if (!Native->IsFocused()) Native->Focus();
			Console->FocusInput();
		}
		if (DrawerArea || ShowsConsoleDrawer()) DrawerSlot->SetConstraints({}, {.Override = std::min(Windows.Primary->GetWindowGeometryInScreen().GetLogicalSize().y * .55f, 440.f)});
		if (FocusSearch && Windows.Primary->IsMinimized()) Windows.Primary->RestoreWindow();
		if (FocusSearch && !Native->IsFocused()) Native->Focus();
		// Detached updates release cached preview bindings before the hidden controller tick.
		Browser->Update(FocusSearch);
	}

	auto FWorkspaceShell::CreateLevelArea() -> std::shared_ptr<MDockingArea>
	{
		return std::make_shared<MDockingArea>(Level.GetProfile(),
			[this](const Dock::FKey& Key) { return Spawners.GetOrSpawn(Key); },
			[Weak = weak_from_this()](Dock::FEdit Edit) {
				if (auto Self = Weak.lock()) Self->Request(std::move(Edit));
			}, [Weak = weak_from_this()](Dock::FEdit Edit, FVector2d Point) {
				if (auto Self = Weak.lock()) Self->Drop(std::move(Edit), Point);
			});
	}

	auto FWorkspaceShell::Request(Dock::FEdit Edit) -> void
	{
		ValidateDrop = {};
		DropPoint.reset();
		Pending = std::move(Edit);
	}

	auto FWorkspaceShell::Open(std::string_view Panel) -> void
	{
		Request(LevelEditor::OpenDockPanel(Level.GetLayout(), LastExtent, Panel));
	}

	auto FWorkspaceShell::Reserve(const Dock::FBounds& Bounds, const Dock::FEnvironment& Env,
		const std::shared_ptr<MDockingArea>& Area) -> std::shared_ptr<MWindow>
	{
		auto Monitor = std::ranges::find(Env.Displays, Bounds.Display, &Dock::FDisplay::Id);
		if (Monitor == Env.Displays.end()) return {};
		const float Scale = static_cast<float>(Monitor->Scale);
		const FVector2f Point(float(Monitor->OriginX + Bounds.X * Scale), float(Monitor->OriginY + Bounds.Y * Scale));
		const FVector2f Size(float(Bounds.Width), float(Bounds.Height));
		auto Window = std::make_shared<MWindow>();
		Window->SetTitle("Durin - Level");
		Window->ReshapeWindow(Point, Size);
		auto& App = Mona::FMonaApplication::Get();
		if (!App.AddNativeWindow(Window, PrepareEditorSurfaceShaders, false)) return {};
		Window->ReshapeWindow(Point, Size * Scale);
		App.SetSurfaceStyleSource(Window, FEditorStyle::Get().GetSource());
		const auto Weak = weak_from_this();
		Window->SetActivationHandler([Weak] {
			auto Self = Weak.lock();
			return Self && Self->Activate();
		});
		Window->SetCommandSource([Weak] {
			auto Self = Weak.lock();
			return Self ? Self->Windows.Primary->GetCommandList() : nullptr;
		});
		Window->SetCloseRequestHandler([Weak, View = std::weak_ptr(Area)] {
			auto Self = Weak.lock();
			auto LiveArea = View.lock();
			if (Self && LiveArea)
				if (const auto* Key = LiveArea->GetFirstForegroundTab()) Self->Request({Dock::EAction::Redock, *Key});
		});
		return Window;
	}

	auto FWorkspaceShell::Retire(const std::shared_ptr<MWindow>& Window) -> void
	{
		if (Window == Windows.Primary) return;
		Window->SetCloseRequestHandler({});
		Window->SetActivationHandler({});
		Window->SetCommandSource({});
		Window->HideWindow();
		Window->RequestDestroyWindow();
	}

	auto FWorkspaceShell::Drop(Dock::FEdit Edit, FVector2d Point) -> void
	{
		using namespace Dock;
		auto& App = Mona::FMonaApplication::Get();
		const auto Target = App.LocateWindowUnderMouse(Point).Window;
		if (Edit.Action == EAction::Float)
		{
			if (Target) return;
		}
		else if (!Target || !std::ranges::any_of(Areas, [&](const FAreaHost& Area) {
			return Area.Window == Target && Area.DockArea->ContainsTab(Edit.Target);
		})) return;
		Request(std::move(Edit));
		DropPoint = Point;
		const auto Geometry = Target ? Target->GetWindowGeometryInScreen() : FMonaWindowGeometry{};
		ValidateDrop = [Target, Point, Geometry] {
			if (Mona::FMonaApplication::Get().LocateWindowUnderMouse(Point).Window != Target) return false;
			if (!Target) return true;
			const auto Now = Target->GetWindowGeometryInScreen();
			return !Target->IsMinimized() && Geometry.Scale == Now.Scale
				&& Geometry.Origin == Now.Origin && Geometry.ClientSize == Now.ClientSize;
		};
	}

	auto FWorkspaceShell::TrackPlacement(const std::function<Dock::FEnvironment()>& Environment) -> void
	{
		if (Areas.size() < 2) return;
		const auto Now = std::chrono::steady_clock::now();
		if (Now - LastPlacementCheck < std::chrono::milliseconds(250)) return;
		LastPlacementCheck = Now;
		for (size_t I = 1; I < Areas.size(); ++I)
		{
			auto& Area = Areas[I];
			if (Area.Window->IsMaximized() || Area.Window->IsMinimized()) continue;
			auto Screen = Area.Window->GetWindowGeometryInScreen();
			if (Area.Origin == Screen.Origin && Area.Size == Screen.ClientSize && Area.Scale == Screen.Scale) continue;
			auto Env = Environment();
			auto Bounds = Dock::Placement(Env, Screen.Origin, Screen.ClientSize);
			if (!Bounds) continue;
			if (!Level.UpdateAreaPlacement(Env, Area.Id, *Bounds))
				DURIN_WARN("Rejected floating Level window placement.");
			Area.Origin = Screen.Origin;
			Area.Size = Screen.ClientSize;
			Area.Scale = Screen.Scale;
		}
	}

	auto FWorkspaceShell::Focus(const Dock::FKey& Key) -> void
	{
		for (const auto& Area : Areas)
		{
			if (!Area.DockArea->IsVisible(Key)) continue;
			auto Window = Area.Window;
			if (Window->IsMinimized()) Window->RestoreWindow();
			if (!Window->GetNativeWindow()->IsFocused()) Window->GetNativeWindow()->Focus();
			if (auto Session = Workspace.lock(); Session && Area.DockArea->Focus(Key)) Session->FocusPanel(Key.Panel);
			return;
		}
	}

	auto FWorkspaceShell::ApplyEdit(const Dock::FEdit& Edit, const Dock::FEnvironment& Env, FVector2f Extent) -> bool
	{
		using namespace Dock;
		auto Owner = Toolkit.lock();
		if (!Owner || !Activate() || (ValidateDrop && !ValidateDrop())) return false;
		auto Selection = Preferred;
		if (Edit.Action == EAction::Reset) Selection = {Level.GetProfile().Scope, "Viewport"};
		else if (Edit.Action != EAction::Hide && Edit.Action != EAction::Resize) Selection = Edit.Key;
		const auto Current = Owner->CaptureCommandTarget();
		if (!Level.Apply(Env, Edit, [&](const FLayout& Layout) {
			return PresentAreas(Layout, Env, Extent, Selection, [&] {
				return Current() && (!ValidateDrop || ValidateDrop());
			});
		})) return false;
		Preferred = std::move(Selection);
		LastExtent = Extent;
		return true;
	}

	auto FWorkspaceShell::PresentAreas(const Dock::FLayout& Layout, const Dock::FEnvironment& Env, FVector2f Extent,
		const Dock::FKey& Selection, const std::function<bool()>& CanCommit) -> bool
	{
		auto Owner = Toolkit.lock();
		if (!Owner) return false;
		const auto Primary = LevelEditor::ArrangeDockRoot(Layout.Areas.front().Root, Extent, Selection);
		std::vector<FAreaHost> Next;
		std::vector<MDockingArea::FTransfer> Changes;
		std::vector<std::shared_ptr<MWindow>> Reserved;
		auto Abort = [&] {
			for (auto& Window : Reserved) Retire(Window);
			return false;
		};
		auto Retiring = Areas;
		for (const auto& Area : Layout.Areas)
		{
			auto& Host = Next.emplace_back();
			auto Prior = std::ranges::find(Retiring, Area.Id, &FAreaHost::Id);
			if (Prior != Retiring.end())
			{
				Host = std::move(*Prior);
				Retiring.erase(Prior);
				// Only the primary area can differ from its saved tree due to fitting.
				if (Host.Window != Windows.Primary)
				{
					const auto& Saved = Level.GetLayout().Areas;
					auto Previous = std::ranges::find(Saved, Host.Id, &Dock::FArea::Id);
					if (Previous != Saved.end() && Previous->Root == Area.Root) continue;
				}
			}
			else
			{
				Host.Id = Area.Id;
				Host.DockArea = CreateLevelArea();
				if (&Area == &Layout.Areas.front()) Host.Window = Windows.Primary;
				else
				{
					Host.Window = Reserve(Area.Bounds, Env, Host.DockArea);
					if (!Host.Window) return Abort();
					Reserved.push_back(Host.Window);
					auto Body = std::make_shared<MVerticalBox>();
					auto Content = BuildAreaContent(Env, Host);
					Body->AddChild(Content.MenuBar);
					Body->AddChild(Content.Level, FMonaBoxSize::Fill());
					if (!Host.Window->SetContent(Body)) return Abort();
				}
			}
			Changes.push_back({Host.DockArea.get(), Host.Window == Windows.Primary ? &Primary : &Area.Root});
		}
		for (const auto& Old : Retiring) Changes.push_back({Old.DockArea.get(), nullptr});
		if (!MDockingArea::Transfer(Changes, CanCommit, [&] { return Owner->RequestDeactivate(); })) return Abort();
		Areas = std::move(Next);
		for (const auto& Host : Areas)
		{
			if (Host.Window == Windows.Primary) continue;
			const auto& Area = *Host.DockArea;
			Host.Window->SetTitle(Area.GetStackCount() == 1 ? "Durin - " + Area.GetFirstForegroundTab()->Panel : "Durin - Level");
		}
		for (auto& Window : Reserved)
		{
			Windows.Primary->AddChildWindow(Window);
			Window->ShowWindow();
		}
		for (const auto& Old : Retiring) Retire(Old.Window);
		return true;
	}

	auto FWorkspaceShell::BeginFrame(const std::function<Dock::FEnvironment()>& Environment) -> void
	{
		using namespace Dock;
		auto Session = Workspace.lock();
		if (!Session || Areas.empty()) return;
		auto Edit = std::exchange(Pending, {});
		auto Extent = Areas.front().DockArea->GetArrangedGeometry().GetLocalSize();
		if (Extent.x <= 0 || Extent.y <= 0) Extent = LastExtent;
		if (Edit)
		{
			const auto Env = Environment();
			if (Edit->Action == EAction::Float)
			{
				if (DropPoint)
				{
					auto Bounds = Placement(Env, *DropPoint, {1, 1});
					if (!Bounds) Edit.reset();
					else
					{
						Edit->Bounds = *Bounds;
						Edit->Bounds.X -= 48;
						Edit->Bounds.Y = std::max(32., Bounds->Y - 16);
					}
				}
				else if (Edit->Bounds.Display.empty())
				{
					const auto Screen = Windows.Primary->GetWindowGeometryInScreen();
					if (auto Bounds = Placement(Env, Screen.Origin, Screen.ClientSize))
					{
						Edit->Bounds = *Bounds;
						Edit->Bounds.X += std::max(0., Bounds->Width - 512.);
						Edit->Bounds.Y += 48;
					}
				}
				if (Edit)
				{
					Edit->Bounds.Width = Edit->Key.Panel == "Viewport" ? 960 : 480;
					Edit->Bounds.Height = 640;
					if (std::ranges::find(Env.Displays, Edit->Bounds.Display, &FDisplay::Id) == Env.Displays.end()) Edit.reset();
				}
			}
			if (Edit && !ApplyEdit(*Edit, Env, Extent))
			{
				DURIN_WARN("Rejected Level dock operation for '{}'.", Edit->Key.Panel);
				Edit.reset();
			}
			ValidateDrop = {};
			DropPoint.reset();
		}
		if (Extent != LastExtent)
		{
			auto Owner = Toolkit.lock();
			const auto Primary = LevelEditor::ArrangeDockRoot(Level.GetLayout().Areas.front().Root, Extent, Preferred);
			const MDockingArea::FTransfer Fit{Areas.front().DockArea.get(), &Primary};
			if (Owner && MDockingArea::Transfer({&Fit, 1}, {}, [&] { return Owner->RequestDeactivate(); }))
				LastExtent = Extent;
		}
		TrackPlacement(Environment);
		bFocusAfterRefresh = Edit && Edit->Action != EAction::Resize && Edit->Action != EAction::Hide;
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
		if (std::exchange(bFocusAfterRefresh, false) && !Dialog) Focus(Preferred);
	}
}
