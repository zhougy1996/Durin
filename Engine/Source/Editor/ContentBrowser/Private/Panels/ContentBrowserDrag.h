#pragma once

#include "ContentBrowserItemAttributeHelpers.h"
#include "Asset/MAssetDragDrop.h"

namespace Durin::ContentBrowser::Private
{
	struct FDragSnapshot
	{
		uint64 Serial = 0;
		std::vector<FContentBrowserItem> Items;

		// Never project a mixed selection onto a single-reference target.
		auto MakeAssetOperation(std::function<bool()> Current) const -> std::shared_ptr<FMonaDragDropOperation>
		{
			std::vector<FTopLevelAssetPath> Paths;
			for (const auto& Item : Items)
			{
				if (!Item.IsAsset() || Item.IsRedirector()) continue;
				FTopLevelAssetPath Path;
				if (!FTopLevelAssetPath::TryCreate(ItemAttributes::String(Item, ContentBrowserItemAttributes::AssetPath), Path))
					return {};
				Paths.push_back(std::move(Path));
			}
			if (Paths.empty()) return {};
			if (Items.size() == 1) return std::make_shared<FAssetDragDropOp>(std::move(Paths.front()), std::move(Current));
			return std::make_shared<FAssetCollectionDragDropOp>(std::move(Paths), std::move(Current));
		}
	};
}
