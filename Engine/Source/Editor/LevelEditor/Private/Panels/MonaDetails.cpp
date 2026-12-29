#include "Panels/MonaDetails.h"
#include "PropertyEditor/DetailRowLayout.h"

#include "Components/CameraComponent.h"
#include "Components/LightComponent.h"
#include "Components/MeshComponent.h"
#include "Components/SceneComponent.h"
#include "DObject/Class.h"
#include "Templates/GuardValue.h"
#include "Widgets/MSearchBox.h"
#include "Widgets/MResponsiveRow.h"
#include "Widgets/MTableView.h"
#include "Widgets/MSplitter.h"
#include "Settings/LevelEditorWorkspaceSettings.h"
#include "Engine/Actor.h"
#include "Engine/Level.h"
#include "Widgets/MLevelRenameEntry.h"
#include "Workspace/LevelEditorCommands.h"
#include "LevelEditorSelectionSet.h"
#include "ILevelEditor.h"
#include "Panels/DetailsPanelTargeting.h"
#include "Mona.h"
#include "Transactions/Transactor.h"
#include "EditorIcons.h"
#include "EditorToolbar.h"
#include "Widgets/MTreeRow.h"
#include "Widgets/MWidget.h"

namespace Durin::LevelEditor
{
	namespace
	{
		auto Attachment(DActorComponent* Component) -> TObjectKey<DActorComponent>
		{
			auto* Scene = Cast<DSceneComponent>(Component);
			return TObjectKey<DActorComponent>(Scene ? Scene->GetAttachParent() : nullptr);
		}

		auto ComponentIcon(DActorComponent& Component) -> EEditorIcon
		{
			if (Component.IsA(DCameraComponent::StaticClass())) return EEditorIcon::Camera;
			if (Component.IsA(DLightComponent::StaticClass())) return EEditorIcon::Light;
			if (Component.IsA(DMeshComponent::StaticClass())) return EEditorIcon::Mesh;
			return EEditorIcon::Grid;
		}

		class MActorTitle final : public MEditableText
		{
		public:
			using MEditableText::MEditableText;
			auto IsTextInputActive() const -> bool override { return IsEditingText(); }

		private:
			auto OnInput(const FMonaInput& Event) -> FMonaReply override
			{
				if (IsEditingText()) return MEditableText::OnInput(Event);
				const bool Down = Event.Type == EMonaInput::Down;
				if ((Down && Event.bDoubleClick) || (Event.Type == EMonaInput::KeyDown && Event.Key == EKey::F2)
					|| Event.IsSubmit())
				{
					BeginText(GetText(), true);
					return {.bHandled = true, .bFocus = true};
				}
				return {.bHandled = Down || Event.Type == EMonaInput::Up, .bFocus = Down};
			}

			auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
			{
				if (IsEditingText()) return MEditableText::OnPaint(Out, Bounds, Clip);
				const auto& Frame = FMonaStyleSet::Resolve(GetStyleSet()).Tool.Frame;
				Frame.Resolve(*this).Paint(Out, Bounds, Clip);
				if (HasFocus()) Frame.PaintFocus(Out, Bounds, Clip, true);
			}
		};

		class MComponentTree final : public MVerticalBox
		{
		public:
			std::shared_ptr<FMonaUICommandList> Commands;
			static constexpr float RowHeight = MTreeRow::CompactHeight;
			std::shared_ptr<MSizeBox> Box = std::make_shared<MSizeBox>();
			std::shared_ptr<MTreeView> Tree;
			bool RestoreFocus = false;
			float Share = 0;
			float Extent = 0;
			float Maximum = RowHeight;
			std::function<void(float)> CommitShare;

			auto HasDynamicChildren() const -> bool override { return true; }
			auto UpdateChildrenAfterLayout() -> void override
			{
				// Leave room for search and property editing even in a shallow dock.
				Extent = GetParent()->GetArrangedGeometry().GetLocalSize().y;
				const float Capacity = std::clamp(std::floor(Extent / (4 * RowHeight)), 1.f, 5.f);
				const float Rows = std::clamp(float(Tree->GetItemsSource()->GetItems().size()), 1.f, Capacity);
				Maximum = std::max(RowHeight, std::min(Extent * 0.65f, Extent - 170.f));
				const float Desired = Share > 0 ? Extent * Share : Rows * RowHeight;
				Box->SetConstraints({}, {.Override = std::clamp(Desired, RowHeight, Maximum)});
				if (std::exchange(RestoreFocus, false)) Tree->RequestFocus();
			}

			auto GetCommandList() const -> std::shared_ptr<const FMonaUICommandList> override
			{
				return Tree->HasFocus() ? Commands : nullptr;
			}
		};

		// Only the header is owned by LevelEditor. The property form allocates the remaining space.
		class MComponentHeightHandle final : public MSplitterHandle
		{
		public:
			explicit MComponentHeightHandle(std::shared_ptr<MComponentTree> InRow)
				: MSplitterHandle(EMonaOrientation::Vertical), Row(std::move(InRow))
			{
				SetName("ComponentTreeHeight");
				SetToolTipText("Drag to resize the component tree. Double-click for automatic height.");
			}

