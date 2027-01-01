#include "Widgets/MTreeRow.h"
#include "Widgets/MListViewBase.h"
#include "Widgets/MTreeExpander.h"
#include "Widgets/MEditableText.h"
#include "Widgets/MLabel.h"
#include "Widgets/MTableRow.h"

namespace Durin
{
	namespace
	{
		class MTreeLabel final : public MEllipsisLabel
		{
		public:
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
		std::shared_ptr<MTreeExpander> Expander = MNew<MTreeExpander>({});
		std::shared_ptr<MImage> Mark = MNew<MImage>({});
		std::shared_ptr<MSizeBox> NameCell = MNew<MSizeBox>({});
		std::shared_ptr<MTreeLabel> Name = MNew<MTreeLabel>({.Text = ""});
		std::shared_ptr<MTreeLabel> Caption = MNew<MTreeLabel>({.Text = "", .Role = "Caption"});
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
			// Give up optional columns before compressing the tree indent or losing the name.
			constexpr float MinName = 36, MinArrow = 16;
			if (Leading && Width >= 26 + MinArrow + MinName) Cell(*Leading, 26);
			const float Remaining = Bounds.Max.x - Bounds.Min.x;
			const float Indent = std::min(Expander->GetCachedDesiredSize().x, std::max(MinArrow, Remaining - MinName));
			Cell(*Expander, Indent);
			if (Remaining - Indent >= 24 + MinName) Cell(*Mark, 24);
			const float Available = Bounds.Max.x - Bounds.Min.x;
			const bool ShowTail = Tail > 0 && Available >= Tail + MinName;
			Cell(*NameCell, ShowTail ? Available - Tail : Available);
			if (ShowTail) Cell(*Caption, Tail);
		}
	};

	auto MTreeRow::Construct(FArguments Args) -> void
	{
		require(std::isfinite(Args.ColumnWidth) && Args.ColumnWidth >= 0);
		OnContextMenuOpening = std::move(Args.OnContextMenuOpening);
		Columns = MNew<MColumns>({});
		Columns->Leading = std::move(Args.Leading);
		Columns->ColumnWidth = Args.ColumnWidth;
		if (Columns->Leading) require(Columns->AddSlot({.Content = Columns->Leading}));
		Columns->AddSlot({.Content = Columns->Expander});
		Columns->AddSlot({.Content = Columns->Mark, .Layout = {.Horizontal = EMonaAlign::Center, .Vertical = EMonaAlign::Center}});
		Columns->NameCell->SetContent(Columns->Name);
		Columns->AddSlot({.Content = Columns->NameCell, .Placement = FMonaBoxSize::Fill(), .Layout = {.Vertical = EMonaAlign::Center}});
		Columns->AddSlot({.Content = Columns->Caption, .Layout = {.Vertical = EMonaAlign::Center}});
		require(SetContent(Columns, {.Padding = {4, 0, 4, 0}}));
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

	auto MTreeRow::OnContextMenu(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply
	{
		if (!OnContextMenuOpening) return FMonaReply::Unhandled();
		if (GetOwnerList()) OnContextMenuOpening(*this, Event.Position);
		return FMonaReply::Handled();
	}

	auto MTreeRow::OnMouseButtonUp(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply
	{
		if (Event.Button != EMouseButton::Left) return FMonaReply::Unhandled();
		auto Reply = MTableRow::OnMouseButtonUp(Geometry, Event);
		// Reveal only after release, so a drag starts at the original row position.
		if (Reply.IsEventHandled() && IsHovered() && IsItemSelected())
			if (auto List = GetOwnerList())
				if (auto Index = GetIndexInList()) List->ScrollToRow(*Index);
		return Reply;
	}

	auto MTreeRow::OnCanAcceptDrop(const FMonaDragDropEvent& Event, EMonaItemDropZone) const
		-> std::optional<EMonaItemDropZone>
	{
		return MTableRow::OnCanAcceptDrop(Event, EMonaItemDropZone::OntoItem);
	}
}
