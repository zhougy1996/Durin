#include "Misc/PackageFilePath.h"
#include "DObject/Package.h"
#include "Misc/UnifiedError.h"
#include "Asset/LoadErrors.h"
#include "Tasks/Task.h"
#include "Panels/ContentBrowserModel.h"
#include "AssetRegistry/ContentChangeScopes.h"
#include "Misc/ContentFilesystem.h"

#include "Asset/Asset.h"
#include "Profiling/Profiling.h"
#include "Misc/MountPaths.h"

namespace Durin::ContentBrowser::Private
{
	namespace
	{
		template<typename F>
		auto CaptureSnapshot(F Work)
		{
			return [Work = std::move(Work)]() mutable -> std::expected<std::invoke_result_t<F&>, std::string> {
				try { return Work(); }
				catch (const std::exception& Error) { return std::unexpected(std::string(Error.what())); }
			};
		}

		using ContentStorage::Filesystem::NormalizePath;
	} // namespace

	auto FContentBrowserModel::DirectoryKey(std::string_view Path) -> std::string
	{
		auto Key = std::filesystem::path(Path).lexically_normal().generic_string();
		while (Key.size() > 1 && Key.back() == '/') Key.pop_back();
		return Key;
	}

	FContentBrowserModel::FContentBrowserModel(FContentBrowserDataQuery& InDataQuery)
		: DataQuery(InDataQuery)
	{
		if (auto* Data = DataQuery.GetDataSubsystem())
		{
			const std::weak_ptr<void> Lifetime = EventLifetime;
			ItemsUpdated = Data->OnItemDataUpdated().AddLambda([this, Lifetime](std::span<const FContentBrowserItemDataUpdate> Updates) {
				if (Lifetime.expired()) return;
				PendingItemUpdates.insert(PendingItemUpdates.end(), Updates.begin(), Updates.end());
				if (ItemsRequest && (ItemsRequest->State == EItemsRequestState::Queued || ItemsRequest->State == EItemsRequestState::Capturing))
					ItemsRequest->Updates.insert(ItemsRequest->Updates.end(), Updates.begin(), Updates.end());
			});
			ItemsRefreshed = Data->OnItemDataRefreshed().AddLambda([this, Lifetime] {
				if (!Lifetime.expired()) bRefreshRequested = true;
			});
		}
	}

	FContentBrowserModel::~FContentBrowserModel()
	{
		EventLifetime.reset();
		OnDirectoryChanged = {};
		if (auto* Data = DataQuery.GetDataSubsystem())
		{
			Data->OnItemDataUpdated().Remove(ItemsUpdated);
			Data->OnItemDataRefreshed().Remove(ItemsRefreshed);
		}
		CancelPendingSnapshots();
		// Module code must remain loaded until both owned worker bodies have exited.
		(void)ItemsTask.Wait();
		(void)TreeTask.Wait();
	}

	auto FContentBrowserModel::InvalidateDirectoryTree() -> void
	{
		for (auto& [Scope, Entry] : Directories)
			if (Entry.Capture) Entry.Capture->Cancel();
		Directories.clear();
		DirectoryQueue.clear();
		if (OnDirectoryChanged) OnDirectoryChanged({});
	}

	auto FContentBrowserModel::InvalidateDirectories(std::span<const FContentBrowserItemDataUpdate> Updates) -> void
	{
		std::vector<std::string> Removed;
		auto Retire = [&](auto It) {
			auto& Entry = It->second;
			if (Entry.Capture) Entry.Capture->Cancel();
			else if (!Entry.Snapshot) DirectoryQueue.erase(It->first);
			Removed.push_back(std::move(Entry.Path));
			return Directories.erase(It);
		};
		auto Invalidate = [&](const std::string& Path, bool Subtree) {
			if (Path.empty()) return;
			const auto Parent = Path.substr(0, Path.rfind('/') + 1);
			if (auto It = Directories.find(Parent); It != Directories.end()) Retire(It);
			if (!Subtree) return;
			const auto Prefix = Path == "/" ? Path : Path + "/";
			for (auto It = Directories.lower_bound(Prefix); It != Directories.end() && It->first.starts_with(Prefix);)
				It = Retire(It);
		};
		using EUpdate = EContentBrowserItemUpdateType;
		for (const auto& Update : Updates)
		{
			const auto& Data = Update.GetItemData();
			if (Data.GetItemType() != EContentBrowserItemFlags::Type_Folder || !Data.GetOwnerDataSource()) continue;
			const auto Type = Update.GetUpdateType();
			if (Type == EUpdate::Moved)
				Invalidate(FContentBrowserItemDataKey(Data.GetItemType(), Update.GetPreviousVirtualPath()).GetVirtualPath(), true);
			Invalidate(Data.GetItemDataKey().GetVirtualPath(), Type == EUpdate::Removed || Type == EUpdate::Moved);
		}
		if (OnDirectoryChanged)
			for (const auto& Path : Removed) OnDirectoryChanged(Path);
	}