		private:
			auto SupportsKeyboardFocus() const -> bool override { return IsDragging(); }
			auto GetRange() const -> FRange override
			{
				const float Minimum = std::max(Row->RowHeight, Row->Extent * FLevelEditorWorkspaceSettings::MinimumDetailsPaneRatio);
				return {Row->Extent, Minimum, Row->Maximum, Row->Tree->GetScrollMetrics().Viewport, Row->Share};
			}
			auto ChangeShare(float Share, EChange Change) -> void override
			{
				Row->Share = Share;
				if (Change != EChange::Preview) Row->RestoreFocus = HasFocus();
				if (Change == EChange::Commit) Row->CommitShare(Share);
			}
			auto ResetShare() -> bool override
			{
				ChangeShare(0, EChange::Commit);
				return true;
			}
			std::shared_ptr<MComponentTree> Row;
		};
	}

	FMonaDetails::~FMonaDetails() { Close(); }

	struct FMonaDetails::MSurface final : MOverlay
	{
		explicit MSurface(std::weak_ptr<FMonaDetails> InOwner) : Owner(std::move(InOwner)) {}
		std::weak_ptr<FMonaDetails> Owner;
		bool bFocusSearch = false;

		auto CanTick() const -> bool override { return true; }
		auto Tick(const FMonaGeometry&, double, float) -> void override
		{
			auto Panel = Owner.lock();
			if (!Panel || Panel->Surface.get() != this) return;
			Panel->UpdateSelection();
			// The child view applies this selection during its own tick.
			if (bFocusSearch || Panel->FocusTree || Panel->RenameEntry || !Panel->PendingRename.Part.IsNull())
				RequestWidgetUpdate();
		}

		auto OnWidgetUpdate() -> void override
		{
			auto Panel = Owner.lock();
			if (!Panel || Panel->Surface.get() != this || IsEffectivelyCollapsed()) return;
			Panel->RefreshComponentRename();
			Panel->FocusTree = false;
			if (std::exchange(bFocusSearch, false) && IsMounted() && Panel->Surface.get() == this && Panel->View)
				Panel->View->FocusSearch();
		}
	};

	auto FMonaDetails::RequestFocus() -> void
	{
		if (Surface && Surface->IsMounted()) Surface->bFocusSearch = true;
	}

	auto FMonaDetails::Content(DTransactor& History) -> std::shared_ptr<MWidget>
	{
		if (!View)
		{
			const auto Weak = weak_from_this();
			Transactions = &History;
			Undo = History.OnUndo().AddLambda([Weak](const FTransactionContext& Event, bool Success) {
				if (auto Self = Weak.lock(); Self && Success) Self->ReplayEdit(Event.TransactionId, false);
			});
			Redo = History.OnRedo().AddLambda([Weak](const FTransactionContext& Event, bool Success) {
				if (auto Self = Weak.lock(); Self && Success) Self->ReplayEdit(Event.TransactionId, true);
			});
			View = CreateDetailView({
				.bIncludeTransient = false,
				.IsReadOnly = [Weak] { auto Self = Weak.lock(); return !Self || Self->Selection.bReadOnly; },
				.IsCurrent = [Weak] { auto Self = Weak.lock(); return Self && Self->IsSelectionCurrent(); },
				.ReportError = [Weak](std::string Error) {
					if (auto Self = Weak.lock()) Self->Editor.ReportEditError(std::move(Error));
				},
				.BuildHeader = [Weak](const auto& Header) {
					auto Self = Weak.lock();
					return Self ? Self->BuildHeader(Header) : FDetailsViewHeader{};
				},
				.CreateHostContext = [Weak]() -> std::shared_ptr<IDetailHostContext> {
					auto Self = Weak.lock();
					return Self ? std::make_shared<FLevelDetailHostContext>(Self->Editor) : nullptr;
				},
				.Commands = &Commands
			});
			Surface = std::make_shared<MSurface>(Weak);
			ComponentLayer = std::make_shared<MModalLayer>();
			Surface->AddChild(View->AsWidget());
			Surface->AddChild(ComponentLayer, 1);
		}
		return Surface;
	}

	auto FMonaDetails::UndoId() const -> FTransactionId
	{
		auto* History = Transactions.Get();
		return History ? History->GetUndoContext(false).TransactionId : 0;
	}

	auto FMonaDetails::RecordEdit(FTransactionId Previous, FPartSelection Before) -> void
	{
		const auto Id = UndoId();
		if (!Id || Id == Previous) return;
		// Bound discarded redo snapshots by the queue size without scanning it on every edit.
		auto& History = *Transactions.Get();
		if (PartEdits.size() >= History.GetQueueLength())
		{
			std::unordered_set<FTransactionId> Live;
			for (size_t I = 0; I < History.GetQueueLength(); ++I)
				if (auto* Entry = History.GetTransaction(I)) Live.insert(Entry->GetId());
			std::erase_if(PartEdits, [&](const auto& Entry) { return !Live.contains(Entry.first); });
		}
		PartEdits.emplace(Id, FPartEdit{Selection.Actor, std::move(Before), {SelectedParts, RangeAnchor}, CaptureScroll()});
	}

