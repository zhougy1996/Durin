#pragma once

#include "CoreMinimal.h"
#include "Widgets/MTileView.h"
#include "Panels/ContentBrowserQuery.h"
#include "Thumbnail/AssetThumbnailTypes.h"
#include "Widgets/MControls.h"

namespace Durin::ContentBrowser::Private
{
	class FContentBrowserThumbnailReferences;

	struct FBrowserTileLayout
	{
		static constexpr float Gap = 6, PreviewInset = 5, TextInset = 4, TextGap = 4, LabelPadding = 0;
		float IconSize;
		bool Compact, ShowType;
		float Height;

		static auto Fit(float Preferred, float Height, const FMonaStyles& Styles) -> FBrowserTileLayout;
		auto RowHeight() const -> float { return Height; }
		auto TextStart() const -> float { return PreviewInset + IconSize + TextGap; }
		auto ColumnWidth() const -> float { return IconSize + Gap + 2 * PreviewInset + (Compact ? 116 : 0); }
		auto CardPadding() const -> FMonaMargin { return {Gap / 2, Gap / 2, Gap / 2, Gap / 2}; }
		auto TextSlot() const -> FMonaSlot;
		auto Preview(FMonaRect Card) const -> FMonaRect;
		auto operator==(const FBrowserTileLayout&) const -> bool = default;
	};

	// Each published paint list holds only weak image sources. Rebinding retires
	// the previous source instead of changing the image seen by an old paint list.
	class MBrowserCard final : public TMonaStyled<MTableRowBase, &FMonaStyles::TableRow>
	{
	public:
		struct FArguments
		{
			std::weak_ptr<MWidget> Grid;
			FBrowserTileLayout Layout;
		};
		auto Construct(FArguments Args) -> void
		{
			Grid = std::move(Args.Grid);
			Tile = Args.Layout;
			InitializeStyle({});
		}
		auto Bind(const FContentBrowserItem* Item) -> void;
		auto ResetRow() -> void override { Bind(nullptr); }
		auto ReleaseImage() -> void { Present({}, bSelected, bActive); }
		auto Present(const FAssetThumbnailView& View, bool Selected, bool Active) -> void;

	private:
		auto ApplyStyle(const FMonaTableRowStyle& Value) -> void override
		{
			Style = Value;
			Invalidate(EMonaInvalidateWidgetReason::Paint);
		}
		std::weak_ptr<MWidget> Grid;
		FBrowserTileLayout Tile;
		FMonaTableRowStyle Style;
		auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override;
		auto OnHoverChanged(bool) -> void override { Invalidate(EMonaInvalidateWidgetReason::Paint); }
		auto GetClipping() const -> EMonaClipping override { return EMonaClipping::ClipToBounds; }
		std::shared_ptr<MEllipsisLabel> Label, Type;
		std::shared_ptr<IViewportDisplaySource> Image;
		FVector2f Dimensions{};
		EAssetThumbnailState State = EAssetThumbnailState::None;
		uint32 TypeColor = 0;
		bool bBound = false, bFolder = false, bAsset = false, bSelected = false, bActive = false;
	};

	class MBrowserGrid final : public MTileView
	{
	public:
		using FId = FMonaListItemId;
		struct FArguments
		{
			FBrowserTileLayout Layout{};
			std::function<void(float)> OnZoom;
		};
		auto Construct(FArguments Args) -> void;
		auto SetItems(const FContentBrowserItemRange& Range, FSource Source, uint64 PresentationRevision) -> void;
		auto FirstVisibleKey() const -> FContentBrowserItemKey;
		auto IsCursorVisible() const -> bool;
		auto ReleaseImages() -> void;
		std::function<std::shared_ptr<FMonaDragDropOperation>(FId)> BeginDrag;
		auto Hit(FVector2f Point) const -> FId;
		std::function<void()> OnVisibleRowsChanged;
		auto RequestThumbnails(FContentBrowserThumbnailReferences& References) -> void;
		auto Present(const FContentBrowserThumbnailReferences& References) -> void;
		auto GetTileLayout() const -> const FBrowserTileLayout& { return Tile; }

	private:
		FBrowserTileLayout Tile{};
		auto BeginRowDrag(FId Item) -> std::shared_ptr<FMonaDragDropOperation> override
		{
			return BeginDrag ? BeginDrag(Item) : nullptr;
		}
		auto UpdateChildrenAfterLayout() -> void override;
		auto OnMouseWheel(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override;
		size_t FirstRow = 0, RowCount = 0, RequestedColumns = 0;
		std::function<void(float)> Resize;
		FContentBrowserItemRange Items;
		uint64 Revision = 0;
	};
}
