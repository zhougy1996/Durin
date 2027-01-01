#include "PropertyEditor/MDetailsViewBase.h"
#include "Styling/MonaButtonStyle.h"
#include "Styling/MonaCoreStyle.h"
#include "PropertyEditor/DetailRowLayout.h"
#include "PropertyEditor/DetailFilter.h"
#include "PropertyEditor/DetailLayoutNode.h"
#include "DObject/Class.h"
#include "DObject/Property.h"
#include "DObject/ObjectDelegates.h"
#include "DObject/PropertyChange.h"
#include "Engine/Actor.h"
#include "EditorIcons.h"
#include "EditorToolbar.h"
#include "Widgets/MResponsiveRow.h"
#include "Editor/EditorHistoryCommands.h"
#include "DObject/TransactionObjectEvent.h"
#include "Mona.h"
#include "Widgets/MSearchBox.h"
#include "Widgets/MButton.h"
#include "Widgets/MLabel.h"
#include "Widgets/MNumericDrag.h"
#include "Widgets/SMenuAnchor.h"

namespace Durin
{
	class MDetailsViewBase::MDetailsForm final : public MVerticalBox
	{
	public:
		explicit MDetailsForm(const FEditorHistoryCommands* Commands) { if (Commands) History = Commands->Actions; }
		auto DisableHistory() -> void { History.reset(); }
		std::shared_ptr<MSearchBox> Search;
		std::shared_ptr<SMenuAnchor> Options;
		bool FiltersActive = false;
		auto OnStyleChanged() -> void override
		{
			if (!Options) return;
			if (FiltersActive) Options->SetFrameStyle(MonaCoreStyle::Resolve(GetStyleSet()).GetWidgetStyle<FMonaButtonStyle>("CheckedTool").Frame);
			else Options->ClearFrameStyle();
		}
		std::shared_ptr<MSizeBox> ResultsSlot = MNew<MSizeBox>({});
		using FToggle = bool PropertyEditor::FDetailFilters::*;
		std::vector<std::pair<std::shared_ptr<MButton>, FToggle>> Toggles;
		std::weak_ptr<MDetailsViewBase> View;

	private:
		auto GetCommandList() const -> std::shared_ptr<const FUICommandList> override
		{
			auto Owner = View.lock();
			return Owner && Owner->HasCapturedRow() ? nullptr : History.lock();
		}

		std::weak_ptr<const FUICommandList> History;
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

	auto MDetailsViewBase::Construct(FArguments InArgs) -> void
	{
		Args = std::move(InArgs);
		const auto Weak = WeakView();
		PropertyChanged = OnObjectPropertyChanged().AddLambda([Weak](DObject& Object, const auto& Event) {
			if (auto Self = Weak.lock(); Self && Self->DetailTree)
			{
				Self->FilterBindings.Invalidate(Object, Event.MemberProperty);
				Self->EditorBindings.Invalidate(Object, Event.MemberProperty);
			}
		});
		Transacted = OnObjectTransacted().AddLambda([Weak](DObject& Object, const FTransactionObjectEvent& Event) {
			if (Event.Type != ETransactionObjectEventType::UndoRedo) return;
			if (auto Self = Weak.lock(); Self && Self->DetailTree)
			{
				Self->FilterBindings.Invalidate(Object);
				Self->EditorBindings.Invalidate(Object);
			}
		});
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
		Form.reset();
		RetireTree();
		DetailLayouts.Builders.clear();
		SelectedObjects.clear();
	}

