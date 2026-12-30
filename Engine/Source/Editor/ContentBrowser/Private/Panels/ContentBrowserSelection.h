#pragma once

#include "CoreMinimal.h"

#include "AssetRegistry/ContentChangeScopes.h"
#include "Panels/ContentBrowserQuery.h"

namespace Durin::ContentBrowser::Private
{
	// Repair keys against the complete directory snapshot so filtering preserves hidden members.
	struct FContentBrowserSelection
	{
		FContentBrowserItemKeySet Selected;
		auto Repair(const FContentBrowserItemRange& Items) -> void
		{
			if (Selected.empty()) return;
			FContentBrowserItemKeySet Present;
			for (const auto& Item : Items)
			{
				if (Selected.contains(Item.GetItemKey())) Present.insert(Item.GetItemKey());
				if (Present.size() == Selected.size()) return;
			}
			Selected = std::move(Present);
		}
		// Update ownership is mandatory even when the logical key omits folder owners.
		static auto Migrate(FContentBrowserItemKey& Key, const FContentBrowserItemDataUpdate& Update) -> bool
		{
			const auto& Data = Update.GetItemData();
			const bool Moved = Update.GetUpdateType() == EContentBrowserItemUpdateType::Moved;
			if (!Key.IsValid() || !Data.GetOwnerDataSource()
				|| (!Moved && Update.GetUpdateType() != EContentBrowserItemUpdateType::Removed)) return false;
			if (Key.GetItemType() == EContentBrowserItemFlags::Type_File && Key.GetOwnerKey() != Data.GetOwnerKey()) return false;
			const FContentBrowserItemDataKey Previous(Data.GetItemType(), Moved ? Update.GetPreviousVirtualPath() : Data.GetVirtualPath());
			const auto& OldPath = Previous.GetVirtualPath();
			const auto& Path = Key.GetVirtualPath();
			const bool Folder = Data.GetItemType() == EContentBrowserItemFlags::Type_Folder;
			if (!(Folder ? ContentChangeScopes::WithinAssetDirectory(Path, OldPath)
				: Key.GetItemType() == Previous.GetItemType() && Path == OldPath)) return false;
			Key = Moved ? FContentBrowserItemKey(Key.GetItemType(), Data.GetVirtualPath() + Path.substr(OldPath.size()), Key.GetOwnerKey())
				: FContentBrowserItemKey{};
			return true;
		}
		template<typename TItems>
		static auto HasOtherFolderContribution(const FContentBrowserItemKey& Key, const FContentBrowserItemDataUpdate& Update,
			const TItems& Items) -> bool
		{
			if (Key.GetItemType() != EContentBrowserItemFlags::Type_Folder) return false;
			const auto Row = std::ranges::find_if(Items, [&](const auto& Item) { return Item.GetItemKey() == Key; });
			return Row != Items.end() && std::ranges::any_of(Row->GetInternalItems(), [&](const auto& Data) {
				return Data.GetOwnerDataSource() && Data.GetOwnerKey() != Update.GetItemData().GetOwnerKey();
			});
		}
		template<typename TItems = std::span<const FContentBrowserItem>>
		auto Apply(const FContentBrowserItemDataUpdate& Update, const TItems& Items = {}) -> void
		{
			FContentBrowserItemKeySet Next;
			for (auto Key : Selected)
			{
				if (HasOtherFolderContribution(Key, Update, Items)) Next.insert(Key);
				Migrate(Key, Update);
				if (Key.IsValid()) Next.insert(std::move(Key));
			}
			Selected = std::move(Next);
		}
	};
}
