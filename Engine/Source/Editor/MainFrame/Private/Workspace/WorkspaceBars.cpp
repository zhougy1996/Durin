#include "Workspace/WorkspaceShell.h"

#include "Framework/Application/SlateApplication.h"
#include "Application/MonaUICommandList.h"
#include "Workspace/WorkspaceMenus.h"
#include "Docking/MDockingArea.h"
#include "EditorHostWindows.h"
#include "EditorToolbar.h"
#include "Toolkits/AssetEditorToolkit.h"
#include "Widgets/MControls.h"
#include "Widgets/MMultiBoxWidget.h"
#include "Widgets/MonaMultiBoxBuilder.h"

namespace Durin::MainFrame
{
	class MWorkspaceToolbar final : public MEditorStrip
	{
	public:
		explicit MWorkspaceToolbar(bool UnderDocumentTab) : MEditorStrip(&FMonaStyles::ToolBar, UnderDocumentTab)
		{
			Compact.Assign(*this, TAttribute<bool>::CreateLambda([this] { return GetSurfaceSize().x < 620; }));
		}
		auto IsCompact() const -> bool { return Compact.Get(); }
		FMonaMultiBoxBuilder::FExtension Playback;

	private:
		TMonaAttribute<bool, EMonaInvalidateWidgetReason::None, true> Compact;
	};

