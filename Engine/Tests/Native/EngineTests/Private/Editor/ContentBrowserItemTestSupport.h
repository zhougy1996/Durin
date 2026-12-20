#pragma once
#include "CoreMinimal.h"
#include "Editor/ContentBrowserStorageFixture.h"

namespace Durin::ContentBrowser::Private
{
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
