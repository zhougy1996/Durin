#include "Panels/RetainedBrowserGrid.h"
#include "Styling/MonaBrush.h"
#include "Styling/MonaFrameStyle.h"
#include "Styling/MonaIconStyle.h"
#include "Styling/MonaNamedStyleSet.h"
#include "Styling/MonaTextStyle.h"
#include "Styling/MonaCoreStyle.h"
#include "Widgets/MListView.h"
#include "ContentBrowser/ContentBrowserContracts.h"
#include "ContentBrowserItemAttributeHelpers.h"
#include "Math/Color.h"

#include "Assets/ContentBrowserThumbnailReferences.h"
#include "Rendering/StaticTextureDisplaySource.h"
#include "Widgets/MLabel.h"

namespace Durin::ContentBrowser::Private
{
	auto FBrowserTileLayout::Fit(float Preferred, float Height, const FMonaNamedStyleSet& Styles) -> FBrowserTileLayout
	{
		const auto Line = [](const FMonaLabelStyle& Style) {
			const auto& Text = Style.Text;
			return std::ceil(Text.LineHeight > 0 ? Text.LineHeight : Text.FontSize * 1.25f);
		};
		const auto& CaptionStyle = Styles.GetWidgetStyle<FMonaLabelStyle>("Caption");
		const auto& LabelStyle = Styles.GetWidgetStyle<FMonaLabelStyle>("Label");
		const float Name = Line(LabelStyle), Type = Line(CaptionStyle);
		FBrowserTileLayout Regular{Preferred, false, true, 0};
		Regular.Height = Gap + Regular.TextStart() + Name + Type + 4 * LabelPadding;
		if (Height <= 0 || Height >= Regular.Height) return Regular;
		Regular.ShowType = false;
		Regular.Height -= Type + 2 * LabelPadding;
		if (Height >= Regular.Height) return Regular;

		// Discrete compact sizes keep the grid stable while dragging the dock splitter.
		const float Border = 2 * PreviewInset;
		const float CompactHeight = Gap + std::max(40 + Border, Name + Type + 2 * (LabelStyle.Padding + CaptionStyle.Padding));
		if (Height >= CompactHeight) return {40, true, true, CompactHeight};
		const float Size = Height >= Gap + 40 + Border ? 40.f : 24.f;
		return {Size, true, false, Gap + std::max(Size + Border, Name + 2 * LabelStyle.Padding)};
	}

	auto FBrowserTileLayout::TextSlot() const -> FMonaSlot
	{
		if (Compact) return {.Padding = {TextStart(), 0, TextInset, 0}, .Vertical = EMonaAlign::Center};
		return {.Padding = {TextInset, TextStart(), TextInset, 0}, .Vertical = EMonaAlign::Start};
	}

	auto FBrowserTileLayout::Preview(FMonaRect Card) const -> FMonaRect
	{
		const auto Space = Card.Max - Card.Min;
		const float Side = std::clamp(std::min(Space.x, Space.y) - 2 * PreviewInset, 0.f, IconSize);
		const float Left = Compact ? PreviewInset : (Space.x - Side) * .5f;
		const float Top = Compact ? (Space.y - Side) * .5f : PreviewInset;
		const auto Min = Card.Min + FVector2f{Left, Top};
		return {Min, Min + FVector2f{Side, Side}};
	}

	auto MBrowserCard::CreateDragOperation(const FMonaPointerEvent&) -> std::shared_ptr<FMonaDragDropOperation>
	{
		auto Owner = std::static_pointer_cast<MBrowserGrid>(GetOwnerList());
		return Owner && Owner->BeginDrag ? Owner->BeginDrag(Owner->ItemFromWidget(*this)) : nullptr;
	}

	auto MBrowserCard::Bind(const FContentBrowserItem* Item) -> void
	{
		Present({}, false, false);
		if (!Label)
		{
			auto MakeLabel = [&](FName Role) {
				if (Tile.Compact) return MNew<MEllipsisLabel>({.Text = "", .Role = Role});
				return MNew<MEllipsisLabel>({.Text = "", .Role = Role, .Align = EMonaAlign::Start, .Padding = Tile.LabelPadding});
			};
			Label = MakeLabel("Label");
			if (Tile.ShowType)
			{
				auto Text = MNew<MVerticalBox>({});
				Text->AddSlot({.Content = Label});
				Type = MakeLabel("Caption");
				Text->AddSlot({.Content = Type});
				ReplaceContent(Text, Tile.TextSlot());
			}
			else ReplaceContent(Label, Tile.TextSlot());
		}
		bBound = Item != nullptr;
		bFolder = Item && Item->IsFolder();
		bAsset = Item && Item->IsAsset();
		TypeColor = 0;
		if (bAsset && !Item->IsRedirector())
		{
			if (const auto Definition = FindAssetTypePresentation(ItemAttributes::String(*Item, ContentBrowserItemAttributes::Class)))
			{
				const auto& [R, G, B, A] = Definition->Color;
				const auto Color = FLinearColor(R, G, B, A).QuantizeRound();
				TypeColor = Color.R | (uint32(Color.G) << 8) | (uint32(Color.B) << 16) | (uint32(Color.A) << 24);
			}
		}
		Label->SetMiddleEllipsis(Item && !bFolder && Item->GetItemName().find('_') != std::string::npos, '_');
		Label->SetText(Item ? Item->GetItemName() : "");
		SetToolTipText(Label->GetText());
		if (Type)
		{
			Type->SetText(Item ? ContentBrowserQuery::DisplayType(*Item) : "");
			Type->SetCollapsed(Type->GetText().empty() || Type->GetText() == Label->GetText());
		}
		Invalidate(EMonaInvalidateWidgetReason::Paint);
	}

