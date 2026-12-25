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
		auto OnInput(const FMonaInput& Event) -> FMonaReply override
		{
			// Text entries handle their own history first. Never replay over a captured slider.
			if (Event.Type != EMonaInput::KeyDown || (Results && Results->HasCapturedRow())) return {};
			auto List = History.lock();
			return {List && List->ProcessCommandBindings({Event.Key, Event.Mods}, Event.bRepeat)};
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

	auto FMonaDetails::Open(DTransactor& History) -> void
	{
		if (auto Existing = Window.lock(); Existing && Existing->IsRetainedSurface())
		{
			if (Existing->IsMinimized()) Existing->RestoreWindow();
			Existing->GetNativeWindow()->Focus();
			return;
		}
		Close();
		auto Panel = CreateMonaPanelWindow("Mona Details", {380, 480});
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
		Window = Panel;
		const auto Weak = weak_from_this();
		Panel->SetCloseRequestHandler([Weak] {
			if (auto Self = Weak.lock(); Self && Self->Settle(false)) Self->Close();
		});
		PropertyChanged = OnObjectPropertyChanged().AddLambda([Weak](DObject& Object, const auto& Event) {
			if (auto Self = Weak.lock()) Self->Rows.Invalidate(Object, Event);
		});
		Transactions = &History;
		auto Changed = [Weak](const FTransactionContext&, bool Success) {
			if (auto Self = Weak.lock(); Self && Success) Self->Rows.InvalidateAll();
		};
		Undo = History.OnUndo().AddLambda(Changed);
		Redo = History.OnRedo().AddLambda(Changed);
		Refresh();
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
		Selection = {};
		Locked.reset();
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
		if (Target.bMultiple) return {.bMultiple = true};
		return Target;
	}

	auto FMonaDetails::MatchesComponents() const -> bool
	{
		auto* Actor = Selection.Actor.ResolveObjectPtr();
		if (!Actor) return Selection.Actor.IsNull();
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
		return DetailsLayout && Selection == Selected() && DetailsLayout->IsCacheValid();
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
		auto Panel = Window.lock();
		if (!Panel || !Panel->IsRetainedSurface()) return;
		if (Locked && Selected().Actor.IsNull()) Locked.reset();
		if (bRebuild || Selection != Selected() || !MatchesComponents()
			|| (DetailsLayout && !DetailsLayout->IsCacheValid()) || !Rows.RefreshVisibleOwners())
		{
			if (!Settle(false)) return;
			Rows.Clear();
			Selection = Selected();
			bRebuild = false;
			Build();
			Panel->SetContent(Form);
		}
		else if (const auto& Search = Form->Search)
		{
			const auto Query = Search->IsEditingText() ? Search->GetDraft() : std::string_view(Search->GetText());
			if (Query == Filter)
			{
				for (const auto& Reference : Form->Results->References) Reference->Refresh();
				return;
			}
			if (!Settle(false)) return;
			Filter = Query;
			ShowRows();
		}
	}

	auto FMonaDetails::Edit(const std::shared_ptr<FBinding>& Binding, EMonaEdit Phase, double Value)
		-> std::optional<double>
	{
		std::string Error;
		if (Phase == EMonaEdit::Begin)
		{
			if (Active || !IsCurrent() || !Prepare() || !IsCurrent() || Binding->Read() != Value) return {};
			if (!Binding->Begin(Error))
			{
				Editor.ReportEditError(std::move(Error));
				return {};
			}
			Active = Binding;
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
			.bInteger = Binding.IsInteger()};
	}

	auto FMonaDetails::MakeValueWidget(DObject& Owner, const PropertyEditor::FRetainedPropertyRow& Row,
		std::shared_ptr<MButton>& OutReset)
		-> std::shared_ptr<MWidget>
	{
		using namespace PropertyEditor;
		const auto Weak = weak_from_this();
		const auto Version = Generation;
		auto PrepareWrite = [Weak, Version]() -> std::shared_ptr<FMonaDetails> {
			auto Self = Weak.lock();
			auto Current = [&] { return Self && Version == Self->Generation && !Self->Selection.bReadOnly && Self->IsCurrent(); };
			if (!Current() || !Self->Settle(true) || !Current() || !Self->Prepare() || !Current()) return {};
			return Self;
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
			if constexpr (std::is_same_v<T, FArrayPropertyEdit>)
			{
				using Action = FArrayPropertyEdit::EAction;
				auto Line = std::make_shared<MHorizontalBox>();
				const auto Index = Binding->GetIndex();
				const auto Caption = Index ? Row.Label : std::format("{} ({})", Row.Label, Value.value_or(0));
				Line->AddChild(std::make_shared<MLabel>(Caption), FMonaBoxSize::Fill());
				Rows.Add(Owner, Binding, Value, [](uint64) {});
				if (!Value || Selection.bReadOnly || !Binding->IsEditable()) return Line;
				auto Button = [&](const char* Text, Action Operation) {
					auto Control = MButton::Create(Text, [Submit, Binding, Operation] { Submit(Binding, Operation); });
					Control->SetName(FName(std::string("Array") + Text));
					Line->AddChild(Control);
				};
				if (!Index) Button("Add", Action::Add);
				else
				{
					Button("Insert", Action::Insert);
					if (*Index > 0) Button("Up", Action::Up);
					if (*Index + 1 < *Value) Button("Down", Action::Down);
					Button("Remove", Action::Remove);
				}
				return Line;
			}
			if (!Value || Selection.bReadOnly || !Binding->IsEditable())
			{
				auto Line = std::make_shared<MHorizontalBox>();
				Line->AddChild(std::make_shared<MLabel>(Row.Label));
				auto Label = std::make_shared<MLabel>("unavailable");
				Line->AddChild(Label, FMonaBoxSize::Fill());
				const bool Disabled = !Selection.bReadOnly && Binding->GetHandle()
					&& Binding->GetHandle()->GetEditState() == EPropertyEditState::ConditionDisabled;
				auto Display = [Label, Binding, Disabled](auto Current) {
					std::string Text;
					if constexpr (std::is_same_v<T, FNumericPropertyEdit>)
					{
						const auto Params = Binding->GetParameters();
						Text = std::format("{:.{}f}", Current, Params.Precision);
						if (!Params.Units.empty()) Text += std::format(" {}", Params.Units);
					}
					else if constexpr (std::is_same_v<T, FBoolPropertyEdit>) Text = Current ? "On" : "Off";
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
				auto Control = MNumericDrag::Create(*Value, MakeMonaNumber(Row.Label, *Binding),
					[Weak, Version, Binding](EMonaEdit Phase, double Next) -> std::optional<double> {
						if (auto Self = Weak.lock(); Self && Version == Self->Generation)
							return Self->Edit(Binding, Phase, Next);
						return {};
					});
				Track([Control](double Current) { Control->SetNumber(Current); });
				return Control;
			}
			else if constexpr (std::is_same_v<T, FNamePropertyEdit>)
			{
				auto Line = std::make_shared<MHorizontalBox>();
				Line->AddChild(std::make_shared<MLabel>(Row.Label));
				auto Control = std::make_shared<MEditableText>(Value->ToString(),
					[Submit, Binding](const std::string& Text, EMonaTextCommit) {
						return Text.size() < FName::MaxSize && Submit(Binding, FName(Text));
					});
				Line->AddChild(Control, FMonaBoxSize::Fill());
				Track([Control](FName Current) { Control->SetText(Current.ToString()); });
				return Line;
			}
			else if constexpr (std::is_same_v<T, FBoolPropertyEdit>)
			{
				auto Control = MCheckBox::Create(Row.Label, *Value,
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
				Display(*Value);
				Track(std::move(Display));
				return Control;
			}
			return {};
		}, Row.Binding);
	}

	auto FMonaDetails::Build() -> void
	{
		++Generation;
		DetailsLayout.reset();
		Form = std::make_shared<MDetailsForm>(Commands);
		Components.clear();
		auto* Actor = Selection.Actor.ResolveObjectPtr();
		if (!Actor)
		{
			Form->AddChild(std::make_shared<MLabel>(Selection.bMultiple ? "Select a single actor." : "Select an actor in the Outliner or viewport.", &FMonaStyles::Caption));
			return;
		}

		const auto Weak = weak_from_this();
		ActorLabel = Actor->GetActorLabel();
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
		DetailsLayout->ApplyRegisteredCustomizations(Target);
		DetailsLayout->AddDefaultProperties(Target, false);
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
		const auto Fields = Layout(*DetailsLayout);
		std::vector<std::string> Path{Selection.InspectedObject()->GetClass()->GetQualifiedName().ToString()};
		std::vector<std::shared_ptr<MDetailsGroup>> Branch;
		for (const auto& Row : Fields)
		{
			auto* Owner = Row.Owner.Get();
			if (!Owner) continue;
			const auto Handle = Row.GetHandle();
			if (Handle && Handle->GetEditState() == EPropertyEditState::Hidden)
			{
				// Keep watching the condition even when its entire group is absent.
				std::visit([&](const auto& Binding) { Rows.Add(*Owner, Binding, {}, [](const auto&) {}); }, Row.Binding);
				continue;
			}
			size_t Common = 0;
			while (Common < Branch.size() && Common < Row.Groups.size() && Path[Common + 1] == Row.Groups[Common].Id)
				++Common;
			Branch.resize(Common);
			Path.resize(Common + 1);
			auto Append = [&](const std::shared_ptr<MWidget>& Widget) {
				if (Branch.empty()) Results->AddChild(Widget);
				else Branch.back()->Body->AddChild(Widget);
			};
			for (size_t Depth = Common; Depth < Row.Groups.size(); ++Depth)
			{
				const auto& Group = Row.Groups[Depth];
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
			std::shared_ptr<MButton> Reset;
			auto Control = MakeValueWidget(*Owner, Row, Reset);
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
				Results->AddChild(MButton::Create(Command->Name, [Weak, Version, Command] {
					if (auto Self = Weak.lock(); Self && Version == Self->Generation && Self->IsCurrent())
						Self->Commands.Actions->TryExecuteAction(Command);
				}));
		}
		if (Form->Results) Form->RemoveChild(Form->Results);
		Form->Results = Results;
		Form->AddChild(Results, FMonaBoxSize::Fill());
	}
}
