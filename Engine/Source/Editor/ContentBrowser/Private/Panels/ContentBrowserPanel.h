#pragma once

#include "CoreMinimal.h"

#include "Panels/ContentBrowserSelection.h"

#include "ContentBrowser/ContentBrowserTool.h"
#include "Panels/ContentBrowserModel.h"
#include "ContentBrowserDataSubsystem.h"
#include "Misc/Clipboard.h"
#include "Settings/EditorSettings.h"

namespace Durin::ContentBrowser::Private
{
	class FContentBrowserThumbnailReferences;
	class FContentBrowserImGuiView;

	// Selects grid or list presentation for content-browser items.
	enum class EContentBrowserViewMode : uint8
	{
		Grid,
		Details
	};

	enum class EBrowserCommand : uint8
	{
		Open, Rename, Duplicate, Copy, Paste, Delete, NewFolder, Refresh
	};

	enum class EBrowserMenu { Context, Import };

	struct FBrowserAction
	{
		std::string Group, Label, Shortcut;
		bool Enabled;
		std::function<void()> Run;
	};

	struct FBrowserClipboard
	{
		std::function<std::optional<std::string>()> Read = Clipboard::Paste;
		std::function<bool(const std::string&)> Write = Clipboard::Copy;
	};

	// One durable controller per tool. Presenters borrow it without owning discovery or selection.
	class FContentBrowserPanel final
		: public IContentBrowserTool
	{
	public:
		FContentBrowserPanel(FPresentationSettings InSettings,
			FSavePresentationSettings InSaveSettings, FContentBrowserHostContext InHost,
			FBrowserClipboard InClipboard = {});
		~FContentBrowserPanel() override;

		auto CanChangePresenter() const -> bool;
		auto CreateRetainedBrowser() -> std::shared_ptr<IRetainedBrowser> override;
		auto TickWhenHidden() -> void override;
		auto DrawContents(bool bAllowAssetMutation) -> void override;
		auto DispatchHostPresenters(EHostPhase Phase, bool bAllowAssetMutation) -> void override;
		auto GetSelectedAssets() const -> std::vector<FTopLevelAssetPath> override;
		auto RevealAsset(std::string_view AssetPath) -> bool override;
		auto RevealDirectory(std::string_view DirectoryPath) -> bool override;
		auto RequestFocus() -> bool override;
		auto StopRequestAdmission() -> void override;
		auto GetAdmissionState() const
			-> EAdmissionState override
		{
			return AdmissionState;
		}

		auto Tick() -> void;
		auto CanExecute(EBrowserCommand Command, const FContentBrowserItem* Target = nullptr) const -> bool;
		auto Execute(EBrowserCommand Command, const FContentBrowserItem* Target = nullptr) -> void;
		auto BuildMenu(const FContentBrowserItem* Primary = nullptr, std::string TreePath = {},
			EBrowserMenu Menu = EBrowserMenu::Context) -> std::vector<FBrowserAction>;
		auto SelectionDetails() const -> std::vector<FDetailRow>;
		auto MakeExtensionAction(const FExtensionDescriptor& Entry, FExtensionContext Context) -> std::function<void()>;
		auto TakeRevealIndex() -> std::optional<int32>;
		auto NavigateToPhysical(std::string_view PhysicalPath, bool bAddHistory = true) -> bool;
		auto NavigateHistory(int32 Delta) -> void;
		auto SelectItem(size_t Index, bool Extend, bool Toggle) -> void;
		auto ClearSelection() -> void;
		auto ClearFilters() -> void;
		auto SetSearch(std::string_view Text) -> void;
		auto SetFilter(EContentBrowserTypeFilter Filter, std::vector<std::string> Category = {}) -> void;
		auto SetShowRedirectors(bool Show) -> void;
		auto SetSort(EContentBrowserSortColumn Column, bool Ascending) -> void;
		auto CurrentSettings() const -> FPresentationSettings;
		auto ApplyPreferences(const FPresentationSettings& Next) -> bool;
		auto GetModel() const -> const FContentBrowserModel& { return Model; }
		auto GetSelection() const -> const FContentBrowserSelection& { return SelectionState; }

	private:
		friend class FContentBrowserImGuiView;
		friend class FRetainedBrowser;
		friend struct FContentBrowserPanelTestAccess;
		auto CanWriteDirectory(std::string_view Physical, std::string_view Virtual) const -> bool;
		auto ActionGuard() -> std::function<bool()>;
		auto CanManageFolder(std::string_view Physical, std::string_view Virtual) const -> bool;
		auto ChooseDestination(bool Duplicate) -> void;
		auto ShowDestinationPicker(bool Duplicate, std::function<void(std::string, std::string)> Submit) -> void;
		auto CanMutateContent() const -> bool;
		auto CanDeleteSelection() const -> bool;
		auto ResolveOperationItems(std::span<const FContentBrowserItem>, const FContentBrowserOperationContext&) const -> std::vector<FContentBrowserItem>;

		auto MakeRequestHost(FContentBrowserHostContext Host) -> FContentBrowserHostContext;
		auto GetDataSubsystem() const -> DContentBrowserDataSubsystem*;
		auto FindItemAtPath(std::string_view VirtualPath) const -> FContentBrowserItem;
		static auto CollectItemData(std::span<const FContentBrowserItem>) -> std::vector<FContentBrowserItemData>;
		auto MoveItems(std::vector<FContentBrowserItem>, std::string Destination) -> bool;
		auto OnNavigated() -> void;
		auto RestoreViewSettings(const FPresentationSettings& Next) -> void;
		auto SaveViewSettings() -> void;
		auto Reimport(std::string_view Path, bool FromFile) -> void;
		auto SelectedItem() const -> const FContentBrowserItem*;
		auto ImmediateView() -> FContentBrowserImGuiView&;
		std::unique_ptr<FContentBrowserImGuiView> Immediate;
		std::weak_ptr<class FRetainedBrowser> Retained;
		FBrowserClipboard ClipboardAccess;
		auto Refresh() -> void;
		auto ApplyItemDataUpdates(std::span<const FContentBrowserItemDataUpdate>) -> void;
		FDelegateHandle ItemDataUpdatedHandle;
		FDelegateHandle ItemDataRefreshedHandle;
		auto RefreshItemsSnapshot() -> void;
		auto RefreshMountSnapshot() -> void;
		auto PhysicalToVirtualDirectory(std::string_view PhysicalPath) const -> std::string;

		auto MakeExtensionContext(const FContentBrowserItem* PrimaryItem = nullptr,
			std::string_view TargetPhysicalDirectory = {}, std::string_view TargetVirtualDirectory = {}) const
			-> FExtensionContext;

		auto OpenItem(const FContentBrowserItem& Item) -> void;
		auto BeginRename(const FContentBrowserItem& Item) -> void;
		auto CancelRename() -> void;
		auto CommitRename(const FContentBrowserItem& Item) -> bool;
		auto SyncToItem(const FContentBrowserItem& Item) -> bool;
		auto DuplicateItem(const FContentBrowserItem& Item) -> void;
		auto CopyContentSelection() -> void;
		auto PasteContent(std::string_view DestinationDirectory = {}) -> void;
		auto HasContentClipboard(std::string_view Destination = {}) const -> bool;
		auto CreateFolder(std::string_view PhysicalDirectory) -> void;
		auto SaveItem(const FContentBrowserItem& Item) -> void;
		auto ApplySaveResult(bool Success) -> void;
		auto ApplyTransferResult(bool Success, bool Move) -> void;
		auto ResaveItems(std::vector<FContentBrowserItem> Items) -> void;
		auto FixUpRedirector(const FContentBrowserItem& Item) -> void;
		auto FixUpFolder(std::string_view VirtualDirectory) -> void;
		auto FixUpProject() -> void;
		auto FocusFolderInParent(std::string_view PhysicalDirectory, bool bDelete) -> void;
		auto CompletePendingItemAction() -> void;
		// Deferred mutations are tied to navigation, not a replaceable capture request.
		struct FPendingItemAction
		{
			FContentBrowserItemKey ItemKey;
			uint64 NavigationRevision = 0;
			bool bDelete = false;
		};
		std::optional<FPendingItemAction> PendingItemAction;
		auto DeleteSelection() -> void;
		auto ShowInExplorer(std::string_view PhysicalPath) const -> void;
		auto CopyToClipboard(std::string_view Text) -> bool;

		auto SetError(std::string Message) -> void;
		auto SetWarning(std::string Message) -> void;
		auto RepairSelection() -> void;

		auto DescribePreferences(ISettingsForm& Form) -> void;
		auto ResetPreferences() -> bool;
		FEditorSettingsPageRegistration SettingsPage;
		FPresentationSettings PresentationSettings;
		std::optional<FPresentationSettings> FailedSave;
		FSavePresentationSettings SavePresentationSettings;
		std::shared_ptr<void> ExtensionLifetime = std::make_shared<uint8>(0);
		FContentBrowserHostContext HostContext;
		FContentBrowserDataQuery DataQuery;
		FContentBrowserModel Model;
		FContentBrowserSelection SelectionState;
		bool bFocusSearch = false;
		EContentBrowserViewMode ViewMode = EContentBrowserViewMode::Grid;
		bool bShowSelectionDetails = false;
		bool bIconSizeLocked = false;
		float IconSize;
		std::optional<float> ManualTreeRatio;
		struct FPendingFolder
		{
			FContentBrowserItemDataTemporaryContext Context;
			uint64 NavigationRevision;
			std::string ValidationError;
		};
		std::optional<FPendingFolder> PendingFolder;
		FContentBrowserItemKey RenameTarget;
		FContentBrowserItemKey PendingReveal;
		std::array<char, 256> RenameBuffer{};
		bool bFocusRename = false;
		bool bRefreshItemsOnFirstTick = true;
		bool bSelectionRepairDeferred = false;
		bool bResetContentScroll = false;
		std::string ErrorMessage;
		std::string WarningMessage;
		std::unique_ptr<FContentBrowserThumbnailReferences> ThumbnailReferences;
		uint64 PresentationRevision = 0;
		EAdmissionState AdmissionState =
			EAdmissionState::Accepting;
		bool bAllowAssetMutation = true;
	};
} // namespace Durin::ContentBrowser::Private
