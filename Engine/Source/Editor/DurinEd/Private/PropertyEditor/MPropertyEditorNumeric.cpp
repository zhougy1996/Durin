#include "PropertyEditor/PropertyEditorFactory.h"
#include "PropertyEditor/MonaDetailsView.h"
#include "Widgets/MNumericDrag.h"

namespace Durin
{
	auto MakeMonaNumber(std::string_view Label, const PropertyEditor::FNumericPropertyEdit& Binding) -> FMonaNumber
	{
		const auto Params = Binding.GetParameters();
		return {.Minimum = Params.Minimum, .Maximum = Params.Maximum, .Step = Params.Step, .Precision = Params.Precision,
			.Caption = std::string(Label), .Units = std::string(Params.Units),
			.bInteger = Binding.IsInteger(), .AllowSpin = Params.AllowSpin,
			.SliderMinimum = Params.SliderMinimum, .SliderMaximum = Params.SliderMaximum};
	}
}

namespace Durin::PropertyEditor
{
	auto FPropertyEditorFactory::MakeNumeric(const TEditor<FNumericPropertyEdit>& Editor, const std::string& Axis) const
		-> std::shared_ptr<MWidget>
	{
		const auto State = Editor.Observe(Rows);
		auto Control = MNew<MNumericDrag>({.Value = Editor.Initial.Value, .Format = MakeMonaNumber(Axis, *Editor.Binding),
			.OnEdit = [Edit = EditNumber, Binding = Editor.Binding](EMonaEdit Phase, FNumericValue Next) {
				return Edit(Binding, Phase, Next);
			}});
		Control->SetOptionalNumber(TAttribute<std::optional<FNumericValue>>::CreateLambda([State] { return State->Common(); }),
			Axis.empty() ? "Multiple Values" : "Mixed");
		return Control;
	}
}
