#include "PropertyEditor/MDetailsViewBase.h"
#include "PropertyEditor/MObjectReference.h"
#include "PropertyEditor/MPropertyEditorColor.h"
#include "PropertyEditor/PropertyHandleImpl.h"
#include "DObject/Class.h"
#include "DObject/Property.h"
#include "DObject/ObjectDelegates.h"
#include "DObject/PropertyChange.h"
#include "Engine/Actor.h"
#include "EditorIcons.h"
#include "Editor/EditorHistoryCommands.h"
#include "Editor/EditorEngine.h"
#include "Transactions/Transactor.h"
#include "Mona.h"

namespace Durin
{
	namespace
	{
		// Reflow existing controls in place so a width change preserves capture, drafts and focus.
		struct FDetailColumns
		{
			std::shared_ptr<MGridPanel> Grid = std::make_shared<MGridPanel>();
			std::shared_ptr<MWidget> Label;
			std::vector<std::shared_ptr<MWidget>> Values;

			auto Add(const std::shared_ptr<MWidget>& Control) -> void
			{
				Grid->AddChild(Control);
				Values.push_back(Control);
			}

			auto Arrange(float Width) -> bool
			{
				constexpr float SidePadding = 2;
				// Equal columns must fit the widest caption, formatted value, units and reset action.
				const bool Stack = Label ? Width < 280 : std::ranges::any_of(Values, [Width, this](const auto& Value) {
					return Width < Values.size() * std::max(116.f, Value->GetCachedDesiredSize().x + 2 * SidePadding);
				});
				if (Stacked == Stack) return false;
				Stacked = Stack;
				Grid->SetColumnFill(0, 1);
				if (Label)
				{
					Grid->SetSlot(Label, {}, {.Padding = {6, 0, 4, 0}, .Vertical = EMonaAlign::Center});
					Grid->SetColumnFill(1, 2);
				}
				for (int32 I = 0; I < int32(Values.size()); ++I)
				{
					const int32 Index = I + (Label ? 1 : 0);
					if (!Label) Grid->SetColumnFill(I, 1);
					Grid->SetSlot(Values[I], Stack ? FMonaGridCell{0, Index} : FMonaGridCell{Index, 0},
						{.Padding = {SidePadding, 1, SidePadding, 1}, .Vertical = EMonaAlign::Center});
				}
				return true;
			}

		private:
			std::optional<bool> Stacked;
		};

		class MDetailsGroup final : public MVerticalBox
		{
		public:
			auto Initialize(const FDetailGroup& Group, size_t Depth, bool Expanded, std::function<void(bool)> Save) -> void
			{
				auto Header = std::make_shared<MHorizontalBox>();
				Header->AddChild(Arrow, {}, {.Padding = {4 + 8.f * std::min<size_t>(Depth, 4), 0, 2, 0},
					.Vertical = EMonaAlign::Center});
				Header->AddChild(std::make_shared<MEllipsisLabel>(Group.Label, Depth ? &FMonaStyles::Label : &FMonaStyles::Heading),
					FMonaBoxSize::Fill());
				if (Save)
				{
					auto Button = std::make_shared<MButton>([Weak = weak_from_this(), Save = std::move(Save)] {
						if (auto Self = std::static_pointer_cast<MDetailsGroup>(Weak.lock()))
						{
							const bool Open = Self->Body->IsCollapsed();
							Self->Expand(Open);
							Save(Open);
						}
					});
					Button->SetName("DetailsGroup");
					Button->SetContent(Header);
					if (Depth) Button->SetStyleRole(&FMonaStyles::Tool);
					AddChild(Button, {}, {.Padding = {0, 2, 0, 1}});
					Expand(Expanded);
				}
				else AddChild(Header);
				if (!Depth) AddChild(std::make_shared<MSeparator>(), {.Limits = {1.f, 1.f}});
				AddChild(Body);
			}
			std::shared_ptr<MVerticalBox> Body = std::make_shared<MVerticalBox>();
			std::shared_ptr<FDetailColumns> Components;

		private:
			auto Expand(bool Open) -> void
			{
				Body->SetCollapsed(!Open);
				Arrow->SetBrush(EditorIcon(Open ? EEditorIcon::Collapse : EEditorIcon::Expand));
			}
			std::shared_ptr<MImage> Arrow = std::make_shared<MImage>();
		};

