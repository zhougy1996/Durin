#include "Panels/MonaDetails.h"

#include "Components/CameraComponent.h"
#include "Components/LightComponent.h"
#include "Components/MeshComponent.h"
#include "Components/SceneComponent.h"
#include "Engine/Actor.h"
#include "Engine/Level.h"
#include "Widgets/EditorRenameDialog.h"
#include "LevelEditorSelectionSet.h"
#include "ILevelEditor.h"
#include "Panels/DetailsPanelTargeting.h"
#include "Mona.h"
#include "EditorIcons.h"
#include "Widgets/MTreeExpander.h"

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

		class MComponentRow final : public MTableRow
		{
		public:
			std::function<void(FVector2f)> Menu;
			auto OnInput(const FMonaInput& Event) -> FMonaReply override
			{
				if (Event.Type != EMonaInput::ContextMenu || !Menu) return MTableRow::OnInput(Event);
				Menu(Event.Position);
				return {true};
			}

			auto OnCanAcceptDrop(const FMonaDragDropEvent& Event, EMonaItemDropZone, FMonaListItemId Id) const
				-> std::optional<EMonaItemDropZone> override
			{
				return MTableRow::OnCanAcceptDrop(Event, EMonaItemDropZone::OntoItem, Id);
			}
		};

		class MComponentTree final : public MHorizontalBox
		{
		public:
			std::function<void()> Rename;
			std::function<void(bool)> Clipboard;
			static constexpr float RowHeight = 23.f;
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

			auto OnInput(const FMonaInput& Event) -> FMonaReply override
			{
				if (Clipboard && Tree->HasFocus() && Event.Type == EMonaInput::KeyDown && Event.Mods == EKeyModFlags::Control
					&& (Event.Key == EKey::C || Event.Key == EKey::V))
				{
					Clipboard(Event.Key == EKey::V);
					return {true};
				}
				if (!Rename || Event.Type != EMonaInput::KeyDown || Event.Key != EKey::F2 || Event.Mods != EKeyModFlags::None) return {};
				Rename();
				return {true};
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
		if (!Context.RenameDialog) Renaming = {};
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
		Renaming = {};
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

	auto FMonaDetails::ChooseComponent(MTreeView& Tree, FMonaListItemId Id, EKeyModFlags Mods, bool All) -> void
	{
		const auto Previous = Selection;
		const auto Header = CurrentHeader.lock();
		if (!Header || !IsSelectionCurrent() || !IsHeaderCurrent() || !Settle(false) || !Prepare()
			|| Header != CurrentHeader.lock() || Selected() != Previous || !IsHeaderCurrent()) return;
		auto KeyOf = [&](FMonaListItemId Item) { return Item.Value < 2 ? FPart{} : Components.at(Item.Value - 2).Key; };
		auto Key = KeyOf(Id);
		auto Eligible = [](FPart Part) {
			auto* Item = Part.ResolveObjectPtr();
			return Item && Item->GetCreationMethod() != EComponentCreationMethod::Generated;
		};
		if (!All && !Eligible(Key))
		{
			SelectParts({Key});
			return;
		}
		const bool Control = (Mods & EKeyModFlags::Control) != EKeyModFlags::None;
		const bool Shift = (Mods & EKeyModFlags::Shift) != EKeyModFlags::None;
		auto Parts = Control && !All && !Previous.bGenerated ? SelectedParts : std::vector<FPart>{};
		auto Order = Tree.GetItemsSource()->GetItems();
		auto Anchor = std::ranges::find(Order, RangeAnchor, KeyOf);
		if (All || (Shift && !RangeAnchor.IsNull() && Anchor != Order.end()))
		{
			auto End = std::ranges::find(Order, Id);
			if (!All && End == Order.end()) return;
			auto First = All ? Order.begin() : std::min(Anchor, End);
			auto Last = All ? Order.end() : std::max(Anchor, End) + 1;
			for (; First != Last; ++First)
			{
				auto Item = KeyOf(*First);
				if (Eligible(Item) && Item != Key && !std::ranges::contains(Parts, Item)) Parts.push_back(Item);
			}
			if (!All)
			{
				std::erase(Parts, Key);
				Parts.insert(Parts.begin(), Key);
			}
			SelectParts(std::move(Parts), All ? FPart{} : RangeAnchor);
			return;
		}
		if (!std::erase(Parts, Key)) Parts.insert(Parts.begin(), Key);
		SelectParts(std::move(Parts));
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
				auto Row = std::static_pointer_cast<MComponentRow>(Recycled);
				if (!Row) Row = std::make_shared<MComponentRow>();
				Row->Menu = [Weak, Parent, Id, Item = std::weak_ptr(Row)](FVector2f Point) {
					auto Self = Weak.lock();
					auto Current = Item.lock();
					if (!Self || !Current || !Self->View || Parent.lock() != Self->CurrentHeader.lock()
						|| Current->GetItemId() != Id || !Self->CanEditComponents()) return;
					auto Part = Id.Value == 1 ? FPart{} : Self->Components.at(Id.Value - 2).Key;
					Self->OpenComponents(Part, false, Current->GetOwnerList(), Point);
				};
				auto Line = std::make_shared<MHorizontalBox>();
				Line->AddChild(std::make_shared<MTreeExpander>());
				const auto& [Text, Icon, IsRoot] = Labels.at(Id.Value - 1);
				Line->AddChild(std::make_shared<MImage>(EditorIcon(Icon)),
					{}, {.Padding = {0, 0, 5, 0}, .Vertical = EMonaAlign::Center});
				Line->AddChild(std::make_shared<MEllipsisLabel>(Text), FMonaBoxSize::Fill(), {.Vertical = EMonaAlign::Center});
				if (IsRoot)
					Line->AddChild(std::make_shared<MLabel>("Root", &FMonaStyles::Caption), {},
						{.Padding = {6, 0, 6, 0}, .Vertical = EMonaAlign::Center});
				Row->SetContent(Line, {.Padding = {4, 0, 4, 0}});
				Row->SetToolTipText(IsRoot ? Text + " (Root Component)" : Text);
				return Row;
			});
		Tree->SetName("DetailsComponents");
		Tree->SetSelectionMode(EMonaSelectionMode::Multi);
		Tree->SetItemExpansion(Root, true, true);
		std::vector<FMonaListItemId> Highlight;
		for (auto Key : SelectedParts)
			if (auto It = Ids.find(Key.ResolveObjectPtr()); It != Ids.end()) Highlight.push_back(It->second);
		if (Highlight.empty()) Highlight.push_back(SelectedId);
		Tree->SetSelectionProjection(Highlight, SelectedId);
		Tree->RequestRevealItem(SelectedId);
		BindComponentDrag(Tree);
		Tree->SetOnSelectionIntent([Weak, Parent = CurrentHeader, &List = *Tree]
			(auto Intent, FMonaListItemId Id, EKeyModFlags Mods) {
			using EIntent = MListView::ESelectionIntent;
			// Rebuilding on press would retire the drag source before the pointer moves.
			// Native mouse-up carries no modifiers. Keep the gesture from mouse-down.
			if (Intent == EIntent::Press)
			{
				if (auto Self = Weak.lock()) Self->ComponentPressMods = Mods;
				return MListView::EPressResult::Defer;
			}
			if (Intent == EIntent::SelectAll || (Id.Value && (Intent == EIntent::Release || Intent == EIntent::Navigate || Intent == EIntent::Activate)))
				if (auto Self = Weak.lock(); Self && Self->View && Parent.lock() == Self->CurrentHeader.lock())
					Self->ChooseComponent(List, Id, Intent == EIntent::Release ? Self->ComponentPressMods : Mods, Intent == EIntent::SelectAll);
			return MListView::EPressResult::Handle;
		});
		auto Row = std::make_shared<MComponentTree>();
		Row->Tree = Tree;
		Row->Clipboard = [Weak, Header = CurrentHeader](bool Paste) {
			if (auto Self = Weak.lock(); Self && Header.lock() == Self->CurrentHeader.lock())
				Self->EditPart(Paste ? EPartAction::Paste : EPartAction::Copy, Self->Selection.Component);
		};
		Row->Box->SetContent(Tree);
		Row->AddChild(Row->Box, FMonaBoxSize::Fill());
		const FLevelRenameTarget Target{TObjectKey(Context.GetLevel()), Selection.Actor, Selection.Component};
		if (FocusTree || (!Context.RenameDialog && !Target.Component.IsNull() && Renaming == Target.Component))
			Row->RestoreFocus = true;
		if (SelectedParts.size() > 1)
			Row->AddChild(std::make_shared<MLabel>(std::format("{} selected", SelectedParts.size()), &FMonaStyles::Caption),
				{}, {.Padding = {5, 0, 0, 0}, .Vertical = EMonaAlign::Center});
		else if (!Selection.Component.IsNull() && !Selection.bReadOnly && Target.CurrentName(Context))
		{
			Row->Rename = [Weak, Parent = CurrentHeader, Target] {
				auto Self = Weak.lock();
				if (Self && Parent.lock() == Self->CurrentHeader.lock())
					Self->EditPart(EPartAction::Rename, Target.Component);
			};
			auto Rename = MButton::Create("Rename", Row->Rename);
			Rename->SetToolTipText("Rename component (F2)");
			Row->AddChild(Rename, {}, {.Padding = {4, 0, 0, 0}, .Vertical = EMonaAlign::Center});
		}
		Header->AddChild(Row, {}, {.Padding = {4, 0, 4, 0}});
	}

	auto FMonaDetails::BuildHeader(const std::shared_ptr<MVerticalBox>& Header) -> FDetailsViewHeader
	{
		if (ComponentLayer && !ComponentLayer->IsCollapsed()) ComponentLayer->Close();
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
