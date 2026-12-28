#include "Workspace/WorkspaceShell.h"

#include "Application/MonaUICommandList.h"
#include "Workspace/WorkspaceMenus.h"
#include "Docking/MDockingArea.h"
#include "EditorHostWindows.h"
#include "EditorToolbar.h"
#include "Toolkits/AssetEditorToolkit.h"
#include "Widgets/MControls.h"
#include "Widgets/MMultiBoxWidget.h"

namespace Durin::MainFrame
{
	class MWorkspaceToolbar final : public MEditorStrip
	{
	public:
		MWorkspaceToolbar() : MEditorStrip(&FMonaStyles::ToolBar)
		{
			Mode.Assign(*this, TAttribute<EMode>::CreateLambda([this] {
				const auto Width = GetSurfaceSize().x;
				if (Width < 330) return EMode::Hidden;
				return Width < 620 ? EMode::Icons : EMode::Labels;
			}), [this](EMode Value) { SetCollapsed(Value == EMode::Hidden); });
		}

		auto IsCompact() const -> bool { return Mode.Get() == EMode::Icons; }

	private:
		enum class EMode { Labels, Icons, Hidden };
		TMonaAttribute<EMode, EMonaInvalidateWidgetReason::None, true> Mode;
	};

	auto FWorkspaceShell::BuildAreaContent(const Dock::FEnvironment& Env, FAreaHost& Area) -> FAreaContent
	{
		const auto Weak = weak_from_this();
		auto Root = std::make_shared<MVerticalBox>();
		auto Menus = std::make_shared<MEditorStrip>(&FMonaStyles::MenuBar);
		auto Commands = std::make_shared<MMultiBoxWidget>();
		Menus->AddChild(Commands, FMonaBoxSize::Fill());
		auto Toolbar = std::make_shared<MWorkspaceToolbar>();
		auto Actions = Toolkit.lock()->GetHistoryCommands().Actions;
		auto Command = [&](const char* Context, const char* Id) {
			return FMonaMenuEntry::FromCommand(Actions, Actions->FindCommand(Context, Id), [Weak] {
				auto Self = Weak.lock();
				return Self && Self->Activate();
			});
		};

		FMonaMenu All;
		auto Assets = std::make_shared<FWorkspaceAssetMenus>();
		auto Menu = [&](std::string Title, FMonaMenu Items) {
			return MMenuAnchor::CreateMenu(std::move(Title), std::move(Items),
				[Actions, Assets, Owner = Toolkit] {
					if (auto Session = Owner.lock())
						if (auto* Host = Session->GetAssetEditorSubsystem()) Assets->Capture(*Host);
					return Actions->CaptureTarget();
				});
		};
		auto SubMenu = [Assets](const char* Label, auto Member) -> FMonaMenuEntry {
			return {.Label = Label, .SubMenu = TAttribute<std::shared_ptr<const FMonaMenu>>::CreateLambda(
				[Assets, Member] { return Assets.get()->*Member; })};
		};
		auto Group = [&](std::string Title, FMonaMenu Entries) {
			All.push_back({.Label = Title, .SubMenu = std::make_shared<const FMonaMenu>(Entries)});
			auto Anchor = Menu(std::move(Title), std::move(Entries));
			Commands->AddMenu(Anchor);
			return Anchor;
		};
		const auto Save = Command("EditorHistory", "SaveCurrent");
		const auto Undo = Command("EditorHistory", "Undo"), Redo = Command("EditorHistory", "Redo");
		const auto Play = Command("PlayWorld", "Toggle"), Pause = Command("PlayWorld", "Pause");
		const auto Step = Command("PlayWorld", "Step"), Drawer = Command("MainFrame", "ContentDrawer");
		auto File = Group("File", {Save, Command("LevelEditor", "SaveLevelAs"), Command("MainFrame", "SaveAll"),
			Command("LevelEditor", "CloseLevel"), Command("LevelEditor", "EditLevel"),
			Command("LevelEditor", "RootGameMode"), Command("LevelEditor", "EnableWorldPartition"),
			SubMenu("Recent Assets", &FWorkspaceAssetMenus::Recent), Command("LevelEditor", "OpenProject"), Command("MainFrame", "Export")});
		if (Area.Window == Windows.Primary) FileMenu = File;
		Group("Edit", {Undo, Redo, Command("LevelEditor", "EditMode"), Command("MainFrame", "Preferences"), Command("MainFrame", "ProjectSettings"),
			Command("MainFrame", "Plugins")});
		Group("Play", {Play, Pause, Step, Command("LevelEditor", "StartAtCamera"),
			Command("LevelEditor", "PlayDetached"), Command("LevelEditor", "SimulatePhysics"),
			Command("LevelEditor", "ApplySelected"), Command("LevelEditor", "ApplyAll")});
		Group("Tools", {Drawer, Command("MainFrame", "ConsoleDrawer"), Command("MainFrame", "Activity"),
			Command("MainFrame", "Upgrade"), Command("MainFrame", "Python")});

		FMonaMenu Panels, Floats;
		for (const auto& Panel : Level.GetProfile().Panels)
		{
			Dock::FKey Key{Level.GetProfile().Scope, Panel.Id};
			Panels.push_back({Key.Panel, {
				.Execute = [Weak, Key] { if (auto Self = Weak.lock()) Self->Open(Key.Panel); },
				.CanExecute = [Weak] { return !Weak.expired(); },
				.IsChecked = [Weak, Key] {
					auto Self = Weak.lock();
					return Self && std::ranges::any_of(Self->Areas,
						[&](const auto& Host) { return Host.DockArea->IsVisible(Key); });
				}}});
		}
		for (size_t I = 0; I < Env.Displays.size(); ++I)
		{
			const auto& Display = Env.Displays[I];
			for (const auto& Panel : Level.GetProfile().Panels)
			{
				Dock::FEdit Edit{.Action = Dock::EAction::Float, .Key = {Level.GetProfile().Scope, Panel.Id},
					.Bounds = {Display.Id, 64, 64}};
				auto Text = std::format("{} on display {} ({:.0f}%)", Panel.Id, I + 1, Display.Scale * 100);
				Floats.push_back({std::move(Text), {
					.Execute = [Weak, Edit] { if (auto Self = Weak.lock()) Self->Request(Edit); },
					.CanExecute = [Weak, Key = Edit.Key] {
						auto Self = Weak.lock();
						return Self && std::ranges::any_of(Self->Areas,
							[&](const auto& Host) { return Host.DockArea->ContainsTab(Key); });
					}}});
			}
		}
		Panels.push_back({"Reset Level Layout", {[Weak] { if (auto Self = Weak.lock()) Self->Request({Dock::EAction::Reset}); }}});
		Panels.push_back(Command("MainFrame", "ResetHost"));
		Panels.push_back(SubMenu("Editors", &FWorkspaceAssetMenus::Editors));
		Panels.push_back(SubMenu("Reset Asset Editor Layout", &FWorkspaceAssetMenus::Reset));
		Panels.push_back(Command("MainFrame", "Console"));
		Panels.push_back(Command("MainFrame", "Browser"));
		Group("Window", std::move(Panels));
		if (!Floats.empty()) Group("Float", std::move(Floats));
		Group("Help", {Command("MainFrame", "About")});
		auto Overflow = Menu("Commands", std::move(All));
		Commands->SetOverflow(Overflow);

		auto Compact = TAttribute<bool>::CreateLambda([WeakBar = std::weak_ptr(Toolbar)] {
			auto Bar = WeakBar.lock();
			return Bar && Bar->IsCompact();
		});
		auto Tool = [&](FMonaMenuEntry Entry, EEditorIcon Icon, EEditorIcon Checked = EEditorIcon::Count) {
			auto Button = MEditorTool::Create(std::move(Entry), Icon, MEditorTool::FArguments{}.CheckedIcon(Checked).Compact(Compact));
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
		Root->AddChild(Toolbar);
		Root->AddChild(Area.DockArea, FMonaBoxSize::Fill());

		return {Menus, Root};
	}
}