		class MDetailsRows final : public MScrollBox
		{
		public:
			auto NewColumns() -> std::shared_ptr<FDetailColumns>
			{
				return Columns.emplace_back(std::make_shared<FDetailColumns>());
			}
			std::vector<std::shared_ptr<PropertyEditor::MObjectReference>> References;
			std::vector<std::shared_ptr<MWidget>> Controls;
			std::vector<std::function<bool()>> CustomRefresh;
			std::vector<std::pair<std::shared_ptr<MButton>, FMonaUICommand>> HistoryButtons;
			auto HasCapturedRow() const -> bool
			{
				return std::ranges::any_of(Controls, [](const auto& Row) { return Row->HasCapture(); });
			}

		private:
			auto HasDynamicChildren() const -> bool override { return true; }
			auto UpdateChildrenAfterLayout() -> void override
			{
				const float Width = GetArrangedGeometry().GetLocalSize().x;
				if (Width <= 0 || HasCapturedRow()) return;
				bool Reflow = Width != PreviousWidth;
				PreviousWidth = Width;
				for (const auto& Row : Columns) Reflow |= Row->Arrange(Width);
				if (Reflow) RequestRevealFocus();
			}
			float PreviousWidth = 0;
			std::vector<std::shared_ptr<FDetailColumns>> Columns;
		};
	}

	class MDetailsViewBase::MDetailsForm final : public MVerticalBox
	{
	public:
		explicit MDetailsForm(const FEditorHistoryCommands* Commands) { if (Commands) History = Commands->Actions; }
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

	MDetailsViewBase::~MDetailsViewBase() { Close(); }

	auto MDetailsViewBase::FocusSearch() -> void
	{
		if (Form && Form->Search) Form->Search->RequestFocus();
	}

	auto MDetailsViewBase::SetObject(DObject* Object, bool bForceRefresh) -> void
	{
		SetObjects({&Object, Object ? 1u : 0u}, bForceRefresh);
	}

	auto MDetailsViewBase::SetObjects(std::span<DObject* const> Objects, bool bForceRefresh) -> void
	{
		if (bClosed) return;
		std::vector<TWeakObjectPtr<DObject>> Next;
		std::unordered_set<DObject*> Seen;
		for (auto* Object : Objects)
			if (IsValid(Object) && Seen.insert(Object).second)
				Next.emplace_back(Object);
		if (!bForceRefresh && std::ranges::equal(Next, SelectedObjects, [](const auto& A, const auto& B) {
			return A.Get() == B.Get();
		})) return;
		SelectedObjects = std::move(Next);
		ForceRefresh();
	}

	auto MDetailsViewBase::ForceRefresh() -> void
	{
		if (bClosed) return;
		++RowGeneration;
		RequestRefresh();
	}

	auto MDetailsViewBase::Construct() -> void
	{
		const auto Weak = WeakView();
		PropertyChanged = OnObjectPropertyChanged().AddLambda([Weak](DObject& Object, const auto& Event) {
			if (auto Self = Weak.lock()) Self->Rows.Invalidate(Object, Event);
		});
		if (!Args.History)
			if (auto* Editor = GetTransactionEditor()) Args.History = Editor->GetTransactor();
		if (!Args.History) return;
		auto& History = *Args.History;
		Transactions = &History;
		Args.History = nullptr;
		auto Changed = [Weak](const FTransactionContext&, bool Success) {
			if (auto Self = Weak.lock(); Self && Success) Self->Rows.InvalidateAll();
		};
		Undo = History.OnUndo().AddLambda(Changed);
		Redo = History.OnRedo().AddLambda(Changed);
	}

	auto MDetailsViewBase::Close() -> void
	{
		if (std::exchange(bClosed, true)) return;
		ClearDeferredActions();
		FinishActiveEdit(false);
		if (PropertyChanged.IsValid()) OnObjectPropertyChanged().Remove(PropertyChanged);
		PropertyChanged.Reset();
		if (auto* History = Transactions.Get())
		{
			History->OnUndo().Remove(Undo);
			History->OnRedo().Remove(Redo);
		}
		Transactions.Reset();
		++RowGeneration;
		if (IsMounted()) ReplaceContent(nullptr);
		Rows.Clear();
		Form.reset();
		DetailLayouts.clear();
		SelectedObjects.clear();
	}

	auto MDetailsViewBase::IsCurrent() const -> bool
	{
		return !bClosed && IsMounted() && !DetailLayouts.empty() && (!Args.IsCurrent || Args.IsCurrent())
			&& bReadOnly == (Args.IsReadOnly && Args.IsReadOnly())
			&& std::ranges::all_of(SelectedObjects, [](const auto& Target) { return Target.IsValid(); })
			&& std::ranges::all_of(DetailLayouts, [](const auto& Layout) { return IsLayoutCurrent(*Layout); });
	}

