#include "PropertyEditor/MObjectReference.h"

#include "DObject/StrongObjectPtr.h"
#include "Widgets/MControls.h"

namespace Durin::PropertyEditor
{
	auto MObjectReference::Create(std::string Label, const DClass* Required, const FReferenceDisplay& Initial,
		FAssign Assign, std::function<void()> OnLoad, std::function<void(std::string)> Error) -> std::shared_ptr<MObjectReference>
	{
		auto Row = std::make_shared<MObjectReference>();
		Row->Config.RequiredClass = Required;
		Row->Config.MaxSearchResults = 64;
		Row->Assign = std::move(Assign);
		Row->Error = std::move(Error);
		Row->AddChild(std::make_shared<MLabel>(std::move(Label)));
		auto Line = std::make_shared<MHorizontalBox>();
		const auto Weak = std::weak_ptr(Row);
		if (std::holds_alternative<FWeakObjectPtr>(Initial.Value))
		{
			Row->WeakLabel = std::make_shared<MLabel>(Initial.Label);
			Line->AddChild(Row->WeakLabel, FMonaBoxSize::Fill());
		}
		else
		{
			Row->Value = MButton::Create("", [Weak] {
				if (auto Self = Weak.lock()) Self->Toggle();
			});
			Line->AddChild(Row->Value, FMonaBoxSize::Fill());
			if (std::holds_alternative<FSoftObjectPath>(Initial.Value))
			{
				Row->Config.AssignmentMode = EAssetAssignmentMode::AssetPath;
				Row->Load = MButton::Create("Load", [Weak, OnLoad = std::move(OnLoad)] {
					// Loading disables this button. Keep keyboard navigation on this row.
					if (auto Self = Weak.lock(); Self && Self->Load->HasFocus()) Self->Value->RequestFocus();
					OnLoad();
				});
				Line->AddChild(Row->Load);
			}
		}
		const auto Empty = std::visit([](const auto& Ref) -> FReferenceValue {
			return std::decay_t<decltype(Ref)>{};
		}, Initial.Value);
		Row->Clear = MButton::Create("Clear", [Weak, Empty] {
			if (auto Self = Weak.lock())
			{
				if (Self->Value && Self->Clear->HasFocus()) Self->Value->RequestFocus();
				Self->Assign(Empty);
			}
		});
		Line->AddChild(Row->Clear);
		Row->AddChild(Line);
		Row->Display(Initial);
		return Row;
	}

	auto MObjectReference::Display(const FReferenceDisplay& State) -> void
	{
		if (WeakLabel) WeakLabel->SetText(State.Label);
		if (Value) Value->SetText(State.Label);
		if (Load) Load->SetEnabled(State.bCanLoad);
		Clear->SetEnabled(State.bCanClear);
	}

	auto MObjectReference::Refresh() -> void
	{
		if (!Search) return;
		const auto Text = Input->IsEditingText() ? Input->GetDraft() : std::string_view(Input->GetText());
		if (!Search->Update(Config, Text)) return;
		if (Choices) RemoveChild(Choices);
		std::vector<std::string> Labels;
		for (const auto& Path : Search->Matches()) Labels.push_back(Path.ToString());
		auto Weak = weak_from_this();
		Choices = MComboBox::Create("Assets", std::move(Labels), [Weak, Revision = ++ListRevision](size_t Index) {
			auto Self = std::static_pointer_cast<MObjectReference>(Weak.lock());
			if (!Self || !Self->Search || Revision != Self->ListRevision || Index >= Self->Search->Matches().size()) return;
			const auto Path = Self->Search->Matches()[Index];
			if (Self->Config.AssignmentMode == EAssetAssignmentMode::AssetPath)
				Self->Assign(FSoftObjectPath(Path));
			else
			{
				std::string Message;
				TStrongObjectPtr<DObject> Object(AssetPicker::LoadSelection(Path, Self->Config, Message));
				if (!Object) return Self->Error(std::move(Message));
				Self->Assign(FObjectKey(Object.Get()));
			}
			if (Self->Search) Self->Toggle();
		});
		Choices->SetSelection({}, Search->Matches().empty() ? "No matches" :
			Search->IsTruncated() ? "First 64 matches" : "Choose asset");
		AddChild(Choices);
	}

	auto MObjectReference::Toggle() -> void
	{
		if (Search)
		{
			Search.reset();
			RemoveChild(Input);
			if (Choices) RemoveChild(Choices);
			Input.reset();
			Choices.reset();
			Value->RequestFocus();
			return;
		}
		Search = AssetPicker::CreateSearch();
		Input = std::make_shared<MEditableText>("", MEditableText::FCommit{});
		AddChild(Input);
	}
}