	auto FContentBrowserModel::ClearPublishedItems() -> void
	{
		Records.clear();
		Items.Rows().clear();
		++ItemsRevision;
		ItemFilter.reset();
	}

	auto FContentBrowserModel::CancelPendingSnapshots() -> void
	{
		if (ItemsRequest) ItemsRequest->State = EItemsRequestState::Cancelled;
		ItemsCancellation->Cancel();
		ItemsRequest.reset();
		InvalidateDirectoryTree();
	}

	auto FContentBrowserModel::ReportTaskFailure(std::string Message) -> void
	{
		if (EnumerationDiagnostics.size() < 8)
			EnumerationDiagnostics.push_back({EEnumerationDiagnosticKind::Traversal,
				Session.CurrentPhysicalPath, std::move(Message)});
	}

	auto FContentBrowserModel::HasSnapshotWork() const -> bool
	{
		return bRefreshRequested || !PendingItemUpdates.empty()
			|| (ItemsTask.IsValid() ? ItemsTask.IsCompleted() : IsLoading())
			|| (TreeTask.IsValid() ? TreeTask.IsCompleted() : !DirectoryQueue.empty());
	}

	auto FContentBrowserModel::PumpPendingSnapshots() -> bool
	{
		if (!DataQuery.IsAcceptingRequests())
		{
			CancelPendingSnapshots();
			ClearPublishedItems();
		}
		if (std::exchange(bRefreshRequested, false))
		{
			RefreshMountSnapshot();
			RefreshItemsSnapshot();
		}
		const std::weak_ptr<void> Lifetime = EventLifetime;
		bool bPublished = false;
		if (!PendingItemUpdates.empty())
		{
			auto Updates = std::exchange(PendingItemUpdates, {});
			// Invalidate once at ingress, even without a list filter or when navigation
			// consumes an update. Replaying a captured list never invalidates the tree.
			InvalidateDirectories(Updates);
			if (Lifetime.expired()) return bPublished;
			bPublished = ApplyItemUpdates(Updates);
			if (Lifetime.expired()) return bPublished;
		}
		if (ItemsTask.IsValid() && ItemsTask.IsCompleted())
		{
			auto Completed = std::exchange(ItemsTask, {});
			auto Request = std::exchange(ActiveItemsRequest, {});
			if (Request && Request == ItemsRequest
				&& Request->State == EItemsRequestState::Capturing)
			{
				auto Result = std::move(Completed.GetResult());
				if (Result)
				{
					auto Snapshot = std::move(*Result);
					PublishItems(std::move(*Snapshot), Request->Updates);
					if (Lifetime.expired()) return bPublished;
				}
				else
					ReportTaskFailure("Content scan did not complete: " + Result.error());
				Request->State = EItemsRequestState::Completed;
				Request->Updates.clear();
				bPublished = true;
			}
		}
		if (ItemsRequest && ItemsRequest->State == EItemsRequestState::Queued && !ItemsTask.IsValid())
		{
			const auto Request = ItemsRequest;
			ActiveItemsRequest = Request;
			Request->State = EItemsRequestState::Capturing;
			ItemsCancellation = std::make_shared<Tasks::FCancellationToken>();
			auto Work = DataQuery.PrepareItemsCapture(ActiveItemsRequest->Directory, ActiveItemsRequest->bRecursive, ItemsCancellation);
			if (Lifetime.expired()) return bPublished;
			if (ItemsRequest != Request || ActiveItemsRequest != Request) return bPublished;
			if (!Work) { CancelPendingSnapshots(); return false; }
			ItemsTask = Tasks::Launch("ContentBrowser.Items", CaptureSnapshot(std::move(Work)));

		}
		if (TreeTask.IsValid() && TreeTask.IsCompleted())
		{
			auto Completed = std::exchange(TreeTask, {});
			auto Scope = std::exchange(ActiveTreeDirectory, {});
			const auto It = Directories.find(Scope);
			if (It != Directories.end() && It->second.Capture)
			{
				auto Result = std::move(Completed.GetResult());
				if (!Result) ReportTaskFailure("Directory scan did not complete: " + Result.error());
				PublishDirectory(Scope, Result ? std::move(*Result) : std::make_unique<FContentBrowserDirectorySnapshot>());
				if (Lifetime.expired()) return bPublished;
			}
		}
		if (ActiveTreeDirectory.empty() && !DirectoryQueue.empty())
		{
			ActiveTreeDirectory = std::move(DirectoryQueue.extract(DirectoryQueue.begin()).value());
			const auto Cancellation = std::make_shared<Tasks::FCancellationToken>();
			Directories.at(ActiveTreeDirectory).Capture = Cancellation;
			auto Work = DataQuery.PrepareDirectoryCapture(ActiveTreeDirectory, Cancellation);
			if (Lifetime.expired()) return bPublished;
			if (Cancellation->IsCanceled() || !Work)
			{
				ActiveTreeDirectory.clear();
				if (!Cancellation->IsCanceled()) CancelPendingSnapshots();
				return bPublished;
			}
			TreeTask = Tasks::Launch("ContentBrowser.Directory", CaptureSnapshot(std::move(Work)));
		}
		return bPublished;
	}

