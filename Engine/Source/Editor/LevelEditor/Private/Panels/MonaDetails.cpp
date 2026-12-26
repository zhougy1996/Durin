#include "Panels/MonaDetails.h"
#include "PropertyEditor/MObjectReference.h"

#include "Components/SceneComponent.h"
#include "DObject/Class.h"
#include "DObject/Property.h"
#include "Engine/Actor.h"
#include "LevelEditorSelectionSet.h"
#include "DObject/ObjectDelegates.h"
#include "DObject/PropertyChange.h"
#include "Editor/EditorHistoryCommands.h"
#include "ILevelEditor.h"
#include "Panels/DetailsPanelTargeting.h"
#include "Mona.h"
#include "Panels/MonaPanelWindow.h"
#include "Transactions/Transactor.h"

namespace Durin::LevelEditor
{
	namespace
	{
		class MDetailsGroup final : public MVerticalBox
		{
		public:
			auto Initialize(const FDetailGroup& Group, bool Expanded, std::function<void(bool)> Save) -> void
			{
				Label = Group.Label;
				if (Save)
				{
					Button = MButton::Create("", [Weak = weak_from_this(), Save = std::move(Save)] {
						if (auto Self = std::static_pointer_cast<MDetailsGroup>(Weak.lock()))
						{
							const bool Open = Self->Body->IsCollapsed();
							Self->Expand(Open);
							Save(Open);
						}
					});
					Button->SetName("DetailsGroup");
					AddChild(Button);
					Expand(Expanded);
				}
				else AddChild(std::make_shared<MLabel>(Label, &FMonaStyles::Caption));
				AddChild(Body, {}, {.Padding = {8, 0, 0, 0}});
			}
			std::shared_ptr<MVerticalBox> Body = std::make_shared<MVerticalBox>();

		private:
			auto Expand(bool Open) -> void
			{
				Body->SetCollapsed(!Open);
				Button->SetText((Open ? "-  " : "+  ") + Label);
			}
			std::string Label;
			std::shared_ptr<MButton> Button;
		};

		class MDetailsRows final : public MScrollBox
		{
		public:
			std::vector<std::shared_ptr<PropertyEditor::MObjectReference>> References;
			std::vector<std::shared_ptr<MWidget>> Controls;
			std::vector<std::function<bool()>> CustomRefresh;
			std::vector<std::pair<std::shared_ptr<MButton>, FMonaUICommand>> HistoryButtons;
			auto HasCapturedRow() const -> bool
			{
				return std::ranges::any_of(Controls, [](const auto& Row) { return Row->HasCapture(); });
			}
		};
	}

	class FMonaDetails::MDetailsForm final : public MVerticalBox
	{
	public:
		explicit MDetailsForm(const FEditorHistoryCommands& Commands) : History(Commands.Actions) {}
		auto DisableHistory() -> void { History.reset(); }
		std::shared_ptr<MEditableText> Search;
		std::shared_ptr<MDetailsRows> Results;

	private:
		auto GetCommandList() const -> std::shared_ptr<const FMonaUICommandList> override
		{
			return Results && Results->HasCapturedRow() ? nullptr : History.lock();
		}

		std::weak_ptr<const FMonaUICommandList> History;
	};

	FMonaDetails::~FMonaDetails() { Close(); }

	auto FMonaDetails::CreateStyleSet() -> std::shared_ptr<const FMonaStyleSet>
	{
		FMonaStyles Styles;
		Styles.Heading.Text.FontSize = 21;
		Styles.Heading.Padding = 14;
		Styles.Caption.Text.Foreground = 0xffe6c087;
		Styles.Caption.Padding = 12;
		return FMonaStyleSet::Create(std::move(Styles));
	}

