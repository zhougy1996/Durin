#pragma once

#include "CoreMinimal.h"
#include "Styling/MonaButtonStyle.h"
#include "Styling/MonaSplitterStyle.h"
#include "Styling/MonaCoreStyle.h"
#include "PropertyEditor/DetailRowMenu.h"
#include "Widgets/MButton.h"
#include "Widgets/MSplitter.h"

namespace Durin::PropertyEditor
{
	auto DetailNameInset(size_t Level, bool HasArrow = false) -> float;

	// One preference per inspector. A narrow host constrains the visible split without
	// overwriting the user's choice when the dock grows again.
	struct FDetailColumnSizeData
	{
		static constexpr float MinName = 96.f;
		static constexpr float MinValue = 156.f;
		float NameShare = 0.5f;
		bool bDeferReflow = false;

		static auto Clamp(float Share, float Width) -> float
		{
			return std::clamp(Share * Width, MinName, Width - MinValue) / Width;
		}
	};

	// A row owns only the hit strip. All rows, including passive diagnostics, preview
	// the same boundary. Moving the strip never reparents the editor in the value cell.
	class MDetailColumnHandle final : public MSplitterHandle
	{
	public:
		explicit MDetailColumnHandle(std::shared_ptr<FDetailColumnSizeData> InSize)
			: MSplitterHandle(EMonaOrientation::Horizontal), Size(std::move(InSize))
		{
			SetName("DetailColumnHandle");
			SetToolTipText("Drag to resize property columns");
		}

		auto Available(float Width) const -> float { return Width - HitWidth(); }
		auto Share(float Width) const -> float { return Size->Clamp(Size->NameShare, Available(Width)); }

	private:
		auto OnStyleChanged() -> void override
		{
			auto Style = MonaCoreStyle::Resolve(GetStyleSet()).GetWidgetStyle<FMonaSplitterStyle>("Splitter");
			Style.Normal.ScaleTintOpacity(.35f);
			ApplyStyle(Style);
		}
		auto GetRange() const -> FRange override
		{
			const float Width = Available(GetParent()->GetArrangedGeometry().GetLocalSize().x);
			return {Width, Size->MinName, Width - Size->MinValue, Size->NameShare * Width, Size->NameShare};
		}
		auto ChangeShare(float Share, EChange) -> void override { Size->NameShare = Share; }
		std::shared_ptr<FDetailColumnSizeData> Size;
	};

	// Keep hover, the grid rule and the context target on the entire row,
	// including the space between a label and its editor.
	class MDetailRow : public MCompoundWidget
	{
	public:
		using MCompoundWidget::ReplaceContent;
		std::function<void(FVector2f)> Open;

	private:
		auto OnContextMenu(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override
		{
			if (!Open) return FMonaReply::Unhandled();
			Open(Event.Position);
			return FMonaReply::Handled();
		}
		auto OnStyleChanged() -> void override { Invalidate(EMonaInvalidateWidgetReason::Paint); }
		auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
		{
			const auto& Styles = MonaCoreStyle::Resolve(GetStyleSet());
			auto Rule = Bounds;
			Rule.Min.y = Bounds.Max.y - 1;
			auto Line = Styles.GetWidgetStyle<FMonaSplitterStyle>("Splitter").Normal;
			Line.ScaleTintOpacity(.25f);
			Line.Paint(Out, Rule, Clip);
			Bounds.Max.y = Rule.Min.y;
			if (IsHovered()) Styles.GetWidgetStyle<FMonaButtonStyle>("Tool").Frame.Hovered.Paint(Out, Bounds, Clip);
		}
	};

	// Custom whole-row groups that participate in the surrounding view's column layout.
	class MDetailColumnGroup : public MVerticalBox
	{
	public:
		std::shared_ptr<FDetailColumnSizeData> ColumnSize;
		size_t GroupDepth = 0;
		FDetailMenuHost Menu;
	};

	class MDetailColumns final : public MCompoundWidget
	{
	public:
		explicit MDetailColumns(std::shared_ptr<FDetailColumnSizeData> InSize) : Size(std::move(InSize)) {}
		auto SetCells(std::shared_ptr<MWidget> InLabel, const std::shared_ptr<MWidget>& Value, size_t Depth) -> void;
		auto SetComponents(const std::shared_ptr<MWidget>& Header, const std::shared_ptr<MVerticalBox>& Body) -> void;
		auto AddComponent(const std::shared_ptr<MWidget>& Control, const std::shared_ptr<MButton>& Reset) -> void;
		static auto WithResetSlot(const std::shared_ptr<MWidget>& Value, const std::shared_ptr<MButton>& Reset)
			-> std::shared_ptr<MWidget>;

	private:
		auto HasDynamicChildren() const -> bool override { return true; }
		auto UpdateChildrenAfterLayout() -> void override;
		auto Arrange(float Width) -> bool;

		static constexpr float ResetWidth = 26.f;
		std::shared_ptr<FDetailColumnSizeData> Size;
		std::shared_ptr<MGridPanel> Grid = MNew<MGridPanel>({});
		std::vector<std::shared_ptr<MWidget>> Values;
		std::shared_ptr<MGridPanel> Line;
		std::shared_ptr<MWidget> Title;
		std::shared_ptr<MVerticalBox> Fields;
		std::optional<bool> InlineTitle;
		float NameInset = 0;
		std::shared_ptr<MWidget> Label;
		std::shared_ptr<MDetailColumnHandle> Handle;
		std::optional<bool> Stacked;
	};
}
