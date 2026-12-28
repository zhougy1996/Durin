#include "Assets/ContentBrowserThumbnailReferences.h"
#include "Panels/ContentBrowserQuery.h"
#include "ContentBrowserItemAttributeHelpers.h"
#include "Panels/ContentBrowserDataTypes.h"
#include "Assets/SourceImageThumbnailDecoder.h"

#include "Assets/SourceImageThumbnailCache.h"
#include "Thumbnail/ThumbnailManager.h"

namespace Durin::ContentBrowser::Private
{
	FContentBrowserThumbnailReferences::FContentBrowserThumbnailReferences()
		: SourceImages(std::make_unique<FSourceImageThumbnailCache>())
	{
		AssetQueryChanged = OnAssetQueryChanged().AddLambda([this](const FContentChangeBatch& Changes) {
			for (auto& [Key, Entry] : AssetThumbnails)
			{
				const auto Path = Entry.Thumbnail->GetAssetData().AssetPath.ToString();
				if (Changes.bFullRefresh || std::ranges::any_of(Changes.Changes, [&](const FContentChange& Change) {
					return Path == Change.OldAssetPath || Path == Change.NewAssetPath;
				}))
					Entry.AssetPath.clear();
			}
		});
	}



	FContentBrowserThumbnailReferences::~FContentBrowserThumbnailReferences()
	{
		OnAssetQueryChanged().Remove(AssetQueryChanged);
		Clear();
	}

	auto FContentBrowserThumbnailReferences::BeginFrame() -> void
	{
		RequestedItems.clear();
		FlushAssetQueryChanges();
		SourceImages->BeginFrame();
	}

	auto FContentBrowserThumbnailReferences::RequestRows(const FContentBrowserItemRange& Items,
		size_t Columns, size_t First, size_t End) -> void
	{
		if (!Columns || First >= End) return;
		constexpr size_t PrefetchRows = 2;
		const auto Begin = First > PrefetchRows ? First - PrefetchRows : 0;
		const auto Limit = std::min(Items.size(), (End + PrefetchRows) * Columns);
		for (size_t I = Begin * Columns; I < Limit; ++I)
			Request(Items[I], I >= First * Columns && I < End * Columns
				? EAssetThumbnailPriority::Visible : EAssetThumbnailPriority::Prefetch);
	}

	auto FContentBrowserThumbnailReferences::Request(
		const FContentBrowserItem& Item, EAssetThumbnailPriority Priority) -> void
	{
		const auto& Identity = Item.GetItemKey();
		if (!Identity.IsValid() || Item.IsFolder()) return;
		RequestedItems.insert(Identity);
		if ((!Item.IsFolder() && !Item.IsAsset()))
		{
			FContentBrowserItemDataAttributeValue Extension, Time;
			std::string Physical;
			if (!Item.GetItemAttribute(ContentBrowserItemAttributes::Extension, Extension)
				|| !Extension.GetValue<std::string>() || !IsSupportedSourceImageExtension(*Extension.GetValue<std::string>())
				|| !Item.GetItemPhysicalPath(Physical)
				|| !Item.GetItemAttribute(ContentBrowserItemAttributes::LastWriteTime, Time) || !Time.GetValue<int64>()) return;
			const auto Bytes = ItemAttributes::TryUnsigned(Item, ContentBrowserItemAttributes::ItemDiskSize);
			if (!Bytes) return;
			const auto Stamp = std::filesystem::file_time_type(std::filesystem::file_time_type::duration(*Time.GetValue<int64>()));
			SourcePaths[Identity] = {Physical, *Bytes, Stamp, Priority};
			SourceImages->Request({
				.Identity = Physical, .PhysicalPath = std::move(Physical),
				.FileSize = *Bytes,
				.LastWriteTime = Stamp,
				.Priority = Priority});
			return;
		}
		FContentBrowserItemDataAttributeValue Resource;
		if (!Item.GetItemAttribute(ContentBrowserItemAttributes::AssetPath, Resource) || !Resource.GetValue<std::string>())
		{
			AssetThumbnails.erase(Identity); return;
		}
		const auto& AssetPath = *Resource.GetValue<std::string>();
		const auto Cached = AssetThumbnails.find(Identity);
		if (!AssetPath.empty() && Cached != AssetThumbnails.end() && Cached->second.AssetPath == AssetPath)
		{
			Cached->second.Priority = Priority;
			Cached->second.Thumbnail->AccessTexture(Priority);
			return;
		}
		FTopLevelAssetPath Path;
		if (!FTopLevelAssetPath::TryCreate(AssetPath, Path))
		{
			AssetThumbnails.erase(Identity);
			return;
		}
		const auto Asset = FindAssetExact(Path);
		if (!Asset)
		{
			AssetThumbnails.erase(Identity);
			return;
		}
		auto& Entry = AssetThumbnails[Identity];
		auto& Thumbnail = Entry.Thumbnail;
		Entry.Priority = Priority;
		Entry.AssetPath = AssetPath;
		if (!Thumbnail) Thumbnail = std::make_unique<FAssetThumbnail>(*Asset.Asset);
		else Thumbnail->SetAsset(*Asset.Asset);
		Thumbnail->AccessTexture(Priority);
	}