	auto FMonaDetails::Open(DTransactor& History, std::function<bool()> Activate) -> void
	{
		if (auto Existing = Window.lock(); Existing && Existing->IsRetainedSurface())
		{
			if (Existing->IsMinimized()) Existing->RestoreWindow();
			Existing->GetNativeWindow()->Focus();
			return;
		}
		Close();
		auto Panel = CreateMonaPanelWindow("Mona Details", {380, 480}, std::move(Activate));
		if (!Panel)
		{
			Editor.ReportEditError("Could not create the Mona Details surface.");
			return;
		}
		Mona::FMonaApplication::Get().SetSurfaceStyleSet(Panel, CreateStyleSet());
		Attach(Panel, History);
	}

	auto FMonaDetails::Attach(const std::shared_ptr<MWindow>& Panel, DTransactor& History) -> void
	{
		if (!Panel || Body || !Panel->IsRetainedSurface()) return;
		if (!Panel->SetContent(Content(History))) return Close();
		Window = Panel;
		const auto Weak = weak_from_this();
		Panel->SetCloseRequestHandler([Weak] {
			if (auto Self = Weak.lock(); Self && Self->Settle(false)) Self->Close();
		});
	}

	auto FMonaDetails::Focus() -> void
	{
		if (Form && Form->Search) Form->Search->RequestFocus();
	}

	auto FMonaDetails::Content(DTransactor& History) -> std::shared_ptr<MWidget>
	{
		if (Body) return Body;
		Body = std::make_shared<MSizeBox>();
		const auto Weak = weak_from_this();
		PropertyChanged = OnObjectPropertyChanged().AddLambda([Weak](DObject& Object, const auto& Event) {
			if (auto Self = Weak.lock()) Self->Rows.Invalidate(Object, Event);
		});
		Transactions = &History;
		auto Changed = [Weak](const FTransactionContext&, bool Success) {
			if (auto Self = Weak.lock(); Self && Success) Self->Rows.InvalidateAll();
		};
		Undo = History.OnUndo().AddLambda(Changed);
		Redo = History.OnRedo().AddLambda(Changed);
		return Body;
	}

	auto FMonaDetails::Close() -> void
	{
		Settle(false);
		if (PropertyChanged.IsValid()) OnObjectPropertyChanged().Remove(PropertyChanged);
		PropertyChanged.Reset();
		if (auto* History = Transactions.Get())
		{
			History->OnUndo().Remove(Undo);
			History->OnRedo().Remove(Redo);
		}
		Transactions.Reset();
		if (auto Panel = Window.lock(); Panel && Panel->IsRetainedSurface())
		{
			Panel->SetCloseRequestHandler({});
			if (Panel->GetNativeWindow()) Panel->RequestDestroyWindow();
			else Panel->SetContent(nullptr);
		}
		Window.reset();
		Body.reset();
		Selection = {};
		Locked.reset();
		OtherLayouts.clear();
		DetailsLayout.reset();
		Form.reset();
		Filter.clear();
		Expansion.clear();
		Components.clear();
		Rows.Clear();
		bRebuild = true;
		++Generation;
	}

	auto FMonaDetails::Selected() const -> DetailsPanelTargeting::FTarget
	{
		auto Target = DetailsPanelTargeting::ResolveTarget(Editor.GetSelectionSet(), Editor.IsReadOnly(), Locked ? &*Locked : nullptr);
		if (Target.bMultiple) Target.Component = {};
		return Target;
	}

	auto FMonaDetails::MatchesComponents() const -> bool
	{
		auto* Actor = Selection.Actor.ResolveObjectPtr();
		if (!Actor) return Selection.Actor.IsNull();
		if (Selection.bMultiple) return true;
		if (ActorLabel != Actor->GetActorLabel()) return false;
		size_t Index = 0;
		for (const auto& Entry : Actor->GetComponents())
		{
			auto* Component = Entry.Get();
			if (!DetailsPanelTargeting::IsLiveComponent(Component)) continue;
			if (Index == Components.size() || Components[Index].Key.ResolveObjectPtr() != Component
				|| Components[Index].Name != Component->GetFName()) return false;
			++Index;
		}
		return Index == Components.size();
	}