	auto MBrowserCard::Present(const FAssetThumbnailView& View, bool Selected, bool Active) -> void
	{
		auto* Texture = View.State == EAssetThumbnailState::Ready ? View.Texture : nullptr;
		const FVector2f Size{float(View.Width), float(View.Height)};
		const bool ImageChanged = FStaticTextureDisplaySource::Update(Image, Texture);
		if (!ImageChanged && Size == Dimensions && State == View.State && Selected == bSelected && Active == bActive) return;
		State = View.State;
		Dimensions = Size;
		if (Type && Selected != bSelected)
			Type->SetStyleName(Selected ? "Status" : "Caption");
		bSelected = Selected;
		bActive = Active;
		Invalidate(EMonaInvalidateWidgetReason::Paint);
	}

	auto MBrowserCard::OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void
	{
		if (!bBound) return;
		const auto Owner = bSelected || bActive ? Grid.lock() : nullptr;
		const auto& Palette = MonaCoreStyle::Resolve(GetStyleSet());
		const auto& CaptionStyle = Palette.GetWidgetStyle<FMonaLabelStyle>("Caption");
		const auto& BorderStyle = Palette.GetWidgetStyle<FMonaFrameStyle>("Border");
		const auto& FolderStyle = Palette.GetWidgetStyle<FMonaIconStyle>("Folder");
		const auto& ErrorMarkStyle = Palette.GetWidgetStyle<FMonaBrush>("ErrorMark");
		const bool Focused = Owner && Owner->HasFocusWithin();
		const bool Cursor = bActive && Owner && Owner->HasFocus();
		const bool Hover = IsHovered() && IsEffectivelyEnabled();
		const auto Preview = Tile.Preview(Bounds);
		const float Side = Preview.Max.y - Preview.Min.y;
		if (Side <= 0) return;

		if (bSelected || Hover || Cursor)
		{
			const uint32 Tint = Style.Background(bSelected, Focused, Hover).Tint;
			const uint32 Fill = bSelected || Hover ? (Tint & 0xffffff) | ((Tint >> 24) / 2 << 24) : 0;
			const uint32 Edge = Focused ? Style.Selector.Tint : CaptionStyle.Text.Foreground;
			FMonaBrush::Rounded(Fill, 4, Cursor ? 2.f : bSelected ? 1.f : 0.f, Edge).Paint(Out, Bounds, Clip);
		}

		// Keep artwork on a neutral plate even when the caption is selected.
		const float Stripe = TypeColor ? 2.f : 0.f;
		const auto Plate = FMonaRect{Preview.Min - FVector2f{1, 1}, Preview.Max + FVector2f{1, 1 + Stripe}};
		FMonaBrush::Rounded(BorderStyle.Background.Tint, 3).Paint(Out, Plate, Clip);
		if (TypeColor)
			FMonaBrush::Solid(TypeColor, {0, Stripe}).PaintBottom(Out, Plate, Clip);
		const auto Center = (Preview.Min + Preview.Max) * .5f;
		if (Image)
		{
			const auto Half = Dimensions.x > 0 && Dimensions.y > 0
				? Dimensions * (.5f * Side / std::max(Dimensions.x, Dimensions.y)) : FVector2f{Side * .5f, Side * .5f};
			Out.push_back({{Center - Half, Center + Half}, Clip, 0xffffffff, Image});
			return;
		}

		// Both glyphs span one unit on their long axis, centered in the same square.
		const float ArtSize = Side * (bFolder ? .72f : .56f);
		auto Box = [&](float X, float Y, float W, float H, uint32 Color, float Radius) {
			const auto Min = Center + FVector2f{X, Y} * ArtSize;
			FMonaBrush::Rounded(Color, Radius * ArtSize).Paint(Out, {Min, Min + FVector2f{W, H} * ArtSize}, Clip);
		};
		if (bFolder)
		{
			const auto Back = Palette.GetWidgetStyle<FMonaIconStyle>("SharedFolder").Normal.Tint;
			Box(-.50f, -.34f, .40f, .20f, Back, .045f);
			Box(-.50f, -.25f, 1.f, .54f, Back, .045f);
			Box(-.50f, -.17f, 1.f, .51f, FolderStyle.Normal.Tint, .045f);
			return;
		}

		const uint32 Ink = BorderStyle.Background.Tint;
		Box(-.36f, -.50f, .72f, 1.f, bAsset ? FolderStyle.Normal.Tint : CaptionStyle.Text.Foreground, .06f);
		Box(-.22f, -.12f, .44f, .055f, Ink, .027f);
		Box(-.22f, .06f, .29f, .055f, Ink, .027f);

		// Marks occupy the empty corner of fallback artwork, never a live image.
		const float Unit = std::clamp(Side / 24.f, 1.f, 3.f);
		auto Mark = [&](const FMonaBrush& Brush, float X, float Y, float Height) {
			const auto End = Preview.Max - FVector2f{X, Y} * Unit;
			Brush.Paint(Out, {End - FVector2f{Unit, Height * Unit}, End}, Clip);
		};
		if (State == EAssetThumbnailState::Failed)
		{
			Mark(ErrorMarkStyle, 0, 2, 3);
			Mark(ErrorMarkStyle, 0, 0, 1);
		}
		else if (State == EAssetThumbnailState::Pending)
			for (float X : {0.f, 2.f, 4.f}) Mark(Palette.GetWidgetStyle<FMonaBrush>("InfoMark"), X, 0, 1);
	}