	auto MDetailsViewBase::Prepare() -> bool
	{
		return !Args.PrepareWrite || Args.PrepareWrite();
	}

	auto MDetailsViewBase::ReportError(std::string Error) -> void
	{
		if (Args.ReportError) Args.ReportError(std::move(Error));
	}

	auto MDetailsViewBase::FinishActiveEdit(bool bCommit) -> bool
	{
		if (!Active) return true;
		auto Binding = std::exchange(Active, {});
		++RowGeneration;
		RequestRefresh();
		std::string Error;
		if (Binding->Finish(bCommit && IsCurrent(), Error)) return true;
		ReportError(std::move(Error));
		return false;
	}

	auto MDetailsViewBase::Tick() -> void
	{
		if (bClosed || !IsMounted() || bUpdating) return;
		bUpdating = true;
		struct FReset { bool& Flag; ~FReset() { Flag = false; } } Reset{bUpdating};
		RunDeferredActions();
		if (bClosed || !IsMounted()) return;
		if (Form && Form->Results)
			for (const auto& [Button, Command] : Form->Results->HistoryButtons)
				Button->SetEnabled(Args.Commands->Actions->CanExecuteAction(Command));

		// A map-key preview retires its value row. Keep capture until the gesture finishes.
		const bool EditingKey = Active && Active->GetHandle() && Active->GetHandle()->IsMapKey();
		using EValidation = PropertyEditor::EPropertyDataValidationResult;
		auto Validation = EValidation::DataValid;
		bool Rebuild = ConsumeRefreshRequest() || bReadOnly != (Args.IsReadOnly && Args.IsReadOnly());
		if (!Rebuild)
		{
			PropertyEditor::FPropertyReadScope Scope;
			for (const auto& Layout : DetailLayouts)
			{
				if (!IsLayoutCurrent(*Layout))
				{
					Rebuild = true;
					break;
				}
				if (!EditingKey) Validation = std::max(Validation, Layout->EnsureDataIsValid());
			}
			if (!Rebuild && !EditingKey && Validation == EValidation::DataValid)
				Rebuild = !Rows.RefreshValidatedOwners();
		}
		if (Rebuild || Validation >= EValidation::PropertiesChanged)
		{
			if (!FinishActiveEdit(false) || bClosed) return;
			ConsumeRefreshRequest();
			Build();
			return;
		}
		if (!Form || !Form->Search) return;
		const auto Search = Form->Search;
		const auto Query = Search->IsEditingText() ? Search->GetDraft() : std::string_view(Search->GetText());
		if (Validation == EValidation::DataValid && Query == Filter
			&& std::ranges::none_of(DetailLayouts, [](const auto& Layout) { return Layout->RefreshSearchData(); })
			&& std::ranges::all_of(Form->Results->CustomRefresh, [](const auto& Refresh) { return Refresh(); }))
		{
			for (const auto& Reference : Form->Results->References) Reference->Refresh();
			return;
		}
		if (!FinishActiveEdit(false) || bClosed) return;
		Filter = Query;
		ShowRows();
	}

