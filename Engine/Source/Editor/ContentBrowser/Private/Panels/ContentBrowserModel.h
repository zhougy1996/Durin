#pragma once

#include "CoreMinimal.h"
#include "Misc/UnifiedError.h"
#include "Asset/LoadErrors.h"
#include "Tasks/Task.h"

#include "ContentBrowserDataQuery.h"
#include "Misc/ContentMountPaths.h"
#include "Panels/ContentBrowserSession.h"

namespace Durin::ContentBrowser::Private
{
	// Coordinates capture publication with the browser session and indexed query projection.
	class FContentBrowserModel
	{
		friend struct FContentBrowserModelFixtureAccess;
	public:
		explicit FContentBrowserModel(FContentBrowserDataQuery& InDataQuery);
		~FContentBrowserModel();
		FContentBrowserModel(const FContentBrowserModel&) = delete;
		auto operator=(const FContentBrowserModel&) -> FContentBrowserModel& = delete;
		// Owner-thread, nonblocking frame pump; true means item publication or failure
		// completed and the panel may repair its selection against current rows.
		auto PumpPendingSnapshots() -> bool;
		auto HasSnapshotWork() const -> bool;
		auto IsLoading() const -> bool { return ItemsRequest && ItemsRequest->State != EItemsRequestState::Completed; }
		// An empty key resets the tree. Other keys identify one changed child list.
		using FDirectoryChanged = std::function<void(const std::string&)>;
		auto SetOnDirectoryChanged(FDirectoryChanged Changed) -> void { OnDirectoryChanged = std::move(Changed); }
		static auto DirectoryKey(std::string_view Path) -> std::string;
		auto GetNavigationRevision() const -> uint64 { return Session.NavigationRevision; }
		// Invalidates publication and requests cooperative cancellation without waiting.
		auto CancelPendingSnapshots() -> void;

		using EEnumerationDiagnosticKind = Private::EEnumerationDiagnosticKind;
		using FEnumerationDiagnostic = Private::FEnumerationDiagnostic;

		using FMountSnapshot = ContentStorage::FContentMountPaths::FMountSnapshot;
		using FMountPath = ContentStorage::FContentMountPaths::FMountPath;
		auto RefreshMountSnapshot() -> void;
		auto RescanRegistry() -> std::expected<void, Durin::UnifiedError::FError>;
		// Replaces the pending request and clears actionable rows immediately.
		auto RefreshItemsSnapshot(bool bInvalidateDirectoryTree = true) -> void;
		auto RebuildItems() -> void;
		auto NavigateToPhysical(std::string_view PhysicalPath, bool bAddHistory = true) -> bool;
		auto NavigateToVirtual(std::string_view VirtualPath, bool bAddHistory = true) -> bool;
		auto CanNavigateHistory(int32 Delta) const -> bool;
		auto NavigateHistory(int32 Delta) -> bool;

		auto ClearFilters() -> void;
		auto SetSearch(std::string_view Search) -> void;
		auto SetTypeFilter(EContentBrowserTypeFilter Filter) -> void;
		auto SetCategoryPath(std::vector<std::string> Path) -> void;
		auto GetCategoryPath() const -> const std::vector<std::string>& { return Session.Query.CategoryPath; }
		auto SetSort(EContentBrowserSortColumn Column, bool bAscending) -> void;
		auto SetShowHiddenFiles(bool bShow) -> void;
		auto SetShowRedirectors(bool bShow) -> void;

		auto PhysicalToVirtualDirectory(std::string_view PhysicalPath) const -> std::string;
		auto ResolveMountPath(std::string_view PhysicalPath) const -> FMountPath;
		auto VirtualToPhysical(std::string_view VirtualPath) const -> std::string;
		// Returns the accepted identity; visibility is resolved after publication.
		auto RevealPhysicalItem(std::string_view PhysicalPath) -> FContentBrowserItemKey;
		auto RevealAsset(std::string_view AssetPath) -> FContentBrowserItemKey;

