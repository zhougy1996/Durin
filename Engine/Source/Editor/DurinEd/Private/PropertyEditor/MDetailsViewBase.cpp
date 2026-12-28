#include "PropertyEditor/MDetailsViewBase.h"
#include "PropertyEditor/MObjectReference.h"
#include "PropertyEditor/DetailRowMenu.h"
#include "PropertyEditor/MPropertyEditorColor.h"
#include "PropertyEditor/PropertyHandleImpl.h"
#include "DObject/Class.h"
#include "DObject/Property.h"
#include "DObject/ObjectDelegates.h"
#include "DObject/PropertyChange.h"
#include "Engine/Actor.h"
#include "EditorIcons.h"
#include "Editor/EditorHistoryCommands.h"
#include "DObject/TransactionObjectEvent.h"
#include "Transactions/Transactor.h"
#include "Editor/EditorEngine.h"
#include "Mona.h"
#include "Widgets/MSearchBox.h"

namespace Durin
{
	namespace
	{
		using PropertyEditor::FDetailColumns;
		using PropertyEditor::MDetailRow;
		using PropertyEditor::FDetailMenuHost;

		auto WithResetSlot(const std::shared_ptr<MWidget>& Value, const std::shared_ptr<MButton>& Reset)
			-> std::shared_ptr<MWidget>
		{
			auto Line = std::make_shared<MHorizontalBox>();
			Line->AddChild(Value, FMonaBoxSize::Fill());
			auto Slot = std::make_shared<MSizeBox>();
			if (Reset) Slot->SetContent(Reset);
			constexpr float Width = FDetailColumns::ResetWidth;
			Line->AddChild(Slot, {.Limits = {Width, Width}}, {.Vertical = EMonaAlign::Center});
			return Line;
		}

		auto AxisCaption(std::string_view Label) -> std::string
		{
			if (Label == "x" || Label == "Roll") return "X";
			if (Label == "y" || Label == "Pitch") return "Y";
			if (Label == "z" || Label == "Yaw") return "Z";
			if (Label == "w") return "W";
			return std::string(Label);
		}

		class MDetailAxis final : public MDetailRow
		{
		public:
			auto Initialize(const std::shared_ptr<MWidget>& Control, const std::string& Axis) -> void
			{
				// Match the viewport's XYZ convention. Keep a letter on every field as well.
				if (Axis == "X") Marker = FMonaBrush::Solid(0xff1818e0);
				if (Axis == "Y") Marker = FMonaBrush::Solid(0xff28ad18);
				if (Axis == "Z") Marker = FMonaBrush::Solid(0xffef5018);
				ReplaceContent(Control, {.Padding = {.Left = 3}});
			}

		private:
			auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
			{
				Bounds.Max.x = Bounds.Min.x + 3;
				Bounds.Min.y += 3;
				Bounds.Max.y -= 3;
				Marker.Paint(Out, Bounds, Clip);
			}
			FMonaBrush Marker;
		};

