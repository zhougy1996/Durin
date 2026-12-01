#pragma once

#include "CoreMinimal.h"
#include "AssetRegistry/Catalog.h"
#include "Thumbnail/AssetThumbnailTypes.h"

namespace Durin
{
	struct FThumbId
	{
		FTopLevelAssetPath AssetPath;
		uint32 Width = FAssetThumbnailOutputSettings::DefaultSize;
		uint32 Height = FAssetThumbnailOutputSettings::DefaultSize;
		auto operator<=>(const FThumbId&) const = default;
	};

	struct FAssetThumbnailRequest
	{
		FAssetData Asset;
		uint32 Width = FAssetThumbnailOutputSettings::DefaultSize;
		uint32 Height = FAssetThumbnailOutputSettings::DefaultSize;
		EAssetThumbnailPriority Priority = EAssetThumbnailPriority::Prefetch;
		auto GetId() const -> FThumbId { return {Asset.AssetPath, Width, Height}; }
	};

	// Holds only pending demand. Admitted work and its lifetime belong to the pool.
	class FAssetThumbnailRequestQueue
	{
	public:
		explicit FAssetThumbnailRequestQueue(uint32 InMaximumRequests = 512)
			: MaximumRequests(InMaximumRequests) {}

		// False means capacity is exhausted; a later access can retry.
		DURINED_API auto Request(const FAssetThumbnailRequest& Request) -> bool;
		DURINED_API auto Prioritize(const FThumbId& Id) -> void;
		DURINED_API auto BeginFrame() -> void;
		DURINED_API auto TakeNext() -> std::optional<FAssetThumbnailRequest>;
		DURINED_API auto Remove(const FThumbId& Id) -> void;
		auto Num() const -> size_t { return Requests.size(); }

	private:
		uint32 MaximumRequests;
		std::vector<FAssetThumbnailRequest> Requests;
	};
}