	auto FMonaDetails::ChooseComponent(size_t Index) -> void
	{
		const auto Previous = Selection;
		const auto Key = Index ? Components[Index - 1].Key : TObjectKey<DActorComponent>{};
		if (Selected() != Previous || !MatchesComponents() || !Settle(false)) return;
		const auto Version = Generation;
		if (!Prepare() || Generation != Version || Selected() != Previous) return;
		auto* Actor = Previous.Actor.ResolveObjectPtr();
		auto* Component = Key.ResolveObjectPtr();
		if (!Actor || (Index && (!Component || !DetailsPanelTargeting::ResolveSelectedComponent(Actor, Component)))) return;
		if (Locked) Locked->Component = Key;
		else if (auto* Set = Editor.GetMutableSelectionSet()) Set->SelectComponent(Component);
	}

	auto FMonaDetails::IsCurrent() const -> bool
	{
		return Body && Body->IsMounted() && DetailsLayout && Selection == Selected() && DetailsLayout->AreCustomizationsCurrent() && DetailsLayout->IsCacheValid()
			&& std::ranges::all_of(OtherLayouts, [](const auto& Other) { return Other->AreCustomizationsCurrent() && Other->IsCacheValid(); });
	}

	auto FMonaDetails::Settle(bool bCommit) -> bool
	{
		if (!Active) return true;
		auto Binding = std::exchange(Active, {});
		++Generation;
		bRebuild = true;
		std::string Error;
		if (Binding->Finish(bCommit && IsCurrent(), Error)) return true;
		Editor.ReportEditError(std::move(Error));
		return false;
	}

	auto FMonaDetails::Refresh() -> void
	{
		if (!Body || !Body->IsMounted()) return;
		if (Form && Form->Results)
			for (const auto& [Button, Command] : Form->Results->HistoryButtons)
				Button->SetEnabled(Commands.Actions->CanExecuteAction(Command));
		if (Locked && Selected().Actor.IsNull()) Locked.reset();
		// A key preview retires its value row. Rebuild after the gesture releases capture.
		const bool EditingKey = Active && Active->GetHandle() && Active->GetHandle()->IsMapKey();
		if (bRebuild || (DetailsLayout ? !IsCurrent() : Selection != Selected()) || !MatchesComponents()
			|| (!EditingKey && !Rows.RefreshVisibleOwners()))
		{
			if (!Settle(false)) return;
			Rows.Clear();
			Selection = Selected();
			bRebuild = false;
			Build();
			Body->SetContent(Form);
		}
		else if (const auto& Search = Form->Search)
		{
			const auto Query = Search->IsEditingText() ? Search->GetDraft() : std::string_view(Search->GetText());
			if (Query == Filter && !DetailsLayout->RefreshSearchData()
				&& std::ranges::none_of(OtherLayouts, [](const auto& Other) { return Other->RefreshSearchData(); })
				&& std::ranges::all_of(Form->Results->CustomRefresh, [](const auto& Refresh) { return Refresh(); }))
			{
				for (const auto& Reference : Form->Results->References) Reference->Refresh();
				return;
			}
			if (!Settle(false)) return;
			Filter = Query;
			ShowRows();
		}
	}

	auto FMonaDetails::Edit(const std::shared_ptr<FBinding>& Binding, EMonaEdit Phase, FNumericValue Value)
		-> std::optional<FNumericValue>
	{
		std::string Error;
		if (Phase == EMonaEdit::Begin)
		{
			if (Active || !IsCurrent() || !Prepare() || !IsCurrent() || (Binding->Read() != Value && !Binding->MixedSample())) return {};
			if (!Binding->Begin(Error))
			{
				Editor.ReportEditError(std::move(Error));
				return {};
			}
			Active = Binding;
			return Value;
		}
		else if (Active != Binding) return {};
		else if (Phase == EMonaEdit::Preview || Phase == EMonaEdit::PreviewText)
		{
			const bool Accepted = IsCurrent() && (Phase == EMonaEdit::PreviewText
				? Binding->Preview(Value, Error) : Binding->PreviewSlider(Value, Error));
			if (!Accepted || !IsCurrent() || Active != Binding)
			{
				Settle(false);
				if (!Error.empty()) Editor.ReportEditError(std::move(Error));
				return {};
			}
		}
		else
		{
			Active.reset();
			Binding->Finish(Phase == EMonaEdit::Commit && IsCurrent(), Error);
		}
		if (!Error.empty())
		{
			Editor.ReportEditError(std::move(Error));
			return {};
		}
		return Binding->Read();
	}

