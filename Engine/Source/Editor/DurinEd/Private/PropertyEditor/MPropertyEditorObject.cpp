#include "PropertyEditor/PropertyEditorFactory.h"
#include "PropertyEditor/MObjectReference.h"
#include "DObject/DurinPropertyTypes.h"
#include "Engine/Actor.h"

namespace Durin::PropertyEditor
{
	auto FPropertyEditorFactory::MakeObject(const TEditor<FObjectPropertyEdit>& Editor) const -> std::shared_ptr<MWidget>
	{
		auto Actions = Context.ReferenceActions;
		if (Actions.LockDetails)
			Actions.LockDetails = [Current = Context.IsCurrent, Lock = Actions.LockDetails] {
				if (Current()) Lock();
			};
		auto Load = [Binding = Editor.Binding, Current = Context.IsCurrent, Report = Context.ReportError] {
			if (!Current()) return;
			std::string Error;
			if (!Binding->Load(Error)) Report(std::move(Error));
		};
		auto Control = MNew<MObjectReference>({.Required = Editor.Binding->GetLeaf()->GetReferencedClass(), .Initial = Editor.Initial.Value,
			.Assign = Submit(Editor.Binding), .Load = std::move(Load),
			.Error = Context.ReportError, .ContextActor = ContextActor,
			.IsCurrent = Context.IsCurrent, .Actions = std::move(Actions)});
		Editor.Observe(Rows, [Control](const auto& State) {
			Control->Display(State.Value);
		});
		return Control;
	}
}