	auto FContentBrowserModel::RefreshMountSnapshot() -> void
	{
		auto NextMountSnapshot = ContentStorage::FContentMountPaths::CaptureMounts();

		const bool bUnchanged = std::ranges::equal(
			NextMountSnapshot,
			MountSnapshot,
			[](const FMountSnapshot& A, const FMountSnapshot& B) {
				return A.VirtualRoot == B.VirtualRoot
					&& A.PhysicalRoot == B.PhysicalRoot
					&& A.bContentWritable == B.bContentWritable;
			});
		if (bUnchanged) return;

		MountSnapshot = std::move(NextMountSnapshot);
		CancelPendingSnapshots();
		if (!Session.CurrentPhysicalPath.empty() && !ResolveMountPath(Session.CurrentPhysicalPath))
		{
			Session.CurrentPhysicalPath.clear();
			Session.CurrentVirtualPath.clear();
			++Session.NavigationRevision;
			ClearPublishedItems();
		}
		else if (!Session.CurrentPhysicalPath.empty())
			RefreshItemsSnapshot(false);
	}

	auto FContentBrowserModel::RescanRegistry() -> std::expected<void, Durin::UnifiedError::FError>
	{
		const FAssetCatalogRefreshResult Refresh =
			RefreshAssetRegistry(
				EAssetRegistryScanMode::Incremental);
		if (Refresh) return {};
		return Refresh.Errors.empty()
			? std::expected<void, Durin::UnifiedError::FError>{std::unexpected(Durin::UnifiedError::FError{Durin::PackageReadErrors::IoError, "Asset catalog refresh was incomplete."})}
			: std::expected<void, Durin::UnifiedError::FError>{std::unexpected(Durin::UnifiedError::FError{Durin::PackageReadErrors::IoError, FormatAssetRegistryError(Refresh.Errors.front())})};
	}

	auto FContentBrowserModel::PhysicalToVirtualDirectory(
		std::string_view PhysicalPath) const -> std::string
	{
		return ContentStorage::FContentMountPaths::PhysicalToVirtualDirectory(PhysicalPath);
	}

	auto FContentBrowserModel::ResolveMountPath(std::string_view PhysicalPath) const -> FMountPath
	{
		return ContentStorage::FContentMountPaths::ResolveMountPath(PhysicalPath);
	}

	auto FContentBrowserModel::VirtualToPhysical(std::string_view VirtualPath) const -> std::string
	{
		return ContentStorage::FContentMountPaths::VirtualToPhysical(VirtualPath);
	}

