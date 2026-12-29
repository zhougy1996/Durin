#include "Panels/ContentBrowserPanel.h"
#include "Panels/ContentBrowserExtensionPresentation.h"
#include "ContentBrowserItemAttributeHelpers.h"
#include "Asset/RegistryOperations.h"
#include "Asset/Load.h"
#include "AssetRegistry/Catalog.h"
#include "AssetRegistry/References.h"
#include "DObject/Package.h"

namespace Durin::ContentBrowser::Private
{
	namespace
	{
		auto WithoutSlash(std::string_view Path) -> std::string_view
		{
			while (Path.ends_with('/')) Path.remove_suffix(1);
			return Path;
		}

		auto ResolveStateLabel(EAssetPathResolveState State)
			-> std::string_view
		{
			switch (State)
			{
			case EAssetPathResolveState::Resolved: return "Resolved";
			case EAssetPathResolveState::ProjectionPending:
				return "Pending synchronization";
			case EAssetPathResolveState::NotFound: return "Not found";
			case EAssetPathResolveState::MissingRedirectTarget:
				return "Missing target";
			case EAssetPathResolveState::RedirectCycle: return "Cycle";
			case EAssetPathResolveState::RedirectDepthExceeded:
				return "Depth exceeded";
			case EAssetPathResolveState::UnknownTargetClass:
				return "Unknown target class";
			case EAssetPathResolveState::RedirectTypeMismatch:
				return "Type mismatch";
			case EAssetPathResolveState::CorruptRedirector:
				return "Corrupt redirector";
			}
			return "Unknown";
		}

	}

	auto FContentBrowserPanel::SelectionDetails() const -> std::vector<FDetailRow>
	{
		auto Context = MakeExtensionContext();
		if (!Context.PrimaryItem) return {};
		const auto& Item = *Context.PrimaryItem;
		std::vector<FDetailRow> Rows;
		auto Row = [&](const char* Label, std::string_view Value) { Rows.push_back({Label, std::string(Value)}); };
		if (GetSelection().Selected.size() > 1)
			Row("Selected", std::format("{} items", GetSelection().Selected.size()));
		else
		{
			Row("Type", ContentBrowserQuery::TypeLabel(Item));
			Row("Virtual", Item.GetVirtualPath().empty() ? "-" : Item.GetVirtualPath());
			Row("Physical", ItemAttributes::PhysicalPath(Item));
			if (Item.IsAsset() || Item.IsRedirector())
			{
				const FPackagePath& Path = ItemAttributes::PackagePath(Item);
				if (Path.IsValid())
				{
					if (const auto Counts = GetPackageReferenceCounts(Path))
					{
						Row("Hard dependencies", std::format("{}", Counts->HardDependencies));
						Row("Soft dependencies", std::format("{}", Counts->SoftDependencies));
						Row("Hard refs", std::format("{}", Counts->HardReferencers));
						Row("Soft refs", std::format("{}", Counts->SoftReferencers));
						Row("Redirect refs", std::format("{}", Counts->RedirectReferencers));
						if (Item.IsRedirector())
						{
							Row("Destination", ItemAttributes::RedirectDestination(Item).ToString());
							FSoftObjectPath ObjectPath;
							FSoftObjectPath::TryCreate(Item.GetVirtualPath(), ObjectPath);
							const FObjectPathResolveResult Resolution =
								ResolveAssetObjectPathForOperation(ObjectPath);
							Row("State", ResolveStateLabel(Resolution.State));
							Row("Final", Resolution.FinalPath.IsValid()
								? Resolution.FinalPath.ToString()
								: "-");
							Row("Chain", std::format("{}", Resolution.RedirectChain.size()));
						}
					}
				}
			}
		}
		for (auto& Detail : CaptureSelectionDetails(Context)) Rows.push_back(std::move(Detail));
		return Rows;
	}

	auto FContentBrowserPanel::CanWriteDirectory(std::string_view Physical, std::string_view Virtual) const -> bool
	{
		if (!CanMutateContent() || Virtual.empty() || Physical.empty()) return false;
		const auto Resolved = Model.ResolveMountPath(Physical);
		if (!Resolved || !Resolved.Mount->bContentWritable) return false;
		return WithoutSlash(Resolved.VirtualPath) == WithoutSlash(Virtual) && Model.IsDirectoryAvailable(Resolved.NormalizedPhysicalPath);
	}