	auto FMonaDetails::ReplayEdit(FTransactionId Id, bool Forward) -> void
	{
		auto It = PartEdits.find(Id);
		if (It == PartEdits.end()) return;
		const auto& Edit = It->second;
		const auto Target = Selected();
		if (Target.bMultiple || Target.Actor != Edit.Actor) return;
		auto [Parts, Anchor] = Forward ? Edit.After : Edit.Before;
		auto* Actor = Edit.Actor.ResolveObjectPtr();
		auto Missing = [Actor](FPart Key) {
			return !DetailsPanelTargeting::ResolveSelectedComponent(Actor, Key.ResolveObjectPtr());
		};
		std::erase_if(Parts, Missing);
		SelectParts(std::move(Parts), Missing(Anchor) ? FPart{} : Anchor, false);
		PartsChanged = true;
		RevealPart = true;
		if (Forward) ReplayScroll.reset();
		else ReplayScroll = Edit.Scroll;
	}

	auto FMonaDetails::UpdateSelection() -> void
	{
		auto Current = View;
		if (!Current) return;
		auto Next = Selected();
		if (Locked && Next.Actor.IsNull())
		{
			Locked.reset();
			Next = Selected();
		}
		// SetObjects and Tick may replace the header. Preserve keyboard ownership only on the same Actor.
		if (auto Tree = ComponentTree.lock(); Tree && Tree->HasFocus() && Selection.Actor == Next.Actor)
			FocusTree = true;
		if (std::exchange(PartsChanged, false) || Next != Selection || !IsHeaderCurrent())
		{
			Selection = std::move(Next);
			if (SelectedParts.empty() || SelectedParts.front() != Selection.Component || Selection.bGenerated)
			{
				SelectedParts.clear();
				RangeAnchor = Selection.Component;
				if (!Selection.Component.IsNull()) SelectedParts.push_back(Selection.Component);
			}
			else
			{
				auto* Owner = Selection.Actor.ResolveObjectPtr();
				std::erase_if(SelectedParts, [Owner](FPart Key) {
					auto* Part = DetailsPanelTargeting::ResolveSelectedComponent(Owner, Key.ResolveObjectPtr());
					return !Part || Part->GetCreationMethod() == EComponentCreationMethod::Generated;
				});
			}
			std::vector<DObject*> Objects;
			if (auto* Target = Selection.InspectedObject()) Objects.push_back(Target);
			for (const auto& Part : SelectedParts)
				if (Part != Selection.Component) Objects.push_back(Part.ResolveObjectPtr());
			for (const auto& Key : Selection.Actors)
				if (Key != Selection.Actor) Objects.push_back(Key.ResolveObjectPtr());
			Current->SetObjects(Objects, true);
		}
	}

	auto FMonaDetails::Settle(bool bCommit) -> bool
	{
		auto Current = View;
		return !Current || Current->FinishActiveEdit(bCommit);
	}

	auto FMonaDetails::Close() -> void
	{
		if (auto* History = Transactions.Get())
		{
			History->OnUndo().Remove(Undo);
			History->OnRedo().Remove(Redo);
		}
		Transactions.Reset();
		PartEdits.clear();
		TreeStates.clear();
		ComponentFilter.clear();
		Ids.clear();
		TreeActor = {};
		ReplayScroll.reset();
		RevealPart = false;
		if (ComponentLayer) ComponentLayer->Close();
		ComponentLayer.reset();
		Surface.reset();
		if (auto Old = std::exchange(View, {})) Old->Close();
		CurrentHeader.reset();
		Selection = {};
		SelectedParts.clear();
		RangeAnchor = {};
		ComponentTree.reset();
		EditingRow.reset();
		RenameEntry.reset();
		PendingRename = {};
		FocusTree = false;
		Locked.reset();
		Components.clear();
	}

	auto FMonaDetails::Selected() const -> DetailsPanelTargeting::FTarget
	{
		auto Target = DetailsPanelTargeting::ResolveTarget(Editor.GetSelectionSet(), Editor.IsReadOnly(), Locked ? &*Locked : nullptr);
		if (Target.bMultiple) Target.Component = {};
		return Target;
	}

	auto FMonaDetails::IsHeaderCurrent() -> bool
	{
		auto* Actor = Selection.Actor.ResolveObjectPtr();
		if (!Actor) return Selection.Actor.IsNull();
		if (Selection.bMultiple) return true;
		if (ActorLabel != Actor->GetActorLabel() || SceneRoot.ResolveObjectPtr() != Actor->GetRootComponent()) return false;
		const auto CurrentRevision = DetailsPanelTargeting::GetComponentRevision(*Actor);
		// Reattaching a scene component need not change actor membership.
		if (CurrentRevision == ComponentRevision)
			return std::ranges::all_of(Components, [](const auto& Item) {
				return Item.Parent == Attachment(Item.Key.ResolveObjectPtr());
			});
		size_t Index = 0;
		for (const auto& Entry : Actor->GetComponents())
		{
			auto* Component = Entry.Get();
			if (!DetailsPanelTargeting::IsLiveComponent(Component)) continue;
			if (Index == Components.size() || Components[Index].Key.ResolveObjectPtr() != Component
				|| Components[Index].Name != Component->GetFName() || Components[Index].Parent != Attachment(Component)) return false;
			++Index;
		}
		if (Index != Components.size()) return false;
		ComponentRevision = CurrentRevision;
		return true;
	}