	auto MDetailsViewBase::IsCurrent() const -> bool
	{
		return !bClosed && IsMounted() && !DetailLayouts.Builders.empty() && (!Args.IsCurrent || Args.IsCurrent())
			&& bReadOnly == (Args.IsReadOnly && Args.IsReadOnly())
			&& std::ranges::all_of(SelectedObjects, [](const auto& Target) { return Target.IsValid(); })
			&& std::ranges::all_of(DetailLayouts.Builders, [](const auto& Layout) { return IsLayoutCurrent(*Layout); });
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
		bUpdating = true;
		struct FReset { bool& Flag; ~FReset() { Flag = false; } } Reset{bUpdating};
		RunDeferredActions();
		if (bClosed || !IsMounted()) return;
		using EValidation = PropertyEditor::EPropertyDataValidationResult;
		auto Validation = EValidation::DataValid;
		const bool Rebuild = ConsumeRefreshRequest() || bReadOnly != (Args.IsReadOnly && Args.IsReadOnly())
			|| !std::ranges::all_of(DetailLayouts.Builders, [](const auto& Layout) { return IsLayoutCurrent(*Layout); });
		// A map-key preview retires its value row. Keep capture until the gesture finishes.
		const bool EditingKey = Active && Active->GetHandle() && Active->GetHandle()->IsMapKey();
		if (!Rebuild && !EditingKey)
			for (const auto& Layout : DetailLayouts.Builders)
				Validation = std::max(Validation, Layout->EnsureDataIsValid());

		if (Rebuild || Validation >= EValidation::PropertiesChanged)
		{
			if (!FinishActiveEdit(false) || bClosed) return;
			Build();
			return;
		}
		if (EditingKey || !Form || !Form->Search) return;
		// Releasing capture only invalidates paint. Finish any column reflow deferred during the drag.
		if (ColumnSize->bDeferReflow && !HasCapturedRow())
			Invalidate(EMonaInvalidateWidgetReason::Arrange);
		// Conditions can depend on owners outside the selection. Only a new epoch
		// needs a permission pass, including filtered and offscreen properties.
		bool PermissionsChanged = false;
		const auto Epoch = GetPropertyEditStateEpoch();
		if (std::exchange(PermissionEpoch, Epoch) != Epoch)
			for (const auto& Node : Permissions)
				PermissionsChanged |= Node->RefreshPermission(Epoch);
		const bool FilterCurrent = FilterBindings.Update();
		const bool Project = !EditorBindings.Update() || !FilterCurrent || PermissionsChanged || Validation != EValidation::DataValid
			|| (!Active && Filters.NeedsRefresh())
			|| (!Filter.empty() && std::ranges::any_of(DetailLayouts.Builders, [](const auto& Layout) { return Layout->RefreshSearchData(); }));
		if (Project)
		{
			UpdateFilteredDetails();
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

	auto MDetailsViewBase::WidgetContext(DObject& Owner, std::weak_ptr<MDetailTableRowBase> Row) -> FDetailWidgetContext
	{
		const auto Weak = WeakView();
		auto Current = [Weak, Row, Version = RowGeneration, Target = TWeakObjectPtr<DObject>(&Owner)] {
			auto Self = Weak.lock();
			const auto Item = Row.lock();
			return Self && Item && Item->Bindings.Current && Self->Nodes.contains(Item->Node.lock()) && Self->RowGeneration == Version && Target.Get() && Self->IsCurrent();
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
		if (Form) ReplaceContent(nullptr);
		RetireTree();
		DetailLayouts.Builders.clear();
		Form = std::make_shared<MDetailsForm>(Args.Commands);
		Form->View = WeakView();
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
				Form->AddSlot({.Content = MNew<MLabel>({.Text = "Read only", .Role = "Caption"}), .Layout = {.Padding = PropertyEditor::DetailSingleColumnPadding}});
			}
			Form->Search = MNew<MSearchBox>(MSearchBox::FArguments{}
				.SearchIcon(EditorIcon(EEditorIcon::Search))
				.ClearIcon(EditorIcon(EEditorIcon::Close))
				.InitialText(Filter)
				.HintText("Search Properties")
				.OnTextChanged([Weak = WeakView(), Host = std::weak_ptr(Form)](std::string_view Text) {
					if (auto Self = Weak.lock(); Self && Self->Form == Host.lock())
					{
						Self->Filter = Text;
						Self->Filters.Dirty = true;
					}
				}));
			Form->Search->GetInput()->SetName("Search Details");
			Form->Search->GetInput()->SetToolTipText("Search properties and categories");
			using FFilters = PropertyEditor::FDetailFilters;
			auto Switch = [Weak = WeakView(), Host = std::weak_ptr(Form)](MDetailsForm::FToggle Flag) {
				auto Self = Weak.lock();
				if (!Self || !Self->Form || Self->Form != Host.lock() || !Self->IsCurrent()) return;
				auto& State = Self->Filters;
				State.*Flag = !(State.*Flag);
				State.Dirty = true;
			};
			auto Menu = [Weak = WeakView(), Host = std::weak_ptr(Form), Switch] {
				FMenuEntries Items;
				auto Self = Weak.lock();
				auto Panel = Host.lock();
				if (!Self || !Panel || Self->Form != Panel || !Self->IsCurrent()) return Items;
				auto Add = [&](const char* Label, MDetailsForm::FToggle Flag) {
					Items.push_back({Label, {.Execute = [Switch, Flag] { Switch(Flag); }, .IsChecked = [Weak, Flag] {
						auto View = Weak.lock();
						return View && View->Filters.*Flag;
					}}});
				};
				Add("Favorites", &FFilters::Favorites);
				Add("Modified", &FFilters::Modified);
				Add("Advanced", &FFilters::Advanced);
				for (auto& Item : Self->CategoryActions())
					Items.push_back({std::move(Item.Label), {std::move(Item.Execute)}});
				return Items;
			};
			auto Tools = MNew<MHorizontalBox>({});
			auto Toggle = [&](const char* Label, const char* Hint, EEditorIcon Icon, MDetailsForm::FToggle Flag) {
				auto Button = MNew<MButton>({.OnClick = [Switch, Flag] { Switch(Flag); }});
				Button->SetContent(MNew<MEditorIcon>({.Icon = Icon}), {.Padding = {5, 5, 5, 5}});
				Button->SetName(Label);
				Button->SetToolTipText(Hint);
				Form->Toggles.emplace_back(Button, Flag);
				Tools->AddSlot({.Content = Button});
			};
			Toggle("Favorites", "Show only favorites. Right-click a property to add it.", EEditorIcon::Favorite, &FFilters::Favorites);
			Toggle("Modified", "Show only properties different from their defaults", EEditorIcon::Modified, &FFilters::Modified);
			Toggle("Advanced", "Show all advanced properties", EEditorIcon::Advanced, &FFilters::Advanced);
			auto FullOptions = MNew<SMenuAnchor>({.Caption = "…", .OnGetEntries = Menu});
			FullOptions->SetToolTipText("View Options");
			Tools->AddSlot({.Content = FullOptions});
			Form->Options = MNew<SMenuAnchor>({.Caption = "…", .OnGetEntries = std::move(Menu)});
			Form->Options->SetName("DetailsViewOptions");
			Form->Options->SetToolTipText("View Options");
			Form->AddSlot({.Content = MNew<MResponsiveRow>({.Field = Form->Search,
				.Choices = {{Tools, 96, FullOptions}, {Form->Options, MSearchBox::MinWidth}}}), .Layout = {.Padding = {6, 3, 6, 3}}});
			Form->AddSlot({.Content = Form->ResultsSlot, .Placement = FMonaBoxSize::Fill()});
			MenuHost = {Form, Form->Search->GetInput()};
			ConstructTreeView();
			Form->ResultsSlot->SetContent(DetailTree);
			UpdateFilteredDetails();
		}
		ReplaceContent(Form);
	}

	auto MDetailsViewBase::UpdateFilteredDetails() -> void
	{
		if (!Anchor) Anchor = DetailTree->CaptureScrollAnchor();
		Filters.BeginProjection();
		const bool Filtered = Filters.RestrictsRows() || Filters.Advanced;
		if (std::exchange(Form->FiltersActive, Filtered) != Filtered) Form->OnStyleChanged();
		for (const auto& [Button, Flag] : Form->Toggles)
			Button->SetStyleName(Filters.*Flag ? "CheckedTool" : "Tool");
		const auto Weak = WeakView();
		const auto Version = RowGeneration;
		for (const auto& Layout : DetailLayouts.Builders)
		{
			Layout->SetSearchText(Filter);
			Layout->RefreshSearchData();
		}
		auto Next = std::make_unique<PropertyEditor::FDetailBindingSet>();
		Permissions.clear();
		PermissionEpoch = GetPropertyEditStateEpoch();
		FDetailFilter Query{Filters, !Filter.empty(), Args.bShowFunctions, PermissionEpoch, Permissions, *Next, [Weak, Version] {
			if (auto Self = Weak.lock(); Self && Version == Self->RowGeneration) Self->Filters.Dirty = true;
		}};
		Nodes.clear();
		RootTreeNodes = DetailLayouts.FilterDetailLayout(Query);
		FilterBindings = {};
		Watches = std::move(Next);
		FilterBindings.Include(*Watches);
		PublishDetails(Query.Filtering());
	}
}
