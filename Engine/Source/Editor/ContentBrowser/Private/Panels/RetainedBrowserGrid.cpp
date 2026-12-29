#include "Panels/RetainedBrowserGrid.h"
#include "Widgets/MListView.h"

#include "Assets/ContentBrowserThumbnailReferences.h"
#include "Rendering/StaticTextureDisplaySource.h"

namespace Durin::ContentBrowser::Private
{
	namespace
	{
		class MCardRow final : public MTableRowBase
		{
		public:
			size_t First = 0;
			std::vector<std::shared_ptr<MBrowserCard>> Cards;
			auto Build(size_t Count, std::weak_ptr<MWidget> Grid, FBrowserTileLayout Tile) -> void
			{
				auto Line = std::make_shared<MHorizontalBox>();
				for (size_t I = 0; I < Count; ++I)
				{
					auto Card = std::make_shared<MBrowserCard>(Grid, Tile);
					Line->AddChild(Card, FMonaBoxSize::Fill(), {.Padding = Tile.CardPadding()});
					Cards.push_back(std::move(Card));
				}
				SetContent(Line);
			}
			auto ResetRow() -> void override
			{
				for (const auto& Card : Cards) Card->Bind(nullptr);
			}
			// A row is a layout unit, not an item. Route clicks to the grid.
			auto OnInput(const FMonaInput&) -> FMonaReply override { return {}; }
		};
	}