	auto FMonaDetails::ChooseComponent(MTreeView& Tree, FMonaListItemId Id, FMonaTreeSelection::EGesture Gesture) -> bool
	{
		using EGesture = FMonaTreeSelection::EGesture;
		const auto Previous = Selection;
		const auto Header = CurrentHeader.lock();
		if (!Header || !IsSelectionCurrent() || !IsHeaderCurrent() || !Settle(false)
			|| Header != CurrentHeader.lock() || Selected() != Previous || !IsHeaderCurrent()) return false;
		auto KeyOf = [&](FMonaListItemId Item) { return Item.Value < 2 ? FPart{} : Components.at(Item.Value - 2).Key; };
		auto Key = KeyOf(Id);
		auto Eligible = [](FPart Part) {
			auto* Item = Part.ResolveObjectPtr();
			return Item && Item->GetCreationMethod() != EComponentCreationMethod::Generated;
		};
		const bool All = Gesture == EGesture::SelectAll;
		if (!All && !Eligible(Key))
		{
			SelectParts({Key});
			return true;
		}
		const bool Extend = Gesture == EGesture::Toggle || Gesture == EGesture::Add || Gesture == EGesture::AddRange;
		auto Parts = Extend && !Previous.bGenerated ? SelectedParts : std::vector<FPart>{};
		FPart Anchor = Key;
		if (All || Gesture == EGesture::Range || Gesture == EGesture::AddRange)
		{
			const auto Source = Tree.GetItemsSource();
			std::span<const FMonaListItemId> Items = Source->GetItems();
			if (!All)
			{
				auto Start = std::ranges::find(Components, RangeAnchor, &FComponentOption::Key);
				const FMonaListItemId First{Start == Components.end() ? 0 : size_t(Start - Components.begin()) + 2};
				Items = FMonaTreeSelection::Range(*Source, First, Id);
				if (Items.size() > 1) Anchor = RangeAnchor;
			}
			for (auto Item : Items)
			{
				auto Part = KeyOf(Item);
				if (Eligible(Part) && Part != Key && !std::ranges::contains(Parts, Part)) Parts.push_back(Part);
			}
		}
		if (!All && (!std::erase(Parts, Key) || Gesture != EGesture::Toggle)) Parts.insert(Parts.begin(), Key);
		SelectParts(std::move(Parts), Anchor);
		return true;
	}

	auto FMonaDetails::SelectParts(std::vector<FPart> Parts, FPart Anchor, bool Focus) -> void
	{
		if (!Parts.empty() && Parts.front().IsNull()) Parts.clear();
		const auto Part = Parts.empty() ? FPart{} : Parts.front();
		RangeAnchor = Anchor.IsNull() ? Part : Anchor;
		if (SelectedParts == Parts && Part == Selected().Component) return;
		SelectedParts = std::move(Parts);
		PartsChanged = true;
		FocusTree |= Focus;
		if (Locked) Locked->Component = Part;
		else if (auto* Set = Editor.GetMutableSelectionSet()) Set->SelectComponent(Part.ResolveObjectPtr());
	}

	auto FMonaDetails::RefreshComponentRename() -> void
	{
		auto Tree = ComponentTree.lock();
		if (!Tree) return;
		if (RenameEntry)
		{
			if (RenameEntry->IsMounted() && RenameEntry->IsEditingText()
				&& RenameEntry->Target.CurrentName(Context) == RenameEntry->Original) return;
			if (RenameEntry->HasFocus()) Tree->RequestFocus();
			if (auto Row = EditingRow.lock(); Row && RenameEntry->IsMounted()) Row->SetEditor(nullptr);
			EditingRow.reset();
			RenameEntry.reset();
		}
		if (PendingRename.Part.IsNull() || !Tree->IsMounted() || Tree->IsTreeRefreshPending()) return;
		// The replacement tree requests focus after layout, one tick after the Add command.
		if (PendingRename.Creation && !Tree->HasFocus() && FocusTree) return;
		auto Request = std::exchange(PendingRename, {});
		const FLevelRenameTarget Target{TObjectKey(Context.GetLevel()), Selection.Actor, Request.Part};
		auto Name = Target.CurrentName(Context);
		auto It = std::ranges::find(Components, Request.Part, &FComponentOption::Key);
		if (!Name || It == Components.end() || !Tree->HasFocus()) return;
		const FMonaListItemId Id{size_t(It - Components.begin()) + 2};
		auto Row = std::static_pointer_cast<MTreeRow>(Tree->GetVisibleRow(Id));
		if (!Row)
		{
			if (Tree->RequestRevealItem(Id)) PendingRename = std::move(Request);
			return;
		}
		EditingRow = Row;
		RenameEntry = std::make_shared<MLevelRenameEntry>();
		RenameEntry->SetName("ComponentName");
		RenameEntry->Commit = [Weak = weak_from_this(), Header = CurrentHeader, Entry = std::weak_ptr(RenameEntry),
			Creation = std::move(Request.Creation)](const std::string& Text) {
			auto Self = Weak.lock();
			auto Field = Entry.lock();
			if (!Self || !Field || Self->RenameEntry != Field || Header.lock() != Self->CurrentHeader.lock()
				|| !Self->CanEditComponents() || !Self->IsHeaderCurrent()
				|| Field->Target.CurrentName(Self->Context) != Field->Original) return false;
			const auto Previous = Self->UndoId();
			auto Error = Self->Workspace.CommitRename(Self->Context, Field->Target, Text, Creation.get());
			if (!Error.empty())
			{
				Field->SetToolTipText(Error);
				Self->Editor.ReportEditError(std::move(Error));
				return false;
			}
			Self->RecordEdit(Previous, {Self->SelectedParts, Self->RangeAnchor});
			Self->FocusTree = true;
			return true;
		};
		Row->SetEditor(RenameEntry);
		RenameEntry->Start(Target, *Name);
	}