		class MDetailsGroup final : public MVerticalBox
		{
		public:
			auto Initialize(const FDetailGroup& Group, size_t Depth, bool Expanded, std::function<void(bool)> InSave, bool Favorite) -> void
			{
				Save = std::move(InSave);
				auto Header = std::make_shared<MHorizontalBox>();
				Arrow->SetCollapsed(!Save);
				const auto Indent = Favorite ? 0.f : 4 + 8.f * std::min<size_t>(Depth, 4);
				Header->AddChild(Arrow, {}, {.Padding = {Indent, 0, 2, 0},
					.Vertical = EMonaAlign::Center});
				Header->AddChild(std::make_shared<MEllipsisLabel>(Favorite ? "★ " + Group.Label : Group.Label, Depth ? &FMonaStyles::Label : &FMonaStyles::Heading),
					FMonaBoxSize::Fill(), {.Padding = {.Left = Save ? 0.f : 8.f}});
				Title = Header;
				if (Save)
				{
					auto Button = std::make_shared<MButton>([Weak = weak_from_this()] {
						if (auto Self = std::static_pointer_cast<MDetailsGroup>(Weak.lock()))
						{
							const bool Open = Self->Body->IsCollapsed();
							Self->Expand(Open);
						}
					});
					Button->SetName("DetailsGroup");
					Button->SetContent(Header);
					Button->SetStyleRole(&FMonaStyles::Tool);
					Title = Button;
					Body->SetCollapsed(!Expanded);
				}
				Arrow->SetBrush(EditorIcon(Expanded ? EEditorIcon::Collapse : EEditorIcon::Expand));
				if (Components)
				{
					Band = std::make_shared<MDetailRow>();
					Band->ReplaceContent(Title);
					AddChild(Components->SetComponentLayout(Band, Body), {}, {.Padding = {0, 1, 0, 1}});
					return;
				}
				Band = std::make_shared<MDetailRow>(!Depth);
				Band->ReplaceContent(Title, {.Padding = {0, 0, 0, 1}});
				AddChild(Band, {}, {.Padding = {0, Depth ? 0.f : 3.f, 0, 0}});
				AddChild(Body);
			}
			std::shared_ptr<MVerticalBox> Body = std::make_shared<MVerticalBox>();
			std::shared_ptr<FDetailColumns> Components;
			std::shared_ptr<MButton> Reset;
			std::shared_ptr<MDetailRow> Band;
			std::shared_ptr<MWidget> Title;
			auto Expand(bool Open) -> void
			{
				if (!Save || Body->IsCollapsed() == !Open) return;
				Body->SetCollapsed(!Open);
				Save(Open);
				Arrow->SetBrush(EditorIcon(Open ? EEditorIcon::Collapse : EEditorIcon::Expand));
			}
		private:
			std::function<void(bool)> Save;
			std::shared_ptr<MImage> Arrow = std::make_shared<MImage>();
		};

		class MDetailsRows final : public MScrollBox
		{
		public:
			auto NewColumns() -> std::shared_ptr<FDetailColumns>
			{
				return Columns.emplace_back(std::make_shared<FDetailColumns>());
			}
			auto CategoryActions() -> std::vector<PropertyEditor::FDetailMenuItem>
			{
				if (Categories.empty()) return {};
				auto Set = [Weak = weak_from_this()](bool Open) {
					if (auto Rows = std::static_pointer_cast<MDetailsRows>(Weak.lock()))
						for (auto& Category : Rows->Categories) Category->Expand(Open);
				};
				return {
					{"Expand All Categories", [Set] { Set(true); }},
					{"Collapse All Categories", [Set] { Set(false); }}
				};
			}
			auto RegisterCategory(const std::shared_ptr<MDetailsGroup>& Group, FDetailMenuHost Host) -> void
			{
				Categories.push_back(Group);
				Group->Band->Open = [Weak = weak_from_this(), Host, Restore = Group->Title](FVector2f Point) {
					if (auto Rows = std::static_pointer_cast<MDetailsRows>(Weak.lock()))
						Host.Open(Point, Restore, Rows->CategoryActions());
				};
			}
			std::vector<std::shared_ptr<MWidget>> Controls;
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
			std::vector<std::shared_ptr<MDetailsGroup>> Categories;
			float PreviousWidth = 0;
			std::vector<std::shared_ptr<FDetailColumns>> Columns;
		};
	}

	class MDetailsViewBase::MDetailsForm final : public MVerticalBox
	{
	public:
		explicit MDetailsForm(const FEditorHistoryCommands* Commands) { if (Commands) History = Commands->Actions; }
		auto DisableHistory() -> void { History.reset(); }
		std::shared_ptr<MSearchBox> Search;
		std::shared_ptr<MButton> Options;
		std::shared_ptr<MSizeBox> ResultsSlot = std::make_shared<MSizeBox>();
		using FToggle = bool PropertyEditor::FDetailFilters::*;
		std::vector<std::pair<std::shared_ptr<MButton>, FToggle>> Toggles;
		std::shared_ptr<MDetailsRows> Results;
		std::shared_ptr<MModalLayer> Menu = std::make_shared<MModalLayer>();

