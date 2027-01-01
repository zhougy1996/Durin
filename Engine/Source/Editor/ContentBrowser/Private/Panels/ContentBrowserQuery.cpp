#include "ContentBrowserItemAttributeHelpers.h"
#include "Misc/PackageFilePath.h"
#include "Panels/ContentBrowserQuery.h"
#include "ContentBrowser/ContentBrowserContracts.h"
#include "Misc/StringHelper.h"

namespace Durin::ContentBrowser::Private
{
	using StringUtils::ContainsInsensitive;

	auto ContentBrowserQuery::TypeLabel(const FContentBrowserItem& Item)
		-> std::string
	{
		FContentBrowserItemDataAttributeValue DisplayName;
		if (Item.GetItemAttribute(ContentBrowserItemAttributes::ItemTypeDisplayName, DisplayName))
			if (const auto* Name=DisplayName.GetValue<std::string>(); Name && !Name->empty()) return *Name;
		if (Item.IsFolder()) return "Folder";
		if (Item.IsRedirector()) return "Redirector";
		return (Item.IsAsset() && !Item.IsRedirector()) ? "Asset" : "File";
	}

	auto ContentBrowserQuery::DisplayType(const FContentBrowserItem& Item) -> std::string
	{
		auto Type = TypeLabel(Item);
		if (!Item.IsAsset()) return Type;
		return Type == "Texture2D" ? "Texture 2D" : StringUtils::HumanizeName(Type);
	}

	static auto MatchesTypeFilter(
		const FContentBrowserItem& Item, EContentBrowserTypeFilter TypeFilter) -> bool
	{
		if (TypeFilter == EContentBrowserTypeFilter::All
			|| Item.IsFolder())
			return true;
		if (TypeFilter == EContentBrowserTypeFilter::Assets)
			return (Item.IsAsset() && !Item.IsRedirector());
		if (TypeFilter == EContentBrowserTypeFilter::Files)
			return (!Item.IsFolder() && !Item.IsAsset());
		if (TypeFilter == EContentBrowserTypeFilter::Redirectors)
			return Item.IsRedirector();
		if (!((Item.IsAsset() && !Item.IsRedirector()))) return false;
		const auto Type = FindAssetTypePresentation(ItemAttributes::String(Item, ContentBrowserItemAttributes::Class));
		const auto HasCategory = [&](std::string_view Category) {
			return Type && std::ranges::any_of(Type->CategoryPaths,
				[&](const auto& Path) { return !Path.empty() && Path.front() == Category; });
		};
		// Persisted built-in filter shortcuts resolve the same definition categories as the dynamic menu.
		switch (TypeFilter)
		{
		case EContentBrowserTypeFilter::Levels: return HasCategory("Level");
		case EContentBrowserTypeFilter::StaticMeshes: return HasCategory("Meshes");
		case EContentBrowserTypeFilter::Materials: return HasCategory("Material");
		case EContentBrowserTypeFilter::Textures: return HasCategory("Texture");
		default: return !HasCategory("Level") && !HasCategory("Meshes") && !HasCategory("Material") && !HasCategory("Texture");
		}
	}