	auto FMonaDetails::CaptureScroll() const -> FTreeScroll
	{
		auto Tree = ComponentTree.lock();
		if (!Tree) return {};
		const auto Anchor = Tree->CaptureScrollAnchor();
		return {Anchor.Item.Value < 2 ? FPart{} : Components.at(Anchor.Item.Value - 2).Key, Anchor.Offset};
	}

	auto FMonaDetails::ComponentSource() -> MTreeView::FTreeSource
	{
		using FItem = FMonaTreeItemsSource::FItem;
		const FMonaListItemId Root{1};
		std::vector<FItem> Items{{Root, {}}};
		for (auto& Entry : Components)
		{
			Entry.Match = FMonaTreeSearch::EMatch::None;
			const auto Parent = Ids.find(Entry.Parent);
			Items.push_back({{Items.size() + 1}, Parent == Ids.end() ? Root : Parent->second});
		}
		if (!ComponentFilter.empty())
		{
			// Parents may follow children in Actor order. Mark each path at most once.
			std::vector<bool> Keep(Items.size());
			for (size_t I = 0; I < Components.size(); ++I)
			{
				auto* Part = Components[I].Key.ResolveObjectPtr();
				if (!Part) continue;
				Components[I].Match = FMonaTreeSearch::Match(Part->GetName(), Part->GetClass()->GetDisplayName(), ComponentFilter);
				if (Components[I].Match == FMonaTreeSearch::EMatch::None) continue;
				for (auto Id = Items[I + 1].Id; Id.Value && !Keep[Id.Value - 1]; Id = Items[Id.Value - 1].Parent)
					Keep[Id.Value - 1] = true;
			}
			std::erase_if(Items, [&](const FItem& Item) { return !Keep[Item.Id.Value - 1]; });
		}
		return FMonaTreeItemsSource::Create(Items);
	}

	auto FMonaDetails::RestoreBranches(MTreeView& Tree, FTreeScroll Scroll) -> void
	{
		auto& State = TreeStates[TreeActor];
		const TGuardValue Guard(RestoringBranches, true);
		Tree.SetItemExpansion({1}, true, true);
		if (auto Empty = NoMatches.lock()) Empty->SetCollapsed(!Tree.GetItemsSource()->GetItems().empty());
		if (ComponentFilter.empty())
		{
			std::erase_if(State.Collapsed, [](FPart Part) { return !Part.IsNull() && !Part.ResolveObjectPtr(); });
			for (auto Key : State.Collapsed)
				if (auto It = Ids.find(Key); It != Ids.end()) Tree.SetItemExpansion(It->second, false);
		}
		const auto Top = Ids.find(Scroll.Top);
		Tree.RestoreScrollAnchor({Top == Ids.end() ? FMonaListItemId{} : Top->second, Scroll.Offset});
	}

	auto FMonaDetails::SetComponentFilter(std::string_view Query) -> void
	{
		auto Tree = ComponentTree.lock();
		if (!Tree || Query == ComponentFilter) return;
		auto& State = TreeStates[TreeActor];
		if (ComponentFilter.empty()) State.Scroll = CaptureScroll();
		ComponentFilter = Query;
		auto Source = ComponentSource();
		// Rows that survive a filter change keep their widget, even if the matched range changed.
		for (const auto& Widget : Tree->GetRealizedRows())
		{
			auto& Row = static_cast<MTreeRow&>(*Widget);
			if (auto Id = Row.GetItemId()) BindComponentLabel(Row, *Id);
		}
		Tree->RefreshTree(std::move(Source));
		RestoreBranches(*Tree, ComponentFilter.empty() ? State.Scroll : FTreeScroll{});
	}