	auto MBrowserGrid::Construct(FArguments Args) -> void
	{
		Tile = Args.Layout;
		MTileView<FBrowserItem>::Construct({.ItemWidth = Tile.ColumnWidth(), .ItemHeight = Tile.RowHeight(),
			.ListItemsSource = std::move(Args.ListItemsSource), .OnGenerateTile = [this](FBrowserItem Id, const std::shared_ptr<MTableViewBase>&) {
				auto Card = MNew<MBrowserCard>({.Grid = weak_from_this(), .Layout = Tile});
				Card->Bind(Id.get());
				return Card;
			}, .SelectionMode = EMonaSelectionMode::Multi, .Padding = Tile.CardPadding()});
		Resize = std::move(Args.OnZoom);
		SetControlSpaceSelectionEnabled(false);
	}

	auto MBrowserGrid::FirstVisibleKey() const -> FContentBrowserItemKey
	{
		const auto Item = CaptureScrollAnchor().Item;
		return Item ? Item->GetItemKey() : FContentBrowserItemKey{};
	}

	auto MBrowserGrid::IsCursorVisible() const -> bool
	{
		auto Cursor = GetSelectorItem();
		return Cursor && WidgetFromItem(Cursor);
	}

	auto MBrowserGrid::ReleaseImages() -> void
	{
		RequestedColumns = 0;
		for (size_t I = 0; I < GetChildren().Num(); ++I)
		{
			const auto& Card = GetChildren().GetChildAt(I);
			static_cast<MBrowserCard&>(*Card).ReleaseImage();
		}
	}

	auto MBrowserGrid::UpdateChildrenAfterLayout() -> void
	{
		const bool Refresh = IsPendingRefresh();
		MTileView<FBrowserItem>::UpdateChildrenAfterLayout();
		if (IsPendingRefresh() || !OnThumbnailWindowChanged) return;
		const auto CardCount = GetNumRealizedRows();
		const size_t Columns = GetNumItemsPerLine();
		const auto First = !CardCount ? 0 : *GetRealizedRowAt(0)->GetIndexInList() / Columns;
		const size_t Count = GetArrangedGeometry().IsArranged() ? (CardCount + Columns - 1) / Columns : 0;
		if (!Refresh && Columns == RequestedColumns && First == FirstRow && Count == RowCount) return;
		RequestedColumns = Columns;
		FirstRow = First;
		RowCount = Count;
		constexpr size_t PrefetchRows = 2;
		const auto Items = GetItemsSource().GetItems();
		const size_t Begin = First > PrefetchRows ? (First - PrefetchRows) * Columns : 0;
		const size_t End = Count ? std::min(Items.size(), (First + Count + PrefetchRows) * Columns) : Begin;
		OnThumbnailWindowChanged(Items.Slice(Begin, End - Begin), First * Columns - Begin, Count * Columns);
	}

	auto MBrowserGrid::Present(const FContentBrowserThumbnailReferences& References) -> void
	{
		for (size_t I = 0; I < GetNumRealizedRows(); ++I)
		{
			const auto Widget = GetRealizedRowAt(I);
			auto& Card = static_cast<MBrowserCard&>(*Widget);
			const auto Item = ItemFromWidget(Card);
			Card.Present(References.Find(Item), Card.IsItemSelected(), Item == GetSelectorItem());
		}
	}

	auto MBrowserGrid::Hit(FVector2f Point) const -> FBrowserItem
	{
		for (size_t I = 0; I < GetNumRealizedRows(); ++I)
		{
			const auto Card = GetRealizedRowAt(I);
			if (Card->GetArrangedGeometry().Clip.Contains(Point)) return ItemFromWidget(*Card);
		}
		return {};
	}

	auto MBrowserGrid::OnMouseWheel(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply
	{
		if (Event.Has(EKeyModFlags::Control))
		{
			Resize(Event.WheelDelta);
			return FMonaReply::Handled();
		}
		return MListViewBase::OnMouseWheel(Geometry, Event);
	}
}
