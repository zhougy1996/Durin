#pragma once
#include "CoreMinimal.h"
#include "ContentBrowserAssetDataSourceAPI.h"
#include "ContentBrowserDataSource.h"
#include "DObject/AssetPath.h"
#include "ContentBrowserAssetDataSource.gen.h"
namespace Durin::ContentBrowser::AssetDataSource::Private
{
	struct FContentBrowserPackageItems;
	struct FContentBrowserAssetDirectory;
	struct FContentBrowserAssetCatalog
	{
		std::unordered_map<FPackagePath, std::shared_ptr<const FContentBrowserPackageItems>> Packages;
		std::unordered_map<std::filesystem::path, std::shared_ptr<FContentBrowserAssetDirectory>> Roots;
		auto SetPackage(const FPackagePath& Path, FContentBrowserPackageItems Items) -> void;
		auto RemovePackage(const FPackagePath& Path) -> void;
		auto FindDirectory(const std::filesystem::path& Physical) const -> std::shared_ptr<const FContentBrowserAssetDirectory>;
	};
}
namespace Durin
{
	struct FAssetData;
	DCLASS()
	class DContentBrowserAssetDataSource : public DContentBrowserDataSource
	{
		GENERATED_BODY()
	public:
		CONTENTBROWSERASSETDATASOURCE_API explicit DContentBrowserAssetDataSource(const FObjectInitializer&);
		CONTENTBROWSERASSETDATASOURCE_API auto Initialize(bool AutoRegister = true) -> void override;
		CONTENTBROWSERASSETDATASOURCE_API auto Tick(float DeltaSeconds) -> void override;
		CONTENTBROWSERASSETDATASOURCE_API auto Shutdown() -> void override;
		CONTENTBROWSERASSETDATASOURCE_API auto EnumerateItemsMatchingFilter(const ContentBrowser::FContentBrowserDataCompiledFilter&, const std::function<bool(ContentBrowser::FContentBrowserItemData&&)>&) -> void override;
		CONTENTBROWSERASSETDATASOURCE_API auto EnumerateItemsUnderPath(std::string_view Path, const ContentBrowser::FContentBrowserDataFilter& Filter, const std::function<bool(ContentBrowser::FContentBrowserItemData&&)>& Callback) -> void override;
		CONTENTBROWSERASSETDATASOURCE_API auto BindItemData(const ContentBrowser::FContentBrowserItemData&, const ContentBrowser::FContentBrowserOperationContext& = {}) -> ContentBrowser::FContentBrowserItemData override;
		CONTENTBROWSERASSETDATASOURCE_API auto CanCreateFolder(std::string_view, std::string* = nullptr) const -> bool override;
		CONTENTBROWSERASSETDATASOURCE_API auto CreateFolder(std::string_view, ContentBrowser::FContentBrowserItemDataTemporaryContext&, const ContentBrowser::FContentBrowserOperationContext& = {}) -> bool override;
		CONTENTBROWSERASSETDATASOURCE_API auto CanDeleteItem(const ContentBrowser::FContentBrowserItemData&, std::string* = nullptr) const -> bool override;
		CONTENTBROWSERASSETDATASOURCE_API auto DeleteItem(const ContentBrowser::FContentBrowserItemData&) -> bool override;
		CONTENTBROWSERASSETDATASOURCE_API auto BulkDeleteItems(std::span<const ContentBrowser::FContentBrowserItemData>) -> bool override;