	auto FContentBrowserModel::NavigateToPhysical(
		std::string_view PhysicalPath,
		bool bAddHistory) -> bool
	{
		RefreshMountSnapshot();
		const FMountPath Resolved = ResolveMountPath(PhysicalPath);
		if (!Resolved || !IsDirectoryAvailable(Resolved.NormalizedPhysicalPath))
			return false;
		if (Resolved.NormalizedPhysicalPath == Session.CurrentPhysicalPath)
			return true;
		std::string Virtual = Resolved.VirtualPath;
		if (!Virtual.ends_with('/')) Virtual += '/';

		++Session.NavigationRevision;
		Session.CurrentPhysicalPath = Resolved.NormalizedPhysicalPath;
		Session.CurrentVirtualPath = Virtual;
		if (bAddHistory)
		{
			if (Session.HistoryIndex >= 0
				&& static_cast<size_t>(Session.HistoryIndex + 1) < Session.NavigationHistory.size())
				Session.NavigationHistory.resize(static_cast<size_t>(Session.HistoryIndex + 1));
			if (Session.NavigationHistory.empty()
				|| Session.NavigationHistory.back() != Resolved.NormalizedPhysicalPath)
			{
				Session.NavigationHistory.push_back(Resolved.NormalizedPhysicalPath);
				Session.HistoryIndex = static_cast<int32>(Session.NavigationHistory.size() - 1);
			}
		}
		RefreshItemsSnapshot(false);
		return true;
	}

	auto FContentBrowserModel::NavigateToVirtual(std::string_view Path, bool AddHistory) -> bool
	{
		if (const auto Physical=VirtualToPhysical(Path); !Physical.empty()) return NavigateToPhysical(Physical, AddHistory);
		if (!DataQuery.IsProviderDirectory(Path)) return false;
		std::string Virtual(Path); if (!Virtual.ends_with('/')) Virtual+='/';
		if (Virtual==Session.CurrentVirtualPath) return true;
		++Session.NavigationRevision;
		Session.CurrentPhysicalPath.clear(); Session.CurrentVirtualPath=Virtual;
		if (AddHistory)
		{
			Session.NavigationHistory.resize(static_cast<size_t>(Session.HistoryIndex+1));
			Session.NavigationHistory.push_back(Virtual);
			Session.HistoryIndex=static_cast<int32>(Session.NavigationHistory.size()-1);
		}
		RefreshItemsSnapshot(false); return true;
	}

	auto FContentBrowserModel::CanNavigateHistory(int32 Delta) const -> bool
	{
		const auto Target = int64(Session.HistoryIndex) + Delta;
		return Session.HistoryIndex >= 0 && Target >= 0 && static_cast<size_t>(Target) < Session.NavigationHistory.size();
	}

	auto FContentBrowserModel::NavigateHistory(int32 Delta) -> bool
	{
		if (!CanNavigateHistory(Delta)) return false;
		Session.HistoryIndex += Delta;
		if (NavigateToPhysical(Session.NavigationHistory[static_cast<size_t>(Session.HistoryIndex)], false)
			|| NavigateToVirtual(Session.NavigationHistory[static_cast<size_t>(Session.HistoryIndex)], false))
			return true;

		Session.NavigationHistory.erase(Session.NavigationHistory.begin() + Session.HistoryIndex);
		Session.HistoryIndex =
			std::min(Session.HistoryIndex, static_cast<int32>(Session.NavigationHistory.size()) - 1);
		return false;
	}

	auto FContentBrowserModel::RevealAsset(std::string_view AssetPath)
		-> FContentBrowserItemKey
	{
		FTopLevelAssetPath Path;
		if (!FTopLevelAssetPath::TryCreate(AssetPath, Path))
		{
			// Save observers identify the committed package. Reveal it only when
			// the catalog identifies a single unambiguous asset in that package.
			FPackagePath PackagePath;
			if (!FPackagePath::TryCreate(AssetPath, PackagePath)) return {};
			const auto Package = FindPackageExact(PackagePath);
			if (!Package || Package->TopLevelAssets.size() != 1) return {};
			Path = Package->TopLevelAssets.front().AssetPath;
		}
		const auto Entry = FindAssetExact(Path);
		if (!Entry) return {};
		if (Entry.Asset->IsRedirector())
			Session.Query.bShowRedirectors = true;
		const auto Resolved = FMountPaths::ResolveAssetPath(Path.GetPackagePath().GetView());
		if (!Entry.Package && !Resolved) return {};
		const auto Revealed = RevealPhysicalItem(Entry.Package ? Entry.Package->PhysicalPath
			: PackageFiles::Destination(Resolved->PhysicalPath, LivePackageExtension(Path.GetPackagePath())).generic_string());
		const FContentBrowserItemKey Key(EContentBrowserItemFlags::Type_File, Path.ToString(), DataQuery.FindSourceKey(FName("Asset")));
		return Revealed.IsValid() ? Key : FContentBrowserItemKey{};
	}

