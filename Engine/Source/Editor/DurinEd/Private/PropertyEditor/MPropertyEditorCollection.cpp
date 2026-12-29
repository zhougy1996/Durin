#include "PropertyEditor/PropertyEditorFactory.h"

namespace Durin::PropertyEditor
{
	auto FPropertyEditorFactory::MakeCollection(const std::shared_ptr<FCollectionPropertyEdit>& Binding, const std::string& Label) const
		-> std::shared_ptr<MWidget>
	{
		using Action = FCollectionPropertyEdit::EAction;
		const auto Value = Binding->Read();
		const auto Index = Binding->GetIndex();
		auto Caption = Label;
		if (!Index && Value)
			Caption += Value->IsMixed() ? std::format(" ({}-{}, mixed)", Value->Minimum, Value->Maximum)
				: std::format(" ({})", Value->Minimum);
		auto Line = std::make_shared<MVerticalBox>();
		Line->AddChild(std::make_shared<MEllipsisLabel>(Caption));
		Rows.Bind(Binding->GetHandle(), [Binding, Value](bool) { return Binding->Read() == Value; });
		if (!Value || Context.bReadOnly || !Binding->IsEditable()) return Line;

		auto Buttons = std::make_shared<MGridPanel>();
		Line->AddChild(Buttons);
		int32 Count = 0;
		auto Button = [&, Apply = Submit(Binding)](const char* Text, Action Operation) {
			auto Control = MNew<MButton>({.Caption = Text, .OnClick = [Apply, Operation] { Apply(Operation); }});
			Control->SetName(FName(std::string(Binding->IsMap() ? "Map" : "Array") + Text));
			Buttons->SetColumnFill(Count % 2, 1);
			Buttons->AddChild(Control, {Count % 2, Count / 2}, {.Padding = {2, 1, 2, 1}});
			++Count;
		};
		if (!Index)
		{
			Button("Add", Action::Add);
			if (!Binding->IsMap() && Value->Maximum) Button("Clear", Action::Clear);
		}
		else if (Binding->IsMap()) Button("Remove", Action::Remove);
		else
		{
			Button("Insert", Action::Insert);
			if (*Index > 0) Button("Up", Action::Up);
			if (*Index + 1 < Value->Minimum) Button("Down", Action::Down);
			Button("Remove", Action::Remove);
		}
		return Line;
	}
}
