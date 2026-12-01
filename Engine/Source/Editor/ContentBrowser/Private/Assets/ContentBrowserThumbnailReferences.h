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


	// Keeps ordinary-file previews private while asset entries are represented by
	// lightweight FAssetThumbnail references into the manager-owned shared pool.
	class FContentBrowserThumbnailReferences
	{
	public:
		// Test/local caches may use the source cache's local task scope.
		FContentBrowserThumbnailReferences();
		~FContentBrowserThumbnailReferences();

		FContentBrowserThumbnailReferences(const FContentBrowserThumbnailReferences&) = delete;
		FContentBrowserThumbnailReferences& operator=(const FContentBrowserThumbnailReferences&) = delete;

		auto BeginFrame() -> void;
		auto Request(const FContentBrowserItem& Item, EAssetThumbnailPriority Priority) -> void;
		auto Find(const FContentBrowserItemKey& Identity) const -> FContentBrowserThumbnailView;
		auto EndFrame() -> void;
		auto CancelPendingRequests() -> void;
		auto Clear() -> void;
		auto ApplyContentChanges(const FContentChangeBatch& Changes) -> void;
		auto GetAssetReferenceCountForTesting() const -> size_t { return AssetThumbnails.size(); }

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
