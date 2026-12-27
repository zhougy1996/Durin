#include "Panels/MonaDetails.h"

#include "Actors/EditorActorSubsystem.h"
#include "Application/MonaDecoratedDragDropOp.h"
#include "Components/CameraComponent.h"
#include "Components/LightComponent.h"
#include "Components/MeshComponent.h"
#include "Components/SceneComponent.h"
#include "Components/ShapeComponent.h"
#include "DObject/Class.h"
#include "DObject/DObjectGlobals.h"
#include "Editor/EditorHistoryCommands.h"
#include "EditorIcons.h"
#include "Engine/Actor.h"
#include "Engine/Level.h"
#include "ILevelEditor.h"
#include "Misc/StringHelper.h"
#include "Workspace/LevelEditorCommands.h"
#include "Widgets/MSearchBox.h"
#include "Widgets/MTreeRow.h"
#include "Widgets/MTreeView.h"

namespace Durin::LevelEditor
{
	namespace
	{
		auto ComponentCategory(DClass* Type) -> std::string_view
		{
			if (Type->IsChildOf(DCameraComponent::StaticClass())) return "Camera";
			if (Type->IsChildOf(DLightComponent::StaticClass())) return "Lights";
			if (Type->IsChildOf(DMeshComponent::StaticClass())) return "Rendering";
			if (Type->IsChildOf(DShapeComponent::StaticClass())) return "Collision";
			if (Type->IsChildOf(DSceneComponent::StaticClass())) return "Scene";
			return "Gameplay";
		}

		class MShortcutLabel final : public MLabel
		{
		public:
			using MLabel::MLabel;
			auto IsSelfHitTestVisible() const -> bool override { return false; }
		};

		struct FComponentDrag final : FMonaDecoratedDragDropOp
		{
			using FMonaDecoratedDragDropOp::FMonaDecoratedDragDropOp;
			std::weak_ptr<MVerticalBox> Header;
			TObjectKey<DActorComponent> Source;
			std::vector<TObjectKey<DActorComponent>> Selection;
		};
	}

	class MComponentMenu final : public MTreeMenu
	{
	public:
		std::shared_ptr<MSearchBox> Search;
		auto EntryCount() const -> size_t { return Entries.size(); }
		struct FCategory
		{
			std::shared_ptr<MLabel> Heading;
			size_t First;
		};
		std::vector<FCategory> Categories;
		std::shared_ptr<MLabel> Empty = std::make_shared<MLabel>("No matching components", &FMonaStyles::Caption);

		auto Refresh() -> void
		{
			if (!Search) return;
			auto Query = Search->Refresh();
			bool Any = false;
			for (size_t I = 0; I < Categories.size(); ++I)
			{
				auto& Group = Categories[I];
				const bool All = StringUtils::ContainsInsensitive(Group.Heading->GetText(), Query);
				const auto End = I + 1 < Categories.size() ? Categories[I + 1].First : Entries.size();
				bool Visible = false;
				for (size_t J = Group.First; J < End; ++J)
				{
					const bool Match = All || StringUtils::ContainsInsensitive(Entries[J]->GetCaption(), Query);
					Entries[J]->SetCollapsed(!Match);
					Visible |= Match;
				}
				Group.Heading->SetCollapsed(!Visible);
				Any |= Visible;
			}
			Empty->SetCollapsed(Any);
		}
	};

	auto FMonaDetails::UpdateComponentMenu() -> void
	{
		if (auto Menu = ActiveMenu.lock()) Menu->Refresh();
	}

	auto FMonaDetails::CanEditComponents() -> bool
	{
		auto* Actor = Selection.Actor.ResolveObjectPtr();
		return View && Actor && !Selection.bReadOnly && !Selection.bMultiple && IsSelectionCurrent()
			&& FLevelEditorCommands::CanEditLevel(Context, Context.GetLevel()) && Context.GetActorEditor()
			&& Context.GetLevel()->ContainsActor(Actor) && !Actor->HasBegunPlay();
	}

	auto FMonaDetails::PartTargets(FPart Part) const -> std::vector<DActorComponent*>
	{
		std::vector<DActorComponent*> Targets;
		if (std::ranges::contains(SelectedParts, Part))
		{
			// A keyboard command or group drag must never edit a selection hidden by a search.
			if (!ComponentFilter.empty())
			{
				auto Tree = ComponentTree.lock();
				if (!Tree || size_t(Tree->GetSelection().GetSelectedCount()) != SelectedParts.size()) return {};
			}
			for (auto Key : SelectedParts) Targets.push_back(Key.ResolveObjectPtr());
		}
		else if (!Part.IsNull()) Targets.push_back(Part.ResolveObjectPtr());
		return Targets;
	}

