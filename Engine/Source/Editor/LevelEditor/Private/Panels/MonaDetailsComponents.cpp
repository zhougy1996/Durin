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
#include "EditorIcons.h"
#include "Engine/Actor.h"
#include "Engine/Level.h"
#include "ILevelEditor.h"
#include "Misc/StringHelper.h"
#include "Widgets/EditorRenameDialog.h"
#include "Widgets/MSearchBox.h"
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

		struct FComponentDrag final : FMonaDecoratedDragDropOp
		{
			using FMonaDecoratedDragDropOp::FMonaDecoratedDragDropOp;
			std::weak_ptr<MVerticalBox> Header;
			TObjectKey<DActorComponent> Source;
		};
	}

	class MComponentMenu final : public TMonaStyled<MVerticalBox, &FMonaStyles::Tool>
	{
	public:
		std::shared_ptr<MSearchBox> Search;
		std::vector<std::shared_ptr<MButton>> Entries;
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

		auto ApplyStyle(const FMonaButtonStyle& Style) -> void override
		{
			auto Item = Style;
			Item.CaptionAlignment = EMonaAlign::Fill;
			Item.Label.HorizontalPadding = 10;
			for (auto& Button : Entries) Button->SetStyle(Item);
		}

		auto OnInput(const FMonaInput& Event) -> FMonaReply override
		{
			if (Event.GetNavigation() == EMonaNavigation::Down)
				return {.bHandled = true, .Navigation = EMonaNavigation::Next};
			if (Event.GetNavigation() == EMonaNavigation::Up)
				return {.bHandled = true, .Navigation = EMonaNavigation::Previous};
			return {};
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
		DActorComponent* Next = nullptr;
		std::vector<FPart> Pasted;
		bool Applied = false;
		switch (Action)
		{
		case EPartAction::Add:
			Next = Commands->AddComponent(*Actor, Type.ResolveObjectPtr(), Destination, {false});
			Applied = Next != nullptr;
			break;
		case EPartAction::Copy:
		{
			std::vector<DActorComponent*> Sources;
			if (std::ranges::contains(SelectedParts, Part))
				for (auto Key : SelectedParts) Sources.push_back(Key.ResolveObjectPtr());
			else if (Component) Sources.push_back(Component);
			if (Commands->CopyComponents(*Actor, Sources, {false})) return true;
			Editor.ReportEditError("Could not copy the selected components.");
			return false;
		}
		case EPartAction::Paste:
			if (!Commands->CanPasteComponent(*Actor)) return false;
			for (auto* Item : Commands->PasteComponents(*Actor, Cast<DSceneComponent>(Component), {false}))
				Pasted.emplace_back(Item);
			Applied = !Pasted.empty();
			break;
		case EPartAction::MakeRoot:
			Applied = Commands->MakeComponentRoot(*Actor, Cast<DSceneComponent>(Component), {false});
			Next = Component;
			break;
		case EPartAction::Duplicate:
			Next = Commands->DuplicateComponent(*Actor, Component, {false});
			Applied = Next != nullptr;
			break;
		case EPartAction::Delete:
			Applied = Commands->DeleteComponent(*Actor, Component, {false});
			break;
		case EPartAction::Rename:
			if (!FEditorRenameDialog::Open(Context, {TObjectKey(Context.GetLevel()), Selection.Actor, Part})) return false;
			Renaming = Part;
			return true;
		case EPartAction::Reparent:
			Applied = Commands->ReparentComponent(*Actor, Cast<DSceneComponent>(Component), Destination, {false});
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
			// Deleting a different row should preserve the current inspection.
			if (!Pasted.empty()) SelectParts(std::move(Pasted));
			else if (Action != EPartAction::Delete || Part == Selection.Component) SelectParts({FPart(Next)});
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
		std::shared_ptr<MWidget> Initial;
		auto Entry = [&](std::string Name, std::function<void()> Run, bool Enabled = true) {
			auto Button = MButton::Create(std::move(Name), [Weak = weak_from_this(), Active = std::weak_ptr(Menu), Run = std::move(Run)] {
				auto Self = Weak.lock();
				if (!Self || !Self->View || Active.expired() || Self->ComponentLayer->IsCollapsed() || Self->ActiveMenu.lock() != Active.lock()) return;
				Self->ComponentLayer->Close();
				Run();
			});
			Button->SetStyleRole(&FMonaStyles::Tool);
			Button->SetEnabled(Enabled);
			if (!Initial && Enabled) Initial = Button;
			List->AddChild(Button);
			Menu->Entries.push_back(Button);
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
			Initial = Menu->Search->GetInput();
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
				Menu->Categories.push_back({Heading, Menu->Entries.size()});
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
			auto* Scene = Cast<DSceneComponent>(Component);
			const bool Multi = SelectedParts.size() > 1 && std::ranges::contains(SelectedParts, Part);
			const bool Instance = Component && Actor->IsInstanceComponent(Component);
			const bool Root = Component == Actor->GetRootComponent();
			Entry("Add Component...", [Weak = weak_from_this(), Part, Restore, Point] {
				if (auto Self = Weak.lock()) Self->OpenComponents(Part, true, Restore, Point);
			});
			if (Component)
			{
				if (!Multi) Entry("Rename", [Run] { Run(EPartAction::Rename); }, !Component->IsTemplateObject());
				Entry(Multi ? std::format("Copy {} selected", SelectedParts.size()) : "Copy", [Run] { Run(EPartAction::Copy); });
			}
			Entry("Paste", [Run] { Run(EPartAction::Paste); }, Context.GetActorEditor()->CanPasteComponent(*Actor));
			if (Component && !Multi)
			{
				Entry("Duplicate", [Run] { Run(EPartAction::Duplicate); }, Instance && !Root);
				if (Scene && !Root)
				{
					Entry("Make Root", [Run] { Run(EPartAction::MakeRoot); }, DEditorActorSubsystem::CanMakeComponentRoot(*Actor, Scene));
					Entry("Detach (Keep World)", [Run] { Run(EPartAction::Reparent); }, Scene->GetAttachParent() != nullptr);
				}
				Entry("Delete", [Run] { Run(EPartAction::Delete); }, Instance);
			}
		}
		auto Size = std::make_shared<MSizeBox>();
		Size->SetConstraints({.Override = Add ? 260.f : 192.f}, {.Limits = {0.f, 260.f}});
		Size->SetContent(List);
		Menu->AddChild(Size, FMonaBoxSize::Fill());
		ActiveMenu = Menu;
		ComponentLayer->Open(Menu, Initial, View->AsWidget(), Restore, Point);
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
			if (Self->SelectedParts.size() > 1 && std::ranges::contains(Self->SelectedParts, Part)) return {};
			auto* Scene = Cast<DSceneComponent>(Part.ResolveObjectPtr());
			if (!DEditorActorSubsystem::CanReparentComponent(*Self->Selection.Actor.ResolveObjectPtr(), Scene, nullptr)) return {};
			auto Drag = std::make_shared<FComponentDrag>(Scene->GetName());
			Drag->Header = Self->CurrentHeader;
			Drag->Source = Part;
			return Drag;
		}, [Current, Restore = std::weak_ptr(Tree)](const FMonaDragDropEvent& Event, auto, FMonaListItemId Id, EMonaItemDropZone Zone, MTreeView::EDropPhase Phase) {
			auto Drag = Event.GetOperationAs<FComponentDrag>();
			auto Self = Current();
			if (!Drag || !Self || Drag->Header.lock() != Self->CurrentHeader.lock() || Zone != EMonaItemDropZone::OntoItem) return false;
			auto* Scene = Cast<DSceneComponent>(Drag->Source.ResolveObjectPtr());
			auto Parent = Id.Value == 1 ? FPart{} : Self->Components.at(Id.Value - 2).Key;
			auto* Target = Cast<DSceneComponent>(Parent.ResolveObjectPtr());
			auto Reject = [&](const char* Message) {
				Drag->SetRejection(Message);
				return false;
			};
			if (!Scene) return false;
			if (!Parent.IsNull() && !Target) return Reject("Only scene components can be parents");
			if (Target == Scene) return Reject("Cannot attach a component to itself");
			if (Target && Target->IsAttachedTo(Scene)) return Reject("Cannot attach to a descendant");
			auto* Actor = Self->Selection.Actor.ResolveObjectPtr();
			if (!DEditorActorSubsystem::CanReparentComponent(*Actor, Scene, Target)) return Reject("This attachment is not editable");
			if (Target && Target == Actor->GetRootComponent() && DEditorActorSubsystem::CanMakeComponentRoot(*Actor, Scene))
			{
				Drag->SetToolTip(Scene->GetAttachParent() == Target ? "Drop to choose Make Root" : "Attach to Root or Make Root");
				if (Phase == MTreeView::EDropPhase::Drop)
					Self->OpenComponents(Drag->Source, false, Restore.lock(), Event.Pointer.Position, Parent);
				return true;
			}
			if (Scene->GetAttachParent() == Target) return Reject(Target ? "Already attached here" : "Already detached");
			Drag->SetToolTip(Target ? "Attach to " + Target->GetName() + " (Keep World)" : "Detach (Keep World)");
			return Phase == MTreeView::EDropPhase::Validate || Self->EditPart(EPartAction::Reparent, Drag->Source, Parent);
		});
	}
}
