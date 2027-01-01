#include "Assets/ContentBrowserThumbnailReferences.h"
#include "ContentBrowserItemAttributeHelpers.h"
#include "Assets/SourceImageThumbnailDecoder.h"

namespace Durin::ContentBrowser::Private
{
	FContentBrowserThumbnailReferences::FContentBrowserThumbnailReferences()
	{
		AssetQueryChanged = OnAssetQueryChanged().AddLambda([this](const FContentChangeBatch& Changes) {
			for (auto& [Item, Entry] : Relevant)
			{
				if (!Entry.Thumbnail) continue;
				const auto Path = Entry.Thumbnail->GetAssetData().AssetPath.ToString();
				if (Changes.bFullRefresh || std::ranges::any_of(Changes.Changes, [&](const FContentChange& Change) {
					return Path == Change.OldAssetPath || Path == Change.NewAssetPath;
				}))
					Entry.bAssetChanged = true;
			}
		});
	}

	FContentBrowserThumbnailReferences::~FContentBrowserThumbnailReferences()
	{
		OnAssetQueryChanged().Remove(AssetQueryChanged);
	}

	auto FContentBrowserThumbnailReferences::Resolve(const FContentBrowserItem& Item, FEntry& Entry) -> void
	{
		if (Item.IsFolder()) return;
		if (!Item.IsAsset())
		{
			FContentBrowserItemDataAttributeValue Extension, Time;
			std::string Physical;
			if (!Item.GetItemAttribute(ContentBrowserItemAttributes::Extension, Extension)
				|| !Extension.GetValue<std::string>() || !IsSupportedSourceImageExtension(*Extension.GetValue<std::string>())
				|| !Item.GetItemPhysicalPath(Physical) || Physical.empty()
				|| !Item.GetItemAttribute(ContentBrowserItemAttributes::LastWriteTime, Time) || !Time.GetValue<int64>()) return;
			const auto Bytes = ItemAttributes::TryUnsigned(Item, ContentBrowserItemAttributes::ItemDiskSize);
			if (!Bytes) return;
			const auto Stamp = std::filesystem::file_time_type(std::filesystem::file_time_type::duration(*Time.GetValue<int64>()));
			Entry.Source = FSourceImageThumbnailRequest{std::move(Physical), *Bytes, Stamp};
			return;
		}
		FContentBrowserItemDataAttributeValue Resource;
		FTopLevelAssetPath Path;
		if (!Item.GetItemAttribute(ContentBrowserItemAttributes::AssetPath, Resource) || !Resource.GetValue<std::string>()
			|| !FTopLevelAssetPath::TryCreate(*Resource.GetValue<std::string>(), Path)) return;
		if (const auto Asset = FindAssetExact(Path))
			Entry.Thumbnail = std::make_unique<FAssetThumbnail>(*Asset.Asset);
	}

	auto FContentBrowserThumbnailReferences::UpdateWindow(TConstArrayView<FBrowserItem> Items,
		size_t FirstVisible, size_t VisibleCount) -> void
	{
		const auto PriorityAt = [&](size_t Index) {
			return Index >= FirstVisible && Index < FirstVisible + VisibleCount
				? EAssetThumbnailPriority::Visible : EAssetThumbnailPriority::Prefetch;
		};
		// A replacement can keep the logical key. Only the immutable row owns this revision.
		if (Items.size() == Relevant.size())
		{
			size_t I = 0;
			for (; I < Items.size(); ++I)
			{
				const auto It = Relevant.find(Items[I]);
				if (It == Relevant.end() || It->second.Priority != PriorityAt(I)) break;
			}
			if (I == Items.size()) return;
		}

		// Pin only the window across provider calls, including rows with no preview.
		const std::vector<FBrowserItem> Window(Items.begin(), Items.end());
		decltype(Relevant) Next;
		Next.reserve(Window.size());
		bool SourcesChanged = false;
		bHasDemand = false;
		for (size_t I = 0; I < Window.size(); ++I)
		{
			const auto& Item = Window[I];
			const auto Priority = PriorityAt(I);
			auto Node = Relevant.extract(Item);
			const bool Added = Node.empty();
			auto& Entry = Added ? Next[Item] : Next.insert(std::move(Node)).position->second;
			if (Added) Resolve(*Item, Entry);
			if (Added || Entry.Priority != Priority)
			{
				Entry.Priority = Priority;
				if (Entry.Thumbnail) Entry.Thumbnail->AccessTexture(Priority);
				if (Entry.Source)
				{
					Entry.Source->Priority = Priority;
					SourcesChanged = true;
				}
			}
			if (Entry.Thumbnail || Entry.Source) bHasDemand = true;
		}
		if (SourcesChanged || std::ranges::any_of(Relevant, [](const auto& Pair) { return Pair.second.Source.has_value(); }))
		{
			std::vector<FSourceImageThumbnailRequest> Sources;
			for (const auto& [Item, Entry] : Next)
				if (Entry.Source) Sources.push_back(*Entry.Source);
			SourceImages.SetDemand(Sources);
		}
		Relevant = std::move(Next);
	}

	auto FContentBrowserThumbnailReferences::Find(const FBrowserItem& Item) const -> FAssetThumbnailView
	{
		const auto It = Relevant.find(Item);
		if (It == Relevant.end()) return {};
		const auto& Entry = It->second;
		if (Entry.Thumbnail) return Entry.Thumbnail->GetView();
		if (Entry.Source) return SourceImages.Find(*Entry.Source);
		return {};
	}

	auto FContentBrowserThumbnailReferences::Tick() -> bool
	{
		if (!HasDemand()) return false;
		FlushAssetQueryChanges();
		bool Changed = false;
		auto Publish = [&](FAssetThumbnailView& Old, FAssetThumbnailView View) {
			if (Old.Texture == View.Texture && Old.State == View.State && Old.Width == View.Width && Old.Height == View.Height) return;
			Old = std::move(View);
			Changed = true;
		};
		SourceImages.Tick();
		bHasDemand = false;
		for (auto& [Item, Entry] : Relevant)
		{
			if (Entry.Thumbnail && std::exchange(Entry.bAssetChanged, false))
			{
				const auto Asset = FindAssetExact(Entry.Thumbnail->GetAssetData().AssetPath);
				if (Asset) Entry.Thumbnail->SetAsset(*Asset.Asset);
				else Entry.Thumbnail.reset();
			}
			// The shared pool resets scheduling priority each frame.
			FAssetThumbnailView View;
			if (Entry.Thumbnail) View = Entry.Thumbnail->AccessTexture(Entry.Priority);
			else if (Entry.Source && Entry.Priority == EAssetThumbnailPriority::Visible)
				View = SourceImages.Find(*Entry.Source);
			if (Entry.Thumbnail || Entry.Source) bHasDemand = true;
			if (Entry.Priority == EAssetThumbnailPriority::Visible) Publish(Entry.Published, std::move(View));
		}
		return Changed;
	}

	auto FContentBrowserThumbnailReferences::CancelPendingRequests() -> void
	{
		SourceImages.CancelPendingRequests();
		Relevant.clear();
		bHasDemand = false;
	}

	auto FContentBrowserThumbnailReferences::ApplyContentChanges(std::span<const FContentChange> Changes) -> void
	{
		SourceImages.ApplyContentChanges(Changes);
	}

	auto FContentBrowserThumbnailReferences::Clear() -> void
	{
		SourceImages.Clear();
		Relevant.clear();
		bHasDemand = false;
	}
} // namespace Durin::ContentBrowser::Private