	auto FMonaDetails::CanRunPart(EPartAction Action, FPart Part) -> bool
	{
		if (!CanEditComponents() || !IsHeaderCurrent() || RenameEntry) return false;
		auto* Actor = Selection.Actor.ResolveObjectPtr();
		auto* Component = Part.ResolveObjectPtr();
		if (!Part.IsNull() && (!DetailsPanelTargeting::ResolveSelectedComponent(Actor, Component)
			|| Component->GetCreationMethod() == EComponentCreationMethod::Generated)) return false;
		const auto Sources = PartTargets(Part);
		if (!Part.IsNull() && Sources.empty()) return false;
		switch (Action)
		{
		case EPartAction::Add: return true;
		case EPartAction::Rename: return Sources.size() == 1 && !Component->IsTemplateObject();
		case EPartAction::Copy: return Component != nullptr;
		case EPartAction::Paste: return Context.GetActorEditor()->CanPasteComponent(*Actor);
		case EPartAction::Duplicate: return DEditorActorSubsystem::CanDuplicateComponents(*Actor, Sources);
		case EPartAction::Delete: return DEditorActorSubsystem::CanDeleteComponents(*Actor, Sources);
		case EPartAction::MakeRoot:
			return Sources.size() == 1 && DEditorActorSubsystem::CanMakeComponentRoot(*Actor, Cast<DSceneComponent>(Component));
		case EPartAction::Reparent:
			return std::ranges::any_of(DEditorActorSubsystem::GetReparentRoots(*Actor, Sources, nullptr),
				[](auto* Item) { return Item->GetAttachParent(); });
		}
		return false;
	}

	auto FMonaDetails::BindPartCommands(FPart Part, std::weak_ptr<MWidget> Restore, std::optional<FVector2f> Point)
		-> std::shared_ptr<FMonaUICommandList>
	{
		auto List = std::make_shared<FMonaUICommandList>(Commands.Actions);
		const auto Weak = weak_from_this();
		// A menu can outlive the row that opened it. Share one captured selection across its bindings.
		const auto Parts = std::make_shared<const std::vector<FPart>>(SelectedParts);
		auto Bind = [&](const FMonaUICommand& Command, EPartAction Action) {
			List->MapAction(Command, {
				[Weak, Part, Action, Restore, Point] {
					auto Self = Weak.lock();
					if (!Self) return;
					if (Action != EPartAction::Add) Self->EditPart(Action, Part);
					else if (auto Anchor = Restore.lock())
					{
						auto Bounds = Anchor->GetArrangedGeometry().Bounds;
						Self->OpenComponents(Part, true, Anchor, Point.value_or(FVector2f{Bounds.Min.x, Bounds.Min.y}));
					}
				},
				[Weak, Header = CurrentHeader, Parts, Part, Action] {
					auto Self = Weak.lock();
					return Self && !Header.expired() && Header.lock() == Self->CurrentHeader.lock()
						&& *Parts == Self->SelectedParts && Self->CanRunPart(Action, Part);
				}});
		};
		Bind(Workspace->ComponentAdd, EPartAction::Add);
		Bind(Workspace->ComponentRename, EPartAction::Rename);
		Bind(Workspace->Copy, EPartAction::Copy);
		Bind(Workspace->Paste, EPartAction::Paste);
		Bind(Workspace->Duplicate, EPartAction::Duplicate);
		Bind(Workspace->DeleteSelection, EPartAction::Delete);
		Bind(Workspace->ComponentBackspace, EPartAction::Delete);
		Bind(Workspace->ComponentDetach, EPartAction::Reparent);
		Bind(Workspace->ComponentMakeRoot, EPartAction::MakeRoot);
		return List;
	}

