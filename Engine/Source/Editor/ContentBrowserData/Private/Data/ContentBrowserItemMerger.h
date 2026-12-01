#pragma once
#include "ContentBrowserItem.h"

namespace Durin::ContentBrowser::Private
{
	class FContentBrowserItemMerger
	{
	public:
		explicit FContentBrowserItemMerger(std::vector<FContentBrowserItem>& OutItems) : Items(OutItems) {}

		auto MergeItem(FContentBrowserItem Item) -> void
		{
			if (Item.IsFolder())
			{
				auto Key = Item.GetItemKey();
				if (Key.IsValid())
				{
					const auto [It, Inserted] = FolderIndices.try_emplace(std::move(Key), Items.size());
					if (!Inserted)
					{
						auto& Contributions = Items[It->second].InternalItems;
						for (auto& Data : Item.InternalItems)
						{
							const auto SourceKey = Data.GetContributionKey();
							if (std::ranges::none_of(Contributions, [&](const auto& Existing) { return Existing.GetContributionKey() == SourceKey; }))
								Contributions.push_back(std::move(Data));
						}
						return;
					}
				}
			}
			Items.push_back(std::move(Item));
		}

	private:
		std::vector<FContentBrowserItem>& Items;
		std::unordered_map<FContentBrowserItemKey, size_t, FContentBrowserItemKeyHash> FolderIndices;
	};
}
