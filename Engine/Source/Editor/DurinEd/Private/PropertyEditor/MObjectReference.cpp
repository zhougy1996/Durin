#include "PropertyEditor/MObjectReference.h"

#include "PropertyEditor/ReferencePicker.h"
#include "Misc/Clipboard.h"
#include "Widgets/MControls.h"

namespace Durin::PropertyEditor
{
	auto MObjectReference::Create(std::string Label, const DClass* Required, const FReferenceDisplay& Initial,
		FAssign Assign, std::function<void()> OnLoad, std::function<void(std::string)> Error,
		TObjectKey<AActor> ContextActor, std::function<bool()> IsCurrent, FReferenceActions Actions,
		FReferenceAssetFilter Filter) -> std::shared_ptr<MObjectReference>
	{
		auto Row = std::make_shared<MObjectReference>();
		Row->Required = Required;
		Row->Filter = std::move(Filter);
		Row->ContextActor = ContextActor;
		Row->IsCurrent = std::move(IsCurrent);
		if (!Actions.Copy) Actions.Copy = Clipboard::Copy;
		if (!Actions.Paste) Actions.Paste = Clipboard::Paste;
		Row->Actions = std::move(Actions);
		Row->Assign = std::move(Assign);
		Row->Error = std::move(Error);
		if (!Label.empty()) Row->AddChild(std::make_shared<MEllipsisLabel>(std::move(Label)));
		auto Line = std::make_shared<MHorizontalBox>();
		const auto Weak = std::weak_ptr(Row);
		Row->Value = MNew<MButton>({.Caption = Initial.Label, .OnClick = [Weak] {
			if (auto Self = Weak.lock()) Self->Toggle();
		}});
		Row->AddChild(Row->Value);
		if (OnLoad && std::holds_alternative<FSoftObjectPath>(Initial.Value))
		{
			Row->Load = MNew<MButton>({.Caption = "Load", .OnClick = [Weak, OnLoad = std::move(OnLoad)] {
				if (auto Self = Weak.lock(); Self && Self->Load->HasFocus()) Self->Value->RequestFocus();
				OnLoad();
			}});
			Line->AddChild(Row->Load, FMonaBoxSize::Fill());
		}
		Row->Empty = std::visit([](const auto& Ref) -> FReferenceValue {
			return std::decay_t<decltype(Ref)>{};
		}, Initial.Value);
		Row->Clear = MNew<MButton>({.Caption = "Clear", .OnClick = [Weak] {
			if (auto Self = Weak.lock())
			{
				if (Self->IsCurrent && !Self->IsCurrent()) return;
				if (Self->Clear->HasFocus()) Self->Value->RequestFocus();
				FReferenceAssignment Request{Self->Assign};
				FReferencePicker Picker(Self->Required, Self->Empty, Self->ContextActor, Self->Filter);
				if (Picker.Clear(Request) && Self->Search) Self->Toggle();
				if (!Request.Error.empty()) Self->Error(std::move(Request.Error));
			}
		}});
		Line->AddChild(Row->Clear, FMonaBoxSize::Fill());
		std::vector<std::string> Options{"Use Selected", "Browse to Target", "Copy Reference", "Paste Reference"};
		if (Row->Actions.LockDetails) Options.push_back("Lock Details");
		Row->Menu = MNew<MComboBox>(MComboBox::FArguments{}.Options(std::move(Options))
			.FallbackText("...")
			.OnSelect([Weak](size_t Index) {
				if (auto Self = Weak.lock()) Self->Execute(static_cast<EReferenceAction>(Index));
			}));
		Row->Menu->SetName("ReferenceActions");
		Line->AddChild(Row->Menu, FMonaBoxSize::Fill());
		Row->AddChild(Line);
		Row->Display(Initial);
		return Row;
	}

	auto MObjectReference::Display(const FReferenceDisplay& State) -> void
	{
		Current = State.Value;
		Value->SetText(State.Label);
		Value->SetToolTipText(State.Label);
		if (Load) Load->SetEnabled(State.bCanLoad);
		Clear->SetEnabled(State.bCanClear);
	}

