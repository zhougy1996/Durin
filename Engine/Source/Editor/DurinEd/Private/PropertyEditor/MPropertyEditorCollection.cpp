#include "PropertyEditor/PropertyEditorFactory.h"
#include "PropertyEditor/DetailRowLayout.h"
#include "Widgets/MButton.h"
#include "Widgets/MLabel.h"
#include "Widgets/SMenuAnchor.h"

namespace Durin::PropertyEditor
{
	using Action = FCollectionPropertyEdit::EAction;

	auto FPropertyEditorFactory::MakeArrayRow(const std::shared_ptr<FCollectionPropertyEdit>& Binding,
		TAttribute<std::string> Label, const std::shared_ptr<MWidget>& Value) const -> std::shared_ptr<MWidget>
	{
		auto Line = MNew<MHorizontalBox>({});
		Line->AddSlot({.Content = MNew<MEllipsisLabel>({.Text = Label, .Role = "SecondaryText"}),
			.Placement = {.Limits = {32, 72}}, .Layout = {.Padding = {DetailContentInset, 0, 4, 0}, .Vertical = EMonaAlign::Center}});
		const bool ShowActions = Binding && !Context.bReadOnly && Binding->IsEditable();
		Line->AddSlot({.Content = Value ? Value : MNew<MSizeBox>({}), .Placement = FMonaBoxSize::Fill(),
			.Layout = {.Padding = {0, 1, ShowActions ? 0.f : DetailContentInset, 1}}});
		if (!ShowActions) return Line;

		const auto Index = *Binding->GetIndex();
		FMenuEntries Items;
		auto Add = [&, Apply = Submit(Binding)](const char* Text, Action Operation) {
			Items.push_back({Text, {.Execute = [Apply, Operation] { Apply(Operation); }}});
		};
		Add("Insert", Action::Insert);
		if (Index > 0) Add("Move Up", Action::Up);
		if (Index + 1 < Binding->Read()->Minimum) Add("Move Down", Action::Down);
		Add("Remove", Action::Remove);
		auto Actions = MNew<SMenuAnchor>({.Caption = "…", .Entries = std::move(Items)});
		Actions->SetName("ArrayElementActions");
		Actions->SetToolTipText("Element actions " + Label.Get());
		Line->AddSlot({.Content = Actions, .Layout = {.Padding = {.Right = DetailContentInset}, .Vertical = EMonaAlign::Center}});
		return Line;
	}

	auto FPropertyEditorFactory::MakeCollection(const std::shared_ptr<FCollectionPropertyEdit>& Binding, const std::string& Label) const
		-> std::shared_ptr<MWidget>
	{
		const auto Value = Binding->Read();
		const auto Index = Binding->GetIndex();
		Rows.Bind(Binding->GetHandle(), [Binding, Value](bool) { return Binding->Read() == Value; });
		if (Index && !Binding->IsMap()) return MakeArrayRow(Binding, Label, nullptr);

		auto Actions = MNew<MHorizontalBox>({});
		if (!Value || Context.bReadOnly || !Binding->IsEditable()) return Actions;
		const auto Apply = Submit(Binding);
		if (Index)
		{
			FMenuEntries Items;
			Items.push_back({"Remove", {.Execute = [Apply] { Apply(Action::Remove); }}});
			auto Menu = MNew<SMenuAnchor>({.Caption = "…", .Entries = std::move(Items)});
			Menu->SetName("MapEntryActions");
			Menu->SetToolTipText("Entry actions " + Label);
			return Menu;
		}

		auto Add = MNew<MButton>({.Caption = "+", .OnClick = [Apply] { Apply(Action::Add); }});
		Add->SetName(Binding->IsMap() ? "MapAdd" : "ArrayAdd");
		Add->SetStyleName("Tool");
		Add->SetToolTipText(Binding->IsMap() ? "Add entry" : "Add element");
		Actions->AddSlot({.Content = Add});
		if (Binding->IsMap()) return Actions;

		FMenuEntries Items;
		Items.push_back({"Clear All", {.Execute = [Apply] { Apply(Action::Clear); }}});
		auto More = MNew<SMenuAnchor>({.Caption = "…", .Entries = std::move(Items)});
		More->SetName("ArrayActions");
		More->SetToolTipText("Array actions");
		// Keep Add under the pointer when the first element appears.
		if (!Value->Maximum) More->SetVisibility(EMonaVisibility::Hidden);
		Actions->AddSlot({.Content = More});
		return Actions;
	}
}