	auto FContentBrowserModel::RevealPhysicalItem(
		std::string_view InPhysicalPath) -> FContentBrowserItemKey
	{
		const std::string PhysicalPath = NormalizePath(InPhysicalPath);
		if (!NavigateToPhysical(
				std::filesystem::path(PhysicalPath)
					.parent_path()
					.generic_string()))
			return {};

		Session.Query.Search.clear();
		Session.Query.TypeFilter = EContentBrowserTypeFilter::All;
		Session.Query.CategoryPath.clear();
		RefreshItemsSnapshot(false);

		if (IsLoading())
		{
			std::error_code Error;
			const auto Status = std::filesystem::status(PhysicalPath, Error);
			if ((Error || !std::filesystem::exists(Status)) && !DataQuery.IsProviderDirectory(PhysicalToVirtualDirectory(std::filesystem::path(PhysicalPath).parent_path().generic_string()))) return {};
			const bool Folder = std::filesystem::is_directory(Status);
			return {Folder ? EContentBrowserItemFlags::Type_Folder : EContentBrowserItemFlags::Type_File,
				PhysicalToVirtualDirectory(PhysicalPath), Folder ? FObjectKey{} : DataQuery.FindSourceKey(FName("File"))};
		}
		const auto It = std::ranges::find_if(Items, [&](const FContentBrowserItem& Item) {
			std::string Physical;
			return Item.GetItemPhysicalPath(Physical) && ContentChangeScopes::SamePath(Physical, PhysicalPath);
		});
		return It == Items.end() ? FContentBrowserItemKey{} : It->GetItemKey();
	}

	auto FContentBrowserModel::RefreshItemsSnapshot(bool bInvalidateDirectoryTree) -> void
	{
		if (bInvalidateDirectoryTree) InvalidateDirectoryTree();
		if (ItemsRequest) ItemsRequest->State = EItemsRequestState::Cancelled;
		ItemsCancellation->Cancel();
		if (!DataQuery.IsAcceptingRequests()) { CancelPendingSnapshots(); return; }
		EnumerationDiagnostics.clear();
		ClearPublishedItems();
		ItemsRequest = std::make_shared<FItemsRequest>(FItemsRequest{
			Session.CurrentVirtualPath, !Session.Query.Search.empty()});
		(void)PumpPendingSnapshots();
	}

