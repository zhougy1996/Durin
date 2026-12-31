#pragma once
#include "CoreMinimal.h"
#include "Panels/ContentBrowserQuery.h"
#include "Editor/ContentBrowserStorageFixture.h"

namespace Durin::ContentBrowser::Private
{
	inline auto ProjectTestItems(std::shared_ptr<const FContentBrowserItemsSnapshot> Snapshot, std::string PhysicalDirectory, FContentBrowserQuerySettings Settings)
		-> FContentBrowserItemRange
	{
		FContentBrowserItemRange Result;
		if (!Snapshot) return Result;
		for (const auto& Item : Snapshot->Items)
		{
			auto Value = ContentBrowserQuery::Evaluate(Item, PhysicalDirectory, Settings, {});
			if (Value) Result.Rows().push_back(std::make_shared<FBrowserViewItem>(FBrowserViewItem{Item, std::move(Value)}));
		}
		std::ranges::stable_sort(Result.Rows(), ContentBrowserQuery::FRowLess{Settings.bSortAscending});
		return Result;
	}

	inline auto ItemDescriptions(std::initializer_list<FStorageItemFixture> Items) -> std::vector<FContentBrowserItem>
	{
		std::vector<FContentBrowserItem> Result;
		for (auto Item : Items)
		{
			// Synthetic fixtures use explicit slash-rooted test paths as their virtual namespace.
			if (Item.VirtualPath.empty() && Item.PhysicalPath.starts_with('/')) Item.VirtualPath = Item.PhysicalPath;
			if (Item.Extension.empty()) Item.Extension = std::filesystem::path(Item.PhysicalPath).extension().generic_string();
			Result.push_back(Item);
		}
		return Result;
	}
}
