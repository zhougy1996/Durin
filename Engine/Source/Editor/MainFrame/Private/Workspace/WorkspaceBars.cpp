#include "Workspace/WorkspaceShell.h"

#include "Application/MonaUICommandList.h"
#include "Docking/DockProjection.h"
#include "EditorHostWindows.h"
#include "EditorToolbar.h"
#include "Toolkits/AssetEditorToolkit.h"
#include "Widgets/MControls.h"
#include "Widgets/MWindow.h"

namespace Durin::MainFrame
{
	auto FWorkspaceShell::BuildShell(const Dock::FEnvironment& Env, FAreaHost& Area) -> std::shared_ptr<MWidget>
	{
		const auto Weak = weak_from_this();
		auto Root = std::make_shared<MVerticalBox>();
		auto Menus = std::make_shared<MEditorStrip>(&FMonaStyles::MenuBar);
		auto Toolbar = std::make_shared<MEditorStrip>(&FMonaStyles::ToolBar);
		auto Actions = Toolkit.lock()->GetHistoryCommands().Actions;
		auto Command = [&](const char* Context, const char* Id, bool Reveal = false) -> FEditorToolAction {
			auto Handle = Actions->FindCommand(Context, Id);
			return {
				[Actions, Handle] {
					if (!Handle) return FMonaMenuEntry{"Unavailable", {}, false};
					const bool Checked = Actions->IsActionChecked(Handle);
					return FMonaMenuEntry{Handle->GetLabel(Checked), Handle->ActiveChord.ToString(),
						Actions->CanExecuteAction(Handle), Checked};
				},
				[Weak, Actions, Handle, Reveal] {
					auto Self = Weak.lock();
					if (!Self || !Self->Activate()) return;
					if (Actions->TryExecuteAction(Handle) && Reveal) Self->Windows.RevealTools();
				}};
		};

		std::vector<std::shared_ptr<MMenuAnchor>> Groups;
		std::vector<FEditorToolAction> All;
		auto Menu = [&](std::string Title, std::vector<FEditorToolAction> Entries) {
			auto Items = std::make_shared<const std::vector<FEditorToolAction>>(std::move(Entries));
			return MMenuAnchor::CreateMenu(std::move(Title), Items->size(),
				[Items](size_t Index) { return Items->at(Index).Query(); },
				[Items](size_t Index) { Items->at(Index).Execute(); },
				[Actions] { return Actions->CaptureTarget(); });
		};
		auto Group = [&](std::string Title, std::vector<FEditorToolAction> Entries) {
			All.append_range(Entries);
			auto Anchor = Menu(std::move(Title), std::move(Entries));
			Menus->AddChild(Anchor);
			Groups.push_back(Anchor);
		};
		const auto Save = Command("EditorHistory", "SaveCurrent", true);
		const auto Undo = Command("EditorHistory", "Undo"), Redo = Command("EditorHistory", "Redo");
		const auto Play = Command("PlayWorld", "Toggle"), Pause = Command("PlayWorld", "Pause");
		const auto Step = Command("PlayWorld", "Step"), Drawer = Command("MainFrame", "ContentDrawer");
		Group("File", {Save, Command("LevelEditor", "SaveLevelAs", true), Command("MainFrame", "SaveAll", true),
			Command("LevelEditor", "OpenProject", true)});
		Group("Edit", {Undo, Redo, Command("MainFrame", "Preferences", true), Command("MainFrame", "ProjectSettings", true)});
		Group("Play", {Play, Pause, Step});
		Group("Tools", {Drawer, Command("MainFrame", "ConsoleDrawer"), Command("MainFrame", "Activity"),
			Command("MainFrame", "Upgrade", true), Command("MainFrame", "Python", true)});

		std::vector<FEditorToolAction> Panels, Floats;
		for (const auto& Panel : Level.GetProfile().Panels)
		{
			Dock::FKey Key{Level.GetScope(), Panel.Id};
			Panels.push_back({[Weak, Key] {
				auto Self = Weak.lock();
				const bool Visible = Self && std::ranges::any_of(Self->Areas,
					[&](const auto& Host) { return Host.View->IsVisible(Key); });
				return FMonaMenuEntry{Key.Panel, {}, bool(Self), Visible};
			}, [Weak, Key] { if (auto Self = Weak.lock()) Self->Open(Key.Panel); }});
		}
		for (size_t I = 0; I < Env.Displays.size(); ++I)
		{
			const auto& Display = Env.Displays[I];
			for (const auto& Panel : Level.GetProfile().Panels)
			{
				Dock::FEdit Edit{.Action = Dock::EAction::Float, .Key = {Level.GetScope(), Panel.Id},
					.Bounds = {Display.Id, 64, 64}};
				auto Text = std::format("{} on display {} ({:.0f}%)", Panel.Id, I + 1, Display.Scale * 100);
				Floats.push_back({[Weak, Key = Edit.Key, Text] {
					auto Self = Weak.lock();
					return FMonaMenuEntry{Text, {}, Self && std::ranges::any_of(Self->Areas,
						[&](const auto& Host) { return Contains(Host.Presented, Key); })};
				}, [Weak, Edit] { if (auto Self = Weak.lock()) Self->Request(Edit); }});
			}
		}
		auto Reveal = [Weak] { if (auto Self = Weak.lock()) Self->Windows.RevealTools(); };
		Panels.push_back({[] { return FMonaMenuEntry{"Reset Level Layout"}; },
			[Weak] { if (auto Self = Weak.lock()) Self->Request({Dock::EAction::Reset}); }});
		Panels.push_back({[] { return FMonaMenuEntry{"Editor Tools"}; }, Reveal});
		if (Browser) Panels.push_back(Command("MainFrame", "Browser"));
		Panels.push_back(Command("MainFrame", "SwitchWorkspace"));
		Group("Window", std::move(Panels));
		if (!Floats.empty()) Group("Float", std::move(Floats));
		Group("Help", {Command("MainFrame", "About", true)});
		auto Overflow = Menu("Commands", std::move(All));
		Menus->AddChild(Overflow);
		Menus->AddChild(std::make_shared<MSizeBox>(), FMonaBoxSize::Fill());
		auto Legacy = MButton::Create("Editor Tools", Reveal);
		Legacy->SetStyleRole(&FMonaStyles::Tool);
		Menus->AddChild(Legacy);
		if (Area.Window == Windows.Primary) Tools = Legacy;

		std::vector<std::shared_ptr<MEditorTool>> Buttons;
		auto Tool = [&](FEditorToolAction Entry, EEditorIcon Icon, EEditorIcon Checked = EEditorIcon::Count) {
			auto Button = std::make_shared<MEditorTool>(std::move(Entry), Icon, Checked == EEditorIcon::Count ? Icon : Checked);
			Button->Initialize();
			Buttons.push_back(Button);
			Toolbar->AddChild(Button, {}, {.Padding = {2, 3, 0, 3}});
		};
		auto Divider = [&] {
			Toolbar->AddChild(std::make_shared<MSeparator>(), {}, {.Padding = {5, 0, 3, 0}, .Vertical = EMonaAlign::Center});
		};
		Tool(Save, EEditorIcon::Save);
		Tool(Undo, EEditorIcon::Undo);
		Tool(Redo, EEditorIcon::Redo);
		Divider();
		Tool(Play, EEditorIcon::Play, EEditorIcon::Stop);
		Tool(Pause, EEditorIcon::Pause, EEditorIcon::Play);
		Tool(Step, EEditorIcon::Step);
		Divider();
		auto Content = MButton::Create(Drawer.Query().Label, Drawer.Execute);
		Content->SetStyleRole(&FMonaStyles::Tool);
		Toolbar->AddChild(Content, {}, {.Vertical = EMonaAlign::Center});
		Root->AddChild(Menus);
		Root->AddChild(Toolbar);
		Root->AddChild(Area.Slot, FMonaBoxSize::Fill());

		Area.RefreshBars = [Window = std::weak_ptr(Area.Window), Groups, Overflow, Buttons, Toolbar, Content, Drawer] {
			auto Host = Window.lock();
			if (!Host) return;
			const auto Width = Host->GetWindowGeometryInScreen().GetLogicalSize().x;
			for (auto& Anchor : Groups)
			{
				Anchor->SetCollapsed(Width < 480);
				Anchor->RefreshMenu();
			}
			Overflow->SetCollapsed(Width >= 480);
			Overflow->RefreshMenu();
			Toolbar->SetCollapsed(Width < 330);
			for (auto& Button : Buttons) Button->Refresh(Width < 620);
			Content->SetEnabled(Drawer.Query().bEnabled);
		};
		Area.RefreshBars();
		return Root;
	}
}
