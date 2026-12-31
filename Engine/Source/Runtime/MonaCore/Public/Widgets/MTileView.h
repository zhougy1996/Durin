#pragma once

#include "Widgets/MListView.h"

namespace Durin
{
	// One generated child per item. Only scrolling and clipping use line indices.
	template<typename ItemType>
	class MTileView : public MListView<ItemType>
	{
	public:
		using Super = MListView<ItemType>;
		struct FArguments
		{
			float ItemWidth = 128;
			float ItemHeight = 128;
			typename Super::FItemsSource ListItemsSource{};
			typename Super::FGenerateItem OnGenerateTile;
			typename Super::FRowReleased OnTileReleased;
			EMonaSelectionMode SelectionMode = EMonaSelectionMode::Single;
			typename Super::FSelectionChanged OnSelectionChanged;
			FMonaMargin Padding{};
		};
		auto Construct(FArguments Args) -> void
		{
			ItemWidth = Args.ItemWidth;
			this->ItemSlot.Padding = Args.Padding;
			require(this->ItemSlot.IsValid() && ItemWidth >= 1 && std::isfinite(ItemWidth));
			Super::Construct({.ItemHeight = Args.ItemHeight, .ListItemsSource = std::move(Args.ListItemsSource),
				.OnGenerateRow = std::move(Args.OnGenerateTile), .OnRowReleased = std::move(Args.OnTileReleased),
				.SelectionMode = Args.SelectionMode, .OnSelectionChanged = std::move(Args.OnSelectionChanged)});
		}
		auto GetNumItemsPerLine() const -> int32 { return this->ItemsPerLine; }

	private:
		auto IsTileView() const -> bool final { return true; }
		auto ResolveOffset(bool Reset) -> float override { return this->ResolveTileOffset(ItemWidth, Reset); }
		float ItemWidth;
	};
}
