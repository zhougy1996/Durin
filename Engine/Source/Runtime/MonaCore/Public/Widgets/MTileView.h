#pragma once

#include "Widgets/MListView.h"

namespace Durin
{
	// One generated child per item. Only scrolling and clipping use line indices.
	class MTileView : public MListView
	{
	public:
		using FRequired = FVector2f;
		struct FArguments
		{
			FSource ListItemsSource;
			FGenerateItem OnGenerateTile;
			FRowReleased OnTileReleased;
			EMonaSelectionMode SelectionMode = EMonaSelectionMode::Single;
			FSelectionChanged OnSelectionChanged;
			FMonaMargin Padding{};
		};
		auto GetNumItemsPerLine() const -> int32 { return ItemsPerLine; }

	protected:
		MONACORE_API MTileView(FVector2f Size, FSource Items, FGenerateItem Generate, FMonaMargin Padding);

	private:
		friend struct FMonaBuilder;
		MONACORE_API explicit MTileView(FVector2f Size);
		auto Construct(FArguments Args) -> bool
		{
			ItemSlot.Padding = Args.Padding;
			return ItemSlot.IsValid() && ItemWidth >= 1 && std::isfinite(ItemWidth)
				&& MListView::Construct({std::move(Args.ListItemsSource), std::move(Args.OnGenerateTile),
					std::move(Args.OnTileReleased), Args.SelectionMode, std::move(Args.OnSelectionChanged)});
		}
		auto IsTileView() const -> bool final { return true; }
		MONACORE_API auto ResolveOffset(bool Reset) -> float override;
		float ItemWidth;
	};
}
