#include "PropertyEditor/PropertyEditorFactory.h"
#include "PropertyEditor/DetailRowMenu.h"
#include "PropertyEditor/PropertyHandleImpl.h"
#include "Widgets/MColorPicker.h"
#include "EditorIcons.h"
#include "Styling/MonaBrush.h"
#include "Widgets/MButton.h"
#include "Widgets/MLabel.h"

namespace Durin::PropertyEditor
{
	namespace
	{
		template<typename T, typename V>
		auto ReadOnlyText(const T& Binding, const TPropertyRead<V>& State) -> std::string
		{
			if (State.IsMixed()) return "Multiple Values";
			const auto& Current = State.Value;
			if constexpr (std::is_same_v<T, FNumericPropertyEdit>)
			{
				const auto Params = Binding.GetParameters();
				auto Text = Current.ToString(Params.Precision);
				if (!Params.Units.empty()) Text += std::format(" {}", Params.Units);
				return Text;
			}
			else if constexpr (std::is_same_v<T, FColorPropertyEdit>)
				return MColorPicker::FormatHex(Current, Binding.ShowAlpha());
			else if constexpr (std::is_same_v<T, FBoolPropertyEdit>) return Current ? "On" : "Off";
			else if constexpr (std::is_same_v<T, FStringPropertyEdit>) return Current;
			else if constexpr (std::is_same_v<T, FNamePropertyEdit>) return Current.ToString();
			else if constexpr (std::is_same_v<T, FObjectPropertyEdit>) return Current.Label;
			else if constexpr (std::is_same_v<T, FEnumPropertyEdit>) return Binding.Display(Current);
		}

		auto MakeReset(const FDetailWidgetContext& Context, const std::shared_ptr<IPropertyHandle>& Handle, std::string Label)
			-> std::shared_ptr<MButton>
		{
			auto Button = MNew<MButton>({.OnClick = ResetAction(Context, Handle)});
			Button->SetName("ResetToDefault");
			Button->SetToolTipText("Reset " + Label + " to default");
			Button->SetStyleName("Tool");
			Button->SetContent(MNew<MImage>({.Brush = EditorIcon(EEditorIcon::Reset)}),
				{.Padding = {5, 5, 5, 5}, .Horizontal = EMonaAlign::Center, .Vertical = EMonaAlign::Center});
			return Button;
		}
	}

	auto FPropertyEditorFactory::Create(const FDetailPropertyBinding& Row, const std::string& Axis, std::shared_ptr<MButton>& Reset) const
		-> FPropertyValueWidget
	{
		FPropertyValueWidget Result;
		Result.Control = std::visit([&]<typename T>(const std::shared_ptr<T>& Binding) -> std::shared_ptr<MWidget> {
			if constexpr (std::is_same_v<T, FCollectionPropertyEdit>)
			{
				Result.bWholeRow = true;
				return MakeCollection(Binding, Row.Label);
			}
			else
			{
				auto Initial = Binding->ReadState();
				// The read resolved the path. Presentation also needs a supported writer,
				// while submission rechecks permissions against the live target.
				if (!Initial.IsAvailable() || Context.bReadOnly || EditState != EPropertyEditState::Editable
					|| !SupportsPropertyEditing(Binding->GetLeaf()))
				{
					auto Label = MNew<MEllipsisLabel>({.Text = "", .Role = "Caption"});
					const bool Disabled = !Context.bReadOnly && EditState == EPropertyEditState::ConditionDisabled;
					Rows.Observe(Binding, std::move(Initial), [Label, Binding, Disabled, Prefix = Axis.empty() ? "" : Axis + "  "](const auto& State) {
						if (!State.IsAvailable()) return Label->SetText(Prefix + "unavailable");
						Label->SetText(Prefix + ReadOnlyText(*Binding, State) + (Disabled ? " (condition not met)" : " (read only)"));
					});
					return Label;
				}

				const auto Handle = Axis.empty() ? Binding->GetHandle() : Row.StructHandle;
				if (!Reset && Handle)
					Reset = MakeReset(Context, Handle, Axis.empty() ? Row.Label : ParentGroup->Label + " (all axes)");
				const TEditor<T> Editor{Binding, std::move(Initial), {Reset, Handle}};
				if constexpr (std::is_same_v<T, FNumericPropertyEdit>) return MakeNumeric(Editor, Axis);
				else if constexpr (std::is_same_v<T, FColorPropertyEdit>) return MakeColor(Editor);
				else if constexpr (std::is_same_v<T, FBoolPropertyEdit>) return MakeBool(Editor);
				else if constexpr (std::is_same_v<T, FEnumPropertyEdit>) return MakeEnum(Editor);
				else if constexpr (std::is_same_v<T, FObjectPropertyEdit>) return MakeObject(Editor);
				else return MakeText(Editor);
			}
		}, Row.Binding);
		return Result;
	}
}