	auto MakeMonaNumber(std::string_view Label, const PropertyEditor::FNumericPropertyEdit& Binding) -> FMonaNumber
	{
		const auto Params = Binding.GetParameters();
		return {.Minimum = Params.Minimum, .Maximum = Params.Maximum, .Step = Params.Step, .Precision = Params.Precision,
			.Caption = std::string(Label), .Units = std::string(Params.Units),
			.bInteger = Binding.IsInteger(), .AllowSpin = Params.AllowSpin,
			.SliderMinimum = Params.SliderMinimum, .SliderMaximum = Params.SliderMaximum};
	}

	auto FMonaDetails::WidgetContext(DObject& Owner) -> FDetailWidgetContext
	{
		const auto Weak = weak_from_this();
		auto Current = [Weak, Version = Generation, Target = TWeakObjectPtr<DObject>(&Owner)] {
			auto Self = Weak.lock();
			return Self && Self->Generation == Version && Target.Get() && Self->IsCurrent();
		};
		return {
			.bReadOnly = Selection.bReadOnly,
			.IsCurrent = Current,
			.PrepareWrite = [Weak, Current] {
				auto Self = Weak.lock();
				return Self && !Self->Selection.bReadOnly && Current() && Self->Settle(true) && Current()
					&& Self->Prepare() && Current();
			},
			.ReportError = [Weak](std::string Error) {
				if (auto Self = Weak.lock()) Self->Editor.ReportEditError(std::move(Error));
			},
			.ReferenceActions = Actions
		};
	}

