#pragma once

#include "CoreMinimal.h"
#include "PropertyEditor/DetailRowMenu.h"
#include "Styling/MonaStyle.h"
#include "Widgets/MControls.h"

namespace Durin::PropertyEditor
{
	// One preference per inspector. A narrow host constrains the visible split without
	// overwriting the user's choice when the dock grows again.
	struct FDetailColumnSizeData
	{
		static constexpr float MinName = 96.f;
		static constexpr float MinValue = 156.f;
		float NameShare = 0.5f;

		static auto Clamp(float Share, float Width) -> float
		{
			return std::clamp(Share * Width, MinName, Width - MinValue) / Width;
		}
	};

	// A row owns only the hit strip. All rows, including passive diagnostics, preview
	// the same boundary. Moving the strip never reparents the editor in the value cell.
	class MDetailColumnHandle final : public TMonaStyled<MLeafWidget, &FMonaStyles::Splitter>
	{
	public:
		explicit MDetailColumnHandle(std::shared_ptr<FDetailColumnSizeData> InSize) : Size(std::move(InSize))
		{
			SetName("DetailColumnHandle");
			SetToolTipText("Drag to resize property columns");
		}

		auto Available(float Width) const -> float { return Width - Style.HitWidth; }
		auto Share(float Width) const -> float { return Size->Clamp(Size->NameShare, Available(Width)); }

	private:
		auto ApplyStyle(const FMonaSplitterStyle& Value) -> void override
		{
			if (Style == Value) return;
			Style = Value;
			Invalidate(EMonaInvalidateWidgetReason::Layout);
		}

		auto ComputeDesiredSize() const -> FVector2f override { return {Style.HitWidth, 0}; }

		auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
		{
			const auto& Brush = HasCapture() ? Style.Active : IsHovered() ? Style.Hovered : Style.Normal;
			const float Center = (Bounds.Min.x + Bounds.Max.x) * 0.5f;
			const float Half = HasCapture() || IsHovered() ? Style.Thickness * 0.5f : 0.5f;
			Bounds.Min.x = Center - Half;
			Bounds.Max.x = Center + Half;
			Brush.Paint(Out, Bounds, Clip);
		}

		auto IsCaptureGeometryValid() const -> bool override
		{
			return Drag && !IsCollapsed() && GetArrangedGeometry().IsArranged()
				&& Available(GetParent()->GetArrangedGeometry().GetLocalSize().x) == Drag->Width;
		}

		auto OnInput(const FMonaInput& Event) -> FMonaReply override
		{
			if (Event.Type == EMonaInput::Down && std::isfinite(Event.Position.x))
			{
				const float Width = GetParent()->GetArrangedGeometry().GetLocalSize().x;
				Drag = FDrag{Event.Position.x, Available(Width), Share(Width), Size->NameShare};
				return {.bHandled = true, .bCapture = true};
			}
			if (!Drag) return {};
			const bool Cancel = Event.Type == EMonaInput::CaptureLost || Event.IsCancel() || !std::isfinite(Event.Position.x);
			if (!Cancel && Event.Type != EMonaInput::Move && Event.Type != EMonaInput::Up) return {};
			const float Delta = Event.Position.x - Drag->Origin;
			Size->NameShare = Cancel || Delta == 0 ? Drag->Saved : Size->Clamp(Drag->Start + Delta / Drag->Width, Drag->Width);
			const bool Done = Cancel || Event.Type == EMonaInput::Up;
			if (Done) Drag.reset();
			Invalidate(EMonaInvalidateWidgetReason::Arrange);
			return {.bHandled = true, .bRelease = Done};
		}

		struct FDrag { float Origin, Width, Start, Saved; };
		std::optional<FDrag> Drag;
		std::shared_ptr<FDetailColumnSizeData> Size;
		FMonaSplitterStyle Style;
	};

	// Keep hover, the grid rule and the context target on the entire row,
	// including the space between a label and its editor.
	class MDetailRow : public MCompoundWidget
	{
	public:
		explicit MDetailRow(bool Category = false) : bCategory(Category) {}
		using MCompoundWidget::ReplaceContent;
		std::function<void(FVector2f)> Open;

