#include "Panels/RetainedBrowserGrid.h"

#include "Assets/ContentBrowserThumbnailReferences.h"
#include "Rendering/ViewportDisplaySource.h"

namespace Durin::ContentBrowser::Private
{
	namespace
	{
		class FPreviewImage final : public IViewportDisplaySource
		{
		public:
			explicit FPreviewImage(FRHITexture* InTexture) : Texture(InTexture) {}
			auto PrepareDisplay(const FVector2f&) -> void override {}
			auto GetDisplayTexture() const -> const FTextureRHIRef& override { return Texture; }
		private:
			FTextureRHIRef Texture;
		};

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
					Line->AddChild(Card, FMonaBoxSize::Fill(), {.Padding = {3, 3, 3, 3}});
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

	auto MBrowserCard::Bind(const FContentBrowserItem* Item) -> void
	{
		Present({}, false, false);
		if (!Label)
		{
			Label = std::make_shared<MEllipsisLabel>("");
			if (Tile.Compact)
			{
				auto Text = std::make_shared<MVerticalBox>();
				Text->AddChild(Label);
				if (Tile.IconSize >= 40)
				{
					Type = std::make_shared<MEllipsisLabel>("", &FMonaStyles::Caption);
					Text->AddChild(Type);
				}
				ReplaceContent(Text, {.Padding = {Tile.IconSize + 12, 0, 5, 0}, .Vertical = EMonaAlign::Center});
			}
			else ReplaceContent(Label, {.Padding = {5, 0, 5, 5}, .Vertical = EMonaAlign::End});
		}
		bBound = Item != nullptr;
		bFolder = Item && Item->IsFolder();
		bAsset = Item && Item->IsAsset();
		Label->SetText(Item ? Item->GetItemName() : "");
		if (Type) Type->SetText(Item ? ContentBrowserQuery::TypeLabel(*Item) : "");
		Invalidate(EMonaInvalidateWidgetReason::Paint);
	}

	auto MBrowserCard::Present(const FContentBrowserThumbnailView& View, bool Selected, bool Active) -> void
	{
		auto* Texture = View.State == EAssetThumbnailState::Ready ? View.Texture : nullptr;
		const FVector2f Size{float(View.Width), float(View.Height)};
		if (Texture != (Image ? Image->GetDisplayTexture().GetReference() : nullptr))
			Image = Texture ? std::make_shared<FPreviewImage>(Texture) : nullptr;
		else if (Size == Dimensions && State == View.State && Selected == bSelected && Active == bActive) return;
		State = View.State;
		Dimensions = Size;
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
		const auto Space = Bounds.Max - Bounds.Min;
		const float Side = std::min(Space.x - 10, Space.y - (Tile.Compact ? 10 : 32));
		if (Side <= 0) return;
		const auto Center = Bounds.Min + FVector2f{Tile.Compact ? Side * .5f + 5 : Space.x * .5f, Side * .5f + 5};
		auto Box = [&](float X, float Y, float W, float H, uint32 Color, float Radius = 0) {
			const auto Min = Center + FVector2f{X, Y} * Side;
			FMonaBrush::Rounded(Color, Radius * Side).Paint(Out, {Min, Min + FVector2f{W, H} * Side}, Clip);
		};
		const auto Preview = FMonaRect{Bounds.Min + FVector2f{3, 3},
			{Tile.Compact ? Center.x + Side * .5f + 2 : Bounds.Max.x - 3, Center.y + Side * .5f + 2}};
		const auto& Palette = FMonaStyleSet::Resolve(GetStyleSet());
		const auto Well = Palette.MenuBar.Draw == EMonaBrushDraw::Solid ? Palette.MenuBar.Tint : 0xff211e1b;
		FMonaBrush::Rounded(Well, 3).Paint(Out, Preview, Clip);
		if (Image)
		{
			const auto Half = Dimensions.x > 0 && Dimensions.y > 0
				? Dimensions * (.5f * Side / std::max(Dimensions.x, Dimensions.y)) : FVector2f{Side * .5f, Side * .5f};
			Out.push_back({{Center - Half, Center + Half}, Clip, 0xffffffff, Image});
		}
		else if (bFolder)
		{
			// Tile art is drawn at the destination size. The tree glyph is only 16 logical units.
			Box(-.38f, -.30f, .32f, .19f, 0xff4086cc, .045f);
			Box(-.38f, -.22f, .76f, .50f, 0xff4086cc, .045f);
			Box(-.33f, -.16f, .66f, .30f, 0xffd6efff, .025f);
			Box(-.39f, -.10f, .78f, .40f, 0xff75c6f7, .045f);
		}
		else
		{
			Box(-.23f, -.3f, .46f, .6f, bAsset ? 0xffd59671 : 0xffa39a91, .04f);
			Box(-.14f, -.14f, .28f, .04f, 0xff423629);
			Box(-.14f, -.03f, .21f, .04f, 0xff423629);
			if (State == EAssetThumbnailState::Failed) Box(-.23f, .23f, .46f, .07f, 0xff527be6);
			if (State == EAssetThumbnailState::Pending) Box(-.23f, .23f, .46f, .07f, 0xffedc36a);
		}
	}

	MBrowserGrid::MBrowserGrid(FBrowserTileLayout Layout, FSelectionIntent Intent, std::function<void(float)> Zoom)
		: MListView(Layout.RowHeight(), FMonaListItemsSource::Create({}), [this](FId Id, std::shared_ptr<MWidget> Row) {
			return GenerateCards(Id, std::move(Row));
		}), Tile(Layout), Select(std::move(Intent)), Resize(std::move(Zoom)) {}

	auto MBrowserGrid::Reflow(const FContentBrowserItemRange& Range, float Width) -> bool
	{
		// Remount can precede arrangement. Keep the existing rows until a width is known.
		const auto Count = Width > 0 ? std::max<size_t>(1, static_cast<size_t>(Width / Tile.ColumnWidth())) : Columns;
		if (Count == Columns && Items.begin() == Range.begin()) return false;
		ReleaseImages();
		Columns = Count;
		Items = Range;
		std::vector<FId> Rows((Items.size() + Columns - 1) / Columns);
		for (size_t I = 0; I < Rows.size(); ++I) Rows[I] = {I + 1};
		RefreshItems(FMonaListItemsSource::Create(Rows));
		RebuildList();
		return true;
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
		for (const auto& Row : GetChildren())
			for (const auto& Card : static_cast<MCardRow&>(*Row).Cards) Card->ReleaseImage();
	}

	auto MBrowserGrid::Reveal(FId Item) -> void
	{
		if (Item.Value && Item.Value <= Items.size()) RequestScrollIntoView({1 + (Item.Value - 1) / Columns});
	}

	auto MBrowserGrid::Present(FContentBrowserThumbnailReferences& References, FId Cursor) -> void
	{
		Active = Cursor;
		References.BeginFrame();
		const auto Rows = GetRealizedRows();
		if (!Rows.empty() && GetArrangedGeometry().IsArranged())
		{
			const auto First = static_cast<MCardRow&>(*Rows.front()).First / Columns;
			References.RequestRows(Items, Columns, First, First + Rows.size());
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
		References.EndFrame();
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
