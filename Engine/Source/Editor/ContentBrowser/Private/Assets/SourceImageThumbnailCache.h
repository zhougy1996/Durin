#pragma once

#include "CoreMinimal.h"
#include "Misc/ContentChanges.h"

#include "Thumbnail/AssetThumbnailTypes.h"

namespace Durin::ContentBrowser::Private
{
	struct FSourceImageThumbnailRequest
	{
		FSourceImageThumbnailRequest(std::string Path, uintmax_t Size, std::filesystem::file_time_type Time);

		std::string PhysicalPath;
		std::filesystem::path::string_type Key;
		uintmax_t FileSize = 0;
		std::filesystem::file_time_type LastWriteTime{};
		EAssetThumbnailPriority Priority = EAssetThumbnailPriority::Prefetch;
	};

	// Coordinates asynchronous decode, GPU upload, memory eviction, and disk reuse.
	class FSourceImageThumbnailCache
	{
	public:
		FSourceImageThumbnailCache();
		~FSourceImageThumbnailCache();

		FSourceImageThumbnailCache(const FSourceImageThumbnailCache&) = delete;
		FSourceImageThumbnailCache& operator=(const FSourceImageThumbnailCache&) = delete;

		auto SetDemand(std::span<const FSourceImageThumbnailRequest> Requests) -> void;
		auto Tick() -> void;
		auto Find(const FSourceImageThumbnailRequest& Request) const -> FAssetThumbnailView;
		auto CancelPendingRequests() -> void;
		auto Clear() -> void;
		auto ApplyContentChanges(std::span<const FContentChange> Changes) -> void;

	private:
		struct FImpl;
		std::unique_ptr<FImpl> Impl;
	};
} // namespace Durin::ContentBrowser::Private