	auto FMonaDetails::MakeValueWidget(DObject& Owner, const PropertyEditor::FRetainedPropertyRow& Row,
		std::shared_ptr<MButton>& OutReset)
		-> std::shared_ptr<MWidget>
	{
		using namespace PropertyEditor;
		const auto Weak = weak_from_this();
		const auto Version = Generation;
		auto PrepareWrite = [Weak, Prepare = WidgetContext(Owner).PrepareWrite]() -> std::shared_ptr<FMonaDetails> {
			return Prepare() ? Weak.lock() : nullptr;
		};
		auto Submit = [PrepareWrite](const auto& Binding, auto Proposal) {
			auto Self = PrepareWrite();
			if (!Self) return false;
			std::string Error;
			if (Binding->Submit(Proposal, Error)) return true;
			Self->Editor.ReportEditError(std::move(Error));
			return false;
		};
		return std::visit([&]<typename T>(const std::shared_ptr<T>& Binding) -> std::shared_ptr<MWidget> {
			const auto Value = Binding->Read();
			if constexpr (std::is_same_v<T, FCollectionPropertyEdit>)
			{
				using Action = FCollectionPropertyEdit::EAction;
				auto Line = std::make_shared<MHorizontalBox>();
				const auto Index = Binding->GetIndex();
				auto Caption = Row.Label;
				if (!Index && Value)
					Caption += Value->IsMixed() ? std::format(" ({}-{}, mixed)", Value->Minimum, Value->Maximum)
						: std::format(" ({})", Value->Minimum);
				Line->AddChild(std::make_shared<MLabel>(Caption), FMonaBoxSize::Fill());
				Rows.Add(Owner, Binding, Value, [](FCollectionSize) {});
				if (!Value || Selection.bReadOnly || !Binding->IsEditable()) return Line;
				auto Button = [&](const char* Text, Action Operation) {
					auto Control = MButton::Create(Text, [Submit, Binding, Operation] { Submit(Binding, Operation); });
					Control->SetName(FName(std::string(Binding->IsMap() ? "Map" : "Array") + Text));
					Line->AddChild(Control);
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
			std::optional<FNumericValue> Sample;
			bool Mixed = false;
			if (!Value && Binding->GetHandle() && Binding->GetHandle()->GetNumPerObjectValues() > 1)
			{
				if constexpr (std::is_same_v<T, FNumericPropertyEdit>)
				{
					Sample = Binding->MixedSample();
					Mixed = Sample.has_value();
				}
				else if constexpr (requires { Binding->IsMixed(); }) Mixed = Binding->IsMixed();
			}
			if ((!Value && !Mixed) || Selection.bReadOnly || !Binding->IsEditable())
			{
				auto Line = std::make_shared<MHorizontalBox>();
				Line->AddChild(std::make_shared<MLabel>(Row.Label));
				auto Label = std::make_shared<MLabel>(Mixed ? "Multiple Values (read only)" : "unavailable");
				Line->AddChild(Label, FMonaBoxSize::Fill());
				const bool Disabled = !Selection.bReadOnly && Binding->GetHandle()
					&& Binding->GetHandle()->GetEditState() == EPropertyEditState::ConditionDisabled;
				auto Display = [Label, Binding, Disabled](auto Current) {
					std::string Text;
					if constexpr (std::is_same_v<T, FNumericPropertyEdit>)
					{
						const auto Params = Binding->GetParameters();
						Text = Current.ToString(Params.Precision);
						if (!Params.Units.empty()) Text += std::format(" {}", Params.Units);
					}
					else if constexpr (std::is_same_v<T, FBoolPropertyEdit>) Text = Current ? "On" : "Off";
					else if constexpr (std::is_same_v<T, FStringPropertyEdit>) Text = Current;
					else if constexpr (std::is_same_v<T, FNamePropertyEdit>) Text = Current.ToString();
					else if constexpr (std::is_same_v<T, FObjectPropertyEdit>) Text = Current.Label;
					else if constexpr (std::is_same_v<T, FEnumPropertyEdit>) Text = Binding->Display(Current);
					Label->SetText(Text + (Disabled ? " (condition not met)" : " (read only)"));
				};
				if (Value) Display(*Value);
				Rows.Add(Owner, Binding, Value, std::move(Display));
				return Line;
			}
			const auto Handle = Binding->GetHandle();
			OutReset = MButton::Create("Reset", [PrepareWrite, Handle] {
				if (auto Self = PrepareWrite())
					if (auto Result = Handle->ResetToDefault(); !Result) Self->Editor.ReportEditError(std::move(Result.error()));
			});
			OutReset->SetName("ResetToDefault");
			OutReset->SetCollapsed(!Handle->CanResetToDefault());
			auto Track = [&](auto Display) {
				Rows.Add(Owner, Binding, Value, [Handle, Reset = OutReset, Display = std::move(Display)](const auto& Current) {
					Display(Current);
					Reset->SetCollapsed(!Handle->CanResetToDefault());
				});
			};
			if constexpr (std::is_same_v<T, FNumericPropertyEdit>)
			{
				auto Control = MNumericDrag::Create(Mixed ? *Sample : *Value, MakeMonaNumber(Row.Label, *Binding),
					[Weak, Version, Binding](EMonaEdit Phase, FNumericValue Next) -> std::optional<FNumericValue> {
						if (auto Self = Weak.lock(); Self && Version == Self->Generation)
							return Self->Edit(Binding, Phase, Next);
						return {};
					});
				if (Mixed) Control->SetUndetermined("Multiple Values");
				Track([Control](FNumericValue Current) { Control->SetNumber(Current); });
				return Control;
			}
			else if constexpr (std::is_same_v<T, FNamePropertyEdit> || std::is_same_v<T, FStringPropertyEdit>)
			{
				auto Line = std::make_shared<MHorizontalBox>();
				Line->AddChild(std::make_shared<MLabel>(Row.Label));
				auto Display = [](const auto& Current) -> std::string {
					if constexpr (std::is_same_v<T, FNamePropertyEdit>) return Current.ToString();
					else return Current;
				};
				if (Mixed) Line->AddChild(std::make_shared<MLabel>("Multiple Values"));
				auto Control = std::make_shared<MEditableText>(Mixed ? std::string{} : Display(*Value),
					[Submit, Binding](const std::string& Text, EMonaTextCommit) {
						if constexpr (std::is_same_v<T, FNamePropertyEdit>)
							return Text.size() < FName::MaxSize && Submit(Binding, FName(Text));
						else return Submit(Binding, Text);
					});
				Line->AddChild(Control, FMonaBoxSize::Fill());
				Track([Control, Display](const auto& Current) { Control->SetText(Display(Current)); });
				return Line;
			}
			else if constexpr (std::is_same_v<T, FBoolPropertyEdit>)
			{
				auto Control = MCheckBox::Create(Mixed ? Row.Label + " (mixed)" : Row.Label, Value.value_or(false),
					[Submit, Binding](bool Next) { Submit(Binding, Next); });
				Track([Control](bool Current) { Control->SetChecked(Current); });
				return Control;
			}
			else if constexpr (std::is_same_v<T, FObjectPropertyEdit>)
			{
				auto Host = Actions;
				Host.SelectedActor = [Weak]() -> AActor* {
					auto Self = Weak.lock();
					auto* Set = Self ? Self->Editor.GetSelectionSet() : nullptr;
					return Set ? Set->GetPrimarySelectedActor() : nullptr;
				};
				if (!Locked) Host.LockDetails = [Weak, Version] {
					auto Self = Weak.lock();
					if (!Self || Version != Self->Generation || !Self->Settle(false) || !Self->IsCurrent()) return;
					Self->Locked = Self->Selection;
					Self->bRebuild = true;
				};
				auto Control = MObjectReference::Create(Row.Label, Binding->GetLeaf()->GetReferencedClass(), *Value,
					[Submit, Binding](FReferenceValue Next) { return Submit(Binding, std::move(Next)); },
					[Weak, Version, Binding] {
						auto Self = Weak.lock();
						if (!Self || Version != Self->Generation || !Self->IsCurrent()) return;
						std::string Error;
						if (!Binding->Load(Error)) Self->Editor.ReportEditError(std::move(Error));
					},
					[Weak](std::string Error) {
						if (auto Self = Weak.lock()) Self->Editor.ReportEditError(std::move(Error));
					}, Selection.Actor, [Weak, Version] {
						auto Self = Weak.lock();
						return Self && Version == Self->Generation && Self->IsCurrent();
					}, std::move(Host));
				Track([Control](const FReferenceDisplay& State) { Control->Display(State); });
				return Control;
			}
			else if constexpr (std::is_same_v<T, FEnumPropertyEdit>)
			{
				std::vector<std::string> Labels;
				for (const auto& Option : Binding->GetOptions()) Labels.push_back(Option.Label);
				auto Control = MComboBox::Create(Row.Label, std::move(Labels),
					[Submit, Binding](size_t Index) { Submit(Binding, Binding->GetOptions()[Index].Value); });
				auto Display = [Control, Binding](FPropertyEnumValue Current) {
					const auto Index = Binding->IndexOf(Current);
					if (Index) Control->SetSelection(Index);
					else Control->SetSelection({}, Binding->Display(Current));
				};
				if (Mixed) Control->SetSelection({}, "Multiple Values");
				else Display(*Value);
				Track(std::move(Display));
				return Control;
			}
			return {};
		}, Row.Binding);
	}

	auto FMonaDetails::Build() -> void
	{
		++Generation;
		OtherLayouts.clear();
		DetailsLayout.reset();
		Form = std::make_shared<MDetailsForm>(Commands);
		Components.clear();
		auto* Actor = Selection.Actor.ResolveObjectPtr();
		if (!Actor)
		{
			Form->AddChild(std::make_shared<MLabel>("Select an actor in the Outliner or viewport.", &FMonaStyles::Caption));
			return;
		}

		const auto Weak = weak_from_this();
		ActorLabel = Selection.bMultiple ? std::format("{} actors selected", Selection.Actors.size()) : Actor->GetActorLabel();
		Form->AddChild(std::make_shared<MLabel>(ActorLabel, &FMonaStyles::Heading));
		if (Locked)
		{
			auto Unlock = MButton::Create("Unlock Details", [Weak, Parent = std::weak_ptr(Form)] {
				auto Self = Weak.lock();
				if (!Self || !Self->Form || Parent.lock() != Self->Form || !Self->Settle(false)) return;
				Self->Locked.reset();
				Self->bRebuild = true;
			});
			Unlock->SetName("UnlockDetails");
			Form->AddChild(Unlock);
		}
		std::vector<std::string> Labels{"Actor"};
		size_t SelectedIndex = 0;
		for (const auto& Entry : Actor->GetComponents())
		{
			if (Selection.bMultiple) break;
			auto* Component = Entry.Get();
			if (!DetailsPanelTargeting::IsLiveComponent(Component)) continue;
			Components.push_back({TObjectKey(Component), Component->GetFName()});
			Labels.push_back(Component->GetName());
			if (Components.back().Key == Selection.Component) SelectedIndex = Components.size();
		}
		if (!Components.empty())
		{
			auto Picker = MComboBox::Create("Inspect", std::move(Labels), [Weak, Parent = std::weak_ptr(Form)](size_t Index) {
				if (auto Self = Weak.lock(); Self && Self->Form && Parent.lock() == Self->Form) Self->ChooseComponent(Index);
			});
			Picker->SetSelection(SelectedIndex);
			Form->AddChild(Picker);
		}
		auto* Target = Selection.InspectedObject();
		if (!Target) return;
		if (Selection.bReadOnly)
		{
			Form->DisableHistory();
			Form->AddChild(std::make_shared<MLabel>("Read only", &FMonaStyles::Caption));
		}
		DetailsLayout.emplace(Editor);
		auto Populate = [](FDetailLayoutBuilder& Builder, DObject* Object) {
			Builder.ApplyRegisteredCustomizations(Object);
			Builder.AddDefaultProperties(Object, false);
		};
		Populate(*DetailsLayout, Target);
		for (const auto& Key : Selection.Actors)
		{
			if (Key == Selection.Actor) continue;
			auto& Other = OtherLayouts.emplace_back(std::make_unique<FLevelDetailLayoutBuilder>(Editor));
			Populate(*Other, Key.ResolveObjectPtr());
		}
		Form->Search = std::make_shared<MEditableText>(Filter, MEditableText::FCommit{});
		auto Bar = std::make_shared<MHorizontalBox>();
		Bar->AddChild(std::make_shared<MLabel>("Search"));
		Bar->AddChild(Form->Search, FMonaBoxSize::Fill());
		Form->AddChild(Bar);
		ShowRows();
	}

	auto FMonaDetails::ShowRows() -> void
	{
		Rows.Clear();
		const auto Weak = weak_from_this();
		const auto Version = ++Generation;
		auto Results = std::make_shared<MDetailsRows>();
		DetailsLayout->SetSearchText(Filter);
		DetailsLayout->RefreshSearchData();
		std::vector<const FDetailLayoutBuilder*> Layouts{&*DetailsLayout};
		for (const auto& Other : OtherLayouts)
		{
			Other->SetSearchText(Filter);
			Other->RefreshSearchData();
			Layouts.push_back(Other.get());
		}
		const auto Fields = Selection.bMultiple ? PropertyEditor::BuildCommonDetailRows(Layouts) : Layout(*DetailsLayout);
		std::vector<std::string> Path{Selection.InspectedObject()->GetClass()->GetQualifiedName().ToString()};
		std::vector<std::shared_ptr<MDetailsGroup>> Branch;
		for (const auto& Field : Fields)
		{
			auto* Owner = std::visit([](const auto& Row) { return Row.Owner.Get(); }, Field);
			if (!Owner) continue;
			std::shared_ptr<MButton> Reset;
			std::shared_ptr<MWidget> Control;
			if (const auto* Row = std::get_if<PropertyEditor::FRetainedPropertyRow>(&Field))
			{
				const auto Handle = Row->GetHandle();
				if (Handle && Handle->GetEditState() == EPropertyEditState::Hidden)
				{
					// Keep watching the condition even when its entire group is absent.
					std::visit([&](const auto& Binding) { Rows.Add(*Owner, Binding, {}, [](const auto&) {}); }, Row->Binding);
					continue;
				}
				Control = MakeValueWidget(*Owner, *Row, Reset);
			}
			else
			{
				const auto& Custom = std::get<PropertyEditor::FRetainedCustomRow>(Field);
				auto Content = Custom.Content.Create(WidgetContext(*Owner));
				if (!Content.Widget) continue;
				Control = std::move(Content.Widget);
				if (Content.Refresh) Results->CustomRefresh.push_back(std::move(Content.Refresh));
			}
			const auto& Groups = std::visit([](const auto& Row) -> const auto& { return Row.Groups; }, Field);
			size_t Common = 0;
			while (Common < Branch.size() && Common < Groups.size() && Path[Common + 1] == Groups[Common].Id)
				++Common;
			Branch.resize(Common);
			Path.resize(Common + 1);
			auto Append = [&](const std::shared_ptr<MWidget>& Widget) {
				if (Branch.empty()) Results->AddChild(Widget);
				else Branch.back()->Body->AddChild(Widget);
			};
			for (size_t Depth = Common; Depth < Groups.size(); ++Depth)
			{
				const auto& Group = Groups[Depth];
				Path.push_back(Group.Id);
				auto Section = std::make_shared<MDetailsGroup>();
				if (Filter.empty())
				{
					const auto It = Expansion.find(Path);
					Section->Initialize(Group, It == Expansion.end() ? !Group.bInitiallyCollapsed : It->second,
						[Weak, Version, Path](bool Open) {
							if (auto Self = Weak.lock(); Self && Self->Generation == Version) Self->Expansion[Path] = Open;
						});
				}
				else Section->Initialize(Group, true, {});
				Append(Section);
				Branch.push_back(std::move(Section));
			}
			if (auto Reference = std::dynamic_pointer_cast<PropertyEditor::MObjectReference>(Control)) Results->References.push_back(Reference);
			Results->Controls.push_back(Control);
			if (Reset)
			{
				auto Line = std::make_shared<MHorizontalBox>();
				Line->AddChild(Control, FMonaBoxSize::Fill());
				Line->AddChild(Reset);
				Append(Line);
			}
			else Append(Control);
		}
		if (Results->Controls.empty())
			Results->AddChild(std::make_shared<MLabel>(Filter.empty() ? "No supported properties." : "No matching properties.", &FMonaStyles::Caption));
		else if (!Selection.bReadOnly) Results->AddChild(std::make_shared<MLabel>("Click to type or drag   ·   Esc to cancel", &FMonaStyles::Caption));
		if (!Selection.bReadOnly)
		{
			for (const auto& Command : {Commands.Undo, Commands.Redo})
			{
				auto Button = MButton::Create(Command->Name, [Weak, Version, Command] {
					if (auto Self = Weak.lock(); Self && Version == Self->Generation && Self->IsCurrent())
						Self->Commands.Actions->TryExecuteAction(Command);
				});
				Button->SetEnabled(Commands.Actions->CanExecuteAction(Command));
				Results->HistoryButtons.emplace_back(Button, Command);
				Results->AddChild(Button);
			}
		}
		if (Form->Results) Form->RemoveChild(Form->Results);
		Form->Results = Results;
		Form->AddChild(Results, FMonaBoxSize::Fill());
	}
}