	auto MObjectReference::UpdateChoices(std::string_view Text) -> void
	{
		if (!Search || !Search->Update(Text)) return;
		const bool RestoreFocus = Choices && Choices->HasFocus();
		if (Choices) RemoveChild(Choices);
		auto Labels = Search->Labels();
		const bool Actors = Search->IsActorPicker();
		const auto Prompt = Labels.empty() ? "No matches" : Search->IsTruncated() ? "First 64 matches"
			: Actors ? "Choose actor" : "Choose asset";
		auto Weak = weak_from_this();
		Choices = MNew<MComboBox>(MComboBox::FArguments{}.Caption(Actors ? "Actors" : "Assets").Options(std::move(Labels))
			.FallbackText(Prompt)
			.OnSelect([Weak, Revision = ++ListRevision](size_t Index) {
				auto Self = std::static_pointer_cast<MObjectReference>(Weak.lock());
				if (!Self || !Self->Search || Revision != Self->ListRevision || (Self->IsCurrent && !Self->IsCurrent())) return;
				const auto Picker = Self->Search;
				FReferenceAssignment Request{Self->Assign};
				const bool Applied = Picker->Choose(Index, Request);
				if (Self->Search != Picker || Revision != Self->ListRevision) return;
				if (Applied) Self->Toggle();
				else if (!Request.Error.empty()) Self->Error(std::move(Request.Error));
			}));
		AddChild(Choices);
		if (RestoreFocus) Choices->RequestFocus();
	}

	auto MObjectReference::Execute(EReferenceAction Action) -> void
	{
		if (IsCurrent && !IsCurrent()) return;
		if (Action == EReferenceAction::Lock)
		{
			if (Actions.LockDetails) Actions.LockDetails();
			return;
		}
		FReferenceAssignment Request{Assign};
		FReferencePicker Picker(Required, Empty, ContextActor, Filter);
		if (!Picker.Execute(Action, Actions, Current, Request) && !Request.Error.empty()) Error(std::move(Request.Error));
	}

	auto MObjectReference::OnDragOver(const FMonaDragDropEvent& Event) -> bool
	{
		return (!IsCurrent || IsCurrent()) && FReferencePicker(Required, Empty, ContextActor, Filter).Drop(Event, nullptr);
	}

	auto MObjectReference::OnDrop(const FMonaDragDropEvent& Event) -> bool
	{
		if (IsCurrent && !IsCurrent()) return false;
		FReferenceAssignment Request{Assign};
		const bool Applied = FReferencePicker(Required, Empty, ContextActor, Filter).Drop(Event, &Request);
		if (Applied && Search) Toggle();
		if (!Request.Error.empty()) Error(std::move(Request.Error));
		return Applied;
	}

	auto MObjectReference::OnInput(const FMonaInput& Event) -> FMonaReply
	{
		if (Event.Type == EMonaInput::KeyDown && Event.Has(EKeyModFlags::Control | EKeyModFlags::Super)
			&& (Event.Key == EKey::C || Event.Key == EKey::V) && !Search && !Menu->IsOpen())
		{
			if (!Event.bRepeat) Execute(Event.Key == EKey::C ? EReferenceAction::Copy : EReferenceAction::Paste);
			return {.bHandled = true};
		}
		if (!Search || !Event.IsCancel()) return {};
		Toggle();
		return {.bHandled = true};
	}

	auto MObjectReference::Toggle() -> void
	{
		if (Search)
		{
			SearchRevision.Assign(*this, uint64{});
			Search.reset();
			RemoveChild(Input);
			if (Choices) RemoveChild(Choices);
			Input.reset();
			Choices.reset();
			Menu->SetCollapsed(false);
			Value->RequestFocus();
			return;
		}
		auto Revision = std::make_shared<uint64>(1);
		auto Changed = [Revision] { ++*Revision; };
		Search = std::make_shared<FReferencePicker>(Required, Empty, ContextActor, Filter, Changed);
		Menu->SetCollapsed(true);
		Input = std::make_shared<MEditableText>("", MEditableText::FCommit{});
		Input->SetOnTextChanged([Changed](std::string_view) { Changed(); });
		AddChild(Input);
		SearchRevision.Assign(*this, TAttribute<uint64>::CreateLambda([Revision] { return *Revision; }),
			[this](uint64) { UpdateChoices(Input->GetCurrentText()); });
	}
}
