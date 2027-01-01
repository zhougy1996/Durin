#include "PropertyEditor/PropertyEditorFactory.h"
#include "DObject/Property.h"
#include "Widgets/MColorPicker.h"
#include "Widgets/MNumericDrag.h"

namespace Durin::PropertyEditor
{
	auto FColorPropertyEdit::ShowAlpha() const -> bool
	{
		return GetLeaf()->GetMetaData("HideAlpha") != "true";
	}

	auto FPropertyEditorFactory::MakeColor(const TEditor<FColorPropertyEdit>& Editor) const -> std::shared_ptr<MWidget>
	{
		const auto Handle = Editor.Binding->GetHandle();
		const bool Alpha = Editor.Binding->ShowAlpha();
		auto Picker = MNew<MColorPicker>({.Color = Editor.Initial.Value, .ShowAlpha = Alpha,
			.OnEdit = [Handle, Prepare = Context.PrepareWrite, Current = Context.IsCurrent, Report = Context.ReportError,
				Active = false](EMonaEdit Phase, FLinearColor Next) mutable {
				if (Phase == EMonaEdit::Preview)
				{
					if (!(Active ? Current() : Prepare())) return false;
					if (Handle->SetValue(Next, EPropertyValueSetFlags::InteractiveChange) == FPropertyAccess::Success)
					{
						Active = true;
						return true;
					}
				}
				else
				{
					if (!std::exchange(Active, false)) return true;
					const bool Commit = Phase == EMonaEdit::Commit && Current();
					if (Commit ? Handle->CommitInteractiveChange() : Handle->CancelInteractiveChange())
						return true;
				}
				Report(Handle->GetLastError());
				return false;
			}});
		Picker->SetName("DetailsColor");
		Editor.Observe(Rows, [Picker](const auto& State) { Picker->SetColor(State.Value); });
		return Picker;
	}
}