	auto FContentBrowserPanel::CanManageFolder(std::string_view Physical, std::string_view Virtual) const -> bool
	{
		return CanWriteDirectory(Physical, Virtual) && std::ranges::none_of(Model.GetMounts(), [&](const auto& Mount) {
			return WithoutSlash(Mount.VirtualRoot) == WithoutSlash(Virtual);
		});
	}

	auto FContentBrowserPanel::ActionGuard() -> std::function<bool()>
	{
		// Share one snapshot across all entries, including large mixed selections.
		auto Selected = std::make_shared<const FContentBrowserItemKeySet>(SelectionState.Selected);
		return [this, Life = std::weak_ptr<void>(ExtensionLifetime), Revision = Model.GetNavigationRevision(),
			Order = Model.GetItems(), Selected] {
			if (Life.expired() || !GetDataSubsystem()) return false;
			if (Revision == Model.GetNavigationRevision() && Order.begin() == Model.GetItems().begin()
				&& *Selected == SelectionState.Selected) return true;
			SetWarning("Content changed. Open the menu again.");
			return false;
		};
	}

	auto FContentBrowserPanel::ChooseDestination(bool Duplicate) -> void
	{
		if (!CanMutateContent()) return;
		auto Items = ContentBrowserQuery::CopySelection(Model.GetItems(), SelectionState.Selected);
		if (Items.empty() || Items.size() != SelectionState.Selected.size() || (Duplicate && Items.size() != 1)) return;
		auto Submit = [this, Current = ActionGuard(), Items = std::move(Items), Duplicate](
			std::string Physical, std::string Destination) mutable {
			if (!Current()) return;
			if (!CanWriteDirectory(Physical, Destination))
			{
				SetError("The chosen folder is no longer available for writing.");
				return;
			}
			if (!Duplicate)
			{
				if (!std::ranges::all_of(Items, [&](const auto& Item) { return Item.CanMove(Destination); }))
					SetError("Cannot move this selection to the chosen directory.");
				else MoveItems(std::move(Items), std::move(Destination));
				return;
			}
			auto Sources = ResolveOperationItems(Items, HostContext);
			if (Sources.size() != 1 || !Sources.front().CanDuplicate() || !CanMutateContent())
			{
				SetError("The selected asset is no longer available for duplication.");
				return;
			}
			const auto& Source = Sources.front();
			if (std::filesystem::path(Source.GetVirtualPath()).parent_path().generic_string() == WithoutSlash(Destination))
			{
				DuplicateItem(Source);
				return;
			}
			std::string Error;
			if (!Source.CanCopy(Destination, &Error) || !Source.Copy(Destination))
				SetError(Error.empty() ? "Cannot duplicate this asset in the chosen folder." : Error);
			else if (Current()) NavigateToPhysical(Physical);
		};
		ShowDestinationPicker(Duplicate, std::move(Submit));
	}

	struct FBrowserMenuBuilder
	{
		std::function<bool()> Current;
		std::vector<FBrowserAction> Actions;
		std::string Group = "Common";

		auto Add(std::string Label, bool Enabled, std::function<void()> Run, std::string Shortcut = {}, std::string Section = {}) -> void
		{
			Actions.push_back({Section.empty() ? Group : std::move(Section), std::move(Label), std::move(Shortcut), Enabled,
				[Guard = Current, Enabled, Run = std::move(Run)] { if (Enabled && Guard()) Run(); }});
		}
	};

