#include "Misc/FeedbackContext.h"
#include "ContentBrowserItemAttributeHelpers.h"
#include "Panels/ContentBrowserPanel.h"
#include "Misc/ContentFilesystem.h"
#include "Misc/ContentChanges.h"

#include "AssetRegistry/Catalog.h"
#include "Assets/ContentBrowserThumbnailReferences.h"
#include "Misc/Paths.h"
#include "Misc/MountPaths.h"
#include "Panels/ContentBrowserPanelView.h"
#include "Panels/ContentBrowserExtensionPresentation.h"
#include "Profiling/Profiling.h"

#ifdef _WIN32
	#include <shellapi.h>
#endif

namespace Durin::ContentBrowser::Private
{
	namespace
	{
		// Shared by browser panels. The system clipboard token invalidates this
		// snapshot when another application or Copy Details replaces the clipboard.
		std::vector<FContentBrowserItem> CopiedContent;
		std::string CopiedContentToken;
		uint64 CopySerial = 0;
	}

	auto FContentBrowserPanel::DispatchHostPresenters(
		EHostPhase Phase, bool bInAllowAssetMutation) -> void
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("ContentBrowser.HostPresenters");
		if (AdmissionState != EAdmissionState::Accepting)
			return;
		bAllowAssetMutation = bInAllowAssetMutation;
		const auto Presenters = CaptureHostPresenters();
		for (const auto& Extension : *Presenters)
			(void)DispatchHostPresentation(
				Extension, Phase, bInAllowAssetMutation, {.Lifetime = ExtensionLifetime, .bHasLifetime = true,
					.AssetEditors = HostContext.AssetEditors, .CanMutateContent = HostContext.CanMutateContent});
	}

	auto FContentBrowserPanel::MakeExtensionAction(const FExtensionDescriptor& Extension, FExtensionContext Context)
		-> std::function<void()>
	{
		// Reacquire by serial at dispatch. Never keep feature callbacks across unload.
		return [this, Lifetime = std::weak_ptr<void>(ExtensionLifetime), Id = Extension.Id,
			Serial = Extension.RegistrationSerial, Category = Extension.Category, Context = std::move(Context)] {
			if (Lifetime.expired() || AdmissionState != EAdmissionState::Accepting) return;
			const auto Entries = CaptureExtensions(Category);
			const auto Entry = std::ranges::find(Entries, Id, &FExtensionDescriptor::Id);
			if (Entry == Entries.end() || Entry->RegistrationSerial != Serial) return;
			const bool Destination = Category == EExtensionCategory::Create || Category == EExtensionCategory::Import;
			if (Destination && !CanWriteDirectory(Context.PhysicalDirectory, Context.VirtualDirectory)) return;
			const bool NeedsTools = Entry->HostPhase == EHostPhase::Draw && Entry->PresentHost;
			const bool Invoked = InvokeExtension(*Entry, {
				.Context = Context,
				.bAllowAssetMutation = CanMutateContent(),
				.RevealAsset = [this, Lifetime](std::string_view Path) { return !Lifetime.expired() && RevealAsset(Path); },
				.RevealDirectory = [this, Lifetime](std::string_view Path) { return !Lifetime.expired() && RevealDirectory(Path); },
				.OpenAsset = [this, Lifetime](std::string_view Path, std::string_view Class) {
					return !Lifetime.expired() && HostContext.OpenAsset && HostContext.OpenAsset(std::string(Path), std::string(Class));
				},
				.ReportError = [this, Lifetime](std::string Message) { if (!Lifetime.expired()) SetError(std::move(Message)); },
				.Host = {.Lifetime = Lifetime, .bHasLifetime = true, .AssetEditors = HostContext.AssetEditors,
					.CanMutateContent = [this, Lifetime, Destination, Physical = Context.PhysicalDirectory, Virtual = Context.VirtualDirectory] {
						return !Lifetime.expired() && (Destination ? CanWriteDirectory(Physical, Virtual) : CanMutateContent());
					}},
			});
			if (Invoked && NeedsTools && !Lifetime.expired() && HostContext.RevealTools) HostContext.RevealTools();
		};
	}

	auto FContentBrowserPanel::SelectedItem() const -> const FContentBrowserItem*
	{
		if (SelectionState.Selected.size() != 1) return nullptr;
		for (const auto& Item : Model.GetItems())
			if (SelectionState.Selected.contains(Item.GetItemKey())) return &Item;
		return nullptr;
	}

	auto FContentBrowserPanel::CanExecute(EBrowserCommand Command, const FContentBrowserItem* Target) const -> bool
	{
		if (!GetDataSubsystem()) return false;
		switch (Command)
		{
		case EBrowserCommand::Refresh: return true;
		case EBrowserCommand::Copy: return !SelectionState.Selected.empty() && (!Target || !Target->InternalItems.empty());
		case EBrowserCommand::Paste:
			return CanMutateContent() && HasContentClipboard(Target && Target->IsFolder() ? Target->GetVirtualPath() : Model.GetCurrentVirtualPath());
		case EBrowserCommand::Delete: return CanMutateContent() && CanDeleteSelection();
		case EBrowserCommand::NewFolder: return CanMutateContent() && !Model.GetCurrentPhysicalPath().empty();
		case EBrowserCommand::Open:
			if (!Target) Target = SelectedItem();
			return Target && (Target->IsFolder() || Target->CanEdit());
		case EBrowserCommand::Rename:
		case EBrowserCommand::Duplicate:
			if (!CanMutateContent()) return false;
			if (!Target) Target = SelectedItem();
			if (!Target || SelectionState.Selected.size() != 1 || !SelectionState.Selected.contains(Target->GetItemKey())) return false;
			return Command == EBrowserCommand::Rename ? Target->CanRename() : Target->CanDuplicate();
		default: return false;
		}
	}

	auto FContentBrowserPanel::Execute(EBrowserCommand Command, const FContentBrowserItem* Target) -> void
	{
		// Hold the published range through provider dispatch. A deferred click may outlive its row.
		const auto Items = Model.GetItems();
		if (Target)
		{
			const auto Key = Target->GetItemKey();
			const auto Current = std::ranges::find_if(Items, [&](const auto& Item) { return Item.GetItemKey() == Key; });
			if (Current == Items.end()) return;
			Target = &*Current;
		}
		else if (Command == EBrowserCommand::Open || Command == EBrowserCommand::Rename || Command == EBrowserCommand::Duplicate)
		{
			Target = SelectedItem();
			if (!Target) return;
		}
		if (!CanExecute(Command, Target)) return;
		switch (Command)
		{
		case EBrowserCommand::Open: OpenItem(*Target); break;
		case EBrowserCommand::Rename: BeginRename(*Target); break;
		case EBrowserCommand::Duplicate: DuplicateItem(*Target); break;
		case EBrowserCommand::Copy: CopyContentSelection(); break;
		case EBrowserCommand::Paste: PasteContent(Target && Target->IsFolder() ? Target->GetVirtualPath() : std::string_view{}); break;
		case EBrowserCommand::Delete: DeleteSelection(); break;
		case EBrowserCommand::NewFolder: CreateFolder(Model.GetCurrentPhysicalPath()); break;
		case EBrowserCommand::Refresh: Refresh(); break;
		}
	}

	auto FContentBrowserPanel::Reimport(std::string_view Path, bool FromFile) -> void
	{
		if (!CanMutateContent() || !HostContext.Reimport) return;
		HostContext.Reimport(FromFile, std::string(Path), [this, Lifetime = std::weak_ptr<void>(ExtensionLifetime)](std::string Message) {
			if (!Lifetime.expired()) SetError(std::move(Message));
		});
	}

	auto FContentBrowserPanel::CanDeleteSelection() const -> bool
	{
		size_t Count = 0;
		bool Allowed = false;
		for (const auto& Item : Model.GetItems())
			if (SelectionState.Selected.contains(Item.GetItemKey())) { Allowed |= Item.CanDelete(); ++Count; }
		return Allowed && Count == SelectionState.Selected.size();
	}

	auto FContentBrowserPanel::CanMutateContent() const -> bool
	{
		return GetDataSubsystem() && HostContext.CanMutateContent();
	}
	auto FContentBrowserPanel::ResolveOperationItems(std::span<const FContentBrowserItem> Items, const FContentBrowserOperationContext& Context) const -> std::vector<FContentBrowserItem>
	{
		std::vector<FContentBrowserItem> Result;
		for (const auto& Item : Items)
		{
			if (Item.InternalItems.empty()) return {};
			FContentBrowserItem Fresh;
			if (auto* Service = GetDataSubsystem()) Service->EnumerateItemsAtPath(Item.GetVirtualPath(), [&](FContentBrowserItem&& Candidate) {
				if (Candidate.GetItemKey() != Item.GetItemKey()) return true;
				Fresh = std::move(Candidate); return false;
			}, Context);
			if (Fresh.InternalItems.size() != Item.InternalItems.size()) return {};
			for (const auto& Data : Item.InternalItems)
				if (!Data.GetOwnerDataSource() || std::ranges::none_of(Fresh.InternalItems, [&](const auto& Current) {
					return Current.GetOwnerDataSource() && Current.GetContributionKey() == Data.GetContributionKey();
				})) return {};
			Result.push_back(std::move(Fresh));
		}
		return Result;
	}

	auto FContentBrowserPanel::MakeRequestHost(FContentBrowserHostContext InHost) -> FContentBrowserHostContext
	{
		const std::weak_ptr<void> Lifetime = ExtensionLifetime;
		InHost.CanMutateContent = [this, Lifetime, Allow = InHost.CanMutateContent] {
			return !Lifetime.expired() && AdmissionState == EAdmissionState::Accepting && bAllowAssetMutation && (!Allow || Allow());
		};
		InHost.ReportDiagnostic = [this, Lifetime](ELogLevel Level, std::string_view Message) {
			DURIN_LOG(Level, "Content Browser: {}", Message);
			if (Lifetime.expired()) return;
			if (Level >= ELogLevel::Error)
				SetError("Content Browser operation failed. See Console for details.");
			else if (Level == ELogLevel::Warn)
				SetWarning("Content Browser operation reported warnings. See Console for details.");
		};
		if (InHost.OpenAsset) InHost.OpenAsset = [Lifetime, Open = InHost.OpenAsset](const std::string& Path, const std::string& Class) { return !Lifetime.expired() && Open(Path, Class); };
		return InHost;
	}
	auto FContentBrowserPanel::GetDataSubsystem() const -> DContentBrowserDataSubsystem*
	{
		auto* Data = HostContext.DataSubsystem.Get();
		return Data && Data->IsActive() && AdmissionState == EAdmissionState::Accepting ? Data : nullptr;
	}
	auto FContentBrowserPanel::CollectItemData(std::span<const FContentBrowserItem> Items) -> std::vector<FContentBrowserItemData>
	{
		std::vector<FContentBrowserItemData> Result;
		for (const auto& Item : Items)
			Result.insert(Result.end(), Item.InternalItems.begin(), Item.InternalItems.end());
		return Result;
	}
	auto FContentBrowserPanel::FindItemAtPath(std::string_view Path) const -> FContentBrowserItem
	{
		FContentBrowserItem Result;
		if (auto* Data = GetDataSubsystem()) Data->EnumerateItemsAtPath(Path, [&](FContentBrowserItem&& Item) {Result=std::move(Item);return false; }, HostContext);
		return Result;
	}
	auto FContentBrowserPanel::MoveItems(std::vector<FContentBrowserItem> Items, std::string Destination) -> bool
	{
		if (!CanMutateContent()) return false;
		auto Current = ResolveOperationItems(Items, HostContext);
		auto* Data = GetDataSubsystem();
		if (!Data || !CanMutateContent() || Current.size() != Items.size()) return false;
		const auto Result = Data->BulkMoveItems(CollectItemData(Current), Destination);
		ApplyTransferResult(Result, true);
		return Result;
	}

	auto FContentBrowserPanel::SaveItem(const FContentBrowserItem& Item) -> void
	{
		if (!CanMutateContent()) return;
		ApplySaveResult(Item.Save(EContentBrowserItemSaveFlags::SaveOnlyIfDirty | EContentBrowserItemSaveFlags::SaveOnlyIfLoaded));
	}

	auto FContentBrowserPanel::ApplyTransferResult(bool Success, bool) -> void
	{
		if (!Success) SetError("Content was not transferred. See Console for details.");
	}
	auto FContentBrowserPanel::ApplySaveResult(bool Success) -> void
	{
		if (!Success) SetError("Content was not saved. See Console for details.");
	}

	auto FContentBrowserPanel::ResaveItems(std::vector<FContentBrowserItem> Items) -> void
	{
		if (!CanMutateContent()) return;
		if (auto* Data = GetDataSubsystem()) ApplySaveResult(Data->BulkSaveItems(CollectItemData(Items), EContentBrowserItemSaveFlags::None));
	}

	FContentBrowserPanel::FContentBrowserPanel(FPresentationSettings InSettings,
		FSavePresentationSettings InSaveSettings, FContentBrowserHostContext InHost, FBrowserClipboard InClipboard)
		: ClipboardAccess(std::move(InClipboard))
		, PresentationSettings(std::move(InSettings))
		, SavePresentationSettings(std::move(InSaveSettings))
		, HostContext(MakeRequestHost(std::move(InHost)))
		, DataQuery(HostContext.DataSubsystem, HostContext)
		, Model(DataQuery)
		, ThumbnailReferences(std::make_unique<FContentBrowserThumbnailReferences>())
	{
		if (auto* Data = GetDataSubsystem())
		{
			const std::weak_ptr<void> Lifetime = ExtensionLifetime;
			ItemDataUpdatedHandle = Data->OnItemDataUpdated().AddLambda([this, Lifetime](std::span<const FContentBrowserItemDataUpdate> Updates) {
				if (!Lifetime.expired() && GetDataSubsystem()) ApplyItemDataUpdates(Updates);
			});
			ItemDataRefreshedHandle = Data->OnItemDataRefreshed().AddLambda([this, Lifetime] {
				if (!Lifetime.expired()) ThumbnailReferences->Clear();
			});
		}

		Model.RefreshMountSnapshot();
		RestoreViewSettings(PresentationSettings);
		if (!PresentationSettings.LastDirectory.empty())
			NavigateToPhysical(
				PresentationSettings.LastDirectory);
		if (Model.GetCurrentVirtualPath().empty())
		{
			for (const FContentBrowserModel::FMountSnapshot& Mount :
				 Model.GetMounts())
				if (NavigateToPhysical(Mount.PhysicalRoot))
					break;
		}
		SettingsPage = FEditorSettingsPageRegistration({
			.Id = "editor.content-browser", .Label = "Content Browser",
			.Keywords = "grid details view thumbnail icon size lock hidden files folders paste save assets",
			.Description = "Configure the browser view and asset operations.",
			.Describe = [this](ISettingsForm& Form) { DescribePreferences(Form); },
			.Reset = [this] { return ResetPreferences(); },
		});
	}

	FContentBrowserPanel::~FContentBrowserPanel()
	{
		StopRequestAdmission();
		SettingsPage = {};
	}

	auto FContentBrowserPanel::Tick() -> void
	{
		if (AdmissionState != EAdmissionState::Accepting) return;
		DURIN_PROFILE_CPU_ZONE_NAMED("ContentBrowser.PrepareForDraw");
		// The host browser is constructed after workspace modules register their
		// thumbnail renderers. Rebuild the restored directory snapshot once
		// those registrations have completed and the panel is first submitted.
		if (bRefreshItemsOnFirstTick)
		{
			RefreshItemsSnapshot();
			bRefreshItemsOnFirstTick = false;
		}

		RefreshMountSnapshot();
		if (Model.PumpPendingSnapshots() || bSelectionRepairDeferred) RepairSelection();
		CompletePendingItemAction();
		if (const uint64 Revision = GetPresentationRevision(); Revision != PresentationRevision)
		{
			PresentationRevision = Revision;
			Model.RebuildItems();
			RepairSelection();
		}
	}

	auto FContentBrowserPanel::TakeRevealIndex() -> std::optional<int32>
	{
		if (AdmissionState != EAdmissionState::Accepting || !PendingReveal.IsValid() || Model.IsLoading()) return {};
		const auto Key = std::exchange(PendingReveal, FContentBrowserItemKey{});
		if (!SelectionState.Selected.contains(Key)) return {};
		const auto& Items = Model.GetItems();
		const auto It = std::ranges::find_if(Items, [&](const auto& Item) { return Item.GetItemKey() == Key; });
		if (It == Items.end()) return {};
		return static_cast<int32>(std::distance(Items.begin(), It));
	}

	auto FContentBrowserPanel::MakeExtensionContext(const FContentBrowserItem* PrimaryItem,
		std::string_view TargetPhysicalDirectory, std::string_view TargetVirtualDirectory) const
		-> FExtensionContext
	{
		auto Context = BuildExtensionContext(ContentBrowserQuery::CopySelection(Model.GetItems(), SelectionState.Selected), SelectionState.Selected,
			Model.GetCurrentPhysicalPath(), Model.GetCurrentVirtualPath(), PrimaryItem,
			TargetPhysicalDirectory, TargetVirtualDirectory);
		Context.CatalogRevision = GetAssetCatalogRevision();
		return Context;
	}

	auto FContentBrowserPanel::RevealDirectory(
		std::string_view DirectoryPath) -> bool
	{
		if (AdmissionState != EAdmissionState::Accepting)
			return false;
		const auto Resolved =
			FMountPaths::ResolveAssetPath(DirectoryPath);
		if (!Resolved)
		{
			SetError((Resolved ? std::string{} : ToString(Resolved.error())));
			return false;
		}
		if (!NavigateToPhysical(Resolved->PhysicalPath.generic_string()))
		{
			SetError(
				"The requested directory is not part of an automatically scanned Content Browser mount.");
			return false;
		}
		return true;
	}

	auto FContentBrowserPanel::RefreshMountSnapshot() -> void
	{
		const bool HadDirectory = !Model.GetCurrentPhysicalPath().empty();
		Model.RefreshMountSnapshot();
		if (HadDirectory && Model.GetCurrentPhysicalPath().empty()) OnNavigated();
	}

	auto FContentBrowserPanel::PhysicalToVirtualDirectory(
		std::string_view PhysicalPath) const -> std::string
	{
		return Model.PhysicalToVirtualDirectory(PhysicalPath);
	}

	auto FContentBrowserPanel::NavigateToPhysical(
		std::string_view PhysicalPath,
		bool bAddHistory) -> bool
	{
		if (AdmissionState != EAdmissionState::Accepting) return false;
		const auto PreviousNavigation = Model.GetNavigationRevision();
		if (!Model.NavigateToPhysical(PhysicalPath, bAddHistory) && !Model.NavigateToVirtual(PhysicalPath, bAddHistory)) return false;
		if (Model.GetNavigationRevision() != PreviousNavigation) OnNavigated();
		return true;
	}

	auto FContentBrowserPanel::NavigateHistory(int32 Delta) -> void
	{
		if (AdmissionState != EAdmissionState::Accepting) return;
		const auto PreviousNavigation = Model.GetNavigationRevision();
		if (Model.NavigateHistory(Delta) && Model.GetNavigationRevision() != PreviousNavigation) OnNavigated();
	}

	auto FContentBrowserPanel::OnNavigated() -> void
	{
		CancelRename();
		ClearSelection();
		PendingItemAction.reset();
		ThumbnailReferences->CancelPendingRequests();
		bResetContentScroll = true;
	}

	auto FContentBrowserPanel::Refresh() -> void
	{
		const auto Result = Model.RescanRegistry();
		if (!Result)
		{
			SetError(Result.error().ToString());
			return;
		}
		if (Model.GetCurrentPhysicalPath().empty() && !Model.GetCurrentVirtualPath().empty())
		{
			Model.RefreshMountSnapshot();
			RefreshItemsSnapshot();
			return;
		}
		ThumbnailReferences->ApplyContentChanges({.bFullRefresh = true});
		ThumbnailReferences->CancelPendingRequests();
		const std::string AvailableDirectory =
			Model.FindNearestAvailableDirectory(Model.GetCurrentPhysicalPath());
		Model.RefreshMountSnapshot();
		if (!AvailableDirectory.empty()
			&& AvailableDirectory != Model.GetCurrentPhysicalPath()
			&& NavigateToPhysical(AvailableDirectory))
			return;
		if (Model.GetCurrentPhysicalPath().empty()
			|| AvailableDirectory.empty()
			|| !Model.ResolveMountPath(Model.GetCurrentPhysicalPath()))
		{
			for (const FContentBrowserModel::FMountSnapshot& Mount :
				 Model.GetMounts())
				if (NavigateToPhysical(Mount.PhysicalRoot)) return;
		}
		RefreshItemsSnapshot();
	}

	auto FContentBrowserPanel::ApplyItemDataUpdates(std::span<const FContentBrowserItemDataUpdate> Updates) -> void
	{
		FContentChangeBatch FileChanges;
		const auto FileSource = DataQuery.FindSourceKey(FName("File"));
		for (const auto& Update : Updates)
		{
			SelectionState.Apply(Update, Model.GetItemsSnapshot());
			FContentBrowserSelection::Migrate(RenameTarget, Update);
			FContentBrowserSelection::Migrate(PendingReveal, Update);
			if (PendingItemAction) FContentBrowserSelection::Migrate(PendingItemAction->ItemKey, Update);

			const auto& Item = Update.GetItemData();
			if (!Item.GetOwnerDataSource() || Item.GetOwnerKey() != FileSource) continue;
			const bool Folder = Item.GetItemType() == EContentBrowserItemFlags::Type_Folder;
			std::string PhysicalPath;
			if (!Item.GetItemPhysicalPath(PhysicalPath)) PhysicalPath = Model.VirtualToPhysical(Item.GetVirtualPath());
			switch (Update.GetUpdateType())
			{
			case EContentBrowserItemUpdateType::Added:
				FileChanges.Changes.push_back({EContentChangeKind::Added, {}, PhysicalPath, {}, {}, Folder});
				break;
			case EContentBrowserItemUpdateType::Modified:
				FileChanges.Changes.push_back({EContentChangeKind::Modified, PhysicalPath, PhysicalPath, {}, {}, Folder});
				break;
			case EContentBrowserItemUpdateType::Removed:
				FileChanges.Changes.push_back({EContentChangeKind::Removed, PhysicalPath, {}, {}, {}, Folder});
				break;
			case EContentBrowserItemUpdateType::Moved:
				FileChanges.Changes.push_back({EContentChangeKind::Renamed, Model.VirtualToPhysical(Update.GetPreviousVirtualPath()), PhysicalPath, {}, {}, Folder});
				break;
			}
		}
		if (!FileChanges.Changes.empty()) ThumbnailReferences->ApplyContentChanges(FileChanges);
	}

	auto FContentBrowserPanel::RefreshItemsSnapshot() -> void
	{
		ThumbnailReferences->CancelPendingRequests();
		Model.RefreshItemsSnapshot();
		RepairSelection();
	}

	auto FContentBrowserPanel::ClearFilters() -> void
	{
		if (AdmissionState != EAdmissionState::Accepting) return;
		Model.ClearFilters();
		RepairSelection();
		bFocusSearch = true;
	}

	auto FContentBrowserPanel::SetSearch(std::string_view Text) -> void
	{
		if (AdmissionState != EAdmissionState::Accepting) return;
		Model.SetSearch(Text);
		RepairSelection();
	}

	auto FContentBrowserPanel::SetFilter(EContentBrowserTypeFilter Filter, std::vector<std::string> Category) -> void
	{
		if (AdmissionState != EAdmissionState::Accepting) return;
		if (Category.empty()) Model.SetTypeFilter(Filter);
		else Model.SetCategoryPath(std::move(Category));
		RepairSelection();
	}

	auto FContentBrowserPanel::SetShowRedirectors(bool Show) -> void
	{
		if (AdmissionState != EAdmissionState::Accepting) return;
		Model.SetShowRedirectors(Show);
		RepairSelection();
	}

	auto FContentBrowserPanel::SetSort(EContentBrowserSortColumn Column, bool Ascending) -> void
	{
		if (AdmissionState == EAdmissionState::Accepting) Model.SetSort(Column, Ascending);
	}

	auto FContentBrowserPanel::ClearSelection() -> void
	{
		SelectionState = {};
		PendingReveal = {};
	}

	auto FContentBrowserPanel::RepairSelection() -> void
	{
		// A later-in-frame mutation can refresh rows before the next owner Tick
		// publishes its move/delete events. Keep old keys until migration runs.
		if (auto* Data = GetDataSubsystem(); Data && Data->HasPendingItemDataUpdates()) { bSelectionRepairDeferred = true; return; }
		bSelectionRepairDeferred = false;
		if (!Model.IsLoading()) SelectionState.Repair(Model.GetItems());
	}

	auto FContentBrowserPanel::SelectItem(size_t Index, bool Extend, bool Toggle) -> void
	{
		if (AdmissionState != EAdmissionState::Accepting) return;
		SelectionState.Select(Model.GetItems(), Index, Extend, Toggle);
	}

	auto FContentBrowserPanel::OpenItem(const FContentBrowserItem& Item) -> void
	{
		if (!GetDataSubsystem()) return;
		if (Item.IsFolder())
		{
			NavigateToPhysical(Item.GetVirtualPath());
			return;
		}
		if (!Item.Edit()) SetError("The item could not be opened by its data source.");
	}

	auto FContentBrowserPanel::BeginRename(const FContentBrowserItem& Item) -> void
	{
		std::string Reason;
		const auto Name = ItemAttributes::RenameName(Item);
		if (!Item.CanRename(Name, &Reason))
		{
			SetError(std::move(Reason));
			return;
		}
		CancelRename();
		RenameTarget = Item.GetItemKey();
		RenameBuffer.fill(0);
		const std::string_view InitialName = Name;
		std::memcpy(
			RenameBuffer.data(),
			InitialName.data(),
			std::min(InitialName.size(), RenameBuffer.size() - 1));
		bFocusRename = true;
	}

	auto FContentBrowserPanel::CancelRename() -> void
	{
		PendingFolder.reset();
		RenameTarget = {};
		bFocusRename = false;
	}

	auto FContentBrowserPanel::CommitRename(const FContentBrowserItem& Item)
		-> bool
	{
		if (!CanMutateContent()) return false;
		const std::string NewName = RenameBuffer.data();
		if (PendingFolder)
		{
			if (PendingFolder->NavigationRevision != Model.GetNavigationRevision())
			{
				CancelRename();
				return false;
			}
			if (!PendingFolder->Context.ValidateItem(NewName, &PendingFolder->ValidationError))
			{
				bFocusRename = true;
				return false;
			}
			FContentBrowserItemData Created;
			if (!PendingFolder->Context.FinalizeItem(NewName, Created))
			{
				bFocusRename = true;
				return false;
			}
			CancelRename();
			if (!SyncToItem(FContentBrowserItem{.InternalItems = {std::move(Created)}})) SetError("The folder was created, but it could not be shown in the content browser.");
			return true;
		}
		if (Item.GetItemKey() != RenameTarget || !SelectionState.Selected.contains(RenameTarget)) return false;
		const auto CurrentName = ItemAttributes::RenameName(Item);
		if (NewName == CurrentName)
		{
			RenameTarget = {};
			return true;
		}

		FContentBrowserItem NewItem;
		const auto RenameResult = Item.Rename(NewName, NewItem);
		ApplyTransferResult(RenameResult, true);
		const bool Result = RenameResult;
		if (!Result)
		{
			SetError("The rename did not complete. See Console for details.");
			return false;
		}
		RenameTarget = {};
		if (!SyncToItem(NewItem)) SetError("The item was renamed, but it could not be shown in the content browser.");
		return true;
	}

	auto FContentBrowserPanel::SyncToItem(const FContentBrowserItem& Item) -> bool
	{
		if (Item.GetVirtualPath().empty()) return false;
		auto Path = Item.GetVirtualPath();
		while (Path.size() > 1 && Path.back() == '/')
			Path.pop_back();
		const auto Parent = std::filesystem::path(Path).parent_path().generic_string();
		if (!NavigateToPhysical(Parent)) return false;
		Model.ClearFilters();
		ClearSelection();
		SelectionState.Selected.insert(Item.GetItemKey());
		return true;
	}

	auto FContentBrowserPanel::DuplicateItem(
		const FContentBrowserItem& Item
	) -> void
	{
		if (!CanMutateContent()) return;
		FContentBrowserItem NewItem;
		Item.Duplicate(NewItem);
		if (NewItem.GetItemKey().IsValid()) SyncToItem(NewItem);
	}

	auto FContentBrowserPanel::CopyContentSelection() -> void
	{
		std::vector<FContentBrowserItem> Items;
		for (const auto& Item : Model.GetItems())
			if (SelectionState.Selected.contains(Item.GetItemKey()))
			{
				if (Item.InternalItems.empty() || std::ranges::any_of(Item.InternalItems, [](const auto& Data) { return !Data.GetOwnerDataSource(); })) return;
				Items.push_back(Item);
			}
		if (Items.empty()) return;
		const auto Token = Items.size() == 1 && Items.front().IsAsset() && !Items.front().IsRedirector()
			? Items.front().GetVirtualPath() : "Durin Content Selection " + std::to_string(++CopySerial);
		if (!CopyToClipboard(Token)) return;
		CopiedContentToken = Token;
		CopiedContent = std::move(Items);
	}

	auto FContentBrowserPanel::PasteContent(
		std::string_view DestinationDirectory) -> void
	{
		if (!CanMutateContent()) return;
		FTopLevelAssetPath SourcePath;
		const auto Text = ClipboardAccess.Read();
		if (!Text) return;
		const bool bContent = !CopiedContent.empty() && CopiedContentToken == *Text;
		if (!bContent && !FTopLevelAssetPath::TryCreate(*Text, SourcePath)) return;
		const std::string Directory(DestinationDirectory.empty() ? Model.GetCurrentVirtualPath() : DestinationDirectory);
		FContentBrowserOperationContext Context = HostContext;
		auto AddedAssets = std::make_shared<std::set<std::string>>();
		if (PresentationSettings.bSaveAssetsOnPaste)
			Context.NotifyContentMutation = [AddedAssets](FContentChangeBatch Batch) {
				for (const auto& Change : Batch.Changes)
					if (Change.Kind == EContentChangeKind::Added && !Change.NewAssetPath.empty())
						AddedAssets->insert(Change.NewAssetPath);
			};
		const auto Sources = bContent ? CopiedContent : std::vector{FindItemAtPath(SourcePath.ToString())};
		const auto Current = ResolveOperationItems(Sources, Context);
		auto* Data = GetDataSubsystem();
		if (!Data || !CanMutateContent() || Current.size() != Sources.size()) return;
		const bool Copied = Data->BulkCopyItems(CollectItemData(Current), Directory);
		ApplyTransferResult(Copied, false);
		for (const auto& Path : *AddedAssets)
		{
			if (!CanMutateContent()) { SetError("Pasted assets could not be saved because editing was disabled."); break; }
			const auto Item = FindItemAtPath(Path);
			if (!Item.Save(EContentBrowserItemSaveFlags::SaveOnlyIfDirty | EContentBrowserItemSaveFlags::SaveOnlyIfLoaded))
				SetError("Could not save pasted asset " + Path + ". See Console for details.");
		}
		if (Copied && bContent) NavigateToPhysical(Directory);
	}

	auto FContentBrowserPanel::HasContentClipboard(std::string_view Destination) const -> bool
	{
		if (!GetDataSubsystem()) return false;
		if (Destination.empty()) Destination = Model.GetCurrentVirtualPath();
		const auto Text = ClipboardAccess.Read();
		if (!Text) return false;
		if (!CopiedContent.empty() && CopiedContentToken == *Text) return std::ranges::all_of(CopiedContent, [&](const auto& Item) { return Item.CanCopy(Destination); });
		FTopLevelAssetPath SourcePath;
		return FTopLevelAssetPath::TryCreate(*Text, SourcePath) && FindItemAtPath(SourcePath.ToString()).CanCopy(Destination);
	}

	auto FContentBrowserPanel::CreateFolder(std::string_view PhysicalDirectory) -> void
	{
		if (!CanMutateContent()) return;
		const std::string Directory(PhysicalDirectory);
		auto* Data = GetDataSubsystem();
		if (!Data) return;
		const auto Virtual = Model.PhysicalToVirtualDirectory(Directory);
		FContentBrowserItemDataTemporaryContext Context;
		bool Prepared = false;
		for (int Suffix = 0; Suffix < 1000; ++Suffix)
		{
			const auto Name = Suffix == 0 ? std::string("New Folder") : std::format("New Folder ({})", Suffix + 1);
			const auto Path = Virtual + (Virtual.ends_with('/') ? "" : "/") + Name;
			if (Data->CanCreateFolder(Path) && Data->CreateFolder(Path, Context, HostContext))
			{
				Prepared = true;
				break;
			}
		}
		if (!Prepared || !NavigateToPhysical(Directory))
		{
			SetError("Cannot create a folder here. Check the destination and write permissions.");
			return;
		}
		CancelRename();
		PendingItemAction.reset();
		SelectionState.Selected.clear();
		PendingFolder = FPendingFolder{std::move(Context), Model.GetNavigationRevision()};
		const auto& Item = PendingFolder->Context.GetItemData();
		RenameTarget = {};
		RenameBuffer.fill(0);
		std::memcpy(RenameBuffer.data(), Item.GetItemName().data(), std::min(Item.GetItemName().size(), RenameBuffer.size() - 1));
		bFocusRename = true;
		bResetContentScroll = true;
	}

	auto FContentBrowserPanel::FixUpRedirector(
		const FContentBrowserItem& Item) -> void
	{
		if (!CanMutateContent()) return;
		std::vector<FTopLevelAssetPath> Redirectors;
		for (const auto& Candidate : Model.GetItems())
			if (Candidate.IsRedirector() && SelectionState.Selected.contains(Candidate.GetItemKey()))
			{
				FTopLevelAssetPath Path;
				if (!FTopLevelAssetPath::TryCreate(Candidate.GetVirtualPath(), Path)) { SetError("A selected redirector identity is invalid."); return; }
				Redirectors.push_back(Path);
			}
		if (Redirectors.empty())
		{
			FTopLevelAssetPath Path;
			if (!FTopLevelAssetPath::TryCreate(Item.GetVirtualPath(), Path)) { SetError("The redirector identity is invalid."); return; }
			Redirectors.push_back(Path);
		}
		if (HostContext.FixUpRedirectors) HostContext.FixUpRedirectors(Redirectors);
	}

	auto FContentBrowserPanel::FixUpFolder(
		std::string_view VirtualDirectory) -> void
	{
		if (!CanMutateContent()) return;
		if (HostContext.FixUpRedirectorsInFolder) HostContext.FixUpRedirectorsInFolder(VirtualDirectory);
	}

	auto FContentBrowserPanel::FixUpProject() -> void
	{
		if (!CanMutateContent()) return;
		if (HostContext.FixUpAllRedirectors) HostContext.FixUpAllRedirectors();
	}

	auto FContentBrowserPanel::FocusFolderInParent(
		std::string_view PhysicalDirectory, bool bDelete) -> void
	{
		const auto Key = Model.RevealPhysicalItem(PhysicalDirectory);
		if (!Key.IsValid())
		{
			SetError("The folder could not be shown in its mounted parent directory.");
			return;
		}
		ThumbnailReferences->CancelPendingRequests();
		bResetContentScroll = true;
		PendingItemAction = FPendingItemAction{Key, Model.GetNavigationRevision(), bDelete};
		CompletePendingItemAction();
	}

	auto FContentBrowserPanel::CompletePendingItemAction() -> void
	{
		if (PendingFolder && PendingFolder->NavigationRevision != Model.GetNavigationRevision()) CancelRename();
		if (!PendingItemAction) return;
		if (PendingItemAction->NavigationRevision != Model.GetNavigationRevision())
		{
			PendingItemAction.reset();
			return;
		}
		if (Model.IsLoading()) return;
		auto Action = std::move(*PendingItemAction);
		PendingItemAction.reset();
		const auto Items = Model.GetItems();
		const auto It = std::ranges::find_if(Items, [&](const auto& Item) { return Item.GetItemKey() == Action.ItemKey; });
		if (It == Items.end())
		{
			SetError("The folder could not be found after refreshing its parent directory.");
			return;
		}
		ClearSelection();
		SelectionState.Selected.insert(It->GetItemKey());
		SelectionState.Anchor = It->GetItemKey();
		if (Action.bDelete) DeleteSelection();
		else Execute(EBrowserCommand::Rename, &*It);
	}

	auto FContentBrowserPanel::DeleteSelection() -> void
	{
		if (!CanMutateContent() || !CanDeleteSelection()) return;
		const auto Items = CollectItemData(ContentBrowserQuery::CopySelection(Model.GetItems(), SelectionState.Selected));
		// A cancelled prompt also returns false. Providers report specific failures.
		if (auto* Data = GetDataSubsystem()) Data->BulkDeleteItems(Items);
	}

	auto FContentBrowserPanel::GetSelectedAssets() const -> std::vector<FTopLevelAssetPath>
	{
		std::vector<FTopLevelAssetPath> Result;
		if (AdmissionState != EAdmissionState::Accepting || SelectionState.Selected.empty()) return Result;
		for (const auto& Item : Model.GetItems())
		{
			if (!Item.IsAsset() || Item.IsRedirector() || !SelectionState.Selected.contains(Item.GetItemKey())) continue;
			FTopLevelAssetPath Path;
			if (FTopLevelAssetPath::TryCreate(ItemAttributes::String(Item, ContentBrowserItemAttributes::AssetPath), Path))
				Result.push_back(std::move(Path));
		}
		return Result;
	}

	auto FContentBrowserPanel::RevealAsset(std::string_view AssetPath) -> bool
	{
		if (AdmissionState != EAdmissionState::Accepting)
			return false;
		const auto PreviousNavigation = Model.GetNavigationRevision();
		PendingItemAction.reset();
		CancelRename();
		const auto Key = Model.RevealAsset(AssetPath);
		if (!Key.IsValid()) return false;
		if (Model.GetNavigationRevision() != PreviousNavigation) OnNavigated();
		ClearSelection();
		SelectionState.Selected.insert(Key);
		PendingReveal = Key;
		return true;
	}

	auto FContentBrowserPanel::RequestFocus() -> bool
	{
		if (AdmissionState != EAdmissionState::Accepting)
			return false;
		bFocusSearch = true;
		return true;
	}

	auto FContentBrowserPanel::StopRequestAdmission() -> void
	{
		if (AdmissionState != EAdmissionState::Accepting)
			return;
		AdmissionState = EAdmissionState::Stopping;
		if (auto* Data = HostContext.DataSubsystem.Get())
		{
			Data->OnItemDataUpdated().Remove(ItemDataUpdatedHandle);
			Data->OnItemDataRefreshed().Remove(ItemDataRefreshedHandle);
		}
		ItemDataUpdatedHandle = {};
		ItemDataRefreshedHandle = {};
		const std::weak_ptr<void> Lifetime = ExtensionLifetime;
		ExtensionLifetime.reset();
		StopHostPresentations(Lifetime);
		DataQuery.StopRequestAdmission();
		if (Immediate) Immediate->ResetDrag();
		ClearSelection();
		Model.CancelPendingSnapshots();
		PendingItemAction.reset();
		CancelRename();
		if (ThumbnailReferences) ThumbnailReferences->CancelPendingRequests();
		AdmissionState = EAdmissionState::Stopped;
	}

	auto FContentBrowserPanel::ShowInExplorer(
		std::string_view PhysicalPath) const -> void
	{
#ifdef _WIN32
		const std::filesystem::path Path(PhysicalPath);
		std::filesystem::path PreferredPath = Path;
		const std::wstring WidePath = PreferredPath.make_preferred().wstring();
		if (ContentStorage::Filesystem::Probe(Path).IsDirectory())
			ShellExecuteW(
				nullptr, L"open", WidePath.c_str(), nullptr, nullptr, SW_SHOW);
		else
		{
			const std::wstring Args = L"/select,\"" + WidePath + L"\"";
			ShellExecuteW(
				nullptr,
				L"open",
				L"explorer.exe",
				Args.c_str(),
				nullptr,
				SW_SHOW);
		}
#endif
	}

	auto FContentBrowserPanel::CopyToClipboard(std::string_view Text) -> bool
	{
		if (ClipboardAccess.Write(std::string(Text))) return true;
		SetError("Could not write to the clipboard.");
		return false;
	}

	auto FContentBrowserPanel::SetError(std::string Message) -> void
	{
		ErrorMessage = std::move(Message);
	}

	auto FContentBrowserPanel::SetWarning(std::string Message) -> void
	{
		WarningMessage = std::move(Message);
	}
} // namespace Durin::ContentBrowser::Private
