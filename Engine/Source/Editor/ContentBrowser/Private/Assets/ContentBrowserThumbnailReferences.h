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
		// Renew only the resources held by the current visible and prefetch rows.
		auto HasDemand() const -> bool { return !SourcePaths.empty() || !AssetThumbnails.empty(); }
		auto Tick() -> bool;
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
		struct FSourceRequest
		{
			std::string Path;
			uintmax_t Bytes;
			std::filesystem::file_time_type Time;
			EAssetThumbnailPriority Priority;
			FContentBrowserThumbnailView Published;
		};
		std::unordered_map<FContentBrowserItemKey, FSourceRequest, FContentBrowserItemKeyHash> SourcePaths;
		struct FCachedAssetThumbnail
		{
			std::unique_ptr<FAssetThumbnail> Thumbnail;
			std::string AssetPath;
			EAssetThumbnailPriority Priority = EAssetThumbnailPriority::Prefetch;
			FContentBrowserThumbnailView Published;
		};
		FDelegateHandle AssetQueryChanged;
		std::unordered_map<FContentBrowserItemKey, FCachedAssetThumbnail, FContentBrowserItemKeyHash> AssetThumbnails;
	};
} // namespace Durin::ContentBrowser::Private