	auto FContentBrowserModel::PublishItems(FContentBrowserItemsCapture Capture, const std::vector<FContentBrowserItemDataUpdate>& Updates) -> void
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("ContentBrowser.PublishItems");
		const auto Cancellation = Capture.Cancellation;
		const std::weak_ptr<void> Lifetime = EventLifetime;
		auto Snapshot = DataQuery.ProjectItems(std::move(Capture), Session.CurrentVirtualPath, !Session.Query.Search.empty());
		if (Lifetime.expired() || ItemsCancellation != Cancellation || (Cancellation && Cancellation->IsCanceled())) return;
		if (Snapshot.bStale) { RefreshItemsSnapshot(false); return; }
		// Tree completions may have published diagnostics while item I/O was pending.
		for (const auto& Diagnostic : Snapshot.Diagnostics)
		{
			if (EnumerationDiagnostics.size() < 8) EnumerationDiagnostics.push_back(Diagnostic);
		}
		FBrowserRecords Baseline;
		for (auto& Item : Snapshot.Items)
		{
			auto Key = Item.GetItemKey();
			Baseline.emplace(std::move(Key), std::make_shared<FBrowserViewItem>(FBrowserViewItem{std::move(Item), {}}));
		}
		// Binding can append events to the request. Replay them before exposing any rows.
		const auto Replay = Updates;
		ApplyItemUpdates(Replay, std::move(Baseline), std::move(Snapshot.Filter));
	}

	auto FContentBrowserModel::UpdateNavigation(const FContentBrowserItemDataUpdate& Update, const FContentBrowserItemKey& OldKey) -> bool
	{
		const auto& Data = Update.GetItemData();
		const auto Type = Update.GetUpdateType();
		const auto& OldPath = OldKey.GetVirtualPath();
		const auto Current = FContentBrowserItemDataKey(EContentBrowserItemFlags::Type_Folder, Session.CurrentVirtualPath).GetVirtualPath();
		if (Current != OldPath && !Current.starts_with(OldPath + "/")) return false;
		if (Type == EContentBrowserItemUpdateType::Moved)
		{
			const auto NewPath = Data.GetItemDataKey().GetVirtualPath();
			const auto OldPhysical = VirtualToPhysical(OldPath), NewPhysical = VirtualToPhysical(NewPath);
			const FContentChange Move{.Kind = EContentChangeKind::Renamed,
				.OldPhysicalPath = OldPhysical.empty() ? OldPath : OldPhysical,
				.NewPhysicalPath = NewPhysical.empty() ? NewPath : NewPhysical, .bDirectory = true};
			for (auto& Path : Session.NavigationHistory) ContentChangeScopes::RemapPhysical(Path, Move);
			NavigateToVirtual(NewPath + Current.substr(OldPath.size()), false);
			return true;
		}
		if (!Session.CurrentPhysicalPath.empty())
		{
			const auto Available = FindNearestAvailableDirectory(Session.CurrentPhysicalPath);
			if (!Available.empty() && Available != Session.CurrentPhysicalPath) { NavigateToPhysical(Available); return true; }
		}
		return false;
	}

	auto FContentBrowserModel::ApplyItemUpdates(std::span<const FContentBrowserItemDataUpdate> Updates,
		FBrowserRecords Changes, std::shared_ptr<const FContentBrowserDataCompiledFilter> BaselineFilter) -> bool
	{
		const std::weak_ptr<void> Lifetime = EventLifetime;
		DURIN_PROFILE_CPU_ZONE_NAMED("ContentBrowser.ApplyItemUpdates");
		const auto Revision = ItemsRevision;
		const bool Baseline = BaselineFilter != nullptr;
		const auto Filter = Baseline ? std::move(BaselineFilter) : ItemFilter;
		if (!Filter) return false;

		// Stage only touched keys across provider callbacks. A null value means deletion.
		auto Edit = [&](const FContentBrowserItemKey& Key, FObjectKey Owner, FContentBrowserItemData* Bound) {
			auto It = Changes.find(Key);
			if (It == Changes.end())
			{
				const auto Old = Records.find(Key);
				if (!Bound && (Baseline || Old == Records.end()
					|| std::ranges::none_of(Old->second->InternalItems, [&](const auto& Part) { return Part.GetOwnerKey() == Owner; }))) return;
				auto Row = std::make_shared<FBrowserViewItem>();
				if (!Baseline && Old != Records.end()) Row->InternalItems = Old->second->InternalItems;
				It = Changes.emplace(Key, std::move(Row)).first;
			}
			auto& Row = It->second;
			if (!Row && !Bound) return;
			if (!Row) Row = std::make_shared<FBrowserViewItem>();
			auto& Parts = Row->InternalItems;
			const auto Part = std::ranges::find(Parts, Owner, &FContentBrowserItemData::GetOwnerKey);
			if (Bound)
			{
				if (Part == Parts.end()) Parts.push_back(std::move(*Bound));
				else *Part = std::move(*Bound);
			}
			else if (Part != Parts.end())
			{
				Parts.erase(Part);
				if (Parts.empty()) Row.reset();
			}
		};
		auto Remove = [&](const FContentBrowserItemData& Data, const FContentBrowserItemKey& Key) {
			Edit(Key, Data.GetOwnerKey(), nullptr);
			if (Key.GetItemType() != EContentBrowserItemFlags::Type_Folder) return;
			const auto Prefix = Key.GetVirtualPath() == "/" ? "/" : Key.GetVirtualPath() + "/";
			auto RemoveChildren = [&](const FBrowserRecords& Source) {
				for (auto It = Source.lower_bound(Prefix); It != Source.end(); ++It)
				{
					const auto& Path = It->first.GetVirtualPath();
					if (!Path.starts_with(Prefix)) break;
					if (&Source == &Changes || !Changes.contains(It->first)) Edit(It->first, Data.GetOwnerKey(), nullptr);
				}
			};
			RemoveChildren(Changes);
			if (!Baseline) RemoveChildren(Records);
		};
		for (const auto& Update : Updates)
		{
			const auto& Data = Update.GetItemData();
			if (!Data.GetOwnerDataSource()) continue;
			const auto Type = Update.GetUpdateType();
			if (Type == EContentBrowserItemUpdateType::Removed || Type == EContentBrowserItemUpdateType::Moved)
			{
				const auto OldKey = Type == EContentBrowserItemUpdateType::Moved
					? FContentBrowserItemKey(Data.GetItemType(), Update.GetPreviousVirtualPath(), Data.GetOwnerKey()) : Data.GetItemKey();
				if (OldKey.GetItemType() == EContentBrowserItemFlags::Type_Folder && UpdateNavigation(Update, OldKey)) return true;
				Remove(Data, OldKey);
			}
			if (Type == EContentBrowserItemUpdateType::Removed) continue;
			auto Bound = DataQuery.ProjectItem(Data, *Filter);
			if (Lifetime.expired() || ItemsRevision != Revision) return false;
			if (Bound) Edit(Bound->GetItemKey(), Bound->GetOwnerKey(), &*Bound);
			else Edit(Data.GetItemKey(), Data.GetOwnerKey(), nullptr);
		}
		if (!Baseline && Changes.empty()) return false;
		const auto Physical = Session.CurrentPhysicalPath, Virtual = Session.CurrentVirtualPath;
		const auto Settings = Session.Query;
		for (auto& [Key, Row] : Changes)
		{
			if (!Row) continue;
			Row->SortValue = ContentBrowserQuery::Evaluate(*Row, Physical, Settings, Virtual);
			if (Lifetime.expired() || ItemsRevision != Revision) return false;
		}

		if (Baseline)
		{
			std::erase_if(Changes, [](const auto& Pair) { return !Pair.second; });
			Records = std::move(Changes);
			ItemFilter = Filter;
			RebuildVisibleRows();
			return true;
		}
		auto& Rows = Items.Rows();
		const ContentBrowserQuery::FRowLess Less{Settings.bSortAscending};
		for (auto& [Key, Row] : Changes)
		{
			const auto Old = Records.find(Key);
			if (Old != Records.end() && Old->second->SortValue)
			{
				const auto Position = Rows.begin() + *Less.Find(Rows, Old->second);
				if (Row && Row->SortValue && !Less(Row, Old->second) && !Less(Old->second, Row))
				{
					*Position = Row;
					Old->second = std::move(Row);
					continue;
				}
				Rows.erase(Position);
			}
			if (Row && Row->SortValue) Rows.insert(std::ranges::upper_bound(Rows, Row, Less), Row);
			if (Row) Records.insert_or_assign(Key, std::move(Row));
			else Records.erase(Key);
		}
		++ItemsRevision;
		return true;
	}

	auto FContentBrowserModel::RebuildItems() -> void
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("ContentBrowser.Project");
		const auto Revision = ItemsRevision;
		const auto Physical = Session.CurrentPhysicalPath, Virtual = Session.CurrentVirtualPath;
		const auto Settings = Session.Query;
		const std::weak_ptr<void> Lifetime = EventLifetime;
		// Query changes reevaluate all records. Pin each row across provider calls.
		std::vector<std::optional<FBrowserSortValue>> Values;
		Values.reserve(Records.size());
		for (const auto& [Key, Record] : Records)
		{
			const auto Row = Record;
			auto Value = ContentBrowserQuery::Evaluate(*Row, Physical, Settings, Virtual);
			if (Lifetime.expired() || ItemsRevision != Revision) return;
			Values.push_back(std::move(Value));
		}
		auto Next = Values.begin();
		for (auto& [Key, Row] : Records) Row->SortValue = std::move(*Next++);
		RebuildVisibleRows();
	}

	auto FContentBrowserModel::RebuildVisibleRows() -> void
	{
		auto& Rows = Items.Rows();
		Rows.clear();
		Rows.reserve(Records.size());
		for (const auto& [Key, Row] : Records)
			if (Row->SortValue) Rows.push_back(Row);
		std::ranges::stable_sort(Rows, ContentBrowserQuery::FRowLess{Session.Query.bSortAscending});
		++ItemsRevision;
	}

	auto FContentBrowserModel::ClearFilters() -> void
	{
		Session.Query.TypeFilter = EContentBrowserTypeFilter::All;
		Session.Query.CategoryPath.clear();
		// SetSearch switches off recursive discovery only when the scope changes.
		SetSearch("");
	}

	auto FContentBrowserModel::SetSearch(std::string_view InSearch) -> void
	{
		const bool bScopeChanged = Session.Query.Search.empty() != InSearch.empty();
		Session.Query.Search = InSearch;
		if (bScopeChanged)
		{
			RefreshItemsSnapshot(false);
			return;
		}
		RebuildItems();
	}

	auto FContentBrowserModel::SetTypeFilter(EContentBrowserTypeFilter Filter) -> void
	{
		Session.Query.TypeFilter = Filter;
		Session.Query.CategoryPath.clear();
		RebuildItems();
	}
	auto FContentBrowserModel::SetCategoryPath(std::vector<std::string> Path) -> void
	{
		Session.Query.TypeFilter = EContentBrowserTypeFilter::Assets;
		Session.Query.CategoryPath = std::move(Path);
		RebuildItems();
	}

	auto FContentBrowserModel::SetSort(
		EContentBrowserSortColumn Column,
		bool bAscending) -> void
	{
		Session.Query.SortColumn = Column;
		Session.Query.bSortAscending = bAscending;
		RebuildItems();
	}

	auto FContentBrowserModel::SetShowHiddenFiles(bool bShow) -> void
	{
		if (Session.Query.bShowHiddenFiles == bShow) return;
		Session.Query.bShowHiddenFiles = bShow;
		RebuildItems();
	}

	auto FContentBrowserModel::SetShowRedirectors(bool bShow) -> void
	{
		Session.Query.bShowRedirectors = bShow;
		RebuildItems();
	}

	auto FContentBrowserModel::DirectoryScope(const std::string& Path) const -> std::string
	{
		auto Scope = PhysicalToVirtualDirectory(Path);
		if (Scope.empty()) Scope = Path;
		if (!Scope.ends_with('/')) Scope += '/';
		return Scope;
	}

	auto FContentBrowserModel::GetDirectorySnapshot(std::string_view PhysicalDirectory) const
		-> const FContentBrowserDirectorySnapshot*
	{
		const auto It = Directories.find(DirectoryScope(DirectoryKey(PhysicalDirectory)));
		return It == Directories.end() ? nullptr : It->second.Snapshot.get();
	}

	auto FContentBrowserModel::RequestDirectoryChildrenSnapshot(std::string_view PhysicalDirectory) -> void
	{
		if (!DataQuery.IsAcceptingRequests() || PhysicalDirectory.empty()) return;
		auto Path = DirectoryKey(PhysicalDirectory);
		auto [It, Added] = Directories.try_emplace(DirectoryScope(Path));
		if (!Added) return;
		It->second.Path = std::move(Path);
		DirectoryQueue.insert(It->first);
	}

	auto FContentBrowserModel::PublishDirectory(const std::string& Scope, std::unique_ptr<FContentBrowserDirectorySnapshot> Snapshot) -> void
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("ContentBrowser.PublishDirectory");
		auto& Entry = Directories.at(Scope);
		const auto Cancellation = Entry.Capture;
		const std::weak_ptr<void> Lifetime = EventLifetime;
		*Snapshot = DataQuery.ProjectDirectory(std::move(*Snapshot), Scope);
		if (Lifetime.expired() || Cancellation->IsCanceled()) return;
		Entry.Capture.reset();
		if (Snapshot->bStale) { DirectoryQueue.insert(Scope); return; }
		for (const auto& Diagnostic : Snapshot->Diagnostics)
		{
			if (EnumerationDiagnostics.size() < 8) EnumerationDiagnostics.push_back(Diagnostic);
		}
		Entry.Snapshot = std::move(Snapshot);
		if (OnDirectoryChanged) OnDirectoryChanged(Entry.Path);
	}

	auto FContentBrowserModel::FindNearestAvailableDirectory(
		std::string_view PhysicalPath) const -> std::string
	{
		std::filesystem::path Directory = NormalizePath(PhysicalPath);
		while (!Directory.empty() && !IsDirectoryAvailable(Directory))
		{
			const std::filesystem::path Parent = Directory.parent_path();
			if (Parent == Directory) return {};
			Directory = Parent;
		}
		return Directory.generic_string();
	}

	auto FContentBrowserModel::IsDirectoryAvailable(
		const std::filesystem::path& Path) const -> bool
	{
		std::error_code Error;
		const std::filesystem::file_status Status = std::filesystem::status(Path, Error);
		if (!Error && std::filesystem::is_directory(Status)) return true;
		if (Error && Error != std::errc::no_such_file_or_directory) return false;
		return DataQuery.IsProviderDirectory(PhysicalToVirtualDirectory(Path.generic_string()));
	}

} // namespace Durin::ContentBrowser::Private