	class FAssetContextMenu
	{
	public:
		static auto AddMenuOptions(FBrowserMenuBuilder& Menu, FContentBrowserPanel& Panel, const FContentBrowserItem& Item,
			std::function<void(std::vector<FBrowserAction>)> ShowReferences) -> void
		{
			const bool Edit = Panel.CanMutateContent();
			Menu.Group = "Asset Actions";
			auto Command = [&](EBrowserCommand Key, const char* Label, const char* Shortcut) {
				Menu.Add(Label, Panel.CanExecute(Key, &Item), [&Panel, Item, Key] { Panel.Execute(Key, &Item); }, Shortcut);
			};
			Command(EBrowserCommand::Open, Item.IsRedirector() ? "Open Destination" : "Open", "Enter");
			const auto Flags = EContentBrowserItemSaveFlags::SaveOnlyIfDirty | EContentBrowserItemSaveFlags::SaveOnlyIfLoaded;
			const auto Path = ItemAttributes::PackagePath(Item);
			const bool Save = Item.CanSave(Flags), Resave = Item.CanSave(EContentBrowserItemSaveFlags::None);
			if (Save || Resave || Path.IsValid())
			{
				auto* Loaded = Path.IsValid() ? FindResidentPackage(Path) : nullptr;
				Menu.Add(Path.IsValid() ? "Save Package" : "Save", Edit && Save, [&Panel, Item] { Panel.SaveItem(Item); });
				Menu.Add(Loaded && Loaded->IsCanonicalResaveRecommended() ? "Resave Package (recommended)" : "Resave",
					Edit && Resave, [&Panel, Item] { Panel.ResaveItems({Item}); });
			}
			if (Panel.SelectionState.Selected.size() > 1)
				Menu.Add("Resave Selected", Edit, [&Panel] {
					auto Selected = ContentBrowserQuery::CopySelection(Panel.Model.GetItems(), Panel.SelectionState.Selected);
					std::erase_if(Selected, [](const auto& I) { return !I.CanSave(EContentBrowserItemSaveFlags::None); });
					if (!Selected.empty()) Panel.ResaveItems(std::move(Selected));
				});
			if (Item.IsAsset() && !Item.IsRedirector() && Panel.HostContext.QueryReimport)
			{
				const auto Available = Panel.HostContext.QueryReimport(ItemAttributes::String(Item, ContentBrowserItemAttributes::Class));
				if (Available.bCanReimport) Menu.Add("Reimport (source unverified)", Edit, [&Panel, Item] { Panel.Reimport(Item.GetVirtualPath(), false); });
				if (Available.bCanReimportFromFile) Menu.Add("Reimport From File...", Edit, [&Panel, Item] { Panel.Reimport(Item.GetVirtualPath(), true); });
			}
			if (Path.IsValid())
			{
				Menu.Add("Find Referencers…", true, [&Panel, Path, Show = std::move(ShowReferences), Current = Menu.Current] {
					std::vector<FBrowserAction> Results;
					for (const auto& SourcePath : GetAssetReferencerPaths(Path))
					{
						const auto Source = SourcePath.ToString();
						Results.push_back({"Referencers", Source, {}, true, [&Panel, Source, Current] {
							if (Current()) Panel.RevealAsset(Source);
						}});
					}
					if (Results.empty()) Results.push_back({"Referencers", "No referencers found", {}, false, {}});
					if (Show) Show(std::move(Results));
				}, {}, "References");
			}
			if (Item.IsRedirector())
			{
				Menu.Add("Reveal Destination", true, [&Panel, Item] { Panel.RevealAsset(ItemAttributes::RedirectDestination(Item).ToString()); });
				Menu.Add(Panel.SelectionState.Selected.size() > 1 ? "Fix Up Selected Redirectors" : "Fix Up Redirector",
					Edit, [&Panel, Item] { Panel.FixUpRedirector(Item); });
			}
			Menu.Group = "Common";
			Command(EBrowserCommand::Duplicate, "Duplicate", "Ctrl+D");
			if (!Panel.Retained.expired() && Item.IsAsset() && !Item.IsRedirector())
				Menu.Add("Duplicate To...", Edit && Panel.CanExecute(EBrowserCommand::Duplicate, &Item), [&Panel] { Panel.ChooseDestination(true); });
			Command(EBrowserCommand::Copy, "Copy", "Ctrl+C");
			Command(EBrowserCommand::Paste, "Paste", "Ctrl+V");
			Command(EBrowserCommand::Rename, "Rename", "F2");
			Menu.Add("Move To...", Edit && !Panel.Retained.expired() && !Panel.SelectionState.Selected.empty(), [&Panel] { Panel.ChooseDestination(false); });
			Command(EBrowserCommand::Delete, "Delete", "Delete");
			Menu.Add("Name", true, [&Panel, Item] { Panel.CopyToClipboard(Item.GetItemName()); }, {}, "Copy Details");
			if (Path.IsValid()) Menu.Add("Object Path", true, [&Panel, Item] { Panel.CopyToClipboard(Item.GetVirtualPath()); }, {}, "Copy Details");
		}
	};