	auto MDetailsViewBase::Edit(const std::shared_ptr<FBinding>& Binding, EMonaEdit Phase, FNumericValue Value)
		-> std::optional<FNumericValue>
	{
		std::string Error;
		if (Phase == EMonaEdit::Begin)
		{
			if (Active || !IsCurrent() || !Prepare() || !IsCurrent() || (Binding->Read() != Value && !Binding->MixedSample())) return {};
			if (!Binding->Begin(Error))
			{
				ReportError(std::move(Error));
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
				FinishActiveEdit(false);
				if (!Error.empty()) ReportError(std::move(Error));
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
			ReportError(std::move(Error));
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

	auto MDetailsViewBase::WidgetContext(DObject& Owner) -> FDetailWidgetContext
	{
		const auto Weak = WeakView();
		auto RowCurrent = [Weak, Version = RowGeneration, Target = TWeakObjectPtr<DObject>(&Owner)] {
			auto Self = Weak.lock();
			return Self && Self->RowGeneration == Version && Target.Get();
		};
		auto Current = [Weak, RowCurrent] {
			auto Self = Weak.lock();
			return Self && RowCurrent() && Self->IsCurrent();
		};
		return {
			.bReadOnly = bReadOnly,
			.bShowFunctions = Args.bShowFunctions,
			.IsCurrent = Current,
			.PrepareWrite = [Weak, Current] {
				auto Self = Weak.lock();
				return Self && !Self->bReadOnly && Current() && Self->FinishActiveEdit(true) && Current()
					&& Self->Prepare() && Current();
			},
			.ReportError = [Weak](std::string Error) {
				if (auto Self = Weak.lock()) Self->ReportError(std::move(Error));
			},
			.ReferenceActions = Actions,
			.IsRowCurrent = RowCurrent,
			.RequestRefresh = [Weak] { if (auto Self = Weak.lock()) Self->ForceRefresh(); }
		};
	}

	auto MDetailsViewBase::MakeValueWidget(DObject& Owner, const PropertyEditor::FRetainedPropertyRow& Row,
		std::shared_ptr<MButton>& OutReset)
		-> std::shared_ptr<MWidget>
	{
		using namespace PropertyEditor;
		const auto Weak = WeakView();
		const auto Version = RowGeneration;
		auto PrepareWrite = [Weak, Prepare = WidgetContext(Owner).PrepareWrite]() -> std::shared_ptr<MDetailsViewBase> {
			return Prepare() ? Weak.lock() : nullptr;
		};
		auto Submit = [PrepareWrite](const auto& Binding, auto Proposal) {
			auto Self = PrepareWrite();
			if (!Self) return false;
			std::string Error;
			if (Binding->Submit(Proposal, Error)) return true;
			Self->ReportError(std::move(Error));
			return false;
		};
		return std::visit([&]<typename T>(const std::shared_ptr<T>& Binding) -> std::shared_ptr<MWidget> {
			const auto Value = Binding->Read();
			if constexpr (std::is_same_v<T, FCollectionPropertyEdit>)
			{
				using Action = FCollectionPropertyEdit::EAction;
				auto Line = std::make_shared<MVerticalBox>();
				const auto Index = Binding->GetIndex();
				auto Caption = Row.Label;
				if (!Index && Value)
					Caption += Value->IsMixed() ? std::format(" ({}-{}, mixed)", Value->Minimum, Value->Maximum)
						: std::format(" ({})", Value->Minimum);
				Line->AddChild(std::make_shared<MEllipsisLabel>(Caption));
				Rows.Add(Owner, Binding, Value, [](FCollectionSize) {});
				if (!Value || bReadOnly || !Binding->IsEditable()) return Line;
				auto Buttons = std::make_shared<MGridPanel>();
				Line->AddChild(Buttons);
				int32 Count = 0;
				auto Button = [&](const char* Text, Action Operation) {
					auto Control = MButton::Create(Text, [Submit, Binding, Operation] { Submit(Binding, Operation); });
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
			const bool Component = !Row.Groups.empty() && Row.Groups.back().bInlineComponents;
			const auto Caption = Component ? Row.Label : std::string{};
			if ((!Value && !Mixed) || bReadOnly || !Binding->IsEditable())
			{
				const std::string Prefix = Component ? Row.Label + "  " : "";
				auto Label = std::make_shared<MEllipsisLabel>(Prefix + (Mixed ? "Multiple Values (read only)" : "unavailable"),
					&FMonaStyles::Caption);
				const bool Disabled = !bReadOnly && Binding->GetHandle()
					&& Binding->GetHandle()->GetEditState() == EPropertyEditState::ConditionDisabled;
				auto Display = [Label, Binding, Disabled, Prefix](auto Current) {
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
					Label->SetText(Prefix + Text + (Disabled ? " (condition not met)" : " (read only)"));
				};
				if (Value) Display(*Value);
				Rows.Add(Owner, Binding, Value, std::move(Display));
				return Label;
			}
			const auto Handle = Binding->GetHandle();
			OutReset = std::make_shared<MButton>([PrepareWrite, Handle] {
				if (auto Self = PrepareWrite())
					if (auto Result = Handle->ResetToDefault(); !Result) Self->ReportError(std::move(Result.error()));
			});
			OutReset->SetName("ResetToDefault");
			OutReset->SetStyleRole(&FMonaStyles::Tool);
			OutReset->SetContent(std::make_shared<MImage>(EditorIcon(EEditorIcon::Reset)),
				{.Padding = {5, 5, 5, 5}, .Horizontal = EMonaAlign::Center, .Vertical = EMonaAlign::Center});
			OutReset->SetCollapsed(!Handle->CanResetToDefault());
			auto Track = [&](auto Display) {
				Rows.Add(Owner, Binding, Value, [Handle, Reset = OutReset, Display = std::move(Display)](const auto& Current) {
					Display(Current);
					Reset->SetCollapsed(!Handle->CanResetToDefault());
				});
			};
			if constexpr (std::is_same_v<T, FNumericPropertyEdit>)
			{
				auto Control = MNumericDrag::Create(Mixed ? *Sample : *Value, MakeMonaNumber(Caption, *Binding),
					[Weak, Version, Binding](EMonaEdit Phase, FNumericValue Next) -> std::optional<FNumericValue> {
						if (auto Self = Weak.lock(); Self && Version == Self->RowGeneration)
							return Self->Edit(Binding, Phase, Next);
						return {};
					});
				if (Mixed) Control->SetUndetermined("Multiple Values");
				Track([Control](FNumericValue Current) { Control->SetNumber(Current); });
				return Control;
			}
			else if constexpr (std::is_same_v<T, FNamePropertyEdit> || std::is_same_v<T, FStringPropertyEdit>)
			{
				auto Display = [](const auto& Current) -> std::string {
					if constexpr (std::is_same_v<T, FNamePropertyEdit>) return Current.ToString();
					else return Current;
				};
				auto Control = std::make_shared<MEditableText>(Mixed ? std::string{} : Display(*Value),
					[Submit, Binding](const std::string& Text, EMonaTextCommit) {
						if constexpr (std::is_same_v<T, FNamePropertyEdit>)
							return Text.size() < FName::MaxSize && Submit(Binding, FName(Text));
						else return Submit(Binding, Text);
					});
				Track([Control, Display](const auto& Current) { Control->SetText(Display(Current)); });
				if (!Mixed) return Control;
				auto Line = std::make_shared<MVerticalBox>();
				Line->AddChild(std::make_shared<MEllipsisLabel>("Multiple Values", &FMonaStyles::Caption));
				Line->AddChild(Control);
				return Line;
			}
			else if constexpr (std::is_same_v<T, FBoolPropertyEdit>)
			{
				auto Control = MCheckBox::Create("", Value,
					[Submit, Binding](bool Next) { Submit(Binding, Next); });
				Track([Control](bool Current) { Control->SetChecked(Current); });
				return Control;
			}
			else if constexpr (std::is_same_v<T, FObjectPropertyEdit>)
			{
				auto ReferenceHost = Actions;
				if (ReferenceHost.LockDetails)
					ReferenceHost.LockDetails = [Weak, Version, Lock = ReferenceHost.LockDetails] {
						if (auto Self = Weak.lock(); Self && Version == Self->RowGeneration && Self->IsCurrent()) Lock();
					};
				auto Control = MObjectReference::Create("", Binding->GetLeaf()->GetReferencedClass(), *Value,
					[Submit, Binding](FReferenceValue Next) { return Submit(Binding, std::move(Next)); },
					[Weak, Version, Binding] {
						auto Self = Weak.lock();
						if (!Self || Version != Self->RowGeneration || !Self->IsCurrent()) return;
						std::string Error;
						if (!Binding->Load(Error)) Self->ReportError(std::move(Error));
					},
					[Weak](std::string Error) {
						if (auto Self = Weak.lock()) Self->ReportError(std::move(Error));
					}, ContextActor, [Weak, Version] {
						auto Self = Weak.lock();
						return Self && Version == Self->RowGeneration && Self->IsCurrent();
					}, std::move(ReferenceHost));
				Track([Control](const FReferenceDisplay& State) { Control->Display(State); });
				return Control;
			}
			else if constexpr (std::is_same_v<T, FEnumPropertyEdit>)
			{
				std::vector<std::string> Labels;
				for (const auto& Option : Binding->GetOptions()) Labels.push_back(Option.Label);
				auto Control = MComboBox::Create("", std::move(Labels),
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

	auto MDetailsViewBase::Build() -> void
	{
		++RowGeneration;
		Rows.Clear();
		DetailLayouts.clear();
		Form = std::make_shared<MDetailsForm>(Args.Commands);
		bReadOnly = Args.IsReadOnly && Args.IsReadOnly();
		auto Header = Args.BuildHeader ? Args.BuildHeader(Form) : FDetailsViewHeader{};
		ContextActor = Header.ContextActor;
		Actions = std::move(Header.ReferenceActions);
		std::vector<DObject*> Objects;
		std::erase_if(SelectedObjects, [](const auto& Target) { return !Target.IsValid(); });
		for (const auto& Target : SelectedObjects) Objects.push_back(Target.Get());
		if (!Objects.empty())
		{
			UpdatePropertyMaps(Objects);
			if (bReadOnly)
			{
				Form->DisableHistory();
				Form->AddChild(std::make_shared<MLabel>("Read only", &FMonaStyles::Caption));
			}
			Form->Search = std::make_shared<MEditableText>(Filter, MEditableText::FCommit{});
			auto Bar = std::make_shared<MHorizontalBox>();
			Bar->AddChild(std::make_shared<MLabel>("Search"));
			Bar->AddChild(Form->Search, FMonaBoxSize::Fill());
			Form->AddChild(Bar, {}, {.Padding = {6, 0, 6, 4}});
			ShowRows();
		}
		ReplaceContent(Form);
	}

	auto MDetailsViewBase::ShowRows() -> void
	{
		Rows.Clear();
		const auto Weak = WeakView();
		const auto Version = ++RowGeneration;
		auto Results = std::make_shared<MDetailsRows>();
		std::vector<const IDetailLayoutBuilder*> Layouts;
		for (const auto& Layout : DetailLayouts)
		{
			Layout->SetSearchText(Filter);
			Layout->RefreshSearchData();
			Layouts.push_back(Layout.get());
		}
		const auto Fields = Layouts.size() > 1 ? PropertyEditor::BuildCommonDetailRows(Layouts) : Args.Project(*Layouts.front());
		std::vector<std::string> Path{Layouts.front()->GetObject()->GetClass()->GetQualifiedName().ToString()};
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
					Section->Initialize(Group, Depth, It == Expansion.end() ? !Group.bInitiallyCollapsed : It->second,
						[Weak, Version, Path](bool Open) {
							if (auto Self = Weak.lock(); Self && Self->RowGeneration == Version) Self->Expansion[Path] = Open;
						});
				}
				else Section->Initialize(Group, Depth, true, {});
				if (Group.bInlineComponents)
				{
					Section->Components = Results->NewColumns();
					Section->Body->AddChild(Section->Components->Grid);
				}
				Append(Section);
				Branch.push_back(std::move(Section));
			}
			auto Reference = std::dynamic_pointer_cast<PropertyEditor::MObjectReference>(Control);
			if (Reference) Results->References.push_back(Reference);
			Results->Controls.push_back(Control);
			if (Reset)
			{
				auto Line = std::make_shared<MHorizontalBox>();
				Line->AddChild(Control, FMonaBoxSize::Fill());
				Line->AddChild(Reset, {}, {.Vertical = EMonaAlign::Center});
				Control = Line;
			}
			const auto* Property = std::get_if<PropertyEditor::FRetainedPropertyRow>(&Field);
			if (Property && Property->ColorHandle)
				Append(PropertyEditor::MakeColorEditor(*Owner, Property->ColorHandle, WidgetContext(*Owner), Rows));
			if (!Branch.empty() && Branch.back()->Components) Branch.back()->Components->Add(Control);
			else if (Property && !std::holds_alternative<std::shared_ptr<PropertyEditor::FCollectionPropertyEdit>>(Property->Binding))
			{
				auto Columns = Results->NewColumns();
				Columns->Label = std::make_shared<MEllipsisLabel>(Property->Label);
				Columns->Grid->AddChild(Columns->Label);
				Columns->Add(Control);
				Append(Columns->Grid);
			}
			else Append(Control);
		}
		if (Results->Controls.empty())
			Results->AddChild(std::make_shared<MLabel>(Filter.empty() ? "No supported properties." : "No matching properties.", &FMonaStyles::Caption));
		else if (!bReadOnly) Results->AddChild(std::make_shared<MEllipsisLabel>("Click to type or drag   ·   Esc to cancel", &FMonaStyles::Caption));
		if (!bReadOnly && Args.Commands)
		{
			for (const auto& Command : {Args.Commands->Undo, Args.Commands->Redo})
			{
				auto Button = MButton::Create(Command->Name, [Weak, Version, Command] {
					if (auto Self = Weak.lock(); Self && Version == Self->RowGeneration && Self->IsCurrent())
						Self->Args.Commands->Actions->TryExecuteAction(Command);
				});
				Button->SetEnabled(Args.Commands->Actions->CanExecuteAction(Command));
				Results->HistoryButtons.emplace_back(Button, Command);
				Results->AddChild(Button);
			}
		}
		if (Form->Results) Form->RemoveChild(Form->Results);
		Form->Results = Results;
		Form->AddChild(Results, FMonaBoxSize::Fill());
	}
}
