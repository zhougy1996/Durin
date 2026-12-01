#include "Thumbnail/AssetThumbnail.h"

#include "Thumbnail/ThumbnailManager.h"

namespace Durin
{
	FAssetThumbnail::FAssetThumbnail(FAssetData InAsset,
		FAssetThumbnailPool* InPool)
		: FAssetThumbnail(std::move(InAsset), FAssetThumbnailOutputSettings::DefaultSize, FAssetThumbnailOutputSettings::DefaultSize, InPool)
	{
	}

	FAssetThumbnail::FAssetThumbnail(FAssetData InAsset, uint32 InWidth, uint32 InHeight, FAssetThumbnailPool* InPool)
		: Asset(std::move(InAsset)), Width(InWidth), Height(InHeight)
		, Pool(InPool ? InPool : &GetDefaultThumbnailManager().GetSharedPool())
	{
		Pool->AddReferencer(Asset.AssetPath, Width, Height);
	}

	FAssetThumbnail::~FAssetThumbnail() { Release(); }

	FAssetThumbnail::FAssetThumbnail(FAssetThumbnail&& Other) noexcept
		: Asset(std::move(Other.Asset)), Width(Other.Width), Height(Other.Height), Pool(std::exchange(Other.Pool, nullptr))
	{
	}

	auto FAssetThumbnail::operator=(FAssetThumbnail&& Other) noexcept -> FAssetThumbnail&
	{
		if (this == &Other) return *this;
		Release();
		Asset = std::move(Other.Asset);
		Width = Other.Width;
		Height = Other.Height;
		Pool = std::exchange(Other.Pool, nullptr);
		return *this;
	}

	auto FAssetThumbnail::Release() -> void
	{
		if (Pool) Pool->RemoveReferencer(Asset.AssetPath, Width, Height);
		Pool = nullptr;
	}

	auto FAssetThumbnail::SetAsset(const FAssetData& InAsset) -> void
	{
		if (Asset == InAsset) return;
		if (Pool) Pool->RemoveReferencer(Asset.AssetPath, Width, Height);
		Asset = InAsset;
		if (Pool) Pool->AddReferencer(Asset.AssetPath, Width, Height);
	}

	auto FAssetThumbnail::AccessTexture(EAssetThumbnailPriority Priority) -> FAssetThumbnailView
	{
		return Pool ? Pool->AccessTexture(Asset, Priority, Width, Height) : FAssetThumbnailView{};
	}

	auto FAssetThumbnail::RefreshThumbnail() -> void
	{
		if (Pool) Pool->RefreshThumbnail(*this);
	}

	auto FAssetThumbnail::GetView() const -> FAssetThumbnailView
	{
		return Pool ? Pool->Find(Asset.AssetPath, Width, Height) : FAssetThumbnailView{};
	}
}
