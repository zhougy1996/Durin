#include "Panels/MonaDetails.h"

#include "Components/CameraComponent.h"
#include "Components/LightComponent.h"
#include "Components/MeshComponent.h"
#include "Components/SceneComponent.h"
#include "Engine/Actor.h"
#include "Engine/Level.h"
#include "Widgets/MLevelRenameEntry.h"
#include "Workspace/LevelEditorCommands.h"
#include "LevelEditorSelectionSet.h"
#include "ILevelEditor.h"
#include "Panels/DetailsPanelTargeting.h"
#include "Mona.h"
#include "EditorIcons.h"
#include "Widgets/MTreeRow.h"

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

		class MComponentTree final : public MHorizontalBox
		{
		public:
			std::shared_ptr<FMonaUICommandList> Commands;
			static constexpr float RowHeight = MTreeRow::CompactHeight;
			std::shared_ptr<MSizeBox> Box = std::make_shared<MSizeBox>();
			std::shared_ptr<MTreeView> Tree;
			bool RestoreFocus = false;

			auto HasDynamicChildren() const -> bool override { return true; }
			auto UpdateChildrenAfterLayout() -> void override
			{
				// Leave room for search and property editing even in a shallow dock.
				const float Height = GetParent()->GetArrangedGeometry().GetLocalSize().y;
				const float Capacity = std::clamp(std::floor(Height / (4 * RowHeight)), 1.f, 5.f);
				const float Rows = std::min(Capacity, float(Tree->GetItemsSource()->GetItems().size()));
				Box->SetConstraints({}, {.Override = Rows * RowHeight});
				if (std::exchange(RestoreFocus, false)) Tree->RequestFocus();
			}

			auto GetCommandList() const -> std::shared_ptr<const FMonaUICommandList> override
			{
				return Tree->HasFocus() ? Commands : nullptr;
			}
		};
	}

	FMonaDetails::~FMonaDetails() { Close(); }

	auto FMonaDetails::Attach(const std::shared_ptr<MWindow>& Panel, DTransactor& History) -> void
	{
		if (!Panel || View || !Panel->IsRetainedSurface()) return;
		if (!Panel->SetContent(Content(History))) return Close();
		Window = Panel;
		const auto Weak = weak_from_this();
		Panel->SetCloseRequestHandler([Weak] {
			if (auto Self = Weak.lock(); Self && Self->Settle(false)) Self->Close();
		});
	}

	auto FMonaDetails::Focus() -> void
	{
		if (View) View->FocusSearch();
	}

	auto FMonaDetails::Content(DTransactor& History) -> std::shared_ptr<MWidget>
	{
		if (!View)
		{
			const auto Weak = weak_from_this();
			View = CreateDetailView({
				.bIncludeTransient = false,
				.Project = Layout,
				.IsReadOnly = [Weak] { auto Self = Weak.lock(); return !Self || Self->Selection.bReadOnly; },
				.IsCurrent = [Weak] { auto Self = Weak.lock(); return Self && Self->IsSelectionCurrent(); },
				.PrepareWrite = [Weak] { auto Self = Weak.lock(); return Self && Self->Prepare(); },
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
				.History = &History,
				.Commands = &Commands
			});
			Surface = std::make_shared<MOverlay>();
			ComponentLayer = std::make_shared<MModalLayer>();
			Surface->AddChild(View->AsWidget());
			Surface->AddChild(ComponentLayer, 1);
		}
		return Surface;
	}

	auto FMonaDetails::Refresh() -> void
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
		Current->Tick();
		UpdateComponentMenu();
		RefreshComponentRename();
		FocusTree = false;
	}

	auto FMonaDetails::Settle(bool bCommit) -> bool
	{
		auto Current = View;
		return !Current || Current->FinishActiveEdit(bCommit);
	}

	auto FMonaDetails::Close() -> void
	{
		if (ComponentLayer) ComponentLayer->Close();
		ComponentLayer.reset();
		Surface.reset();
		if (auto Old = std::exchange(View, {})) Old->Close();
		if (auto Panel = Window.lock(); Panel && Panel->IsRetainedSurface())
		{
			Panel->SetCloseRequestHandler({});
			if (Panel->GetNativeWindow()) Panel->RequestDestroyWindow();
			else Panel->SetContent(nullptr);
		}
		Window.reset();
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
		if (!Header || !IsSelectionCurrent() || !IsHeaderCurrent() || !Settle(false) || !Prepare()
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
			auto Items = Source->GetItems();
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

	auto FMonaDetails::SelectParts(std::vector<FPart> Parts, FPart Anchor) -> void
	{
		if (!Parts.empty() && Parts.front().IsNull()) Parts.clear();
		const auto Part = Parts.empty() ? FPart{} : Parts.front();
		RangeAnchor = Anchor.IsNull() ? Part : Anchor;
		if (SelectedParts == Parts && Part == Selection.Component) return;
		SelectedParts = std::move(Parts);
		PartsChanged = true;
		FocusTree = true;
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
			auto Error = Self->Workspace->CommitRename(Self->Context, Field->Target, Text, Creation.get());
			if (!Error.empty())
			{
				Field->SetToolTipText(Error);
				Self->Editor.ReportEditError(std::move(Error));
				return false;
			}
			Self->FocusTree = true;
			return true;
		};
		Row->SetEditor(RenameEntry);
		RenameEntry->Start(Target, *Name);
	}

	auto FMonaDetails::BuildTree(AActor& Actor, const std::shared_ptr<MVerticalBox>& Header) -> void
	{
		ComponentRevision = DetailsPanelTargeting::GetComponentRevision(Actor);
		SceneRoot = FPart(Actor.GetRootComponent());
		// Tree ids belong to this header only. Resolve every gesture against the captured object keys.
		const FMonaListItemId Root{1};
		auto SelectedId = Root;
		std::unordered_map<DActorComponent*, FMonaListItemId> Ids;
		struct FCaption { std::string Text; EEditorIcon Icon; bool IsRoot = false; };
		std::vector<FCaption> Labels{{ActorLabel + " (Self)", EEditorIcon::Actor}};
		for (const auto& Entry : Actor.GetComponents())
		{
			auto* Component = Entry.Get();
			if (!DetailsPanelTargeting::IsLiveComponent(Component)) continue;
			Components.push_back({TObjectKey(Component), Component->GetFName(), Attachment(Component)});
			Labels.push_back({Component->GetName(), ComponentIcon(*Component), Component == Actor.GetRootComponent()});
			const FMonaListItemId Id{Labels.size()};
			Ids.emplace(Component, Id);
			if (Components.back().Key == Selection.Component) SelectedId = Id;
		}
		// An empty editable Actor still needs a Self row for the first paste.
		if (Components.empty() && !CanEditComponents()) return;
		std::vector<FMonaTreeItemsSource::FItem> Items{{Root, {}}};
		for (const auto& Entry : Components)
		{
			const auto Parent = Ids.find(Entry.Parent.ResolveObjectPtr());
			Items.push_back({{Items.size() + 1}, Parent == Ids.end() ? Root : Parent->second});
		}
		const auto Weak = weak_from_this();
		auto Tree = std::make_shared<MTreeView>(MComponentTree::RowHeight, FMonaTreeItemsSource::Create(Items),
			[Labels = std::move(Labels), Weak, Parent = CurrentHeader](FMonaListItemId Id, std::shared_ptr<MWidget> Recycled) {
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
				const auto& [Text, Icon, IsRoot] = Labels.at(Id.Value - 1);
				Row->SetItem(EditorIcon(Icon), Text, IsRoot ? "Root" : "");
				Row->SetToolTipText(IsRoot ? Text + " (Root Component)" : Text);
				return Row;
			});
		Tree->SetName("DetailsComponents");
		FMonaTreeSelection::Bind(*Tree, [Weak, Parent = CurrentHeader, &List = *Tree](auto Gesture, auto Id) {
			auto Self = Weak.lock();
			return Self && Self->View && Parent.lock() == Self->CurrentHeader.lock() && Self->ChooseComponent(List, Id, Gesture);
		});
		Tree->SetItemExpansion(Root, true, true);
		std::vector<FMonaListItemId> Highlight;
		for (auto Key : SelectedParts)
			if (auto It = Ids.find(Key.ResolveObjectPtr()); It != Ids.end()) Highlight.push_back(It->second);
		if (Highlight.empty()) Highlight.push_back(SelectedId);
		Tree->SetSelectionProjection(Highlight, SelectedId);
		Tree->RequestRevealItem(SelectedId);
		BindComponentDrag(Tree);
		auto Row = std::make_shared<MComponentTree>();
		Row->Tree = Tree;
		ComponentTree = Tree;
		if (Workspace)
		{
			Tree->SetSelectAllCommand(Workspace->ComponentSelectAll);
			Row->Commands = BindPartCommands(Selection.Component, Tree);
		}
		Row->Box->SetContent(Tree);
		Row->AddChild(Row->Box, FMonaBoxSize::Fill());
		Row->RestoreFocus = FocusTree;
		if (SelectedParts.size() > 1)
			Row->AddChild(std::make_shared<MLabel>(std::format("{} selected", SelectedParts.size()), &FMonaStyles::Caption),
				{}, {.Padding = {5, 0, 0, 0}, .Vertical = EMonaAlign::Center});
		Header->AddChild(Row, {}, {.Padding = {4, 0, 4, 0}});
	}

	auto FMonaDetails::BuildHeader(const std::shared_ptr<MVerticalBox>& Header) -> FDetailsViewHeader
	{
		if (ComponentLayer && !ComponentLayer->IsCollapsed()) ComponentLayer->Close();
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
			Header->AddChild(std::make_shared<MLabel>("Select an actor in the Outliner or viewport.", &FMonaStyles::Caption));
			return {};
		}

		const auto Weak = weak_from_this();
		ActorLabel = Selection.bMultiple ? std::format("{} actors selected", Selection.Actors.size()) : Actor->GetActorLabel();
		auto Bar = std::make_shared<MHorizontalBox>();
		Bar->AddChild(std::make_shared<MImage>(EditorIcon(EEditorIcon::Actor)), {},
			{.Padding = {0, 0, 5, 0}, .Vertical = EMonaAlign::Center});
		const FLevelRenameTarget Target{TObjectKey(Context.GetLevel()), Selection.Actor};
		if (!Selection.bMultiple && !Selection.bReadOnly && Workspace && Target.CurrentName(Context))
		{
			auto Name = std::make_shared<MEditableText>(ActorLabel,
				[Weak, Parent = CurrentHeader, Target](const std::string& Text, EMonaTextCommit) {
					auto Self = Weak.lock();
					if (!Self || !Self->View || Parent.lock() != Self->CurrentHeader.lock()
						|| !Self->IsSelectionCurrent() || !Self->IsHeaderCurrent()) return false;
					auto Error = Self->Workspace->CommitRename(Self->Context, Target, Text);
					if (Error.empty()) return true;
					Self->Editor.ReportEditError(std::move(Error));
					return false;
				});
			Name->SetName("ActorLabel");
			Name->SetToolTipText("Edit Actor label");
			Bar->AddChild(Name, FMonaBoxSize::Fill());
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
		auto Lock = MButton::Create(Locked ? "Locked" : "Lock", ToggleLock);
		Lock->SetStyleRole(Locked ? &FMonaStyles::CheckedTool : &FMonaStyles::Tool);
		Lock->SetName(Locked ? "UnlockDetails" : "LockDetails");
		Lock->SetToolTipText(Locked ? "Unlock and follow selection" : "Lock Details to this selection");
		Bar->AddChild(Lock, {}, {.Padding = {4, 0, 0, 0}});
		if (CanEditComponents()) AddComponentButton(*Bar);
		Header->AddChild(Bar, {}, {.Padding = {6, 4, 4, 3}});
		if (!Selection.bMultiple) BuildTree(*Actor, Header);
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
