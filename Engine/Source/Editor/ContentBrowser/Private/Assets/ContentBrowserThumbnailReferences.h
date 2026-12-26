#pragma once

#include "CoreMinimal.h"
#include "Delegates/Delegate.h"

#include "Thumbnail/AssetThumbnail.h"
#include "Assets/ContentBrowserThumbnailView.h"
#include "AssetRegistry/Catalog.h"
#include "ContentBrowserItem.h"

namespace Durin::ContentBrowser::Private
{
	class FSourceImageThumbnailCache;
	class FContentBrowserItemRange;

	// Keeps ordinary-file previews private while asset entries are represented by
	// lightweight FAssetThumbnail references into the manager-owned shared pool.
	class FContentBrowserThumbnailReferences
	{
	public:
		FContentBrowserThumbnailReferences();
		~FContentBrowserThumbnailReferences();

		FContentBrowserThumbnailReferences(const FContentBrowserThumbnailReferences&) = delete;
		FContentBrowserThumbnailReferences& operator=(const FContentBrowserThumbnailReferences&) = delete;

		auto BeginFrame() -> void;
		// Half-open visible row interval. Both presenters use the same prefetch policy.
		auto RequestRows(const FContentBrowserItemRange& Items, size_t Columns, size_t First, size_t End) -> void;
		auto Request(const FContentBrowserItem& Item, EAssetThumbnailPriority Priority) -> void;
		auto Find(const FContentBrowserItemKey& Identity) const -> FContentBrowserThumbnailView;
		auto EndFrame() -> void;
		auto CancelPendingRequests() -> void;
		auto Clear() -> void;
		auto ApplyContentChanges(const FContentChangeBatch& Changes) -> void;

	private:
		std::unique_ptr<FSourceImageThumbnailCache> SourceImages;
		std::unordered_set<FContentBrowserItemKey, FContentBrowserItemKeyHash> RequestedItems;
		std::unordered_map<FContentBrowserItemKey, std::string, FContentBrowserItemKeyHash> SourcePaths;
		struct FCachedAssetThumbnail
		{
			std::unique_ptr<FAssetThumbnail> Thumbnail;
			std::string AssetPath;
		};
		FDelegateHandle AssetQueryChanged;
		std::unordered_map<FContentBrowserItemKey, FCachedAssetThumbnail, FContentBrowserItemKeyHash> AssetThumbnails;
	};
} // namespace Durin::ContentBrowser::Private