	auto FMonaDetails::EditPart(EPartAction Action, FPart Part, FPart Parent, TObjectKey<DClass> Type) -> bool
	{
		auto Header = CurrentHeader.lock();
		if (!Header || !CanEditComponents() || !IsHeaderCurrent() || !Settle(false) || !Prepare()
			|| Header != CurrentHeader.lock() || !CanEditComponents() || !IsHeaderCurrent()) return false;
		auto* Actor = Selection.Actor.ResolveObjectPtr();
		auto* Component = Part.ResolveObjectPtr();
		auto* Destination = Cast<DSceneComponent>(Parent.ResolveObjectPtr());
		if ((!Part.IsNull() && (!DetailsPanelTargeting::ResolveSelectedComponent(Actor, Component)
			|| Component->GetCreationMethod() == EComponentCreationMethod::Generated))
			|| (!Parent.IsNull() && !Destination)) return false;
		auto* Commands = Context.GetActorEditor();
		const auto Sources = PartTargets(Part);
		DActorComponent* Next = nullptr;
		std::shared_ptr<FComponentCreation> Creation;
		std::vector<FPart> Created;
		const auto Previous = UndoId();
		FPartSelection Before{SelectedParts, RangeAnchor};
		bool Applied = false;
		switch (Action)
		{
		case EPartAction::Add:
			Creation = std::make_shared<FComponentCreation>();
			Next = Commands->AddComponent(*Actor, Type.ResolveObjectPtr(), Destination, {false}, Creation.get());
			Applied = Next != nullptr;
			break;
		case EPartAction::Copy:
		{
			if (Commands->CopyComponents(*Actor, Sources, {false})) return true;
			Editor.ReportEditError("Could not copy the selected components.");
			return false;
		}
		case EPartAction::Paste:
			if (!Commands->CanPasteComponent(*Actor)) return false;
			for (auto* Item : Commands->PasteComponents(*Actor, Cast<DSceneComponent>(Component), {false}))
				Created.emplace_back(Item);
			Applied = !Created.empty();
			break;
		case EPartAction::MakeRoot:
			Applied = Commands->MakeComponentRoot(*Actor, Cast<DSceneComponent>(Component), {false});
			Next = Component;
			break;
		case EPartAction::Duplicate:
			for (auto* Item : Commands->DuplicateComponents(*Actor, Sources, {false})) Created.emplace_back(Item);
			Applied = !Created.empty();
			break;
		case EPartAction::Delete:
			Applied = Commands->DeleteComponents(*Actor, Sources, {false});
			break;
		case EPartAction::Rename:
			PendingRename = {Part, {}};
			return true;
		case EPartAction::Reparent:
			Applied = Commands->ReparentComponents(*Actor, Sources, Destination, {false});
			Next = Component;
			break;
		}
		if (!Applied)
		{
			Editor.ReportEditError("The component edit could not be applied.");
			return false;
		}
		// Lifecycle callbacks may have retired the selection while publishing the change.
		if (Header == CurrentHeader.lock() && Selected().Actor == Selection.Actor)
		{
			// Rebuilding the tree replaces the focused widget even when its selection is unchanged.
			FocusTree = true;
			if (Creation && Workspace) PendingRename = {FPart(Next), std::move(Creation)};
			if (!Created.empty()) SelectParts(std::move(Created));
			else if (Action == EPartAction::Delete)
			{
				if (std::ranges::contains(SelectedParts, Part)) SelectParts({});
			}
			else if (Action != EPartAction::Reparent || Sources.size() == 1) SelectParts({FPart(Next)});
			RevealPart = Action == EPartAction::Reparent || Action == EPartAction::MakeRoot;
			RecordEdit(Previous, std::move(Before));
		}
		return true;
	}

	auto FMonaDetails::AddComponentButton(MHorizontalBox& Bar) -> void
	{
		auto Button = MButton::Create("+ Add", [Weak = weak_from_this(), Header = CurrentHeader] {
			auto Self = Weak.lock();
			if (!Self || Header.lock() != Self->CurrentHeader.lock()) return;
			auto Add = Self->AddButton.lock();
			if (!Add) return;
			auto Bounds = Add->GetArrangedGeometry().Bounds;
			Self->OpenComponents(Self->Selection.Component, true, Add, {Bounds.Min.x, Bounds.Max.y});
		});
		Button->SetName("AddComponent");
		Button->SetToolTipText("Add Component");
		AddButton = Button;
		Bar.AddChild(Button, {}, {.Padding = {4, 0, 0, 0}});
	}

