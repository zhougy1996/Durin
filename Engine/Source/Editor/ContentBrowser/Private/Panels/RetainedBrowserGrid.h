#pragma once

#include "CoreMinimal.h"
#include "Widgets/MListView.h"
#include "Panels/ContentBrowserQuery.h"
#include "Assets/ContentBrowserThumbnailView.h"
#include "Widgets/MControls.h"

namespace Durin::ContentBrowser::Private
{
	class FContentBrowserThumbnailReferences;

	struct FBrowserTileLayout
	{
		static constexpr float Gap = 6, PreviewInset = 5, TextInset = 2, TextGap = 6, LabelPadding = 1;
		float IconSize;
		bool Compact, ShowType;
		float Height;

		static auto Fit(float Preferred, float Height, const FMonaStyles& Styles) -> FBrowserTileLayout;
		auto RowHeight() const -> float { return Height; }
		auto TextStart() const -> float { return PreviewInset + IconSize + TextGap; }
		auto ColumnWidth() const -> float { return IconSize + Gap + 2 * PreviewInset + (Compact ? 116 : 0); }
		auto Columns(float Width) const -> size_t { return std::max<size_t>(1, size_t(Width / ColumnWidth())); }
		auto CardPadding() const -> FMonaMargin { return {Gap / 2, Gap / 2, Gap / 2, Gap / 2}; }
		auto TextSlot() const -> FMonaSlot;
		auto Preview(FMonaRect Card) const -> FMonaRect;
		auto operator==(const FBrowserTileLayout&) const -> bool = default;
	};

	// Each published paint list holds only weak image sources. Rebinding retires
	// the previous source instead of changing the image seen by an old paint list.
	class MBrowserCard final : public TMonaStyled<MCompoundWidget, &FMonaStyles::TableRow>
	{
	public:
		MBrowserCard(std::weak_ptr<MWidget> InGrid, FBrowserTileLayout Layout)
			: Grid(std::move(InGrid)), Tile(Layout) { InitializeStyle({}); }
		auto Bind(const FContentBrowserItem* Item) -> void;
		auto ReleaseImage() -> void { Present({}, bSelected, bActive); }
		auto Present(const FContentBrowserThumbnailView& View, bool Selected, bool Active) -> void;

	private:
		auto ApplyStyle(const FMonaTableRowStyle& Value) -> void override
		{
			Style = Value;
			Invalidate(EMonaInvalidateWidgetReason::Paint);
		}
		std::weak_ptr<MWidget> Grid;
		const FBrowserTileLayout Tile;
		FMonaTableRowStyle Style;
		auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override;
		auto OnHoverChanged(bool) -> void override { Invalidate(EMonaInvalidateWidgetReason::Paint); }
		auto GetClipping() const -> EMonaClipping override { return EMonaClipping::ClipToBounds; }
		std::shared_ptr<MEllipsisLabel> Label, Type;
		std::shared_ptr<IViewportDisplaySource> Image;
		FVector2f Dimensions{};
		EAssetThumbnailState State = EAssetThumbnailState::None;
		bool bBound = false, bFolder = false, bAsset = false, bSelected = false, bActive = false;
	};

	// The list virtualizes rows. Only the browser interprets individual card IDs.
	class MBrowserGrid final : public MListView
	{
	public:
		using FId = FMonaListItemId;
		MBrowserGrid(FBrowserTileLayout Layout, FSelectionIntent Intent, std::function<void(float)> Zoom);
		auto Reflow(const FContentBrowserItemRange& Range, size_t Count) -> void;
		auto FirstVisibleKey() const -> FContentBrowserItemKey;
		auto IsCursorVisible() const -> bool;
		auto ReleaseImages() -> void;
		std::function<std::shared_ptr<FMonaDragDropOperation>(FId)> BeginDrag;
		auto Hit(FVector2f Point) const -> FId;
		auto Reveal(FId Item) -> void;
		std::function<bool(const FContentBrowserItemKey&)> IsSelected;
		std::function<void()> OnVisibleRowsChanged;
		auto RequestThumbnails(FContentBrowserThumbnailReferences& References) -> void;
		auto Present(const FContentBrowserThumbnailReferences& References, FId Cursor) -> void;
		auto GetColumns() const -> size_t { return Columns; }
		const FBrowserTileLayout Tile;

	private:
		auto UpdateChildrenAfterLayout() -> void override;
		size_t FirstRow = 0, RowCount = 0;
		bool RowsChanged = true;
		auto GenerateCards(FId Row, std::shared_ptr<MWidget> Recycled) -> std::shared_ptr<MWidget>;
		auto SupportsKeyboardFocus() const -> bool override { return true; }
		auto OnInput(const FMonaInput& Event) -> FMonaReply override;
		FSelectionIntent Select;
		std::function<void(float)> Resize;
		FContentBrowserItemRange Items;
		size_t Columns = 1;
		FId Active, Pressed;
		bool Deferred = false;
	};
}
