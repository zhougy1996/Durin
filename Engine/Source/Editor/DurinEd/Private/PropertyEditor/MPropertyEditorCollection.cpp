#include "PropertyEditor/PropertyEditorFactory.h"

namespace Durin::PropertyEditor
{
	using Action = FCollectionPropertyEdit::EAction;

	auto FPropertyEditorFactory::MakeArrayRow(const std::shared_ptr<FCollectionPropertyEdit>& Binding,
		const std::string& Label, const std::shared_ptr<MWidget>& Value) const -> std::shared_ptr<MWidget>
	{
		auto Line = std::make_shared<MHorizontalBox>();
		Line->AddChild(std::make_shared<MEllipsisLabel>(Label, &FMonaStyles::SecondaryText),
			{.Limits = {32, 72}}, {.Padding = {12, 0, 4, 0}, .Vertical = EMonaAlign::Center});
		Line->AddChild(Value ? Value : std::make_shared<MSizeBox>(), FMonaBoxSize::Fill(), {.Padding = {0, 1, 0, 1}});
		if (Context.bReadOnly || !Binding->IsEditable()) return Line;

		const auto Index = *Binding->GetIndex();
		FMonaMenu Items;
		auto Add = [&, Apply = Submit(Binding)](const char* Text, Action Operation) {
			Items.push_back({Text, {.Execute = [Apply, Operation] { Apply(Operation); }}});
		};
		Add("Insert", Action::Insert);
		if (Index > 0) Add("Move Up", Action::Up);
		if (Index + 1 < Binding->Read()->Minimum) Add("Move Down", Action::Down);
		Add("Remove", Action::Remove);
		auto Actions = MMenuAnchor::CreateMenu("…", std::move(Items));
		Actions->SetName("ArrayElementActions");
		Actions->SetToolTipText("Element actions " + Label);
		Line->AddChild(Actions, {}, {.Vertical = EMonaAlign::Center});
		return Line;
	}

	auto FPropertyEditorFactory::MakeCollection(const std::shared_ptr<FCollectionPropertyEdit>& Binding, const std::string& Label) const
		-> std::shared_ptr<MWidget>
	{
		const auto Value = Binding->Read();
		const auto Index = Binding->GetIndex();
		Rows.Bind(Binding->GetHandle(), [Binding, Value](bool) { return Binding->Read() == Value; });
		if (Index && !Binding->IsMap()) return MakeArrayRow(Binding, Label, nullptr);

		if (!bArrayHeader)
		{
			auto Line = std::make_shared<MVerticalBox>();
			auto Caption = Label;
			if (!Index && Value)
				Caption += Value->IsMixed() ? std::format(" ({}-{}, mixed)", Value->Minimum, Value->Maximum)
					: std::format(" ({})", Value->Minimum);
			Line->AddChild(std::make_shared<MEllipsisLabel>(Caption));
			if (Value && !Context.bReadOnly && Binding->IsEditable())
			{
				auto Button = MNew<MButton>({.Caption = Index ? "Remove" : "Add",
					.OnClick = [Apply = Submit(Binding), Index] { Apply(Index ? Action::Remove : Action::Add); }});
				Button->SetName(Index ? "MapRemove" : "MapAdd");
				Line->AddChild(Button, {}, {.Padding = {2, 1, 2, 1}});
			}
			return Line;
		}

		auto Actions = std::make_shared<MHorizontalBox>();
		if (!Value || Context.bReadOnly || !Binding->IsEditable()) return Actions;
		const auto Apply = Submit(Binding);
		auto Add = MNew<MButton>({.Caption = "+", .OnClick = [Apply] { Apply(Action::Add); }});
		Add->SetName("ArrayAdd");
		Add->SetStyleRole(&FMonaStyles::Tool);
		Add->SetToolTipText("Add element");
		Actions->AddChild(Add);

		FMonaMenu Items;
		Items.push_back({"Clear All", {.Execute = [Apply] { Apply(Action::Clear); }}});
		auto More = MMenuAnchor::CreateMenu("…", std::move(Items));
		More->SetName("ArrayActions");
		More->SetToolTipText("Array actions");
		// Keep Add under the pointer when the first element appears.
		if (!Value->Maximum) More->SetVisibility(EMonaVisibility::Hidden);
		Actions->AddChild(More);
		return Actions;
	}
}
