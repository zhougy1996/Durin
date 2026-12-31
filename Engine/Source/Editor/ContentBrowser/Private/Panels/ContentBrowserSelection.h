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
		auto Repair(const FBrowserRecords& Items) -> void
		{
			std::erase_if(Selected, [&](const auto& Key) { return !Items.contains(Key); });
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
		static auto HasOtherFolderContribution(const FContentBrowserItemKey& Key, const FContentBrowserItemDataUpdate& Update,
			const FBrowserRecords& Items) -> bool
		{
			if (Key.GetItemType() != EContentBrowserItemFlags::Type_Folder) return false;
			const auto Row = Items.find(Key);
			return Row != Items.end() && std::ranges::any_of(Row->second->GetInternalItems(), [&](const auto& Data) {
				return Data.GetOwnerDataSource() && Data.GetOwnerKey() != Update.GetItemData().GetOwnerKey();
			});
		}
		auto Apply(const FContentBrowserItemDataUpdate& Update, const FBrowserRecords& Items) -> void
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
