#include "PropertyEditor/MDetailsViewBase.h"
#include "PropertyEditor/MDetailsRows.h"
#include "DObject/Class.h"
#include "DObject/Property.h"
#include "DObject/ObjectDelegates.h"
#include "DObject/PropertyChange.h"
#include "Engine/Actor.h"
#include "EditorIcons.h"
#include "Editor/EditorHistoryCommands.h"
#include "DObject/TransactionObjectEvent.h"
#include "Mona.h"
#include "Rendering/MonaReview.h"
#include "Widgets/MSearchBox.h"

namespace Durin
{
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
		std::shared_ptr<PropertyEditor::MDetailsRows> Results;
		std::shared_ptr<MModalLayer> Menu = std::make_shared<MModalLayer>();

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

	auto MDetailsViewBase::Construct(FArguments InArgs) -> bool
	{
		Args = std::move(InArgs);
		const auto Weak = WeakView();
		PropertyChanged = OnObjectPropertyChanged().AddLambda([Weak](DObject& Object, const auto& Event) {
			if (auto Self = Weak.lock()) Self->Rows.Invalidate(Object, Event.MemberProperty);
		});
		Transacted = OnObjectTransacted().AddLambda([Weak](DObject& Object, const FTransactionObjectEvent& Event) {
			if (Event.Type == ETransactionObjectEventType::UndoRedo)
				if (auto Self = Weak.lock()) Self->Rows.Invalidate(Object);
		});
		return true;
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
		std::string Error;
		if (Binding->Finish(bCommit && IsCurrent(), Error)) return true;
		ReportError(std::move(Error));
		return false;
	}

	auto MDetailsViewBase::Tick(const FMonaGeometry&, double, float) -> void
	{
		if (bClosed || !IsMounted() || bUpdating) return;
		const Mona::Review::FPanelScope Timing(Mona::Review::FPanelScope::EPanel::Details);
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
		const bool Project = !Rows.Update() || Validation != EValidation::DataValid
			|| (!Active && Filters.NeedsRefresh())
			|| (!Filter.empty() && std::ranges::any_of(DetailLayouts, [](const auto& Layout) { return Layout->RefreshSearchData(); }));
		if (Project)
		{
			ShowRows();
			if (Active && ActiveRow.expired()) FinishActiveEdit(false);
		}
	}