	auto FContentBrowserThumbnailReferences::Find(const FContentBrowserItemKey& Identity) const
		-> FContentBrowserThumbnailView
	{
		const auto It = AssetThumbnails.find(Identity);
		if (It != AssetThumbnails.end()) return {It->second.Thumbnail->GetView()};
		const auto Source = SourcePaths.find(Identity);
		if (Source != SourcePaths.end()) return SourceImages->Find(Source->second.Path);
		return {};
	}

	auto FContentBrowserThumbnailReferences::EndFrame() -> void
	{
		// Only visible cards and the bounded prefetch range pin shared resources.
		std::erase_if(AssetThumbnails, [&](const auto& Entry) { return !RequestedItems.contains(Entry.first); });
		std::erase_if(SourcePaths, [&](const auto& Entry) { return !RequestedItems.contains(Entry.first); });
		SourceImages->EndFrame();
	}

	auto FContentBrowserThumbnailReferences::Tick() -> bool
	{
		if (!HasDemand()) return false;
		FlushAssetQueryChanges();
		bool Changed = false;
		auto Publish = [&](FContentBrowserThumbnailView& Old, FContentBrowserThumbnailView View) {
			if (Old.Texture == View.Texture && Old.State == View.State && Old.Width == View.Width && Old.Height == View.Height) return;
			Old = std::move(View);
			Changed = true;
		};
		bool Withdrawn = false;
		for (auto& [Key, Entry] : AssetThumbnails)
		{
			if (Entry.AssetPath.empty())
			{
				const auto Asset = FindAssetExact(Entry.Thumbnail->GetAssetData().AssetPath);
				if (!Asset)
				{
					Withdrawn = true;
					continue;
				}
				Entry.Thumbnail->SetAsset(*Asset.Asset);
				Entry.AssetPath = Asset.Asset->AssetPath.ToString();
			}
			Entry.Thumbnail->AccessTexture(Entry.Priority);
			if (Entry.Priority == EAssetThumbnailPriority::Visible) Publish(Entry.Published, Find(Key));
		}
		if (Withdrawn) std::erase_if(AssetThumbnails, [](const auto& Pair) { return Pair.second.AssetPath.empty(); });
		if (!SourcePaths.empty())
		{
			SourceImages->BeginFrame();
			for (auto& [Key, Request] : SourcePaths)
			{
				SourceImages->Request({Request.Path, Request.Path, Request.Bytes, Request.Time, Request.Priority});
				if (Request.Priority == EAssetThumbnailPriority::Visible) Publish(Request.Published, Find(Key));
			}
			SourceImages->EndFrame();
		}
		return Changed || Withdrawn;
	}

	auto FContentBrowserThumbnailReferences::CancelPendingRequests() -> void
	{
		SourceImages->CancelPendingRequests();
		// Releasing this panel's references cannot cancel another panel's entries.
		AssetThumbnails.clear();
		SourcePaths.clear();
		RequestedItems.clear();
	}

	auto FContentBrowserThumbnailReferences::ApplyContentChanges(const FContentChangeBatch& Changes) -> void
	{
		SourceImages->ApplyContentChanges(Changes);
		if (!AssetThumbnails.empty())
			GetDefaultThumbnailManager().GetSharedPool().ApplyContentChanges(Changes);
	}

	auto FContentBrowserThumbnailReferences::Clear() -> void
	{
		SourceImages->Clear();
		SourcePaths.clear();
		AssetThumbnails.clear();
		RequestedItems.clear();
	}
} // namespace Durin::ContentBrowser::Private
