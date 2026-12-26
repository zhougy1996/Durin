#include "Workspace/WorkspaceShell.h"

#include "Application/MonaApplication.h"
#include "Docking/DockProjection.h"
#include "EditorHostWindows.h"
#include "Editor/EditorWindowPresentation.h"
#include "Workspace/LevelDockProfile.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Toolkits/AssetEditorToolkit.h"
#include "Widgets/MControls.h"
#include "Widgets/MWindow.h"

namespace Durin::MainFrame
{
	FWorkspaceShell::~FWorkspaceShell()
	{
		if (PreviousContent)
			if (auto Session = Workspace.lock())
			{
				Session->SetPanelOpener({});
				Session->PresentRetained(false);
			}
		for (const auto& Area : Areas) Retire(Area.Window);
		if (PreviousContent)
		{
			Windows.Primary->SetActivationHandler({});
			Windows.Primary->SetContent(PreviousContent);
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

	auto FWorkspaceShell::Mount(const FDockSettings& Host, const std::shared_ptr<FAssetEditorToolkit>& Owner, const Dock::FEnvironment& Env) -> bool
	{
		auto Session = std::dynamic_pointer_cast<IRetainedWorkspace>(Owner);
		if (!Session || !Owner->IsEditorOpen() || HostView) return false;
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

		auto Shell = BuildShell(Env);
		if (!Level.SelectForStartup(Env, Preferred) || !Reconcile(Windows.Primary->GetWindowGeometryInScreen().GetLogicalSize(), nullptr, Env))
			return false;
		HostView = FDockProjection::Create(Host.GetProfile(), Host.GetLayout().Areas.front().Root,
			[&](const Dock::FKey& Key) { return Key.Panel == Profile.Scope ? Shell : nullptr; },
			[Weak](Dock::FEdit) { if (auto Self = Weak.lock()) Self->Activate(); });
		auto Root = std::make_shared<MSizeBox>();
		if (!HostView || !HostView->Mount(*Root)) return false;
		auto Primary = Windows.Primary;
		auto Previous = Windows.StartupContent;
		if (!Primary->SetContent(Root)) return false;
		PreviousContent = std::move(Previous);
		Primary->SetActivationHandler([Weak] {
			auto Self = Weak.lock();
			return Self && Self->Activate();
		});
		Session->PresentRetained(true);
		Session->SetPanelOpener([Weak](std::string_view Panel) {
			if (auto Self = Weak.lock()) Self->Open(Panel);
		});
		Mona::FMonaApplication::Get().SetSurfaceDefaultFocus(Primary, Tools);
		return true;
	}

	auto FWorkspaceShell::Project(const Dock::FNode& Root) -> std::shared_ptr<FDockProjection>
	{
		return FDockProjection::Create(Level.GetProfile(), Root,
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
		Request({Dock::EAction::Open, {Level.GetScope(), std::string(Panel)}});
	}

	auto FWorkspaceShell::Reserve(const Dock::FBounds& Bounds, const Dock::FEnvironment& Env) -> std::shared_ptr<MWindow>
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
		App.SetSurfaceStyleSet(Window, Windows.WorkspaceStyle);
		const auto Weak = weak_from_this();
		Window->SetActivationHandler([Weak] {
			auto Self = Weak.lock();
			return Self && Self->Activate();
		});
		Window->SetCommandSource([Weak] {
			auto Self = Weak.lock();
			return Self ? Self->Windows.Primary->GetCommandList() : nullptr;
		});
		Window->SetCloseRequestHandler([Weak, Host = std::weak_ptr(Window)] {
			auto Self = Weak.lock();
			if (!Self) return;
			for (const auto& Area : Self->Areas)
			{
				if (Area.Window != Host.lock()) continue;
				const auto* Node = &Area.Presented;
				while (!Node->Children.empty()) Node = &Node->Children.front();
				Self->Request({Dock::EAction::Redock, Node->Selected});
				break;
			}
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
			return Area.Window == Target && Contains(Area.Presented, Edit.Target);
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
		if (Areas.size() < 2 || Level.IsProtected()) return;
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
			const auto* Node = &Area.Presented;
			while (!Node->Children.empty()) Node = &Node->Children.front();
			if (*Bounds != Level.GetLayout().Areas[I].Bounds && !Level.Commit(Env,
				{.Action = Dock::EAction::Place, .Key = Node->Selected, .Bounds = *Bounds}))
				DURIN_WARN("Could not save floating Level window placement.");
			Area.Origin = Screen.Origin;
			Area.Size = Screen.ClientSize;
			Area.Scale = Screen.Scale;
			DURIN_INFO("Floating {} on {} at scale {} ({} x {} logical).", Node->Selected.Panel, Bounds->Display,
				Screen.Scale, Bounds->Width, Bounds->Height);
		}
	}

	auto FWorkspaceShell::Focus(const Dock::FKey& Key) -> void
	{
		for (const auto& Area : Areas)
		{
			if (!Area.View->IsVisible(Key)) continue;
			auto Window = Area.Window;
			if (Window->IsMinimized()) Window->RestoreWindow();
			if (!Window->GetNativeWindow()->IsFocused()) Window->GetNativeWindow()->Focus();
			if (auto Session = Workspace.lock(); Session && Area.View->Focus(Key)) Session->FocusPanel(Key.Panel);
			return;
		}
	}

	auto FWorkspaceShell::Reconcile(FVector2f Extent, const Dock::FEdit* Edit, const Dock::FEnvironment& Env) -> bool
	{
		using namespace Dock;
		auto Owner = Toolkit.lock();
		if (!Owner || (Edit && !Activate()) || (ValidateDrop && !ValidateDrop())) return false;
		auto Selection = Preferred;
		std::optional<FLayout> Candidate;
		if (Edit)
		{
			Candidate = Propose(Level.GetProfile(), Env, Level.GetLayout(), *Edit);
			if (!Candidate) return false;
			if (Edit->Action == EAction::Reset) Selection = {Level.GetScope(), "Viewport"};
			else if (Edit->Action != EAction::Hide && Edit->Action != EAction::Resize) Selection = Edit->Key;
		}
		const auto& Layout = Candidate ? *Candidate : Level.GetLayout();
		const auto Current = Owner->CaptureCommandTarget();
		const auto Publish = [&] {
			if (!Edit) return true;
			if (!Current() || (ValidateDrop && !ValidateDrop())) return false;
			return (Edit->Action != EAction::Reset && Layout == Level.GetLayout()) || Level.Commit(Env, *Edit);
		};

		std::vector<FAreaHost> Next;
		std::vector<FDockProjection::FTransfer> Changes;
		std::vector<std::shared_ptr<MWindow>> Reserved;
		auto Abort = [&] {
			for (auto& Window : Reserved) Retire(Window);
			return false;
		};
		// Preserve the native host of each surviving floating area. Removing an
		// earlier area shifts indices, so match by surviving content instead.
		auto Retiring = Areas;
		for (size_t I = 0; I < Layout.Areas.size(); ++I)
		{
			const auto& Area = Layout.Areas[I];
			auto Prior = std::ranges::find_if(Retiring, [&](const FAreaHost& Old) {
				if (I == 0 || Old.Window == Windows.Primary) return I == 0 && Old.Window == Windows.Primary;
				if (Edit && Edit->Action == EAction::Float && I + 1 == Layout.Areas.size()) return false;
				for (const auto& Panel : Level.GetProfile().Panels)
				{
					FKey Key{Level.GetScope(), Panel.Id};
					if (Edit && Key == Edit->Key && (Edit->Action == EAction::Move || Edit->Action == EAction::Split)) continue;
					if (Contains(Old.Presented, Key) && Contains(Area.Root, Key)) return true;
				}
				return false;
			});
			auto& Host = Next.emplace_back();
			if (Prior != Retiring.end())
			{
				Host = *Prior;
				Retiring.erase(Prior);
			}
			else if (I == 0)
			{
				Host.Window = Windows.Primary;
				Host.Slot = LevelSlot;
			}
			else
			{
				Host.Window = Reserve(Area.Bounds, Env);
				if (!Host.Window) return Abort();
				Reserved.push_back(Host.Window);
				Host.Slot = std::make_shared<MSizeBox>();
				if (!Host.Window->SetContent(Host.Slot)) return Abort();
			}
			auto Node = I == 0 ? LevelEditor::ArrangeDockRoot(Area.Root, Extent, Selection) : Area.Root;
			if (!bRepairPreview && Host.View && Host.Presented == Node) continue;
			auto View = Project(Node);
			if (!View) return Abort();
			Changes.push_back({Host.Slot.get(), Host.View.get(), View.get()});
			Host.View = std::move(View);
			Host.Presented = std::move(Node);
		}
		for (const auto& Old : Retiring) Changes.push_back({Old.Slot.get(), Old.View.get(), nullptr});
		if (!Changes.empty() && !Areas.empty() && !Owner->RequestDeactivate()) return Abort();
		if (!FDockProjection::Transfer(Changes, Publish)) return Abort();
		if (Edit && !Changes.empty())
			DURIN_INFO("Level dock updated for '{}' with {} area(s).", Edit->Key.Panel, Next.size());
		Areas = std::move(Next);
		Preferred = std::move(Selection);
		LastExtent = Extent;
		bRepairPreview = false;
		for (size_t I = 1; I < Areas.size(); ++I)
		{
			const auto& Root = Areas[I].Presented;
			Areas[I].Window->SetTitle(Root.Kind == EKind::Stack ? "Durin - " + Root.Selected.Panel : "Durin - Level");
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
		if (!Session) return;
		auto Edit = std::exchange(Pending, {});
		auto Extent = LevelSlot->GetArrangedGeometry().GetLocalSize();
		if (Extent.x <= 0 || Extent.y <= 0) Extent = LastExtent;
		if (Edit || Extent != LastExtent || bRepairPreview)
		{
			const auto Env = Environment();
			if (Edit && Edit->Action == EAction::Float)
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
				if (Edit)
				{
					Edit->Bounds.Width = Edit->Key.Panel == "Viewport" ? 960 : 480;
					Edit->Bounds.Height = 640;
					if (std::ranges::find(Env.Displays, Edit->Bounds.Display, &FDisplay::Id) == Env.Displays.end()) Edit.reset();
				}
			}
			if (!Reconcile(Extent, Edit ? &*Edit : nullptr, Env) && Edit)
			{
				DURIN_WARN("Rejected Level dock operation for '{}'.", Edit->Key.Panel);
				bRepairPreview = Edit->Action == EAction::Resize;
				Edit.reset();
			}
			ValidateDrop = {};
			DropPoint.reset();
		}
		TrackPlacement(Environment);
		bFocusAfterRefresh = Edit && Edit->Action != EAction::Resize && Edit->Action != EAction::Hide;
	}

	auto FWorkspaceShell::Refresh() -> void
	{
		auto Session = Workspace.lock();
		if (!Session) return;
		Session->UpdatePanels();
		for (auto& RefreshAction : RefreshActions) RefreshAction();
		if (std::exchange(bFocusAfterRefresh, false)) Focus(Preferred);
	}

	auto FWorkspaceShell::BuildShell(const Dock::FEnvironment& Env) -> std::shared_ptr<MWidget>
	{
		const auto Weak = weak_from_this();
		auto Root = std::make_shared<MVerticalBox>();
		auto Menus = std::make_shared<MHorizontalBox>();
		auto Toolbar = std::make_shared<MHorizontalBox>();
		auto Actions = Toolkit.lock()->GetHistoryCommands().Actions;
		struct FItem
		{
			const char* Label;
			const char* Context;
			const char* Id;
			bool bShowTools = false;
		};
		auto Invoke = [Weak](const FItem& Item) {
			auto Self = Weak.lock();
			if (!Self || !Self->Activate()) return;
			auto Owner = Self->Toolkit.lock();
			if (!Owner) return;
			auto List = Owner->GetHistoryCommands().Actions;
			if (List->TryExecuteAction(List->FindCommand(Item.Context, Item.Id)) && Item.bShowTools)
				Self->Windows.RevealTools();
		};
		auto Menu = [&](const char* Title, std::vector<FItem> Items) {
			std::vector<std::string> Labels;
			for (const auto& Item : Items) Labels.emplace_back(Item.Label);
			Menus->AddChild(MComboBox::Create(Title, std::move(Labels),
				[Invoke, Items = std::move(Items)](size_t Index) { Invoke(Items.at(Index)); }));
		};
		Menu("File", {{"Save Current", "EditorHistory", "SaveCurrent", true},
			{"Save Level As...", "LevelEditor", "SaveLevelAs", true},
			{"Save All Packages", "MainFrame", "SaveAll", true}, {"Open Project...", "LevelEditor", "OpenProject", true}});
		Menu("Edit", {{"Undo", "EditorHistory", "Undo"}, {"Redo", "EditorHistory", "Redo"},
			{"Editor Preferences...", "MainFrame", "Preferences", true}, {"Project Settings...", "MainFrame", "ProjectSettings", true}});
		Menu("Tools", {{"Content Drawer", "MainFrame", "ContentDrawer"},
			{"Console", "MainFrame", "ConsoleDrawer"}, {"Activity History", "MainFrame", "Activity"},
			{"Project Asset Upgrade...", "MainFrame", "Upgrade", true},
			{"Python Scripts", "MainFrame", "Python", true}});
		Menus->AddChild(MComboBox::Create("Window", {"Viewport", "Outliner", "Details", "Reset Level Layout", "Editor Tools", "Use ImGui Workspace"},
			[Weak, Invoke](size_t Index) {
				auto Self = Weak.lock();
				if (!Self) return;
				constexpr std::array Names{"Viewport", "Outliner", "Details"};
				if (Index < Names.size()) Self->Open(Names[Index]);
				else if (Index == Names.size()) Self->Request({Dock::EAction::Reset});
				else if (Index == Names.size() + 1) Self->Windows.RevealTools();
				else Invoke({"", "MainFrame", "SwitchWorkspace"});
			}));
		std::vector<std::string> Destinations;
		std::vector<Dock::FEdit> Floats;
		for (size_t I = 0; I < Env.Displays.size(); ++I)
		{
			const auto& Display = Env.Displays[I];
			for (const auto& Panel : Level.GetProfile().Panels)
			{
				Destinations.push_back(std::format("{} on display {} ({:.0f}%)", Panel.Id, I + 1, Display.Scale * 100));
				Floats.push_back({.Action = Dock::EAction::Float, .Key = {Level.GetScope(), Panel.Id},
					.Bounds = {Display.Id, 64, 64}});
			}
		}
		if (!Floats.empty())
			Menus->AddChild(MComboBox::Create("Float", std::move(Destinations), [Weak, Floats = std::move(Floats)](size_t Index) {
				if (auto Self = Weak.lock()) Self->Request(Floats.at(Index));
			}));
		Menu("Help", {{"About Durin...", "MainFrame", "About", true}});
		Tools = MButton::Create("Show Editor Tools", [Weak] { if (auto Self = Weak.lock()) Self->Windows.RevealTools(); });
		Menus->AddChild(Tools, {}, {.Padding = {16, 0, 0, 0}});

		auto Button = [&](FItem Item) {
			auto Control = MButton::Create(Item.Label, [Invoke, Item] { Invoke(Item); });
			auto Command = Actions->FindCommand(Item.Context, Item.Id);
			RefreshActions.push_back([Control, Actions, Command] {
				Control->SetEnabled(Actions->CanExecuteAction(Command));
			});
			Toolbar->AddChild(Control, {}, {.Padding = {0, 0, 4, 0}});
		};
		Button({"Save", "EditorHistory", "SaveCurrent", true});
		Button({"Undo", "EditorHistory", "Undo"});
		Button({"Redo", "EditorHistory", "Redo"});
		Button({"Play / Stop", "PlayWorld", "Toggle"});
		Button({"Pause / Resume", "PlayWorld", "Pause"});
		Button({"Step", "PlayWorld", "Step"});
		Button({"Content Drawer", "MainFrame", "ContentDrawer"});
		Root->AddChild(Menus, {}, {.Padding = {6, 4, 6, 2}});
		Root->AddChild(Toolbar, {}, {.Padding = {6, 2, 6, 6}});
		LevelSlot = std::make_shared<MSizeBox>();
		Root->AddChild(LevelSlot, FMonaBoxSize::Fill());
		return Root;
	}
}