		CONTENTBROWSERASSETDATASOURCE_API auto CanRenameItem(const ContentBrowser::FContentBrowserItemData&, std::optional<std::string_view> = std::nullopt, std::string* = nullptr) const -> bool override;
		CONTENTBROWSERASSETDATASOURCE_API auto CanCopyItem(const ContentBrowser::FContentBrowserItemData&, std::string_view, std::string* = nullptr) const -> bool override;
		CONTENTBROWSERASSETDATASOURCE_API auto CanMoveItem(const ContentBrowser::FContentBrowserItemData&, std::string_view, std::string* = nullptr) const -> bool override;
		CONTENTBROWSERASSETDATASOURCE_API auto CanEditItem(const ContentBrowser::FContentBrowserItemData&, std::string* = nullptr) const -> bool override;
		CONTENTBROWSERASSETDATASOURCE_API auto EditItem(const ContentBrowser::FContentBrowserItemData&) -> bool override;
		CONTENTBROWSERASSETDATASOURCE_API auto CanDuplicateItem(const ContentBrowser::FContentBrowserItemData&, std::string* = nullptr) const -> bool override;
		CONTENTBROWSERASSETDATASOURCE_API auto DuplicateItem(const ContentBrowser::FContentBrowserItemData&, ContentBrowser::FContentBrowserItemData&) -> bool override;
		CONTENTBROWSERASSETDATASOURCE_API auto FixUpRedirectors(std::span<const FTopLevelAssetPath>, const ContentBrowser::FContentBrowserOperationContext&) -> bool;
		CONTENTBROWSERASSETDATASOURCE_API auto FixUpRedirectorsInFolder(std::string_view, const ContentBrowser::FContentBrowserOperationContext&) -> bool;
		CONTENTBROWSERASSETDATASOURCE_API auto FixUpAllRedirectors(const ContentBrowser::FContentBrowserOperationContext&) -> bool;
		CONTENTBROWSERASSETDATASOURCE_API auto CanSaveItem(const ContentBrowser::FContentBrowserItemData&, ContentBrowser::EContentBrowserItemSaveFlags, std::string* = nullptr) const -> bool override;
		CONTENTBROWSERASSETDATASOURCE_API auto SaveItem(const ContentBrowser::FContentBrowserItemData&, ContentBrowser::EContentBrowserItemSaveFlags) -> bool override;
		CONTENTBROWSERASSETDATASOURCE_API auto BulkSaveItems(std::span<const ContentBrowser::FContentBrowserItemData>, ContentBrowser::EContentBrowserItemSaveFlags) -> bool override;
		CONTENTBROWSERASSETDATASOURCE_API auto GetDataSourceName() const -> FName override;
		CONTENTBROWSERASSETDATASOURCE_API auto GetItemAttribute(const ContentBrowser::FContentBrowserItemData&, bool, std::string_view, ContentBrowser::FContentBrowserItemDataAttributeValue&) const -> bool override;
		CONTENTBROWSERASSETDATASOURCE_API auto GetItemAttributes(const ContentBrowser::FContentBrowserItemData&, bool, ContentBrowser::FContentBrowserItemDataAttributeValues&) const -> bool override;
		CONTENTBROWSERASSETDATASOURCE_API auto GetItemPhysicalPath(const ContentBrowser::FContentBrowserItemData&, std::string&) const -> bool override;
		CONTENTBROWSERASSETDATASOURCE_API auto CompileFilter(std::string_view, const ContentBrowser::FContentBrowserDataFilter&, ContentBrowser::FContentBrowserDataCompiledFilter&) const -> void override;
		CONTENTBROWSERASSETDATASOURCE_API auto DoesItemPassFilter(const ContentBrowser::FContentBrowserItemData&, const ContentBrowser::FContentBrowserDataCompiledFilter&) const -> bool override;
		CONTENTBROWSERASSETDATASOURCE_API auto GetAssetDisplayName(const FTopLevelAssetPath&) const -> std::string;
		CONTENTBROWSERASSETDATASOURCE_API auto ClearCachedFilterData() const -> void override;
		CONTENTBROWSERASSETDATASOURCE_API auto RenameItem(const ContentBrowser::FContentBrowserItemData&, std::string_view, ContentBrowser::FContentBrowserItemData&) -> bool override;
		CONTENTBROWSERASSETDATASOURCE_API auto CopyItem(const ContentBrowser::FContentBrowserItemData&, std::string_view) -> bool override;
		CONTENTBROWSERASSETDATASOURCE_API auto BulkCopyItems(std::span<const ContentBrowser::FContentBrowserItemData>, std::string_view) -> bool override;
		CONTENTBROWSERASSETDATASOURCE_API auto MoveItem(const ContentBrowser::FContentBrowserItemData&, std::string_view) -> bool override;
		CONTENTBROWSERASSETDATASOURCE_API auto BulkMoveItems(std::span<const ContentBrowser::FContentBrowserItemData>, std::string_view) -> bool override;

	private:
		// Discovery is invalidated by committed query batches, including sibling name changes.
		auto InvalidateCachedFilterDataForItem(const ContentBrowser::FContentBrowserItemDataUpdate&) const -> void override {}
		auto UpdateAssetFolders(const FContentChangeBatch&, bool Publish) -> std::vector<ContentBrowser::FContentBrowserItemDataUpdate>;
		std::unordered_map<FPackagePath, std::unordered_set<FTopLevelAssetPath>> PackageAssets;
		std::unordered_map<std::string, size_t> AssetFolderCounts;
		FDelegateHandle DirectoriesChanged;
		friend struct FContentBrowserAssetSourceTestAccess;
		mutable std::unordered_set<FPackagePath> PendingDiscoveryPackages;
		mutable std::shared_ptr<ContentBrowser::AssetDataSource::Private::FContentBrowserAssetCatalog> DiscoveryCatalog;
		FDelegateHandle QueryChanged, AssetUpdated, AssetUpdatedOnDisk;
		// A bound row comes from OnAssetUpdated. An empty row needs the current merged projection.
		mutable std::unordered_map<FTopLevelAssetPath, ContentBrowser::FContentBrowserItemData> ModifiedAssets;
		auto RecordUpdatedAsset(const FAssetData& Asset) -> void;
	public:

	};
}