	auto FWorkspaceShell::BuildAreaContent(const std::shared_ptr<MDockingArea>& DockArea) -> FAreaContent
	{
		const auto Weak = weak_from_this();
		auto Root = std::make_shared<MVerticalBox>();
		auto Menus = std::make_shared<MEditorStrip>(&FMonaStyles::MenuBar);
		auto Commands = std::make_shared<MMultiBoxWidget>();
		Menus->AddChild(Commands, FMonaBoxSize::Fill(), {.Padding = {5, 2, 5, 2}});
		const auto Manager = LevelTabs();
		auto Toolbar = std::make_shared<MWorkspaceToolbar>(DockArea == Manager->GetPrimaryArea());
		auto Actions = Toolkit.lock()->GetHistoryCommands().Actions;
		auto Command = [&](const char* Context, const char* Id) {
			return FMonaMenuEntry::FromCommand(Actions, Actions->FindCommand(Context, Id), [Weak] {
				auto Self = Weak.lock();
				return Self && Self->Activate();
			});
		};

		FMonaMultiBoxBuilder::FOverflowItems Overflow;
		auto Assets = std::make_shared<FWorkspaceAssetMenus>();
		auto Menu = [&](std::string Title, auto Items) {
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
			auto Branch = std::make_shared<const FMonaMenu>(std::move(Entries));
			auto Anchor = Menu(Title, [Branch] { return *Branch; });
			if (Commands->AddMenu(Anchor))
				Overflow.emplace_back(Anchor, FMonaMenuEntry{.Label = std::move(Title), .SubMenu = Branch});
			return Anchor;
		};
		const auto Save = Command("EditorHistory", "SaveCurrent");
		const auto Undo = Command("EditorHistory", "Undo"), Redo = Command("EditorHistory", "Redo");
		const auto Play = Command("PlayWorld", "Toggle"), Pause = Command("PlayWorld", "Pause");
		const auto Step = Command("PlayWorld", "Step");
		FMonaMultiBoxBuilder Tools;
		Tools.AddSection("History", {Save, Undo, Redo});
		Tools.AddSection("Play", {Play});
		Toolbar->Playback = Tools.Extend("Play", {Pause, Step});
		auto File = Group("File", {Save, Command("LevelEditor", "SaveLevelAs"), Command("MainFrame", "SaveAll"),
			Command("LevelEditor", "CloseLevel"), SubMenu("Recent Assets", &FWorkspaceAssetMenus::Recent),
			Command("LevelEditor", "OpenProject"), Command("MainFrame", "Export")});
		if (!DockArea->GetManagedWindow()) FileMenu = File;
		FMonaMenu Level{Command("LevelEditor", "EditLevel"), Command("LevelEditor", "RootGameMode"),
			Command("LevelEditor", "EnableWorldPartition")};
		Group("Edit", {Undo, Redo, Command("LevelEditor", "EditMode"),
			{.Label = "Level", .SubMenu = std::make_shared<const FMonaMenu>(std::move(Level))},
			Command("MainFrame", "Preferences"), Command("MainFrame", "ProjectSettings"), Command("MainFrame", "Plugins")});
		auto Playback = Tools.MakeMenu("Play");
		Playback.insert(Playback.end(), {Command("LevelEditor", "StartAtCamera"),
			Command("LevelEditor", "PlayDetached"), Command("LevelEditor", "SimulatePhysics"),
			Command("LevelEditor", "ApplySelected"), Command("LevelEditor", "ApplyAll")});
		Group("Play", std::move(Playback));
		Group("Tools", {Command("MainFrame", "Python"), Command("MainFrame", "Upgrade")});

		FMonaMenu Panels;
		for (const auto& Panel : Manager->GetProfile().Panels)
		{
			if (Panel.Role == Dock::ETabRole::Nomad) continue;
			Dock::FKey Key{Manager->GetProfile().Scope, Panel.Id};
			Panels.push_back({Key.Panel, {
				.Execute = [Weak, Key] { if (auto Self = Weak.lock()) Self->Open(Key); },
				.CanExecute = [Weak] { return !Weak.expired(); },
				.IsChecked = [Weak, Key] {
					auto Self = Weak.lock();
					auto* Area = Self ? Self->LevelTabs()->FindArea(Key) : nullptr;
					return Area && Area->IsVisible(Key);
				}}});
		}
		Panels.push_back(Command("MainFrame", "Browser"));
		Panels.push_back(Command("MainFrame", "Console"));
		Panels.push_back(Command("MainFrame", "Activity"));
		Panels.push_back(SubMenu("Editors", &FWorkspaceAssetMenus::Editors));
		auto FloatMenu = [Weak] {
			FMonaMenu Entries;
			auto Self = Weak.lock();
			if (!Self) return Entries;
			auto& Tabs = *Self->LevelTabs();
			const auto Env = Dock::GetEnvironment(*Self->Windows.Primary);
			for (size_t I = 0; I < Env.Displays.size(); ++I)
			{
				const auto& Display = Env.Displays[I];
				for (const auto& Panel : Tabs.GetProfile().Panels)
				{
					Dock::FKey Key{Tabs.GetProfile().RegistrationScope(Panel), Panel.Id};
					auto Owner = Panel.Role == Dock::ETabRole::Nomad ? Self->GlobalTabs->FindLiveTool(Key) : Self->LevelTabs();
					auto Text = std::format("{} on display {} ({:.0f}%)", Panel.Id, I + 1, Display.Scale * 100);
					Entries.push_back({std::move(Text), {
						.Execute = [WeakOwner = std::weak_ptr(Owner), Key, Id = Display.Id, Current = Tabs.CaptureProvider(Key)] {
							Mona::FSlateApplication::Get().Defer([WeakOwner, Key, Id, Current] {
								if (auto Live = WeakOwner.lock(); Live && Live->FindArea(Key) && Current && Current()) Live->FloatTab(Key, Id);
							});
						},
						.CanExecute = [Owner = std::weak_ptr(Owner), Key] {
							auto Manager = Owner.lock();
							return Manager && Manager->FindArea(Key);
						}}});
				}
			}
			return Entries;
		};
		Panels.push_back({.Label = "Float Panel", .SubMenu = TAttribute<std::shared_ptr<const FMonaMenu>>::CreateLambda(
			[FloatMenu] { return std::make_shared<const FMonaMenu>(FloatMenu()); })});
		FMonaMenu Reset{
			{"Level Editor", {[Weak] { if (auto Self = Weak.lock()) Self->ResetLevel(); }}},
			Command("MainFrame", "ResetHost"), SubMenu("Asset Editor", &FWorkspaceAssetMenus::Reset)};
		Panels.push_back({.Label = "Reset Layout", .SubMenu = std::make_shared<const FMonaMenu>(std::move(Reset))});
		Group("Window", std::move(Panels));
		Group("Help", {Command("MainFrame", "About")});
		Commands->SetOverflow(Menu("Commands", FMonaMultiBoxBuilder::MakeOverflow(std::move(Overflow))));

		auto Compact = TAttribute<bool>::CreateLambda([WeakBar = std::weak_ptr(Toolbar)] {
			auto Bar = WeakBar.lock();
			return Bar && Bar->IsCompact();
		});
		auto Buttons = Tools.MakeToolBar([&](const FMonaMenuEntry& Entry) {
			auto Tool = [&](EEditorIcon Icon, EEditorIcon Checked = EEditorIcon::Count) {
				return MNew<MEditorTool>({Entry, Icon}, MEditorTool::FArguments{}.CheckedIcon(Checked).Compact(Compact));
			};
			if (Entry.Command == Save.Command) return Tool(EEditorIcon::Save);
			if (Entry.Command == Undo.Command) return Tool(EEditorIcon::Undo);
			if (Entry.Command == Redo.Command) return Tool(EEditorIcon::Redo);
			if (Entry.Command == Play.Command) return Tool(EEditorIcon::Play, EEditorIcon::Stop);
			if (Entry.Command == Pause.Command) return Tool(EEditorIcon::Pause, EEditorIcon::Play);
			return Tool(EEditorIcon::Step);
		}, [Actions] { return Actions->CaptureTarget(); });
		Toolbar->AddChild(Buttons, FMonaBoxSize::Fill(), {.Padding = {4, 1, 4, 1}});
		Root->AddChild(Toolbar);
		Root->AddChild(DockArea, FMonaBoxSize::Fill(), {.Padding = {.Top = 5}});

		return {Menus, Root};
	}
}
