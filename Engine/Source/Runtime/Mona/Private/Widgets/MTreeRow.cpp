#include "Widgets/MTreeRow.h"
#include "Widgets/MListView.h"
#include "Widgets/MTreeExpander.h"

namespace Durin
{
	namespace
	{
		class MTreeLabel final : public MEllipsisLabel
		{
		public:
			using MEllipsisLabel::MEllipsisLabel;
			auto SetHighlight(std::string_view Value) -> void
			{
				if (Highlight == Value) return;
				Highlight = Value;
				Invalidate(EMonaInvalidateWidgetReason::Paint);
			}

		private:
			auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
			{
				PaintEllipsized(Out, Bounds, Clip, Highlight);
			}
			std::string Highlight;
		};
	}

	class MTreeRow::MColumns final : public MHorizontalBox
	{
	public:
		std::shared_ptr<MWidget> Leading;
		std::shared_ptr<MTreeExpander> Expander = std::make_shared<MTreeExpander>();
		std::shared_ptr<MImage> Mark = std::make_shared<MImage>();
		std::shared_ptr<MSizeBox> NameCell = std::make_shared<MSizeBox>();
		std::shared_ptr<MTreeLabel> Name = std::make_shared<MTreeLabel>("");
		std::shared_ptr<MTreeLabel> Caption = std::make_shared<MTreeLabel>("", &FMonaStyles::Caption);
		TMonaAttribute<bool, EMonaInvalidateWidgetReason::None> LabelEnabled{true};
		float ColumnWidth = 0;

		auto OnArrangeChildren(FMonaRect Bounds, const FArrangeChild& Arrange) const -> void override
		{
			auto Cell = [&](MWidget& Child, float Width) {
				auto Slot = Bounds;
				Slot.Max.x = std::min(Bounds.Max.x, Bounds.Min.x + Width);
				Arrange(Child, Align(Child, Slot));
				Bounds.Min.x = Slot.Max.x;
			};
			// Fixed columns yield to names in a narrow panel. Short badges keep their natural width.
			const float Width = Bounds.Max.x - Bounds.Min.x;
			const float Tail = ColumnWidth > 0 ? (Width >= 360 ? ColumnWidth : 0.f)
				: Caption->GetText().empty() ? 0.f : Caption->GetCachedDesiredSize().x + 6;
			if (Leading) Cell(*Leading, 26);
			Cell(*Expander, Expander->GetCachedDesiredSize().x);
			Cell(*Mark, 24);
			Cell(*NameCell, std::max(0.f, Bounds.Max.x - Bounds.Min.x - Tail));
			if (Tail) Cell(*Caption, Tail);
		}
	};

	auto MTreeRow::BuildRow(FMenu Menu, std::shared_ptr<MWidget> Leading, float ColumnWidth) -> void
	{
		OpenMenu = std::move(Menu);
		Columns = std::make_shared<MColumns>();
		Columns->Leading = std::move(Leading);
		Columns->ColumnWidth = ColumnWidth;
		if (Columns->Leading) Columns->AddChild(Columns->Leading);
		Columns->AddChild(Columns->Expander);
		Columns->AddChild(Columns->Mark, {}, {.Horizontal = EMonaAlign::Center, .Vertical = EMonaAlign::Center});
		Columns->NameCell->SetContent(Columns->Name);
		Columns->AddChild(Columns->NameCell, FMonaBoxSize::Fill(), {.Vertical = EMonaAlign::Center});
		Columns->AddChild(Columns->Caption, {}, {.Vertical = EMonaAlign::Center});
		SetContent(Columns, {.Padding = {4, 0, 4, 0}});
	}

	auto MTreeRow::SetItem(FMonaBrush Icon, std::string Text, std::string Caption) -> void
	{
		Columns->Mark->SetBrush(std::move(Icon));
		Columns->Name->SetText(std::move(Text));
		Columns->Caption->SetText(std::move(Caption));
	}

	auto MTreeRow::SetHighlightText(std::string_view Match) -> void
	{
		Columns->Name->SetHighlight(Match);
		Columns->Caption->SetHighlight(Match);
	}

	auto MTreeRow::SetEditor(const std::shared_ptr<MTextEntry>& Editor) -> void
	{
		if (Editor) Columns->NameCell->SetContent(Editor);
		else Columns->NameCell->SetContent(Columns->Name);
		Editing = bool(Editor);
	}