	auto FMonaDetails::RestoreTree(MTreeView& Tree, FMonaListItemId SelectedId) -> void
	{
		const auto Weak = weak_from_this();
		const bool SameActor = TreeActor == Selection.Actor;
		TreeActor = Selection.Actor;
		auto& State = TreeStates[TreeActor];
		RestoreBranches(Tree, ReplayScroll.value_or(ComponentFilter.empty() ? State.Scroll : FilterScroll));
		Tree.SetOnExpansionChanged([Weak, Parent = CurrentHeader](FMonaListItemId Id, bool Expanded) {
			auto Self = Weak.lock();
			if (!Self || !Self->View || Parent.lock() != Self->CurrentHeader.lock()) return;
			if (Self->RestoringBranches || !Self->ComponentFilter.empty()) return;
			auto& Closed = Self->TreeStates[Self->TreeActor].Collapsed;
			auto Part = Id.Value == 1 ? FPart{} : Self->Components.at(Id.Value - 2).Key;
			if (Expanded) Closed.erase(Part);
			else Closed.insert(Part);
		});
		// Returning via the Outliner selects Self implicitly. Keep the previous reading position.
		const bool Changed = State.Primary != Selection.Component && (SameActor || !Selection.Component.IsNull());
		if (RevealPart || Changed || PendingRename.Creation)
			Tree.RequestRevealItem(SelectedId);
		State.Primary = Selection.Component;
		std::vector<FMonaListItemId> Highlight;
		for (auto Key : SelectedParts)
			if (auto It = Ids.find(Key); It != Ids.end()) Highlight.push_back(It->second);
		if (Highlight.empty()) Highlight.push_back(SelectedId);
		// A collapsed branch hides highlights without changing the inspected objects.
		auto Project = [&List = Tree, Highlight = std::move(Highlight), SelectedId] {
			const auto Source = List.GetItemsSource();
			std::vector<FMonaListItemId> Visible;
			for (auto Id : Highlight)
				if (Source->FindIndex(Id)) Visible.push_back(Id);
			auto Cursor = SelectedId;
			while (Cursor.Value && !Source->FindIndex(Cursor))
			{
				const auto Node = List.GetTreeItemsSource()->GetInfo(Cursor);
				Cursor = Node ? Node->Parent : FMonaListItemId{};
			}
			List.SetSelectionProjection(Visible, Cursor);
		};
		Project();
		Tree.SetOnItemsProjected(std::move(Project));
	}

	auto FMonaDetails::BindComponentLabel(MTreeRow& Row, FMonaListItemId Id) const -> void
	{
		if (Id.Value == 1)
		{
			Row.SetItem(EditorIcon(EEditorIcon::Actor), ActorLabel, "Self");
			Row.SetToolTipText(ActorLabel + " (Self)");
			return;
		}
		const auto& Entry = Components.at(Id.Value - 2);
		auto* Part = Entry.Key.ResolveObjectPtr();
		if (!Part) return;
		const auto Text = Part->GetName();
		const bool IsRoot = Entry.Key == SceneRoot;
		std::string Caption = IsRoot ? "Root" : "";
		if (Entry.Match == FMonaTreeSearch::EMatch::Type)
		{
			if (IsRoot) Caption += " · ";
			Caption += Part->GetClass()->GetDisplayName();
		}
		Row.SetItem(EditorIcon(ComponentIcon(*Part)), Text, std::move(Caption));
		Row.SetHighlightText(Entry.Match == FMonaTreeSearch::EMatch::None ? std::string_view{} : std::string_view(ComponentFilter));
		Row.SetToolTipText(IsRoot ? Text + " (Root Component)" : Text);
	}

