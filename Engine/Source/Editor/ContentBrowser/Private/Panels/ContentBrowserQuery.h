#pragma once

#include "CoreMinimal.h"
#include "Containers/ArrayView.h"

#include "Panels/ContentBrowserDataTypes.h"

namespace Durin::ContentBrowser::Private
{
	// Query settings carry no filesystem or registry ownership.
	struct FContentBrowserQuerySettings
	{
		std::string Search;
		EContentBrowserTypeFilter TypeFilter = EContentBrowserTypeFilter::All;
		std::vector<std::string> CategoryPath;
		EContentBrowserSortColumn SortColumn = EContentBrowserSortColumn::Name;
		bool bSortAscending = true;
		bool bShowHiddenFiles = false;
		bool bShowRedirectors = false;
		auto operator==(const FContentBrowserQuerySettings&) const -> bool = default;
	};

	// A row owns one logical item. Only visible rows need a sort value.
	using FBrowserSortValue = std::variant<std::monostate, std::string, uint64, std::filesystem::file_time_type>;
	struct FBrowserViewItem : FContentBrowserItem
	{
		std::optional<FBrowserSortValue> SortValue;
	};
	using FBrowserItem = std::shared_ptr<const FBrowserViewItem>;

	struct FBrowserKeyLess
	{
		using is_transparent = void;
		auto operator()(const FContentBrowserItemKey& A, std::string_view B) const -> bool { return A.GetVirtualPath() < B; }
		auto operator()(std::string_view A, const FContentBrowserItemKey& B) const -> bool { return A < B.GetVirtualPath(); }
		auto operator()(const FContentBrowserItemKey& A, const FContentBrowserItemKey& B) const -> bool
		{
			if (A.GetVirtualPath() != B.GetVirtualPath()) return A.GetVirtualPath() < B.GetVirtualPath();
			if (A.GetItemType() != B.GetItemType()) return A.GetItemType() < B.GetItemType();
			return A.GetOwnerKey() < B.GetOwnerKey();
		}
	};
	using FBrowserRecords = std::map<FContentBrowserItemKey, std::shared_ptr<FBrowserViewItem>, FBrowserKeyLess>;

	// List and tile views share the same live array. Iterators are borrowed until the next update.
	class FContentBrowserItemRange
	{
		using FStorage = std::vector<FBrowserItem>;
	public:
		class FIterator
		{
		public:
			using iterator_category = std::random_access_iterator_tag;
			using iterator_concept = std::random_access_iterator_tag;
			using value_type = FContentBrowserItem;
			using difference_type = std::ptrdiff_t;
			using reference = const FContentBrowserItem&;
			using pointer = const FContentBrowserItem*;
			FIterator() = default;
			FIterator(const FStorage* InStorage, difference_type InPosition)
				: Storage(InStorage), Position(InPosition) {}
			auto operator*() const -> reference { return *(*Storage)[Position]; }
			auto operator->() const -> pointer { return &**this; }
			auto operator[](difference_type Offset) const -> reference { return *(*this + Offset); }
			auto operator++() -> FIterator& { ++Position; return *this; }
			auto operator++(int) -> FIterator { auto Previous = *this; ++*this; return Previous; }
			auto operator--() -> FIterator& { --Position; return *this; }
			auto operator--(int) -> FIterator { auto Previous = *this; --*this; return Previous; }
			auto operator+=(difference_type Offset) -> FIterator& { Position += Offset; return *this; }
			auto operator-=(difference_type Offset) -> FIterator& { Position -= Offset; return *this; }
			friend auto operator+(FIterator It, difference_type Offset) -> FIterator { return It += Offset; }
			friend auto operator+(difference_type Offset, FIterator It) -> FIterator { return It += Offset; }
			friend auto operator-(FIterator It, difference_type Offset) -> FIterator { return It -= Offset; }
			friend auto operator-(FIterator A, FIterator B) -> difference_type { return A.Position - B.Position; }
			auto operator==(const FIterator&) const -> bool = default;
			auto operator<=>(const FIterator& Other) const { return Position <=> Other.Position; }
		private:
			const FStorage* Storage = nullptr;
			difference_type Position = 0;
		};

		auto begin() const -> FIterator { return {Storage.get(), 0}; }
		auto end() const -> FIterator { return {Storage.get(), static_cast<std::ptrdiff_t>(size())}; }
		auto size() const -> size_t { return Storage->size(); }
		auto empty() const -> bool { return size() == 0; }
		auto operator[](size_t Index) const -> const FContentBrowserItem& { return *(begin() + Index); }
		auto front() const -> const FContentBrowserItem& { return (*this)[0]; }
		auto Rows() const -> const FStorage& { return *Storage; }
		auto Rows() -> FStorage& { return *Storage; }
	private:
		std::shared_ptr<FStorage> Storage = std::make_shared<FStorage>();
	};

	namespace ContentBrowserQuery
	{
		auto Evaluate(const FContentBrowserItem& Item, const std::string& PhysicalDirectory,
			const FContentBrowserQuerySettings& Settings, const std::string& VirtualDirectory) -> std::optional<FBrowserSortValue>;
		struct FRowLess
		{
			bool Ascending;
			auto Find(TConstArrayView<FBrowserItem> Rows, const FBrowserItem& Item) const -> std::optional<int32>;
			auto operator()(const FBrowserItem& A, const FBrowserItem& B) const -> bool;
		};
		auto DisplayType(const FContentBrowserItem& Item) -> std::string;
		auto TypeLabel(const FContentBrowserItem& Item) -> std::string;
		// Materialize only selected records for command APIs that require owned values.
		auto CopySelection(const FContentBrowserItemRange& Items,
			const FContentBrowserItemKeySet& Selection) -> std::vector<FContentBrowserItem>;
	}
}