	auto MDetailsViewBase::Edit(const std::shared_ptr<FBinding>& Binding, EMonaEdit Phase, FNumericValue Value)
		-> std::optional<FNumericValue>
	{
		std::string Error;
		if (Phase == EMonaEdit::Begin)
		{
			if (Active || !IsCurrent() || !Prepare() || !IsCurrent()) return {};
			if (!Binding->Begin(Error, Value))
			{
				if (!Error.empty()) ReportError(std::move(Error));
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

	auto MDetailsViewBase::WidgetContext(DObject& Owner, std::weak_ptr<PropertyEditor::FDetailRowInstance> Row) -> FDetailWidgetContext
	{
		const auto Weak = WeakView();
		auto Current = [Weak, Row, Version = RowGeneration, Target = TWeakObjectPtr<DObject>(&Owner)] {
			auto Self = Weak.lock();
			const auto Item = Row.lock();
			return Self && Item && Item->Bindings.Current && Self->RowGeneration == Version && Target.Get() && Self->IsCurrent();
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
		};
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
			Form->Search = MNew<MSearchBox>(MSearchBox::FArguments{}
				.SearchIcon(EditorIcon(EEditorIcon::Search))
				.ClearIcon(EditorIcon(EEditorIcon::Close))
				.InitialText(Filter)
				.OnTextChanged([Weak = WeakView(), Host = std::weak_ptr(Form)](std::string_view Text) {
					if (auto Self = Weak.lock(); Self && Self->Form == Host.lock())
					{
						Self->Filter = Text;
						Self->Filters.Dirty = true;
					}
				}));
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
				auto Button = MNew<MButton>({.Caption = Label, .OnClick = [Switch, Flag] { Switch(Flag); }});
				Button->SetName(Label);
				Button->SetToolTipText(Hint);
				Form->Toggles.emplace_back(Button, Flag);
				Tools->AddChild(Button, FMonaBoxSize::Fill(), {.Padding = {1, 0, 1, 0}});
			};
			Toggle("Favorites", "Show only favorites. Right-click a property to add it.", &FFilters::Favorites);
			Toggle("Modified", "Show only properties different from their defaults", &FFilters::Modified);
			Toggle("Advanced", "Show all advanced properties", &FFilters::Advanced);
			Area->AddChild(Tools, {0, 1}, {.Padding = {4, 0, 4, 1}});
			Form->Options = MNew<MButton>({.Caption = "", .OnClick = [Weak = WeakView(), Host = std::weak_ptr(Form), Switch] {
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
				const PropertyEditor::FDetailMenuHost Menu{Panel, Panel->Menu, Panel->Search->GetInput()};
				Menu.Open({Bounds.Min.x, Bounds.Max.y}, Panel->Options, std::move(Items));
			}});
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

	auto MDetailsViewBase::AddHistory(MScrollBox& Results) -> void
	{
		if (bReadOnly || !Args.Commands) return;
		const auto Weak = WeakView();
		const auto Version = RowGeneration;
		auto History = std::make_shared<MHorizontalBox>();
		for (const auto& Command : {Args.Commands->Undo, Args.Commands->Redo})
		{
			auto Button = MNew<MButton>({.Caption = Command->Name, .OnClick = [Weak, Version, Command] {
				if (auto Self = Weak.lock(); Self && Version == Self->RowGeneration && Self->IsCurrent())
					Self->Args.Commands->Actions->TryExecuteAction(Command);
			}});
			Button->SetCollapsed(TAttribute<bool>::CreateLambda([Actions = std::weak_ptr(Args.Commands->Actions), Command] {
				const auto List = Actions.lock();
				return !List || !List->CanExecuteAction(Command);
			}));
			Button->SetStyleRole(&FMonaStyles::Tool);
			History->AddChild(Button);
		}
		Results.AddChild(History);
	}

	auto MDetailsViewBase::ShowRows() -> void
	{
		Filters.BeginProjection();
		for (const auto& [Button, Flag] : Form->Toggles)
			Button->SetStyleRole(Filters.*Flag ? &FMonaStyles::CheckedTool : &FMonaStyles::Button);
		const auto Weak = WeakView();
		const auto Version = RowGeneration;
		for (const auto& Layout : DetailLayouts)
		{
			Layout->SetSearchText(Filter);
			Layout->RefreshSearchData();
		}
		const bool First = !Form->Results;
		if (First) Form->Results = std::make_shared<PropertyEditor::MDetailsRows>();
		const auto& Results = Form->Results;
		Results->Populate(GenerateDetailNodes(DetailLayouts),
			DetailLayouts.front()->GetObject()->GetClass()->GetQualifiedName().ToString(), {
				.Rows = Rows, .Filters = Filters, .Searching = !Filter.empty(),
				.Expansion = Expansion, .ColumnSize = ColumnSize,
				.Menu = {Form, Form->Menu, Form->Search->GetInput()}, .ContextActor = ContextActor,
				.WidgetContext = [this](DObject& Owner, auto Row) { return WidgetContext(Owner, Row); },
				.EditNumber = [Weak, Version](auto Row, const std::shared_ptr<FBinding>& Binding, EMonaEdit Phase, FNumericValue Next)
					-> std::optional<FNumericValue> {
					const auto Item = Row.lock();
					auto Self = Weak.lock();
					if (!Item || !Item->Bindings.Current || !Self || Version != Self->RowGeneration) return {};
					auto Result = Self->Edit(Binding, Phase, Next);
					if (Phase == EMonaEdit::Begin && Result) Self->ActiveRow = Item;
					return Result;
				},
				.SaveExpansion = [Weak, Version](const auto& Path, bool Open) {
					if (auto Self = Weak.lock(); Self && Version == Self->RowGeneration) Self->Expansion[Path] = Open;
				},
				.ModifiedChanged = [Weak, Version] {
					if (auto Self = Weak.lock(); Self && Version == Self->RowGeneration) Self->Filters.Dirty = true;
				}
			});
		if (!Form->Menu->IsCollapsed()) Form->Menu->Close();
		if (First)
		{
			AddHistory(*Results);
			Form->ResultsSlot->SetContent(Results);
		}
	}
}
