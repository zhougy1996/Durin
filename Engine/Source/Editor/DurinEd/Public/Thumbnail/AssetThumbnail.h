#pragma once

#include "CoreMinimal.h"
#include "AssetRegistry/Catalog.h"

#include "DurinEdAPI.h"
#include "Thumbnail/AssetThumbnailPool.h"

namespace Durin
{
	// Lightweight UI reference to one asset and requested pixel size in a shared pool.
	class FAssetThumbnail
	{
	public:
		DURINED_API FAssetThumbnail(
			FAssetData Asset,
			FAssetThumbnailPool* Pool = nullptr);
		DURINED_API FAssetThumbnail(FAssetData Asset, uint32 Width, uint32 Height, FAssetThumbnailPool* Pool = nullptr);
		DURINED_API ~FAssetThumbnail();
		FAssetThumbnail(const FAssetThumbnail&) = delete;
		auto operator=(const FAssetThumbnail&) -> FAssetThumbnail& = delete;
		DURINED_API FAssetThumbnail(FAssetThumbnail&& Other) noexcept;
		DURINED_API auto operator=(FAssetThumbnail&& Other) noexcept -> FAssetThumbnail&;

		DURINED_API auto SetAsset(const FAssetData& Asset) -> void;
		DURINED_API auto AccessTexture(EAssetThumbnailPriority Priority = EAssetThumbnailPriority::Visible) -> FAssetThumbnailView;
		DURINED_API auto RefreshThumbnail() -> void;
		DURINED_API auto GetView() const -> FAssetThumbnailView;
		auto GetAssetData() const -> const FAssetData& { return Asset; }

		auto GetWidth() const -> uint32 { return Width; }
		auto GetHeight() const -> uint32 { return Height; }

	private:
		auto Release() -> void;

		FAssetData Asset;
		uint32 Width;
		uint32 Height;
		FAssetThumbnailPool* Pool = nullptr;
	};
}
