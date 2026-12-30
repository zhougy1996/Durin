#pragma once

#include "Widgets/MListView.h"

namespace Durin
{
	// One generated child per item. Only scrolling and clipping use line indices.
	class MTileView : public MListView<FMonaListItemId>
	{
	public:
		struct FArguments
		{
			float ItemWidth = 128;
			float ItemHeight = 128;
			FSource ListItemsSource;
			FGenerateItem OnGenerateTile;
			FRowReleased OnTileReleased;
			EMonaSelectionMode SelectionMode = EMonaSelectionMode::Single;
			FSelectionChanged OnSelectionChanged;
			FMonaMargin Padding{};
		};
		MONACORE_API MTileView();
		auto Construct(FArguments Args) -> void
		{
			ItemWidth = Args.ItemWidth;
			ItemSlot.Padding = Args.Padding;
			require(ItemSlot.IsValid() && ItemWidth >= 1 && std::isfinite(ItemWidth));
			MListView::Construct({.ItemHeight = Args.ItemHeight, .ListItemsSource = std::move(Args.ListItemsSource),
				.OnGenerateRow = std::move(Args.OnGenerateTile), .OnRowReleased = std::move(Args.OnTileReleased),
				.SelectionMode = Args.SelectionMode, .OnSelectionChanged = std::move(Args.OnSelectionChanged)});
		}
		auto GetNumItemsPerLine() const -> int32 { return ItemsPerLine; }

	private:
		auto IsTileView() const -> bool final { return true; }
		MONACORE_API auto ResolveOffset(bool Reset) -> float override;
		float ItemWidth;
	};
}