	private:
		auto OnInput(const FMonaInput& Event) -> FMonaReply override
		{
			if (!Open || Event.Type != EMonaInput::ContextMenu) return {};
			Open(Event.Position);
			return {.bHandled = true};
		}
		auto OnStyleChanged() -> void override { Invalidate(EMonaInvalidateWidgetReason::Paint); }
		auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
		{
			const auto& Styles = FMonaStyleSet::Resolve(GetStyleSet());
			auto Rule = Bounds;
			Rule.Min.y = Bounds.Max.y - 1;
			Styles.Splitter.Normal.Paint(Out, Rule, Clip);
			Bounds.Max.y = Rule.Min.y;
			if (bCategory) FMonaBrush::Solid(Styles.Button.Frame.Background.Tint).Paint(Out, Bounds, Clip);
			else if (IsHovered()) Styles.Tool.Frame.Hovered.Paint(Out, Bounds, Clip);
		}
		bool bCategory;
	};

	// Custom whole-row groups that participate in the surrounding view's column layout.
	class MDetailColumnGroup : public MVerticalBox
	{
	public:
		std::shared_ptr<FDetailColumnSizeData> ColumnSize;
		FDetailMenuHost Menu;
	};

	struct FDetailColumns
	{
		std::shared_ptr<MGridPanel> Grid = std::make_shared<MGridPanel>();
		std::vector<std::shared_ptr<MWidget>> Values;

		auto SetLabel(std::shared_ptr<MWidget> InLabel, const std::shared_ptr<FDetailColumnSizeData>& Size) -> void
		{
			Label = std::move(InLabel);
			Grid->AddChild(Label, {}, {.Padding = {9, 0, 1, 0}, .Vertical = EMonaAlign::Center});
			Handle = std::make_shared<MDetailColumnHandle>(Size);
			Grid->AddChild(Handle, {1, 0});
		}

		auto Add(const std::shared_ptr<MWidget>& Control) -> void
		{
			Grid->AddChild(Control);
			Values.push_back(Control);
		}

		static constexpr float ResetWidth = 26.f;

		auto SetComponentLayout(const std::shared_ptr<MWidget>& Header, const std::shared_ptr<MWidget>& Body)
			-> std::shared_ptr<MGridPanel>
		{
			Title = Header;
			Fields = Body;
			Line = std::make_shared<MGridPanel>();
			Line->AddChild(Title, {}, {.Vertical = EMonaAlign::Center});
			Line->AddChild(Fields, {1, 0});
			return Line;
		}

		auto Arrange(float Width) -> bool
		{
			constexpr float SidePadding = 2;
			bool Stack = Handle && (Width < 280 || Handle->Available(Width) < FDetailColumnSizeData::MinName + FDetailColumnSizeData::MinValue);
			bool Reflow = false;
			if (Line)
			{
				float Cell = 88.f;
				for (const auto& Value : Values)
					Cell = std::max(Cell, Value->GetCachedDesiredSize().x + 2 * SidePadding);
				const float Required = Cell * Values.size() + ResetWidth;
				const float Name = std::max(100.f, Title->GetCachedDesiredSize().x);
				const bool Inline = Width >= Name + Required;
				Line->SetColumnFill(0, Inline ? Name : 1.f);
				Line->SetColumnFill(1, Inline ? Width - Name : 1.f);
				if (InlineTitle != Inline)
				{
					InlineTitle = Inline;
					Line->SetSlot(Title, {0, 0, Inline ? 1 : 2}, {.Vertical = EMonaAlign::Center});
					Line->SetSlot(Fields, Inline ? FMonaGridCell{1, 0} : FMonaGridCell{0, 1, 2});
					Reflow = true;
				}
				Stack = Width < Required;
			}
			if (Label && !Stack)
			{
				const float Share = Handle->Share(Width);
				Grid->SetColumnFill(0, Share);
				Grid->SetColumnFill(2, 1 - Share);
			}
			if (Stacked == Stack) return Reflow;
			Stacked = Stack;
			if (Label)
			{
				Handle->SetCollapsed(Stack);
				if (Stack) Grid->SetColumnFill(0, 1);
			}
			for (int32 I = 0; I < int32(Values.size()); ++I)
			{
				if (!Label) Grid->SetColumnFill(I, 1);
				Grid->SetSlot(Values[I], Stack ? FMonaGridCell{0, I + (Label ? 1 : 0)} : FMonaGridCell{Label ? 2 : I, 0},
					{.Padding = {SidePadding, 1, SidePadding, 2}, .Vertical = EMonaAlign::Center});
			}
			return true;
		}

	private:
		std::shared_ptr<MGridPanel> Line;
		std::shared_ptr<MWidget> Title, Fields;
		std::optional<bool> InlineTitle;
		std::shared_ptr<MWidget> Label;
		std::shared_ptr<MDetailColumnHandle> Handle;
		std::optional<bool> Stacked;
	};
}