	auto FMonaDetails::OpenComponents(FPart Part, bool Add, const std::shared_ptr<MWidget>& Restore, FVector2f Point, FPart DropRoot) -> void
	{
		if (!Restore || !CanEditComponents() || !IsHeaderCurrent() || !ComponentLayer->IsCollapsed()) return;
		auto* Actor = Selection.Actor.ResolveObjectPtr();
		auto* Component = Part.ResolveObjectPtr();
		if (!Part.IsNull() && (!DetailsPanelTargeting::ResolveSelectedComponent(Actor, Component)
			|| Component->GetCreationMethod() == EComponentCreationMethod::Generated)) return;

		auto Menu = std::make_shared<MComponentMenu>();
		auto List = std::make_shared<MScrollBox>();
		auto Entry = [&](std::string Name, std::function<void()> Run, bool Enabled = true) {
			List->AddChild(Menu->MakeEntry(std::move(Name), std::move(Run), Enabled));
		};
		auto Run = [Weak = weak_from_this(), Header = CurrentHeader, Part](EPartAction Action, FPart Parent = {}, TObjectKey<DClass> Type = {}) {
			if (auto Self = Weak.lock(); Self && Header.lock() == Self->CurrentHeader.lock())
				Self->EditPart(Action, Part, Parent, Type);
		};
		if (!DropRoot.IsNull())
		{
			auto* Scene = Cast<DSceneComponent>(Component);
			auto* Root = Actor->GetRootComponent();
			if (!Scene || !Root || DropRoot.ResolveObjectPtr() != Root) return;
			if (Scene->GetAttachParent() != Root)
				Entry("Attach to Root", [Run, DropRoot] { Run(EPartAction::Reparent, DropRoot); });
			Entry("Make Root", [Run] { Run(EPartAction::MakeRoot); });
		}
		else if (Add)
		{
			Menu->Search = MSearchBox::Create("", EditorIcon(EEditorIcon::Search), EditorIcon(EEditorIcon::Close), "Search Components");
			Menu->AddChild(Menu->Search, {}, {.Padding = {0, 0, 0, 5}});
			Menu->Initial = Menu->Search->GetInput();
			auto* Scene = Cast<DSceneComponent>(Component);
			const FPart Parent(Scene ? Scene : Actor->GetRootComponent());
			auto Types = GetDerivedClasses(DActorComponent::StaticClass());
			std::map<std::string_view, std::vector<DClass*>> Groups;
			for (auto* Class : Types)
				if (CanConstructObjectOfClass(Class, DActorComponent::StaticClass()))
					Groups[ComponentCategory(Class)].push_back(Class);
			for (auto& [Name, Classes] : Groups)
			{
				auto Heading = std::make_shared<MLabel>(std::string(Name), &FMonaStyles::Heading);
				Menu->Categories.push_back({Heading, Menu->EntryCount()});
				List->AddChild(Heading);
				std::ranges::sort(Classes, {}, [](const DClass* Class) { return Class->GetDisplayName(); });
				for (auto* Class : Classes)
				{
					auto Target = Class->IsChildOf(DSceneComponent::StaticClass()) ? Parent : FPart{};
					Entry(Class->GetDisplayName(), [Run, Target, Type = TObjectKey(Class)] { Run(EPartAction::Add, Target, Type); });
				}
			}
			List->AddChild(Menu->Empty);
			Menu->Refresh();
		}
		else
		{
			if (!Workspace) return;
			const auto Count = PartTargets(Part).size();
			auto Actions = BindPartCommands(Part, Restore, Point);
			auto Command = [&](const FMonaUICommand& Handle, bool ShowCount = false) {
				auto Caption = Handle->GetLabel();
				if (ShowCount && Count > 1) Caption = std::format("{} {} selected", Caption, Count);
				const bool Enabled = Actions->CanExecuteAction(Handle);
				auto Button = Menu->MakeEntry(std::move(Caption), [Actions, Handle] { Actions->TryExecuteAction(Handle); }, Enabled);
				auto Line = std::make_shared<MOverlay>();
				Line->AddChild(Button);
				auto Hint = std::make_shared<MShortcutLabel>(Handle->ActiveChord.ToString(), &FMonaStyles::Caption);
				Hint->SetEnabled(Enabled);
				Line->AddChild(Hint, 1, {.Padding = {0, 0, 10, 0}, .Horizontal = EMonaAlign::End, .Vertical = EMonaAlign::Center});
				List->AddChild(Line);
			};
			Command(Workspace->ComponentAdd);
			if (Count == 1) Command(Workspace->ComponentRename);
			if (Component) Command(Workspace->Copy, true);
			Command(Workspace->Paste);
			if (Component)
			{
				Command(Workspace->Duplicate, true);
				if (Cast<DSceneComponent>(Component) && Component != Actor->GetRootComponent())
				{
					if (Count == 1) Command(Workspace->ComponentMakeRoot);
					Command(Workspace->ComponentDetach);
				}
				Command(Workspace->DeleteSelection, true);
			}
		}
		Menu->AddChild(List, FMonaBoxSize::Fill());
		ActiveMenu = Menu;
		Menu->Open(ComponentLayer, View->AsWidget(), Restore, Point, Add ? 260.f : 250.f);
	}

