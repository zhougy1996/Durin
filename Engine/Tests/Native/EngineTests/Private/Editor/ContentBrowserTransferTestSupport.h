#pragma once
#include "CoreMinimal.h"
#include "Editor/ContentBrowserOperationFixtures.h"
#include "Misc/ContentMountPaths.h"

namespace Durin::ContentBrowser::Private
{
	// Converts native storage fixtures to real provider contributions. All transfer
	// planning, collision checks and I/O use production Item/provider APIs.
	class FProviderTransferFixture : public FProviderFolderFixture
	{
	public:
		using FProviderFolderFixture::FProviderFolderFixture;
		auto BulkCopyItems(std::span<const FStorageItemFixture> Items, std::string_view Directory) -> bool { return Execute(Items, Directory, false); }
		auto BulkMoveItems(std::span<const FStorageItemFixture> Items, std::string_view Directory) -> bool { return Execute(Items, Directory, true); }
		auto CanMoveItem(const FStorageItemFixture& Item, std::string_view Directory, std::string* Error = nullptr) -> bool
		{ return Bind(Item).CanMove(ContentStorage::FContentMountPaths::PhysicalToVirtualDirectory(Directory), Error); }
		auto CanRenameItem(const FStorageItemFixture& Item, std::string_view Name, std::string* Error = nullptr) -> bool { return Bind(Item).CanRename(Name, Error); }
		auto RenameItem(const FStorageItemFixture& Item, std::string_view Name, FStorageItemFixture& Out) -> bool
		{
			FContentBrowserItem NewItem;
			const bool Success = Bind(Item).Rename(Name, NewItem);
			Describe(NewItem, Out);
			return Success;
		}
	private:
		auto Execute(std::span<const FStorageItemFixture> Items, std::string_view Directory, bool Move) -> bool
		{
			ContentBrowser::FContentBrowserItem Selection;
			for (const auto& Item : Items)
			{
				auto Bound = Bind(Item);
				if (Bound.InternalItems.empty()) return false;
				Selection.InternalItems.insert(Selection.InternalItems.end(), Bound.InternalItems.begin(), Bound.InternalItems.end());
			}
			const auto Destination = ContentStorage::FContentMountPaths::PhysicalToVirtualDirectory(Directory);
			auto* Service = Query.GetServiceForTesting();
			return Move ? Service->BulkMoveItems(Selection.GetInternalItems(), Destination)
				: Service->BulkCopyItems(Selection.GetInternalItems(), Destination);
		}
	};
}