		auto GetCurrentPhysicalPath() const -> const std::string& { return Session.CurrentPhysicalPath; }
		auto GetCurrentVirtualPath() const -> const std::string& { return Session.CurrentVirtualPath; }
		auto GetMounts() const -> const std::vector<FMountSnapshot>& { return MountSnapshot; }
		// Copy the range to retain its snapshot and ordering across a refresh.
		auto GetItems() const -> const FContentBrowserItemRange& { return Items; }
		auto GetRecords() const -> const FBrowserRecords& { return Records; }
		auto GetItemsRevision() const -> uint64 { return ItemsRevision; }
		auto FindVisible(const FContentBrowserItemKey& Key) const -> FBrowserItem
		{
			const auto It = Records.find(Key);
			return It != Records.end() && It->second->SortValue ? It->second : nullptr;
		}
		auto GetSearch() const -> const std::string& { return Session.Query.Search; }
		auto HasFilters() const -> bool
		{
			return !GetSearch().empty() || GetTypeFilter() != EContentBrowserTypeFilter::All || !GetCategoryPath().empty();
		}
		auto GetSortColumn() const -> EContentBrowserSortColumn { return Session.Query.SortColumn; }
		auto IsSortAscending() const -> bool { return Session.Query.bSortAscending; }
		auto GetTypeFilter() const -> EContentBrowserTypeFilter { return Session.Query.TypeFilter; }
		auto IsShowingHiddenFiles() const -> bool { return Session.Query.bShowHiddenFiles; }
		auto IsShowingRedirectors() const -> bool { return Session.Query.bShowRedirectors; }
		auto GetEnumerationDiagnostics() const
			-> const std::vector<FEnumerationDiagnostic>& { return EnumerationDiagnostics; }

		// Borrow only until the next publication or invalidation.
		auto GetDirectorySnapshot(std::string_view PhysicalDirectory) const
			-> const FContentBrowserDirectorySnapshot*;
		// Queues tree-node I/O for the frame pump.
		auto RequestDirectoryChildrenSnapshot(std::string_view PhysicalDirectory)
			-> void;
		auto IsDirectoryAvailable(const std::filesystem::path& Path) const -> bool;
		auto FindNearestAvailableDirectory(std::string_view PhysicalPath) const
			-> std::string;

	private:
		auto ApplyItemUpdates(std::span<const FContentBrowserItemDataUpdate> Updates,
			FBrowserRecords Changes = {},
			std::shared_ptr<const FContentBrowserDataCompiledFilter> BaselineFilter = {}) -> bool;
		auto UpdateNavigation(const FContentBrowserItemDataUpdate& Update, const FContentBrowserItemKey& OldKey) -> bool;
		auto RebuildVisibleRows() -> void;
		auto ClearPublishedItems() -> void;
		auto PublishItems(FContentBrowserItemsCapture Capture, const std::vector<FContentBrowserItemDataUpdate>& Updates) -> void;
		auto DirectoryScope(const std::string& Path) const -> std::string;
		auto PublishDirectory(const std::string& Scope, std::unique_ptr<FContentBrowserDirectorySnapshot> Snapshot) -> void;
		auto InvalidateDirectoryTree() -> void;
		auto InvalidateDirectories(std::span<const FContentBrowserItemDataUpdate> Updates) -> void;
		auto ReportTaskFailure(std::string Message) -> void;

		FContentBrowserSession Session;
		FDirectoryChanged OnDirectoryChanged;
		std::vector<FMountSnapshot> MountSnapshot;
		// All queued, capturing and published listings share one slash-terminated virtual index.
		struct FDirectoryEntry
		{
			std::string Path;
			std::shared_ptr<Tasks::FCancellationToken> Capture;
			std::unique_ptr<FContentBrowserDirectorySnapshot> Snapshot;
		};
		std::map<std::string, FDirectoryEntry> Directories;
		std::unordered_set<std::string> DirectoryQueue;
		// Per-view query state outlives the model; live source access stays on the owner thread.
		FContentBrowserDataQuery& DataQuery;
		FDelegateHandle ItemsUpdated, ItemsRefreshed;
		bool bRefreshRequested = false;
		std::vector<FContentBrowserItemDataUpdate> PendingItemUpdates;
		std::shared_ptr<const FContentBrowserDataCompiledFilter> ItemFilter;
		std::shared_ptr<void> EventLifetime = std::make_shared<int>(0);
		enum class EItemsRequestState : uint8 { Queued, Capturing, Completed, Cancelled };
		// The request owns its virtual scope and publication rights. Replacing it retires publication rights.
		struct FItemsRequest
		{
			std::string Directory;
			bool bRecursive = false;
			EItemsRequestState State = EItemsRequestState::Queued;
			std::vector<FContentBrowserItemDataUpdate> Updates;
		};
		std::shared_ptr<FItemsRequest> ItemsRequest;
		std::shared_ptr<FItemsRequest> ActiveItemsRequest;
		// The model alone consumes these move-only results after worker completion.
		std::shared_ptr<Tasks::FCancellationToken> ItemsCancellation = std::make_shared<Tasks::FCancellationToken>();
		Tasks::TTask<std::expected<std::unique_ptr<FContentBrowserItemsCapture>, std::string>> ItemsTask;
		Tasks::TTask<std::expected<std::unique_ptr<FContentBrowserDirectorySnapshot>, std::string>> TreeTask;
		std::string ActiveTreeDirectory;

		FBrowserRecords Records;
		uint64 ItemsRevision = 0;
		FContentBrowserItemRange Items;
		std::vector<FEnumerationDiagnostic> EnumerationDiagnostics;
	};
} // namespace Durin::ContentBrowser::Private