	auto FBrowserTileLayout::Fit(float Preferred, float Height, const FMonaStyles& Styles) -> FBrowserTileLayout
	{
		const auto Line = [](const FMonaLabelStyle& Style) {
			const auto& Text = Style.Text;
			return std::ceil(Text.LineHeight > 0 ? Text.LineHeight : Text.FontSize * 1.25f);
		};
		const float Name = Line(Styles.Label), Type = Line(Styles.Caption);
		FBrowserTileLayout Regular{Preferred, false, true, 0};
		Regular.Height = Gap + Regular.TextStart() + Name + Type + 4 * LabelPadding;
		if (Height <= 0 || Height >= Regular.Height) return Regular;
		Regular.ShowType = false;
		Regular.Height -= Type + 2 * LabelPadding;
		if (Height >= Regular.Height) return Regular;

		// Discrete compact sizes keep the grid stable while dragging the dock splitter.
		const float Border = 2 * PreviewInset;
		const float CompactHeight = Gap + std::max(40 + Border, Name + Type + 2 * (Styles.Label.Padding + Styles.Caption.Padding));
		if (Height >= CompactHeight) return {40, true, true, CompactHeight};
		const float Size = Height >= Gap + 40 + Border ? 40.f : 24.f;
		return {Size, true, false, Gap + std::max(Size + Border, Name + 2 * Styles.Label.Padding)};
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

	auto MBrowserCard::Bind(const FContentBrowserItem* Item) -> void
	{
		Present({}, false, false);
		if (!Label)
		{
			auto MakeLabel = [&](FMonaLabelStyle FMonaStyles::* Role) {
				if (Tile.Compact) return std::make_shared<MEllipsisLabel>("", Role);
				return std::make_shared<MEllipsisLabel>("", Role, EMonaAlign::Center, Tile.LabelPadding);
			};
			Label = MakeLabel(&FMonaStyles::Label);
			if (Tile.ShowType)
			{
				auto Text = std::make_shared<MVerticalBox>();
				Text->AddChild(Label);
				Type = MakeLabel(&FMonaStyles::Caption);
				Text->AddChild(Type);
				ReplaceContent(Text, Tile.TextSlot());
			}
			else ReplaceContent(Label, Tile.TextSlot());
		}
		bBound = Item != nullptr;
		bFolder = Item && Item->IsFolder();
		bAsset = Item && Item->IsAsset();
		Label->SetMiddleEllipsis(Item && !bFolder && Item->GetItemName().find('_') != std::string::npos, '_');
		Label->SetText(Item ? Item->GetItemName() : "");
		SetToolTipText(Label->GetText());
		if (Type)
		{
			Type->SetText(Item && !bFolder ? ContentBrowserQuery::TypeLabel(*Item) : "");
			Type->SetCollapsed(Type->GetText().empty() || Type->GetText() == Label->GetText());
		}
		Invalidate(EMonaInvalidateWidgetReason::Paint);
	}

	auto MBrowserCard::Present(const FContentBrowserThumbnailView& View, bool Selected, bool Active) -> void
	{
		auto* Texture = View.State == EAssetThumbnailState::Ready ? View.Texture : nullptr;
		const FVector2f Size{float(View.Width), float(View.Height)};
		const bool ImageChanged = FStaticTextureDisplaySource::Update(Image, Texture);
		if (!ImageChanged && Size == Dimensions && State == View.State && Selected == bSelected && Active == bActive) return;
		State = View.State;
		Dimensions = Size;
		if (Type && Selected != bSelected)
			Type->SetStyleRole(Selected ? &FMonaStyles::Status : &FMonaStyles::Caption);
		bSelected = Selected;
		bActive = Active;
		Invalidate(EMonaInvalidateWidgetReason::Paint);
	}

	auto MBrowserCard::OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void
	{
		if (!bBound) return;
		const auto Owner = bSelected || bActive ? Grid.lock() : nullptr;
		Style.Background(bSelected, Owner && Owner->HasFocusWithin(), IsHovered() && IsEffectivelyEnabled()).Paint(Out, Bounds, Clip);
		if (bActive && Owner && Owner->HasFocus()) Style.Selector.PaintLeft(Out, Bounds, Clip);
		const auto Preview = Tile.Preview(Bounds);
		const float Side = Preview.Max.y - Preview.Min.y;
		if (Side <= 0) return;
		const auto Center = (Preview.Min + Preview.Max) * .5f;
		if (Image)
		{
			const auto Half = Dimensions.x > 0 && Dimensions.y > 0
				? Dimensions * (.5f * Side / std::max(Dimensions.x, Dimensions.y)) : FVector2f{Side * .5f, Side * .5f};
			Out.push_back({{Center - Half, Center + Half}, Clip, 0xffffffff, Image});
			return;
		}

		// Both glyphs span one unit on their long axis, centered in the same square.
		const float ArtSize = Side * .90f;
		auto Box = [&](float X, float Y, float W, float H, uint32 Color, float Radius) {
			const auto Min = Center + FVector2f{X, Y} * ArtSize;
			FMonaBrush::Rounded(Color, Radius * ArtSize).Paint(Out, {Min, Min + FVector2f{W, H} * ArtSize}, Clip);
		};
		if (bFolder)
		{
			constexpr uint32 Back = 0xff613416;
			Box(-.50f, -.41f, .40f, .24f, Back, .055f);
			Box(-.50f, -.29f, 1.f, .58f, Back, .06f);
			Box(-.50f, -.17f, 1.f, .58f, 0xff8a542b, .06f);
			return;
		}

		const uint32 Ink = bAsset ? 0xff481c05 : 0xff312318;
		Box(-.36f, -.50f, .72f, 1.f, 0xff86705c, .06f);
		Box(-.22f, -.12f, .44f, .055f, Ink, .027f);
		Box(-.22f, .06f, .29f, .055f, Ink, .027f);

		const auto& Palette = FMonaStyleSet::Resolve(GetStyleSet());
		// Marks occupy the empty corner of fallback artwork, never a live image.
		const float Unit = std::clamp(Side / 24.f, 1.f, 3.f);
		auto Mark = [&](const FMonaBrush& Brush, float X, float Y, float Height) {
			const auto End = Preview.Max - FVector2f{X, Y} * Unit;
			Brush.Paint(Out, {End - FVector2f{Unit, Height * Unit}, End}, Clip);
		};
		if (State == EAssetThumbnailState::Failed)
		{
			Mark(Palette.ErrorMark, 0, 2, 3);
			Mark(Palette.ErrorMark, 0, 0, 1);
		}
		else if (State == EAssetThumbnailState::Pending)
			for (float X : {0.f, 2.f, 4.f}) Mark(Palette.InfoMark, X, 0, 1);
	}

	MBrowserGrid::MBrowserGrid(FBrowserTileLayout Layout, FSelectionIntent Intent, std::function<void(float)> Zoom)
		: MListView(Layout.RowHeight(), FMonaListItemsSource::Create({}), [this](FId Id, std::shared_ptr<MWidget> Row) {
			return GenerateCards(Id, std::move(Row));
		}), Tile(Layout), Select(std::move(Intent)), Resize(std::move(Zoom)) {}

	auto MBrowserGrid::FirstVisibleKey() const -> FContentBrowserItemKey
	{
		const size_t Index = size_t(GetOffset() / GetLineHeight()) * Columns;
		return Index < Items.size() ? Items[Index].GetItemKey() : FContentBrowserItemKey{};
	}

	auto MBrowserGrid::IsCursorVisible() const -> bool
	{
		if (!Active.Value) return false;
		const auto Row = LineBounds(int32((Active.Value - 1) / Columns));
		const auto Clip = GetArrangedGeometry().Clip;
		return Row.Max.y > Clip.Min.y && Row.Min.y < Clip.Max.y;
	}

	auto MBrowserGrid::Reflow(const FContentBrowserItemRange& Range, size_t Count) -> void
	{
		ReleaseImages();
		Columns = Count;
		Items = Range;
		std::vector<FId> Rows((Items.size() + Columns - 1) / Columns);
		for (size_t I = 0; I < Rows.size(); ++I) Rows[I] = {I + 1};
		RefreshItems(FMonaListItemsSource::Create(Rows));
		RebuildList();
	}

	auto MBrowserGrid::GenerateCards(FId Row, std::shared_ptr<MWidget> Recycled) -> std::shared_ptr<MWidget>
	{
		auto Line = std::static_pointer_cast<MCardRow>(Recycled);
		if (!Line || Line->Cards.size() != Columns)
		{
			Line = std::make_shared<MCardRow>();
			Line->Build(Columns, weak_from_this(), Tile);
		}
		Line->First = (Row.Value - 1) * Columns;
		for (size_t I = 0; I < Columns; ++I)
		{
			const auto Index = Line->First + I;
			const auto* Item = Index < Items.size() ? &Items[Index] : nullptr;
			Line->Cards[I]->Bind(Item);
			if (Item) Line->Cards[I]->Present({}, IsSelected(Item->GetItemKey()), Active.Value == Index + 1);
		}
		return Line;
	}

	auto MBrowserGrid::ReleaseImages() -> void
	{
		Pressed = {};
		RowsChanged = true;
		RowCount = 0;
		for (const auto& Row : GetChildren())
			for (const auto& Card : static_cast<MCardRow&>(*Row).Cards) Card->ReleaseImage();
	}

	auto MBrowserGrid::Reveal(FId Item) -> void
	{
		if (Item.Value && Item.Value <= Items.size()) RequestScrollIntoView({1 + (Item.Value - 1) / Columns});
	}

	auto MBrowserGrid::UpdateChildrenAfterLayout() -> void
	{
		MListView::UpdateChildrenAfterLayout();
		const auto Rows = GetRealizedRows();
		const auto First = Rows.empty() ? 0 : static_cast<MCardRow&>(*Rows.front()).First / Columns;
		const size_t Count = GetArrangedGeometry().IsArranged() ? Rows.size() : 0;
		if (!RowsChanged && First == FirstRow && Count == RowCount) return;
		RowsChanged = false;
		FirstRow = First;
		RowCount = Count;
		if (OnVisibleRowsChanged) OnVisibleRowsChanged();
	}

	auto MBrowserGrid::RequestThumbnails(FContentBrowserThumbnailReferences& References) -> void
	{
		References.BeginFrame();
		References.RequestRows(Items, Columns, FirstRow, FirstRow + RowCount);
		References.EndFrame();
	}

	auto MBrowserGrid::Present(const FContentBrowserThumbnailReferences& References, FId Cursor) -> void
	{
		Active = Cursor;
		const auto Rows = GetRealizedRows();
		if (RowCount && !Rows.empty())
		{
			for (const auto& Row : Rows)
			{
				auto& Line = static_cast<MCardRow&>(*Row);
				for (size_t I = 0; I < Columns && Line.First + I < Items.size(); ++I)
				{
					const auto& Key = Items[Line.First + I].GetItemKey();
					Line.Cards[I]->Present(References.Find(Key), IsSelected(Key), Active.Value == Line.First + I + 1);
				}
			}
		}
	}

	auto MBrowserGrid::Hit(FVector2f Point) const -> FId
	{
		for (const auto& Row : GetRealizedRows())
		{
			const auto& Line = static_cast<MCardRow&>(*Row);
			for (size_t I = 0; I < Columns && Line.First + I < Items.size(); ++I)
				if (Line.Cards[I]->GetArrangedGeometry().Clip.Contains(Point)) return {Line.First + I + 1};
		}
		return {};
	}

	auto MBrowserGrid::OnInput(const FMonaInput& Event) -> FMonaReply
	{
		if (Event.Type == EMonaInput::Wheel && Event.Has(EKeyModFlags::Control))
		{
			Resize(Event.WheelDelta);
			return {true};
		}
		if (Event.Type == EMonaInput::Down)
		{
			Active = Hit(Event.Position);
			const auto Result = Select(Active.Value ? ESelectionIntent::Press : ESelectionIntent::Clear, Active, Event.Mods);
			Pressed = Result == EPressResult::Reject ? FId{} : Active;
			Deferred = Result == EPressResult::Defer;
			return {.bHandled = true, .bFocus = true, .bDetectDrag = Pressed.Value != 0};
		}
		if (Event.Type == EMonaInput::CaptureLost) Pressed = {};
		if (Event.Type == EMonaInput::DragDetected && HasCapture())
		{
			const auto Source = std::exchange(Pressed, {});
			return {.bHandled = true, .DragDrop = Source.Value && BeginDrag ? BeginDrag(Source) : nullptr};
		}
		if (Event.Type == EMonaInput::Up && HasCapture())
		{
			const auto Item = std::exchange(Pressed, {});
			if (Item.Value && Hit(Event.Position) == Item)
			{
				if (Deferred) Select(ESelectionIntent::Release, Item, EKeyModFlags::None);
				if (Event.bDoubleClick) NotifyDoubleClick(Item);
			}
			return {.bHandled = true, .bRelease = true};
		}
		if (!HasFocus() || Items.empty() || Event.Has(EKeyModFlags::Alt | EKeyModFlags::Super)) return MListView::OnInput(Event);
		if (Event.GetAction() == EMonaAction::Accept && Active.Value)
		{
			if (!Event.bRepeat) Select(ESelectionIntent::Activate, Active, Event.Mods);
			return {true};
		}
		if (Event.Type != EMonaInput::KeyDown) return MListView::OnInput(Event);
		if (Event.Key == EKey::A && Event.Has(EKeyModFlags::Control))
		{
			if (!Event.bRepeat) Select(ESelectionIntent::SelectAll, {}, Event.Mods);
			return {true};
		}
		int64 Next = int64(Active.Value);
		switch (Event.Key)
		{
		case EKey::Home: Next = 1; break;
		case EKey::End: Next = Items.size(); break;
		case EKey::Left: --Next; break;
		case EKey::Right: ++Next; break;
		case EKey::Up: Next -= int64(Columns); break;
		case EKey::Down: Next = Next ? Next + int64(Columns) : 1; break;
		default: return {};
		}
		Active = {uint64(std::clamp<int64>(Next, 1, Items.size()))};
		Select(ESelectionIntent::Navigate, Active, Event.Mods);
		Reveal(Active);
		return {true};
	}
}
