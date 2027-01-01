#pragma once

#include "CoreMinimal.h"
#include "Containers/ArrayView.h"
#include "Delegates/Delegate.h"
#include "Misc/ContentChanges.h"

#include "Thumbnail/AssetThumbnail.h"
#include "Thumbnail/AssetThumbnailTypes.h"
#include "AssetRegistry/Catalog.h"
#include "Panels/ContentBrowserQuery.h"
#include "Assets/SourceImageThumbnailCache.h"

namespace Durin::ContentBrowser::Private
{
	// Keeps ordinary-file previews private while asset entries are represented by
	// lightweight FAssetThumbnail references into the manager-owned shared pool.
	class FContentBrowserThumbnailReferences
	{
	public:
		FContentBrowserThumbnailReferences();
		~FContentBrowserThumbnailReferences();

		FContentBrowserThumbnailReferences(const FContentBrowserThumbnailReferences&) = delete;
		FContentBrowserThumbnailReferences& operator=(const FContentBrowserThumbnailReferences&) = delete;

		auto HasDemand() const -> bool { return bHasDemand; }
		auto Tick() -> bool;
		auto UpdateWindow(TConstArrayView<FBrowserItem> Items, size_t FirstVisible, size_t VisibleCount) -> void;
		auto Find(const FBrowserItem& Item) const -> FAssetThumbnailView;
		auto CancelPendingRequests() -> void;
		auto Clear() -> void;
		auto ApplyContentChanges(std::span<const FContentChange> Changes) -> void;

	private:
		struct FEntry
		{
			std::unique_ptr<FAssetThumbnail> Thumbnail;
			std::optional<FSourceImageThumbnailRequest> Source;
			EAssetThumbnailPriority Priority = EAssetThumbnailPriority::Prefetch;
			bool bAssetChanged = false;
			FAssetThumbnailView Published;
		};
		static auto Resolve(const FContentBrowserItem& Item, FEntry& Entry) -> void;

		FSourceImageThumbnailCache SourceImages;
		std::unordered_map<FBrowserItem, FEntry> Relevant;
		FDelegateHandle AssetQueryChanged;
		bool bHasDemand = false;
	};
} // namespace Durin::ContentBrowser::Private