	auto FMonaDetails::BuildTree(AActor& Actor, const std::shared_ptr<MVerticalBox>& Header) -> std::shared_ptr<MSearchBox>
	{
		ComponentRevision = DetailsPanelTargeting::GetComponentRevision(Actor);
		SceneRoot = FPart(Actor.GetRootComponent());
		// Tree ids belong to this header only. Resolve every gesture against the captured object keys.
		const FMonaListItemId Root{1};
		auto SelectedId = Root;
		Ids.emplace(FPart{}, Root);
		for (const auto& Entry : Actor.GetComponents())
		{
			auto* Component = Entry.Get();
			if (!DetailsPanelTargeting::IsLiveComponent(Component)) continue;
			Components.push_back({TObjectKey(Component), Component->GetFName(), Attachment(Component)});
			const FMonaListItemId Id{Components.size() + 1};
			Ids.emplace(Components.back().Key, Id);
			if (Components.back().Key == Selection.Component) SelectedId = Id;
		}
		// An empty editable Actor still needs a Self row for the first paste.
		if (Components.empty() && !CanEditComponents()) return {};
		auto Search = MNew<MSearchBox>(MSearchBox::FArguments{}
			.SearchIcon(EditorIcon(EEditorIcon::Search))
			.ClearIcon(EditorIcon(EEditorIcon::Close))
			.InitialText(ComponentFilter)
			.HintText("Search Components")
			.OnTextChanged([Weak = weak_from_this(), Parent = CurrentHeader](std::string_view Text) {
				if (auto Self = Weak.lock(); Self && Self->CurrentHeader.lock() == Parent.lock()) Self->SetComponentFilter(Text);
			}));
		Search->GetInput()->SetName("Search Components");
		Search->GetInput()->SetToolTipText("Filter components by name or type");
		auto Empty = std::make_shared<MEllipsisLabel>("No matching components", &FMonaStyles::Caption);
		NoMatches = Empty;
		const auto Weak = weak_from_this();
		auto Tree = MNew<MTreeView>(MComponentTree::RowHeight, {.TreeItemsSource = ComponentSource(), .OnGenerateRow =
			[Weak, Parent = CurrentHeader](FMonaListItemId Id, std::shared_ptr<MWidget> Recycled) {
				auto Row = std::static_pointer_cast<MTreeRow>(Recycled);
				if (!Row)
				{
					Row = std::make_shared<MTreeRow>();
					Row->BuildRow([Weak, Parent, Item = std::weak_ptr(Row)](FMonaListItemId CurrentId, FVector2f Point) {
						auto Self = Weak.lock();
						auto Current = Item.lock();
						if (!Self || !Current || !Self->View || Parent.lock() != Self->CurrentHeader.lock()
							|| !Self->CanEditComponents() || !Self->IsHeaderCurrent()) return;
						auto Part = CurrentId.Value == 1 ? FPart{} : Self->Components.at(CurrentId.Value - 2).Key;
						Self->OpenComponents(Part, false, Current->GetOwnerList(), Point);
					});
				}
				if (auto Self = Weak.lock(); Self && Self->View && Parent.lock() == Self->CurrentHeader.lock())
					Self->BindComponentLabel(*Row, Id);
				return Row;
			}});
		Tree->SetName("DetailsComponents");
		FMonaTreeSelection::Bind(*Tree, [Weak, Parent = CurrentHeader, &List = *Tree](auto Gesture, auto Id) {
			auto Self = Weak.lock();
			return Self && Self->View && Parent.lock() == Self->CurrentHeader.lock() && Self->ChooseComponent(List, Id, Gesture);
		});
		RestoreTree(*Tree, SelectedId);
		BindComponentDrag(Tree);
		auto Row = std::make_shared<MComponentTree>();
		Row->Tree = Tree;
		ComponentTree = Tree;
		Tree->SetSelectAllCommand(Workspace.ComponentSelectAll);
		Row->Commands = BindPartCommands(Selection.Component, Tree);
		Row->Share = ComponentShare;
		Row->CommitShare = [Weak](float Share) {
			auto Self = Weak.lock();
			if (!Self || Self->ComponentShare == Share) return;
			Self->ComponentShare = Share;
			if (Self->SaveComponentShare) Self->SaveComponentShare(Share);
		};
		auto Body = std::make_shared<MOverlay>();
		Body->AddChild(MNew<MTableView>({.Body = Tree}));
		Body->AddChild(Empty, 1, {.Padding = {.Left = 6}, .Vertical = EMonaAlign::Center});
		Row->Box->SetContent(Body);
		std::shared_ptr<MWidget> Filter = Search;
		if (SelectedParts.size() > 1)
		{
			auto Count = std::make_shared<MLabel>(std::format("{} selected", SelectedParts.size()), &FMonaStyles::Caption);
			auto Short = std::make_shared<MLabel>(std::to_string(SelectedParts.size()), &FMonaStyles::Caption);
			Short->SetToolTipText(Count->GetText());
			Filter = MNew<MResponsiveRow>({.Field = Search, .Choices = {{Count, 120}, {Short, 48}}});
		}
		Search->SetCollapsed(ComponentFilter.empty());
		Row->AddChild(Filter, {}, {.Padding = {2, 2, 2, 2}});
		Row->AddChild(Row->Box);
		Row->RestoreFocus = FocusTree;
		Header->AddChild(Row, {}, {.Padding = {4, 0, 4, 0}});
		Header->AddChild(std::make_shared<MComponentHeightHandle>(Row));
		return Search;
	}