	auto FMonaDetails::BindComponentDrag(const std::shared_ptr<MTreeView>& Tree) -> void
	{
		auto Current = [Weak = weak_from_this(), Header = CurrentHeader]() -> std::shared_ptr<FMonaDetails> {
			auto Self = Weak.lock();
			if (!Self || Header.lock() != Self->CurrentHeader.lock() || !Self->CanEditComponents() || !Self->IsHeaderCurrent()) return {};
			return Self;
		};
		Tree->SetDragDrop([Current](auto, FMonaListItemId Id) -> std::shared_ptr<FMonaDragDropOperation> {
			auto Self = Current();
			if (!Self || Id.Value < 2) return {};
			const auto Part = Self->Components.at(Id.Value - 2).Key;
			auto Sources = Self->PartTargets(Part);
			if (DEditorActorSubsystem::GetReparentRoots(*Self->Selection.Actor.ResolveObjectPtr(), Sources, nullptr).empty()) return {};
			auto Drag = std::make_shared<FComponentDrag>(Sources.size() == 1 ? Sources.front()->GetName()
				: std::format("{} components", Sources.size()));
			Drag->Selection = Self->SelectedParts;
			Drag->Header = Self->CurrentHeader;
			Drag->Source = Part;
			return Drag;
		}, [Current, Restore = std::weak_ptr(Tree)](const FMonaDragDropEvent& Event, auto, FMonaListItemId Id, EMonaItemDropZone Zone, MTreeView::EDropPhase Phase) {
			auto Drag = Event.GetOperationAs<FComponentDrag>();
			auto Self = Current();
			if (!Drag || !Self || Drag->Header.lock() != Self->CurrentHeader.lock() || Zone != EMonaItemDropZone::OntoItem) return false;
			if (Drag->Selection != Self->SelectedParts) return false;
			auto Sources = Self->PartTargets(Drag->Source);
			auto* Scene = Cast<DSceneComponent>(Drag->Source.ResolveObjectPtr());
			auto Parent = Id.Value == 1 ? FPart{} : Self->Components.at(Id.Value - 2).Key;
			auto* Target = Cast<DSceneComponent>(Parent.ResolveObjectPtr());
			auto Reject = [&](const char* Message) {
				Drag->SetRejection(Message);
				return false;
			};
			if (!Scene) return false;
			if (!Parent.IsNull() && !Target) return Reject("Only scene components can be parents");
			auto* Actor = Self->Selection.Actor.ResolveObjectPtr();
			auto Roots = DEditorActorSubsystem::GetReparentRoots(*Actor, Sources, Target);
			if (Roots.empty())
			{
				if (std::ranges::contains(Sources, Target)) return Reject("Cannot attach a component to itself");
				if (Target && std::ranges::any_of(Sources, [Target](auto* Item) {
					auto* Source = Cast<DSceneComponent>(Item);
					return Source && Target->IsAttachedTo(Source);
				})) return Reject("Cannot attach to a descendant");
				return Reject("This attachment is not editable");
			}
			if (Sources.size() == 1 && Target && Target == Actor->GetRootComponent() && DEditorActorSubsystem::CanMakeComponentRoot(*Actor, Scene))
			{
				Drag->SetToolTip(Scene->GetAttachParent() == Target ? "Drop to choose Make Root" : "Attach to Root or Make Root");
				if (Phase == MTreeView::EDropPhase::Drop)
					Self->OpenComponents(Drag->Source, false, Restore.lock(), Event.Pointer.Position, Parent);
				return true;
			}
			const auto Count = std::ranges::count_if(Roots, [Target](auto* Item) { return Item->GetAttachParent() != Target; });
			if (!Count) return Reject(Target ? "Already attached here" : "Already detached");
			auto Quantity = Sources.size() > 1 ? std::format(" {}", Count) : std::string{};
			Drag->SetToolTip((Target ? "Attach" + Quantity + " to " + Target->GetName() : "Detach" + Quantity) + " (Keep World)");
			return Phase == MTreeView::EDropPhase::Validate || Self->EditPart(EPartAction::Reparent, Drag->Source, Parent);
		});
	}
}