	auto MTreeRow::ResetRow() -> void
	{
		if (Editing) SetEditor(nullptr);
		SetHighlightText({});
	}

	auto MTreeRow::SetLabelEnabled(TAttribute<bool> Enabled) -> void
	{
		Columns->LabelEnabled.Assign(*Columns, std::move(Enabled), [Cells = Columns.get()](bool Value) {
			Cells->Name->SetEnabled(Value);
			Cells->Caption->SetEnabled(Value);
		});
	}

	auto MTreeRow::OnInput(const FMonaInput& Event) -> FMonaReply
	{
		if (Event.Type != EMonaInput::ContextMenu || !OpenMenu) return MTableRow::OnInput(Event);
		if (auto Id = GetItemId()) OpenMenu(*Id, Event.Position);
		return {true};
	}

	auto MTreeRow::OnCanAcceptDrop(const FMonaDragDropEvent& Event, EMonaItemDropZone, FMonaListItemId Id) const
		-> std::optional<EMonaItemDropZone>
	{
		return MTableRow::OnCanAcceptDrop(Event, EMonaItemDropZone::OntoItem, Id);
	}

	auto MTreeMenu::MakeEntry(std::string Label, std::function<void()> Run, bool Enabled) -> std::shared_ptr<MButton>
	{
		std::weak_ptr<MTreeMenu> Weak = std::static_pointer_cast<MTreeMenu>(shared_from_this());
		auto Button = MNew<MButton>({.Caption = std::move(Label), .OnClick = [Weak, Run = std::move(Run)] {
			auto Menu = Weak.lock();
			if (!Menu || !Menu->IsMounted()) return;
			auto Layer = Menu->Host.lock();
			if (!Layer || Layer->IsCollapsed()) return;
			// Restore the invoking tree before a command opens another popup or starts editing.
			Layer->Close();
			if (Run) Run();
		}});
		Button->SetStyleRole(&FMonaStyles::Tool);
		Button->SetEnabled(Enabled);
		if (!Initial && Enabled) Initial = Button;
		Entries.push_back(Button);
		return Button;
	}

	auto MTreeMenu::Open(const std::shared_ptr<MModalLayer>& Layer, const std::shared_ptr<MWidget>& Background,
		const std::shared_ptr<MWidget>& Restore, FVector2f Point, float Width) -> void
	{
		bKeyboardNavigation = false;
		OnStyleChanged();
		auto Size = std::make_shared<MSizeBox>();
		Size->SetConstraints({.Override = Width}, {.Limits = {0.f, 320.f}});
		Size->SetContent(shared_from_this());
		Host = Layer;
		Layer->Open(Size, Initial, Background, Restore, Point);
	}

	auto MTreeMenu::ApplyStyle(const FMonaButtonStyle& Style) -> void
	{
		auto Item = Style;
		const auto& Option = FMonaStyleSet::Resolve(GetStyleSet()).Menu.Option;
		Item.Frame.Hovered = bKeyboardNavigation ? Item.Frame.Background : Option.Highlight;
		Item.Frame.Pressed = Option.Frame.Pressed;
		if (!bKeyboardNavigation) Item.Frame.Focus = {};
		Item.CaptionAlignment = EMonaAlign::Fill;
		Item.Label.HorizontalPadding = 10.f;
		for (auto& Button : Entries) Button->SetStyle(Item);
	}

	auto MTreeMenu::OnInput(const FMonaInput& Event) -> FMonaReply
	{
		// Initial focus supports Enter, but should not mark a second row under the pointer.
		const auto Navigation = Event.GetNavigation();
		const bool Keyboard = Navigation != EMonaNavigation::None;
		if ((Keyboard || Event.Type == EMonaInput::Move) && Keyboard != bKeyboardNavigation)
		{
			bKeyboardNavigation = Keyboard;
			OnStyleChanged();
		}
		if (Navigation == EMonaNavigation::Down)
			return {.bHandled = true, .Navigation = EMonaNavigation::Next};
		if (Navigation == EMonaNavigation::Up)
			return {.bHandled = true, .Navigation = EMonaNavigation::Previous};
		return {};
	}
}
