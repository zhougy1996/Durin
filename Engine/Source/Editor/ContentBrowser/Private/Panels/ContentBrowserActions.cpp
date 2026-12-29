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
					if (const FPackageCatalogEntry Data =
						FindPackageExact(Path))
					{
						Row("Hard dependencies", std::format("{}", Data->Dependencies.size()));
						Row("Soft dependencies", std::format("{}", Data->SoftDependencies.size()));
						const FAssetReferenceIndex ReferenceIndex =
							CaptureAssetReferenceIndex();
						size_t HardReferencers = 0;
						size_t SoftReferencers = 0;
						size_t RedirectReferencers = 0;
						for (const FAssetPackageReferenceEdge& Edge :
							 ReferenceIndex.FindReferencers(Path))
							switch (Edge.Kind)
							{
							case EAssetReferenceKind::HardObject:
								++HardReferencers; break;
							case EAssetReferenceKind::SoftObject:
								++SoftReferencers; break;
							case EAssetReferenceKind::Redirect:
								++RedirectReferencers; break;
							}
						Row("Hard refs", std::format("{}", HardReferencers));
						Row("Soft refs", std::format("{}", SoftReferencers));
						Row("Redirect refs", std::format("{}", RedirectReferencers));
						Row("Reference index", ReferenceIndex.IsComplete()
							? "Complete"
							: std::format(
								"Incomplete ({} error{})",
								ReferenceIndex.GetErrors().size(),
								ReferenceIndex.GetErrors().size() == 1 ? "" : "s"));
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

	auto FContentBrowserPanel::BuildMenu(const FContentBrowserItem* Primary, std::string TreePath, EBrowserMenu Menu)
		-> std::vector<FBrowserAction>
	{
		std::vector<FBrowserAction> Actions;
		if (!GetDataSubsystem()) return Actions;
		const bool Tree = !TreePath.empty();
		const bool Folder = Primary && Primary->IsFolder();
		const auto Physical = Tree ? TreePath : Folder ? ItemAttributes::PhysicalPath(*Primary) : Model.GetCurrentPhysicalPath();
		const auto Virtual = Tree ? PhysicalToVirtualDirectory(Physical) : Folder ? Primary->GetVirtualPath() : Model.GetCurrentVirtualPath();
		const bool Writable = CanWriteDirectory(Physical, Virtual);
		const bool Edit = CanMutateContent();
		auto Current = ActionGuard();
		if (Tree)
		{
			Current = [this, Guard = std::move(Current), Physical, Virtual] {
				return Guard() && PhysicalToVirtualDirectory(Physical) == Virtual && Model.IsDirectoryAvailable(Physical);
			};
		}
		auto Add = [&](std::string Label, bool Enabled, std::function<void()> Run,
			std::string Shortcut = {}, std::string Group = {}) {
			Actions.push_back({std::move(Group), std::move(Label), std::move(Shortcut), Enabled,
				[Current, Enabled, Run = std::move(Run)] { if (Enabled && Current()) Run(); }});
		};
		auto Extensions = [&](EExtensionCategory Category, const FExtensionContext& Context, std::string Group) {
			const bool Destination = Category == EExtensionCategory::Create || Category == EExtensionCategory::Import;
			PresentExtensionMenu(Category, Context, Destination ? Writable : Edit,
				[&](const FExtensionDescriptor& Entry, bool Enabled) {
					Add(Entry.Label, Enabled, MakeExtensionAction(Entry, Context), {}, Group);
					return false;
				}, {});
		};
		if (Menu == EBrowserMenu::Import)
		{
			Extensions(EExtensionCategory::Import, MakeExtensionContext(nullptr, Physical, Virtual), {});
			return Actions;
		}
		auto AddCreationActions = [&](const FExtensionContext& Context) {
			Add("New Folder", Writable, [this, Physical, Virtual] {
				if (CanWriteDirectory(Physical, Virtual)) CreateFolder(Physical);
			}, "Ctrl+Shift+N", "Create");
			Extensions(EExtensionCategory::Create, Context, "Create");
		};
		if (Menu == EBrowserMenu::Create)
		{
			AddCreationActions(MakeExtensionContext(nullptr, Physical, Virtual));
			return Actions;
		}
		if ((Tree || Folder) && !Virtual.empty() && Virtual != "/")
		{
			auto Path = Virtual;
			if (!Path.ends_with('/')) Path += '/';
			const bool AddFavorite = !IsFavorite(Path);
			Add(AddFavorite ? "Add to Favorites" : "Remove from Favorites", true,
				[this, Path, AddFavorite] { SetFavorite(Path, AddFavorite); });
		}
		Extensions(EExtensionCategory::ContextMenu, Tree ? MakeExtensionContext(nullptr, Physical, Virtual) : MakeExtensionContext(Primary), {});
		if (!Primary || Folder)
		{
			const auto Context = MakeExtensionContext(nullptr, Physical, Virtual);
			AddCreationActions(Context);
			Extensions(EExtensionCategory::Import, Context, "Import");
		}
		if (Tree)
		{
			const bool Manage = CanManageFolder(Physical, Virtual);
			Add("Open Folder", Physical != Model.GetCurrentPhysicalPath(), [this, Physical] { NavigateToPhysical(Physical); });
			auto Begin = [this, Physical, Virtual](bool Delete) {
				if (CanManageFolder(Physical, Virtual)) FocusFolderInParent(Physical, Delete);
			};
			Add("Rename", Manage, [Begin] { Begin(false); }, "F2");
			Add("Delete", Manage, [Begin] { Begin(true); }, "Delete");
		}
		if (Primary)
		{
			const auto Item = *Primary;
			auto Command = [&](EBrowserCommand Key, const char* Label, const char* Shortcut) {
				Add(Label, CanExecute(Key, &Item), [this, Item, Key] { Execute(Key, &Item); }, Shortcut);
			};
			Command(EBrowserCommand::Open, Folder ? "Open Folder" : Item.IsRedirector() ? "Open Destination" : "Open", "Enter");
			const auto Flags = EContentBrowserItemSaveFlags::SaveOnlyIfDirty | EContentBrowserItemSaveFlags::SaveOnlyIfLoaded;
			const auto Path = ItemAttributes::PackagePath(Item);
			const bool Save = Item.CanSave(Flags), Resave = Item.CanSave(EContentBrowserItemSaveFlags::None);
			if (Save || Resave || Path.IsValid())
			{
				auto* Loaded = Path.IsValid() ? FindResidentPackage(Path) : nullptr;
				Add(Path.IsValid() ? "Save Package" : "Save", Edit && Save, [this, Item] { SaveItem(Item); });
				Add(Loaded && Loaded->IsCanonicalResaveRecommended() ? "Resave Package (recommended)" : "Resave",
					Edit && Resave, [this, Item] { ResaveItems({Item}); });
			}
			if (SelectionState.Selected.size() > 1)
				Add("Resave Selected", Edit, [this] {
					auto Selected = ContentBrowserQuery::CopySelection(Model.GetItems(), SelectionState.Selected);
					std::erase_if(Selected, [](const auto& I) { return !I.CanSave(EContentBrowserItemSaveFlags::None); });
					if (!Selected.empty()) ResaveItems(std::move(Selected));
				});
			if (Item.IsAsset() && !Item.IsRedirector() && HostContext.QueryReimport)
			{
				const auto Available = HostContext.QueryReimport(ItemAttributes::String(Item, ContentBrowserItemAttributes::Class));
				if (Available.bCanReimport) Add("Reimport (source unverified)", Edit, [this, Item] { Reimport(Item.GetVirtualPath(), false); });
				if (Available.bCanReimportFromFile) Add("Reimport From File...", Edit, [this, Item] { Reimport(Item.GetVirtualPath(), true); });
			}
			if (Path.IsValid())
			{
				const auto Index = CaptureAssetReferenceIndex();
				std::set<std::string> Sources;
				for (const auto& Edge : Index.FindReferencers(Path)) Sources.insert(Edge.SourcePackage.ToString());
				for (const auto& Source : Sources)
					Add(Source, true, [this, Source] { RevealAsset(Source); }, {}, "Reveal Referencer");
			}
			if (Item.IsRedirector())
			{
				Add("Reveal Destination", true, [this, Item] { RevealAsset(ItemAttributes::RedirectDestination(Item).ToString()); });
				Add(SelectionState.Selected.size() > 1 ? "Fix Up Selected Redirectors" : "Fix Up Redirector",
					Edit, [this, Item] { FixUpRedirector(Item); });
			}
			Command(EBrowserCommand::Duplicate, "Duplicate", "Ctrl+D");
			if (!Retained.expired() && Item.IsAsset() && !Item.IsRedirector())
				Add("Duplicate To...", Edit && CanExecute(EBrowserCommand::Duplicate, &Item), [this] { ChooseDestination(true); });
			Command(EBrowserCommand::Copy, "Copy", "Ctrl+C");
			Command(EBrowserCommand::Paste, Folder ? "Paste Into Folder" : "Paste", "Ctrl+V");
			Command(EBrowserCommand::Rename, "Rename", "F2");
			Add("Move To...", Edit && !Retained.expired() && !SelectionState.Selected.empty(), [this] { ChooseDestination(false); });
			Command(EBrowserCommand::Delete, "Delete", "Delete");
			Add("Name", true, [this, Item] { CopyToClipboard(Item.GetItemName()); }, {}, "Copy Details");
			if (Path.IsValid()) Add("Object Path", true, [this, Item] { CopyToClipboard(Item.GetVirtualPath()); }, {}, "Copy Details");
		}
		if (Tree)
			Add("Paste Into Folder", Writable && HasContentClipboard(Virtual),
				[this, Physical, Virtual] { if (CanWriteDirectory(Physical, Virtual)) PasteContent(Virtual); }, "Ctrl+V");
		else if (!Primary)
			Add("Paste", CanExecute(EBrowserCommand::Paste), [this] { Execute(EBrowserCommand::Paste); }, "Ctrl+V");
		if (!Primary || Folder)
			Add("Fix Up Redirectors in Folder", Edit && !Virtual.empty(), [this, Virtual] { FixUpFolder(Virtual); });
		if (!Primary && !Tree) Add("Fix Up All Redirectors", Edit, [this] { FixUpProject(); });
		const auto Target = Primary ? ItemAttributes::PhysicalPath(*Primary) : Physical;
		const auto Name = Primary ? Primary->GetVirtualPath() : Virtual;
		Add("Virtual Path", !Name.empty(), [this, Name] { CopyToClipboard(Name); }, {}, "Copy Details");
		Add("Physical Path", !Target.empty(), [this, Target] { CopyToClipboard(Target); }, {}, "Copy Details");
		Add("Show in Explorer", !Target.empty(), [this, Target] { ShowInExplorer(Target); });
		if (!Primary && !Tree)
		{
			Add(Model.IsShowingRedirectors() ? "Hide Redirectors" : "Show Redirectors", true,
				[this] { SetShowRedirectors(!Model.IsShowingRedirectors()); });
			Add("Browser Preferences...", true, [] { FEditorSettingsRegistry::Get().RequestOpen("editor.content-browser"); });
		}
		Add("Refresh", true, [this] { Execute(EBrowserCommand::Refresh); }, "F5");
		return Actions;
	}
}
