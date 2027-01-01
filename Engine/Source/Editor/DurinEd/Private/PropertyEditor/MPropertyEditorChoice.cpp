#include "PropertyEditor/PropertyEditorFactory.h"
#include "Widgets/MCheckBox.h"
#include "Widgets/MComboBox.h"

namespace Durin::PropertyEditor
{
	auto FPropertyEditorFactory::MakeBool(const TEditor<FBoolPropertyEdit>& Editor) const -> std::shared_ptr<MWidget>
	{
		const auto State = Editor.Observe(Rows);
		return MNew<MCheckBox>({.Caption = "", .IsChecked = TAttribute<std::optional<bool>>::CreateLambda([State] { return State->Common(); }),
			.OnChanged = Submit(Editor.Binding)});
	}

	auto FPropertyEditorFactory::MakeEnum(const TEditor<FEnumPropertyEdit>& Editor) const -> std::shared_ptr<MWidget>
	{
		// Resolve labels and unknown values only when the property changes.
		struct FChoice
		{
			std::optional<size_t> Index;
			std::string Fallback;
		};
		auto Choice = std::make_shared<FChoice>();
		Editor.Observe(Rows, [Binding = Editor.Binding, Choice](const auto& State) {
			Choice->Index = State.IsMixed() ? std::nullopt : Binding->IndexOf(State.Value);
			if (!Choice->Index) Choice->Fallback = State.IsMixed() ? "Multiple Values" : Binding->Display(State.Value);
		});
		std::vector<std::string> Labels;
		for (const auto& Option : Editor.Binding->GetOptions()) Labels.push_back(Option.Label);
		return MNew<MComboBox>(MComboBox::FArguments{}.Options(std::move(Labels))
			.Selection_Lambda([Choice] { return Choice->Index; })
			.FallbackText_Lambda([Choice] { return Choice->Fallback; })
			.OnSelect([Apply = Submit(Editor.Binding), Binding = Editor.Binding](size_t Index) {
				Apply(Binding->GetOptions()[Index].Value);
			}));
	}
}