	auto ContentBrowserQuery::Evaluate(const FContentBrowserItem& Item, const std::string& PhysicalDirectory,
		const FContentBrowserQuerySettings& Settings, const std::string& VirtualDirectory) -> std::optional<FBrowserSortValue>
	{
		const bool bSearching = !Settings.Search.empty();
		// Package bulk payloads are internal even when their owner is missing.
		// Filter the presentation, not the physical snapshot or operation scope.
		if ((!Item.IsFolder() && !Item.IsAsset())
			&& StringUtils::FoldAscii(std::filesystem::path(ItemAttributes::PhysicalPath(Item)).extension().string()) == PackageFiles::BulkExtension)
			return {};
		if (Item.IsRedirector()
			&& !Settings.bShowRedirectors
			&& Settings.TypeFilter != EContentBrowserTypeFilter::Redirectors)
			return {};
		auto ItemPath = Item.GetVirtualPath();
		while (ItemPath.size() > 1 && ItemPath.back() == '/')
			ItemPath.pop_back();
		const std::filesystem::path Relative = !VirtualDirectory.empty() && !ItemPath.empty() ? std::filesystem::path(ItemPath).lexically_relative(VirtualDirectory) : std::filesystem::path(ItemAttributes::PhysicalPath(Item)).lexically_relative(PhysicalDirectory);
		if (Relative.empty() || Relative == "."
			|| (!Relative.empty() && *Relative.begin() == ".."))
			return {};
		if (!bSearching && !Relative.parent_path().empty()) return {};
		if (!Settings.bShowHiddenFiles
			&& std::ranges::any_of(
				Relative,
				[](const std::filesystem::path& Component) {
					return Component.generic_string().starts_with('.');
				}))
			return {};

		const auto Type = bSearching || Settings.SortColumn == EContentBrowserSortColumn::Type ? TypeLabel(Item) : std::string{};
		const std::string SearchPath = Item.GetVirtualPath().empty()
			? ItemAttributes::PhysicalPath(Item)
			: Item.GetVirtualPath();
		if (bSearching && !ContainsInsensitive(Item.GetItemName(), Settings.Search)
			&& !ContainsInsensitive(SearchPath, Settings.Search)
			&& !ContainsInsensitive(Type, Settings.Search)
			&& !ContainsInsensitive(
				ItemAttributes::RedirectDestination(Item).ToString(), Settings.Search))
			return {};
		bool MatchesCategory = Settings.CategoryPath.empty() || Item.IsFolder();
		if (!MatchesCategory && (Item.IsAsset() && !Item.IsRedirector()))
			if (const auto Type = FindAssetTypePresentation(ItemAttributes::String(Item, ContentBrowserItemAttributes::Class)))
				MatchesCategory = std::ranges::any_of(Type->CategoryPaths, [&](const auto& Path) {
					return Path.size() >= Settings.CategoryPath.size() && std::equal(Settings.CategoryPath.begin(), Settings.CategoryPath.end(), Path.begin());
				});
		if (!MatchesCategory || !MatchesTypeFilter(Item, Settings.TypeFilter)) return {};
		switch (Settings.SortColumn)
		{
		case EContentBrowserSortColumn::Type: return Type;
		case EContentBrowserSortColumn::Size: return ItemAttributes::Unsigned(Item, ContentBrowserItemAttributes::ItemDiskSize);
		case EContentBrowserSortColumn::Modified: return ItemAttributes::LastWriteTime(Item);
		default: return std::monostate{};
		}
	}

	auto ContentBrowserQuery::FRowLess::Find(TConstArrayView<FBrowserItem> Rows, const FBrowserItem& Item) const -> std::optional<int32>
	{
		if (!Item || !Item->SortValue) return {};
		const auto Matches = std::ranges::equal_range(Rows, Item, *this);
		const auto It = std::ranges::find(Matches, Item);
		if (It == Matches.end()) return {};
		return static_cast<int32>(It - Rows.begin());
	}

	auto ContentBrowserQuery::FRowLess::operator()(const FBrowserItem& A, const FBrowserItem& B) const -> bool
	{
		if (A->IsFolder() != B->IsFolder()) return A->IsFolder();
		if (A->SortValue != B->SortValue)
			return Ascending ? A->SortValue < B->SortValue : B->SortValue < A->SortValue;
		return Ascending ? A->GetItemName() < B->GetItemName() : B->GetItemName() < A->GetItemName();
	}

	auto ContentBrowserQuery::CopySelection(const FContentBrowserItemRange& Items,
		const FContentBrowserItemKeySet& Selection) -> std::vector<FContentBrowserItem>
	{
		std::vector<FContentBrowserItem> Result;
		Result.reserve(Selection.size());
		for (const auto& Item : Items)
			if (Selection.contains(Item.GetItemKey())) Result.push_back(Item);
		return Result;
	}
}