	auto FMonaDetails::BuildHeader(const std::shared_ptr<MVerticalBox>& Header) -> FDetailsViewHeader
	{
		if (ComponentLayer && !ComponentLayer->IsCollapsed()) ComponentLayer->Close();
		if (!ComponentTree.expired())
		{
			if (ComponentFilter.empty()) TreeStates[TreeActor].Scroll = CaptureScroll();
			else FilterScroll = CaptureScroll();
		}
		Ids.clear();
		if (TreeActor != Selection.Actor || Selection.bMultiple || PendingRename.Creation) ComponentFilter.clear();
		if (TreeActor != Selection.Actor)
		{
			std::erase_if(TreeStates, [](const auto& Entry) { return !Entry.first.ResolveObjectPtr(); });
			ReplayScroll.reset();
			RevealPart = false;
		}
		ComponentTree.reset();
		EditingRow.reset();
		RenameEntry.reset();
		// Only an Add request follows the selected component into its newly built header.
		if (!PendingRename.Creation || PendingRename.Part != Selection.Component || !CanEditComponents())
			PendingRename = {};
		CurrentHeader = Header;
		Components.clear();
		auto* Actor = Selection.Actor.ResolveObjectPtr();
		if (!Actor)
		{
			Header->AddChild(std::make_shared<MWrappedLabel>("Select an actor to inspect.", &FMonaStyles::Caption),
				{}, {.Padding = PropertyEditor::DetailSingleColumnPadding});
			return {};
		}

		const auto Weak = weak_from_this();
		ActorLabel = Selection.bMultiple ? std::format("{} actors selected", Selection.Actors.size()) : Actor->GetActorLabel();
		auto Bar = std::make_shared<MHorizontalBox>();
		Bar->AddChild(std::make_shared<MImage>(EditorIcon(EEditorIcon::Actor)), {},
			{.Padding = {0, 0, 5, 0}, .Vertical = EMonaAlign::Center});
		const FLevelRenameTarget Target{TObjectKey(Context.GetLevel()), Selection.Actor};
		if (!Selection.bMultiple && !Selection.bReadOnly && Target.CurrentName(Context))
		{
			auto Name = std::make_shared<MActorTitle>(ActorLabel,
				[Weak, Parent = CurrentHeader, Target](const std::string& Text, EMonaTextCommit) {
					auto Self = Weak.lock();
					if (!Self || !Self->View || Parent.lock() != Self->CurrentHeader.lock()
						|| !Self->IsSelectionCurrent() || !Self->IsHeaderCurrent()) return false;
					auto Error = Self->Workspace.CommitRename(Self->Context, Target, Text);
					if (Error.empty()) return true;
					Self->Editor.ReportEditError(std::move(Error));
					return false;
				});
			Name->SetName("ActorLabel");
			Name->SetToolTipText(ActorLabel + " · Double-click or press F2 to rename");
			auto Title = std::make_shared<MOverlay>();
			auto Display = std::make_shared<MEllipsisLabel>(ActorLabel, &FMonaStyles::Label);
			Display->SetVisibility(TAttribute<EMonaVisibility>::CreateLambda([Name] {
				return Name->IsEditingText() ? EMonaVisibility::Collapsed : EMonaVisibility::HitTestInvisible;
			}));
			Title->AddChild(Name);
			Title->AddChild(Display, 1, {.Vertical = EMonaAlign::Center});
			Bar->AddChild(Title, FMonaBoxSize::Fill());
		}
		else Bar->AddChild(std::make_shared<MEllipsisLabel>(ActorLabel, &FMonaStyles::Heading),
			FMonaBoxSize::Fill(), {.Vertical = EMonaAlign::Center});

		auto ToggleLock = [Weak, Parent = CurrentHeader] {
			auto Self = Weak.lock();
			if (!Self || !Self->View || Parent.lock() != Self->CurrentHeader.lock()
				|| !Self->Settle(false) || !Self->IsSelectionCurrent()) return;
			if (Self->Locked) Self->Locked.reset();
			else Self->Locked = Self->Selection;
			Self->View->ForceRefresh();
		};
		const bool CanAdd = CanEditComponents();
		auto Add = [Weak, Parent = CurrentHeader] {
			auto Self = Weak.lock();
			auto Header = Parent.lock();
			if (!Self || !Header || Header != Self->CurrentHeader.lock()) return;
			if (auto Anchor = Header->GetFocusedDescendant())
			{
				const auto Bounds = Anchor->GetArrangedGeometry().Bounds;
				Self->OpenComponents(Self->Selection.Component, true, Anchor, {Bounds.Min.x, Bounds.Max.y});
			}
		};
		auto Toolbar = std::make_shared<MSizeBox>();
		Header->AddChild(Toolbar, {}, {.Padding = PanelToolbarPadding});
		auto Search = Selection.bMultiple ? nullptr : BuildTree(*Actor, Header);
		auto Buttons = std::make_shared<MHorizontalBox>();
		FMonaMenu Items;
		if (Search)
		{
			auto Toggle = [Search] {
				const bool Open = Search->IsCollapsed();
				if (!Open) Search->GetInput()->ResetText("");
				Search->SetCollapsed(!Open);
				if (Open) Search->GetInput()->RequestFocus();
			};
			auto Find = MNew<MButton>({.OnClick = Toggle});
			Find->SetContent(std::make_shared<MEditorIcon>(EEditorIcon::Search), {.Padding = {5, 5, 5, 5}});
			Find->SetStyleRole(&FMonaStyles::Tool);
			Find->SetToolTipText("Toggle component search");
			Buttons->AddChild(Find);
			Items.push_back({"Search Components", {.Execute = Toggle, .IsChecked = [Search] { return !Search->IsCollapsed(); }}});
		}
		auto Lock = MNew<MButton>({.OnClick = ToggleLock});
		Lock->SetContent(std::make_shared<MEditorIcon>(Locked ? EEditorIcon::Lock : EEditorIcon::Unlock),
			{.Padding = {5, 5, 5, 5}});
		Lock->SetStyleRole(Locked ? &FMonaStyles::CheckedTool : &FMonaStyles::Tool);
		Lock->SetName(Locked ? "UnlockDetails" : "LockDetails");
		Lock->SetToolTipText(Locked ? "Unlock and follow selection" : "Lock Details to this selection");
		Buttons->AddChild(Lock);
		Items.push_back({Locked ? "Unlock Details" : "Lock Details", {ToggleLock}});
		if (CanAdd)
		{
			auto Button = MNew<MButton>({.Caption = "+", .OnClick = Add});
			Button->SetName("AddComponent");
			Button->SetToolTipText("Add Component");
			Button->SetStyleRole(&FMonaStyles::Tool);
			Buttons->AddChild(Button);
			Items.push_back({"Add Component", {Add}});
		}
		auto More = MMenuAnchor::CreateMenu("…", std::move(Items));
		More->SetToolTipText("Actor actions");
		Toolbar->SetContent(MNew<MResponsiveRow>({.Field = Bar, .Choices = {{Buttons, 90, Lock}, {More, 44}}}));
		ReplayScroll.reset();
		RevealPart = false;
		FDetailsViewHeader Result{Selection.Actor, Actions};
		Result.ReferenceActions.SelectedActor = [Weak]() -> AActor* {
			auto Self = Weak.lock();
			auto* Set = Self ? Self->Editor.GetSelectionSet() : nullptr;
			return Set ? Set->GetPrimarySelectedActor() : nullptr;
		};
		if (!Locked) Result.ReferenceActions.LockDetails = ToggleLock;
		return Result;
	}
}