	class FPathContextMenu
	{
	public:
		static auto AddMenuOptions(FBrowserMenuBuilder& Menu, FContentBrowserPanel& Panel, const std::string& Physical,
			const std::string& Virtual, const std::vector<FContentBrowserItem>& Folders) -> void
		{
			Menu.Group = "Folder";
			const bool Single = Folders.size() <= 1;
			if (Single && !Virtual.empty() && Virtual != "/")
			{
				auto Path = Virtual;
				if (!Path.ends_with('/')) Path += '/';
				const bool Favorite = Panel.IsFavorite(Path);
				Menu.Add(Favorite ? "Remove from Favorites" : "Add to Favorites", true,
					[&Panel, Path, Favorite] { Panel.SetFavorite(Path, !Favorite); });
			}
			if (Single)
			{
				Menu.Add("Open Folder", Physical != Panel.Model.GetCurrentPhysicalPath(),
					[&Panel, Physical] { Panel.NavigateToPhysical(Physical); });
				Menu.Add("Paste Into Folder", Panel.CanWriteDirectory(Physical, Virtual) && Panel.HasContentClipboard(Virtual),
					[&Panel, Physical, Virtual] { if (Panel.CanWriteDirectory(Physical, Virtual)) Panel.PasteContent(Virtual); });
			}
			if (Folders.empty())
			{
				const bool Manage = Panel.CanManageFolder(Physical, Virtual);
				auto Begin = [&Panel, Physical, Virtual](bool Delete) {
					if (Panel.CanManageFolder(Physical, Virtual)) Panel.FocusFolderInParent(Physical, Delete);
				};
				Menu.Add("Rename", Manage, [Begin] { Begin(false); });
				Menu.Add("Delete", Manage, [Begin] { Begin(true); });
				return;
			}
			// A mixed selection stays intact until a folder-only operation is chosen.
			auto Targets = std::make_shared<FContentBrowserSelection>();
			for (const auto& Folder : Folders) Targets->Selected.insert(Folder.GetItemKey());
			Targets->Anchor = Folders.front().GetItemKey();
			auto Select = [&Panel, Targets] { Panel.SelectionState = *Targets; };
			const bool Edit = Panel.CanMutateContent();
			if (Single)
			{
				Menu.Add("Duplicate", Edit && Folders.front().CanDuplicate(), [&Panel, Select] {
					if (Panel.CanMutateContent()) { Select(); Panel.Execute(EBrowserCommand::Duplicate); }
				});
				Menu.Add("Rename", Edit && Folders.front().CanRename(), [&Panel, Select] {
					if (Panel.CanMutateContent()) { Select(); Panel.Execute(EBrowserCommand::Rename); }
				});
			}
			Menu.Add("Copy", true, [&Panel, Select] { Select(); Panel.Execute(EBrowserCommand::Copy); });
			Menu.Add("Move To...", Edit && !Panel.Retained.expired(), [&Panel, Select] {
				if (Panel.CanMutateContent()) { Select(); Panel.ChooseDestination(false); }
			});
			Menu.Add("Delete", Edit && std::ranges::any_of(Folders, [](const auto& Item) { return Item.CanDelete(); }),
				[&Panel, Select] { if (Panel.CanMutateContent()) { Select(); Panel.Execute(EBrowserCommand::Delete); } });
		}
	};