	private:
		auto OnInput(const FMonaInput& Event) -> FMonaReply override
		{
			if (!Event.IsCancel() || !Search || !Search->GetInput()->HasFocus() || Search->GetInput()->GetText().empty()) return {};
			Search->GetInput()->SetText("");
			return {.bHandled = true};
		}
		auto GetCommandList() const -> std::shared_ptr<const FMonaUICommandList> override
		{
			return Results && Results->HasCapturedRow() ? nullptr : History.lock();
		}

		std::weak_ptr<const FMonaUICommandList> History;
	};

	MDetailsViewBase::~MDetailsViewBase() { Close(); }

	auto MDetailsViewBase::FocusSearch() -> void
	{
		if (Form && Form->Search) Form->Search->GetInput()->RequestFocus();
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
			if (auto Self = Weak.lock()) Self->Rows.Invalidate(Object, Event.MemberProperty);
		});
		Transacted = OnObjectTransacted().AddLambda([Weak](DObject& Object, const FTransactionObjectEvent& Event) {
			if (Event.Type == ETransactionObjectEventType::UndoRedo)
				if (auto Self = Weak.lock()) Self->Rows.Invalidate(Object);
		});
		auto* Editor = GetTransactionEditor();
		auto* Transactor = Editor ? Editor->GetTransactor() : nullptr;
		if (!Transactor) return;
		CommandHistory = Transactor;
		auto Changed = [Weak] {
			if (auto Self = Weak.lock())
				for (const auto& Entry : Self->CommandAttributes)
					if (auto Widget = Entry.lock()) Widget->InvalidateAttributes();
		};
		TransactionChanged = Transactor->OnTransactionStateChanged().AddLambda([Changed](const auto&, auto) { Changed(); });
		UndoBufferChanged = Transactor->OnUndoBufferChanged().AddLambda(Changed);
	}

	auto MDetailsViewBase::Close() -> void
	{
		if (std::exchange(bClosed, true)) return;
		ClearDeferredActions();
		FinishActiveEdit(false);
		if (PropertyChanged.IsValid()) OnObjectPropertyChanged().Remove(PropertyChanged);
		PropertyChanged.Reset();
		if (Transacted.IsValid()) OnObjectTransacted().Remove(Transacted);
		Transacted.Reset();
		if (auto* Transactor = CommandHistory.Get())
		{
			Transactor->OnTransactionStateChanged().Remove(TransactionChanged);
			Transactor->OnUndoBufferChanged().Remove(UndoBufferChanged);
		}
		CommandHistory.Reset();
		++RowGeneration;
		if (IsMounted()) ReplaceContent(nullptr);
		Rows.Clear();
		CommandAttributes.clear();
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
		using EValidation = PropertyEditor::EPropertyDataValidationResult;
		auto Validation = EValidation::DataValid;
		const bool Rebuild = ConsumeRefreshRequest() || bReadOnly != (Args.IsReadOnly && Args.IsReadOnly())
			|| !std::ranges::all_of(DetailLayouts, [](const auto& Layout) { return IsLayoutCurrent(*Layout); });
		// A map-key preview retires its value row. Keep capture until the gesture finishes.
		const bool EditingKey = Active && Active->GetHandle() && Active->GetHandle()->IsMapKey();
		if (!Rebuild && !EditingKey)
			for (const auto& Layout : DetailLayouts)
				Validation = std::max(Validation, Layout->EnsureDataIsValid());

		if (Rebuild || Validation >= EValidation::PropertiesChanged)
		{
			if (!FinishActiveEdit(false) || bClosed) return;
			Build();
			return;
		}
		if (EditingKey || !Form || !Form->Search) return;
		const auto Query = Form->Search->Refresh();
		const bool Project = Validation != EValidation::DataValid || Query != Filter || !Rows.Update()
			|| (!Active && Filters.NeedsRefresh())
			|| (!Query.empty() && std::ranges::any_of(DetailLayouts, [](const auto& Layout) { return Layout->RefreshSearchData(); }));
		if (Project)
		{
			if (!FinishActiveEdit(false) || bClosed) return;
			Filter = Query;
			ShowRows();
		}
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
		else if (Active != Binding)
		{
			// A host handoff can settle the edit before the widget loses capture.
			// Return the accepted value on release without opening another transaction.
			if (Phase == EMonaEdit::Commit || Phase == EMonaEdit::Cancel) return Binding->Read();
			return {};
		}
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
			.WatchObjectChanges = [Weak, RowCurrent](const auto& Widget) {
				if (auto Self = Weak.lock(); Self && RowCurrent()) Self->Rows.WatchObjectChanges(Widget);
			},
			.WatchCommandChanges = [Weak, RowCurrent](const auto& Widget) {
				if (auto Self = Weak.lock(); Self && RowCurrent()) Self->CommandAttributes.emplace_back(Widget);
			}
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
				Rows.Add(Binding, Value, [](FCollectionSize) {});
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
			const auto Caption = Component ? AxisCaption(Row.Label) : std::string{};
			if ((!Value && !Mixed) || bReadOnly || !Binding->IsEditable())
			{
				const std::string Prefix = Component ? Caption + "  " : "";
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
				Rows.Add(Binding, Value, std::move(Display));
				return Label;
			}
			const auto Handle = Component ? Row.StructHandle : Binding->GetHandle();
			if (!OutReset && Handle)
			{
				OutReset = std::make_shared<MButton>(ResetAction(WidgetContext(Owner), Handle));
				OutReset->SetName("ResetToDefault");
				OutReset->SetToolTipText("Reset " + (Component ? Row.Groups.back().Label + " (all axes)" : Row.Label) + " to default");
				OutReset->SetStyleRole(&FMonaStyles::Tool);
				OutReset->SetContent(std::make_shared<MImage>(EditorIcon(EEditorIcon::Reset)),
					{.Padding = {5, 5, 5, 5}, .Horizontal = EMonaAlign::Center, .Vertical = EMonaAlign::Center});
				OutReset->SetCollapsed(!Handle->CanResetToDefault());
			}
			auto Track = [&](auto Display, std::function<void()> ShowMixed = {}) {
				auto UpdateReset = [Handle, Reset = OutReset] {
					if (Reset) Reset->SetCollapsed(!Handle->CanResetToDefault());
				};
				if (ShowMixed) ShowMixed = [Show = std::move(ShowMixed), UpdateReset] { Show(); UpdateReset(); };
				Rows.Add(Binding, Value, [UpdateReset, Display = std::move(Display)](const auto& Current) {
					Display(Current);
					UpdateReset();
				}, std::move(ShowMixed));
			};
			if constexpr (std::is_same_v<T, FNumericPropertyEdit>)
			{
				auto Control = MNumericDrag::Create(Mixed ? *Sample : *Value, MakeMonaNumber(Caption, *Binding),
					[Weak, Version, Binding](EMonaEdit Phase, FNumericValue Next) -> std::optional<FNumericValue> {
						if (auto Self = Weak.lock(); Self && Version == Self->RowGeneration)
							return Self->Edit(Binding, Phase, Next);
						return {};
					});
				auto ShowMixed = [Control, Component] { Control->SetUndetermined(Component ? "Mixed" : "Multiple Values"); };
				if (Mixed) ShowMixed();
				Track([Control](FNumericValue Current) { Control->SetNumber(Current); }, ShowMixed);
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
				Track([Control](bool Current) { Control->SetChecked(Current); }, [Control] { Control->SetChecked({}); });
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
				auto ShowMixed = [Control] { Control->SetSelection({}, "Multiple Values"); };
				if (Mixed) ShowMixed();
				else Display(*Value);
				Track(std::move(Display), ShowMixed);
				return Control;
			}
			return {};
		}, Row.Binding);
	}

	auto MDetailsViewBase::Build() -> void
	{
		++RowGeneration;
		Rows.Clear();
		CommandAttributes.clear();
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
			Form->Search = MSearchBox::Create(Filter, EditorIcon(EEditorIcon::Search), EditorIcon(EEditorIcon::Close));
			Form->Search->GetInput()->SetBubbleUnchangedEscape(true);
			Form->Search->GetInput()->SetName("Search Details");
			Form->Search->GetInput()->SetToolTipText("Search properties and categories");
			// Put results first in keyboard traversal while placing the switches above them.
			auto Area = std::make_shared<MGridPanel>();
			Area->SetColumnFill(0, 1);
			Area->SetRowFill(2, 1);
			// Reserve the options hit target without letting spanning rows widen its track.
			Area->AddChild(Form->Search, {}, {.Padding = {6, 5, 34, 3}});
			Area->AddChild(Form->ResultsSlot, {0, 2});
			auto Tools = std::make_shared<MHorizontalBox>();
			using FFilters = PropertyEditor::FDetailFilters;
			auto Switch = [Weak = WeakView(), Host = std::weak_ptr(Form)](MDetailsForm::FToggle Flag) {
				auto Self = Weak.lock();
				if (!Self || !Self->Form || Self->Form != Host.lock() || !Self->IsCurrent()) return;
				auto& State = Self->Filters;
				State.*Flag = !(State.*Flag);
				State.Dirty = true;
			};
			auto Toggle = [&](const char* Label, const char* Hint, MDetailsForm::FToggle Flag) {
				auto Button = MButton::Create(Label, [Switch, Flag] { Switch(Flag); });
				Button->SetName(Label);
				Button->SetToolTipText(Hint);
				Form->Toggles.emplace_back(Button, Flag);
				Tools->AddChild(Button, FMonaBoxSize::Fill(), {.Padding = {1, 0, 1, 0}});
			};
			Toggle("Favorites", "Show only favorites. Right-click a property to add it.", &FFilters::Favorites);
			Toggle("Modified", "Show only properties different from their defaults", &FFilters::Modified);
			Toggle("Advanced", "Show all advanced properties", &FFilters::Advanced);
			Area->AddChild(Tools, {0, 1}, {.Padding = {4, 0, 4, 1}});
			Form->Options = MButton::Create("", [Weak = WeakView(), Host = std::weak_ptr(Form), Switch] {
				auto Self = Weak.lock();
				auto Panel = Host.lock();
				if (!Self || !Panel || Self->Form != Panel || !Self->IsCurrent()) return;
				std::vector<PropertyEditor::FDetailMenuItem> Items;
				auto Add = [&](std::string Label, MDetailsForm::FToggle Flag) {
					Items.push_back({(Self->Filters.*Flag ? "✓  " : "    ") + Label, [Switch, Flag] { Switch(Flag); }});
				};
				Add("Show Only Favorites", &FFilters::Favorites);
				Add("Show Only Modified Properties", &FFilters::Modified);
				Add("Show All Advanced Properties", &FFilters::Advanced);
				auto Categories = Panel->Results->CategoryActions();
				if (!Categories.empty())
				{
					Items.emplace_back();
					Items.insert(Items.end(), Categories.begin(), Categories.end());
				}
				const auto Bounds = Panel->Options->GetArrangedGeometry().Bounds;
				const FDetailMenuHost Menu{Panel, Panel->Menu, Panel->Search->GetInput()};
				Menu.Open({Bounds.Min.x, Bounds.Max.y}, Panel->Options, std::move(Items));
			});
			Form->Options->SetName("DetailsViewOptions");
			Form->Options->SetToolTipText("View Options");
			Form->Options->SetStyleRole(&FMonaStyles::Tool);
			Form->Options->SetContent(std::make_shared<MImage>(EditorIcon(EEditorIcon::More)), {.Padding = {5, 4, 5, 4}, .Horizontal = EMonaAlign::Center, .Vertical = EMonaAlign::Center});
			Area->AddChild(Form->Options, {}, {.Padding = {0, 5, 4, 3}, .Horizontal = EMonaAlign::End, .Vertical = EMonaAlign::Center});
			Form->AddChild(Area, FMonaBoxSize::Fill());
			ShowRows();
		}
		auto Overlay = std::make_shared<MOverlay>();
		Overlay->AddChild(Form);
		Overlay->AddChild(Form->Menu, 1);
		ReplaceContent(Overlay);
	}

	auto MDetailsViewBase::ShowRows() -> void
	{
		Rows.Clear();
		CommandAttributes.clear();
		Filters.BeginProjection();
		for (const auto& [Button, Flag] : Form->Toggles)
			Button->SetStyleRole(Filters.*Flag ? &FMonaStyles::CheckedTool : &FMonaStyles::Button);
		const bool Filtering = !Filter.empty() || Filters.RestrictsRows();
		const auto Weak = WeakView();
		const auto Version = ++RowGeneration;
		auto Results = std::make_shared<MDetailsRows>();
		const FDetailMenuHost Menu{Form, Form->Menu, Form->Search->GetInput()};
		for (const auto& Layout : DetailLayouts)
		{
			Layout->SetSearchText(Filter);
			Layout->RefreshSearchData();
		}
		const auto Fields = PropertyEditor::BuildDetailRows(DetailLayouts);
		std::vector<std::string> Path{DetailLayouts.front()->GetObject()->GetClass()->GetQualifiedName().ToString()};
		std::vector<std::shared_ptr<MDetailsGroup>> Branch;
		for (const auto& Field : Fields)
		{
			auto* Owner = std::visit([](const auto& Row) { return Row.Owner.Get(); }, Field);
			if (!Owner) continue;
			std::shared_ptr<MButton> Reset;
			std::shared_ptr<MWidget> Control;
			const auto* Property = std::get_if<PropertyEditor::FRetainedPropertyRow>(&Field);
			std::optional<PropertyEditor::FDetailFilterTarget> Target;
			bool Starred = false;
			if (Property)
			{
				const auto Handle = Property->GetHandle();
				if (Handle && Handle->GetEditState() == EPropertyEditState::Hidden)
				{
					// Keep watching the condition even when its entire group is absent.
					Rows.Bind(Handle);
					continue;
				}
				Target.emplace(*Property);
				Starred = Target->IsFavorite();
				if (Filters.Favorites && !Starred) continue;
				if (Target->Advanced && !Filters.Advanced && !Filtering) continue;
				if (Filters.Modified)
				{
					const auto& Compared = Target->Handle;
					if (!Compared) continue;
					const bool Changed = Compared->DiffersFromDefault();
					Rows.Bind(Compared, [Weak, Compared, Changed](bool) {
						if (auto Self = Weak.lock(); Self && Compared->DiffersFromDefault() != Changed)
							Self->Filters.Dirty = true;
						return true;
					});
					if (!Changed) continue;
				}
			}
			else
			{
				if (Filters.RestrictsRows()) continue;
				const auto& Custom = std::get<PropertyEditor::FRetainedCustomRow>(Field);
				Control = Custom.Content.Create(WidgetContext(*Owner));
				if (!Control) continue;
				if (auto Group = std::dynamic_pointer_cast<PropertyEditor::MDetailColumnGroup>(Control))
				{
					Group->ColumnSize = ColumnSize;
					Group->Menu = Menu;
				}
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
				const bool Favorite = Starred && Group.bInlineComponents;
				Path.push_back(Group.Id);
				auto Section = std::make_shared<MDetailsGroup>();
				if (Group.bInlineComponents) Section->Components = Results->NewColumns();
				if (!Filtering)
				{
					const auto It = Expansion.find(Path);
					Section->Initialize(Group, Depth, It == Expansion.end() ? !Group.bInitiallyCollapsed : It->second,
						[Weak, Version, Path](bool Open) {
							if (auto Self = Weak.lock(); Self && Self->RowGeneration == Version) Self->Expansion[Path] = Open;
						}, Favorite);
				}
				else Section->Initialize(Group, Depth, true, {}, Favorite);
				if (!Depth && !Section->Components && !Filtering) Results->RegisterCategory(Section, Menu);
				Append(Section);
				Branch.push_back(std::move(Section));
			}
			const auto Group = !Branch.empty() && Branch.back()->Components ? Branch.back() : nullptr;
			if (Property) Control = MakeValueWidget(*Owner, *Property, Group ? Group->Reset : Reset);
			Results->Controls.push_back(Control);
			std::string Tip;
			if (Property)
			{
				Tip = Property->Label;
				if (!Property->ToolTip.empty()) Tip += "\n" + Property->ToolTip;
				if (!Control->GetToolTip()) Control->SetToolTipText(Tip);
			}
			if (Group)
			{
				if (Group->Components->Values.empty())
				{
					Group->Body->AddChild(WithResetSlot(Group->Components->Grid, Group->Reset));
					if (Target && !Target->Key.empty())
					{
						Group->Band->Open = [Menu, Title = Group->Title, Context = WidgetContext(*Owner),
							Target = *Target](FVector2f Point) {
							if (!Context.IsCurrent()) return;
							const bool Resettable = !Context.bReadOnly && Target.Handle->CanResetToDefault();
							Menu.Open(Point, Title, {
								{"Reset to Default", Resettable ? ResetAction(Context, Target.Handle) : nullptr},
								Target.FavoriteAction(Context)
							});
						};
					}
				}
				if (Property)
				{
					auto Cell = std::make_shared<MDetailAxis>();
					const auto Caption = AxisCaption(Property->Label);
					Cell->Initialize(Control, Caption);
					Control->SetToolTipText(Groups.back().Label + " · " + Tip + "\nRight-click for property actions");
					const auto Context = WidgetContext(*Owner);
					Cell->Open = PropertyEditor::PropertyMenu(Menu, Context, *Property, Control, Target->FavoriteAction(Context), Caption);
					Control = Cell;
				}
				Group->Components->Add(Control);
				continue;
			}
			const auto FieldControl = Control;
			if (Reset) Control = WithResetSlot(Control, Reset);
			if (Property && Property->StructHandle)
				Append(PropertyEditor::MakeColorEditor(Property->StructHandle, WidgetContext(*Owner), Rows));
			if (Property && !std::holds_alternative<std::shared_ptr<PropertyEditor::FCollectionPropertyEdit>>(Property->Binding))
			{
				auto Columns = Results->NewColumns();
				auto Caption = Property->Label;
				if (!Groups.empty() && Caption.starts_with(Groups.back().Label + " "))
					Caption.erase(0, Groups.back().Label.size() + 1);
				if (Starred) Caption = "★ " + Caption;
				auto Label = std::make_shared<MEllipsisLabel>(Caption);
				Label->SetToolTipText(Tip);
				Columns->SetLabel(Label, ColumnSize);
				Columns->Add(Control);
				auto Surface = std::make_shared<MDetailRow>();
				Surface->ReplaceContent(Columns->Grid);
				const auto Context = WidgetContext(*Owner);
				Surface->Open = PropertyEditor::PropertyMenu(Menu, Context, *Property, FieldControl, Target->FavoriteAction(Context));
				Append(Surface);
			}
			else Append(Control);
		}
		if (Results->Controls.empty())
			Results->AddChild(std::make_shared<MWrappedLabel>(!Filtering ? "No supported properties."
				: Filters.Favorites && Filter.empty() && !Filters.Modified ? "No favorites here. Right-click a property to add it."
				: "No matching properties.", &FMonaStyles::Caption));
		if (!bReadOnly && Args.Commands)
		{
			auto History = std::make_shared<MHorizontalBox>();
			for (const auto& Command : {Args.Commands->Undo, Args.Commands->Redo})
			{
				auto Button = MButton::Create(Command->Name, [Weak, Version, Command] {
					if (auto Self = Weak.lock(); Self && Version == Self->RowGeneration && Self->IsCurrent())
						Self->Args.Commands->Actions->TryExecuteAction(Command);
				});
				Button->BindCollapsed(TAttribute<bool>::CreateLambda([Actions = std::weak_ptr(Args.Commands->Actions), Command] {
					const auto List = Actions.lock();
					return !List || !List->CanExecuteAction(Command);
				}));
				CommandAttributes.emplace_back(Button);
				Button->SetStyleRole(&FMonaStyles::Tool);
				History->AddChild(Button);
			}
			Results->AddChild(History);
		}
		if (!Form->Menu->IsCollapsed()) Form->Menu->Close();
		Form->Results = Results;
		Form->ResultsSlot->SetContent(Results);
	}
}
