#include "PropertyEditor/MDetailRows.h"
#include "PropertyEditor/FixedArrayProperty.h"
#include "PropertyEditor/PropertyLabel.h"
#include "Mona.h"
#include "Widgets/MButton.h"
#include "Widgets/MLabel.h"

namespace Durin::PropertyEditor
{
	namespace
	{
		auto AxisCaption(std::string_view Label) -> std::string
		{
			if (Label == "x" || Label == "Roll") return "X";
			if (Label == "y" || Label == "Pitch") return "Y";
			if (Label == "z" || Label == "Yaw") return "Z";
			if (Label == "w") return "W";
			return std::string(Label);
		}

		class MDetailAxis final : public MDetailRow
		{
		public:
			auto Initialize(const std::shared_ptr<MWidget>& Control, const std::string& Axis) -> void
			{
				// Match the viewport's XYZ convention. Keep a letter on every field as well.
				if (Axis == "X") Marker = FMonaBrush::Solid(0xff1818e0);
				if (Axis == "Y") Marker = FMonaBrush::Solid(0xff28ad18);
				if (Axis == "Z") Marker = FMonaBrush::Solid(0xffef5018);
				ReplaceContent(Control, {.Padding = {.Left = 3}});
			}

		private:
			auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
			{
				Bounds.Max.x = Bounds.Min.x + 3;
				Bounds.Min.y += 3;
				Bounds.Max.y -= 3;
				Marker.Paint(Out, Bounds, Clip);
			}
			FMonaBrush Marker;
		};
	}

	auto MDetailValueCell::Create(const FDetailPropertyBinding& Property, const FDetailFilterTarget& Target, TAttribute<bool> Starred,
		const FPropertyEditorFactory& Factory, const FDetailMenuHost& Menu,
		const std::shared_ptr<FDetailColumnSizeData>& Size, MDetailGroupRow* InlineGroup, size_t Depth) -> FItem
	{
		const auto& Context = Factory.Context;
		const auto Axis = InlineGroup ? AxisCaption(Property.Label) : std::string{};
		std::shared_ptr<MButton> Reset;
		const auto Value = Factory.Create(Property, Axis, InlineGroup ? InlineGroup->ComponentReset(Menu, Context, Target) : Reset);
		const auto& Control = Value.Control;
		auto Tip = Property.Label;
		if (!Property.ToolTip.empty()) Tip += "\n" + Property.ToolTip;
		if (InlineGroup)
		{
			auto Cell = std::make_shared<MDetailAxis>();
			Cell->Initialize(Control, Axis);
			Control->SetToolTipText(Factory.ParentGroup->Label + " · " + Tip + "\nRight-click for property actions");
			Cell->Open = PropertyMenu(Menu, Context, Property, Control, Target.FavoriteAction(Context), Axis);
			return {Control, Cell};
		}

		if (Value.bWholeRow) return {Control, Control};
		if (!Control->GetToolTip()) Control->SetToolTipText(Tip);
		auto Content = Reset ? MDetailColumns::WithResetSlot(Control, Reset) : Control;

		auto Surface = std::make_shared<MDetailValueCell>();
		Surface->Open = PropertyMenu(Menu, Context, Property, Control, Target.FavoriteAction(Context));
		auto Caption = Property.Label;
		const auto Handle = Property.GetHandle();
		const auto* Field = Handle ? Handle->GetProperty() : nullptr;
		if (Field && Field->GetArrayDim() > 1 && !GetArrayIndexEnum(*Field))
		{
			if (auto Index = Handle->GetIndexInArray(); Index && Caption == MakePropertyLabel(*Field, *Index))
				Caption = std::format("[{}]", *Index);
		}
		auto Display = [&](const std::string& Text) {
			return Starred.Transform([Text](bool Favorite) { return Favorite ? "★ " + Text : Text; });
		};
		if (Factory.ElementActions || Caption != Property.Label)
		{
			Surface->ReplaceContent(Factory.MakeArrayRow(Factory.ElementActions, Display(Caption), Content));
			return {Control, Surface};
		}

		if (Factory.ParentGroup && Caption.starts_with(Factory.ParentGroup->Label + " "))
			Caption.erase(0, Factory.ParentGroup->Label.size() + 1);
		auto Label = MNew<MEllipsisLabel>({.Text = Display(Caption)});
		Label->SetToolTipText(Tip);
		auto Columns = std::make_shared<MDetailColumns>(Size);
		Columns->SetCells(Label, Content, Depth);
		Surface->ReplaceContent(Columns);
		return {Control, Surface};
	}
}