	auto FContentBrowserPanel::BuildMenu(const FContentBrowserItem* Primary, std::string TreePath, EBrowserMenu Menu,
		std::function<void(std::vector<FBrowserAction>)> ShowReferences) -> std::vector<FBrowserAction>
	{
		if (!GetDataSubsystem()) return {};
		std::vector<FContentBrowserItem> Folders;
		if (Primary && TreePath.empty() && Menu == EBrowserMenu::Context)
		{
			if (SelectionState.Selected.contains(Primary->GetItemKey()) && std::ranges::any_of(SelectionState.Selected,
				[](const auto& Key) { return Key.GetItemType() == EContentBrowserItemFlags::Type_Folder; }))
			{
				for (const auto& Item : Model.GetItems())
					if (Item.IsFolder() && SelectionState.Selected.contains(Item.GetItemKey())) Folders.push_back(Item);
			}
			else if (Primary->IsFolder()) Folders.push_back(*Primary);
			if (!Folders.empty()) Primary = &Folders.front();
		}
		const bool Tree = !TreePath.empty();
		const bool Folder = Tree || !Folders.empty();
		const bool Single = Folders.size() <= 1;
		const auto Physical = Tree ? TreePath : Folder ? ItemAttributes::PhysicalPath(*Primary) : Model.GetCurrentPhysicalPath();
		const auto Virtual = Tree ? PhysicalToVirtualDirectory(Physical) : Folder ? Primary->GetVirtualPath() : Model.GetCurrentVirtualPath();
		const bool Writable = Single && CanWriteDirectory(Physical, Virtual);
		const bool Edit = CanMutateContent();
		FBrowserMenuBuilder Builder{ActionGuard()};
		if (Folder && Single && !Physical.empty())
			Builder.Current = [this, Guard = Builder.Current, Physical, Virtual] {
				return Guard() && WithoutSlash(PhysicalToVirtualDirectory(Physical)) == WithoutSlash(Virtual) && Model.IsDirectoryAvailable(Physical);
			};
		auto Extensions = [&](EExtensionCategory Category, const FExtensionContext& Context, std::string Group) {
			const bool Destination = Category == EExtensionCategory::Create || Category == EExtensionCategory::Import;
			PresentExtensionMenu(Category, Context, Destination ? Writable : Edit,
				[&](const FExtensionDescriptor& Entry, bool Enabled) {
					Builder.Add(Entry.Label, Enabled, MakeExtensionAction(Entry, Context), {}, Group);
					return false;
				}, {});
		};
		if (Menu == EBrowserMenu::Context)
		{
			auto Context = Tree ? MakeExtensionContext(nullptr, Physical, Virtual) : MakeExtensionContext(Primary);
			if (!Folders.empty()) Context.Selection = Folders;
			Extensions(EExtensionCategory::ContextMenu, Context, Folder ? "Folder" : "Asset Actions");
		}
		if (Single && (!Primary || Folder))
		{
			const auto Context = MakeExtensionContext(nullptr, Physical, Virtual);
			if (Menu != EBrowserMenu::Import)
			{
				Builder.Add("New Folder", Writable, [this, Physical, Virtual] {
					if (CanWriteDirectory(Physical, Virtual)) CreateFolder(Physical);
				}, Folder ? "" : "Ctrl+Shift+N", "Create");
				Extensions(EExtensionCategory::Create, Context, "Create");
			}
			if (Menu != EBrowserMenu::Create) Extensions(EExtensionCategory::Import, Context, "Import");
		}
		if (Menu != EBrowserMenu::Context) return std::move(Builder.Actions);
		if (Folder) FPathContextMenu::AddMenuOptions(Builder, *this, Physical, Virtual, Folders);
		else if (Primary) FAssetContextMenu::AddMenuOptions(Builder, *this, *Primary, std::move(ShowReferences));
		else
		{
			Builder.Add("Paste", CanExecute(EBrowserCommand::Paste), [this] { Execute(EBrowserCommand::Paste); }, "Ctrl+V");
			Builder.Add("Fix Up All Redirectors", Edit, [this] { FixUpProject(); });
			Builder.Add(Model.IsShowingRedirectors() ? "Hide Redirectors" : "Show Redirectors", true,
				[this] { SetShowRedirectors(!Model.IsShowingRedirectors()); });
			Builder.Add("Browser Preferences...", true, [] { FEditorSettingsRegistry::Get().RequestOpen("editor.content-browser"); });
		}
		if (Single)
		{
			if (!Primary || Folder)
				Builder.Add("Fix Up Redirectors in Folder", Edit && !Virtual.empty(), [this, Virtual] { FixUpFolder(Virtual); });
			const auto Target = Primary ? ItemAttributes::PhysicalPath(*Primary) : Physical;
			const auto Name = Primary ? Primary->GetVirtualPath() : Virtual;
			Builder.Add("Virtual Path", !Name.empty(), [this, Name] { CopyToClipboard(Name); }, {}, "Copy Details");
			Builder.Add("Physical Path", !Target.empty(), [this, Target] { CopyToClipboard(Target); }, {}, "Copy Details");
			Builder.Add("Show in Explorer", !Target.empty(), [this, Target] { ShowInExplorer(Target); }, {}, "Explore");
		}
		Builder.Add("Refresh", true, [this] { Execute(EBrowserCommand::Refresh); }, "F5", "Common");
		return std::move(Builder.Actions);
	}
}
