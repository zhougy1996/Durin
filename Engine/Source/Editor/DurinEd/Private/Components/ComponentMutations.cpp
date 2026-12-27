#include "Actors/EditorActorSubsystem.h"
#include "Transactions/Transactor.h"
#include "Actors/ActorEditingScope.h"
#include "Actors/ActorEditingValidation.h"

#include "Components/ActorComponent.h"
#include "Components/SceneComponent.h"
#include "DObject/ObjectGroupDuplication.h"
#include "DObject/StrongObjectPtr.h"
#include "DObject/DObjectArray.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/ObjectKey.h"
#include "DObject/Package.h"
#include "DObject/Class.h"
#include "Engine/Actor.h"
#include "Engine/Level.h"

namespace Durin
{
	namespace
	{
		auto PublishInstance(AActor& Owner, DActorComponent& Component, DSceneComponent* Parent,
			const FTransform& Relative, bool bTransient) -> bool
		{
			TStrongObjectPtr<DActorComponent> Prepared(&Component);
			Component.SetCreationMethod(EComponentCreationMethod::Instance);
			Owner.SetFlags(EObjectFlags::Transactional);
			Owner.Modify(false);
			Component.SetFlags(EObjectFlags::Transactional);
			Component.Modify(false);
			Component.SetTransient(bTransient);
			auto* Scene = Cast<DSceneComponent>(&Component);
			if (Scene)
			{
				Scene->SetRelativeTransform(Relative);
				if (Parent && !Scene->AttachToComponent(Parent, EAttachmentTransformRule::KeepRelative)) return false;
				Scene->UpdateComponentToWorld();
			}
			if (!Owner.SetInstanceComponentPresence(&Component, true, false) || !IsValid(&Component)
				|| !CanEditActorOwner(&Owner) || !Owner.IsInstanceComponent(&Component)) return false;
			if (Scene && !Parent && !Owner.GetRootComponent()) Owner.SetRootComponent(Scene);
			Component.RegisterComponent();
			return CanEditActorOwner(&Owner) && IsValid(&Component) && Owner.IsInstanceComponent(&Component);
		}

		auto UniqueName(AActor& Owner, FName Requested, DObject* Ignored = nullptr,
			const std::unordered_set<FName>& Reserved = {}) -> FName
		{
			FName Name = Requested;
			for (uint32 Suffix = 2; Reserved.contains(Name) || !GDObjectArray.IsObjectNameAvailable(&Owner, Name, Ignored); ++Suffix)
				Name = FName(std::format("{}_{}", Requested, Suffix));
			return Name;
		}
	}

	auto DEditorActorSubsystem::AddComponent(AActor& Owner, DClass* Class, DSceneComponent* Parent,
		const FActorEditContext& Context) -> DActorComponent*
	{
		return RunActorEdit(Context, nullptr, &Owner, [&]() -> DActorComponent*
		{
			FScopedTransaction Scope("Component", "Add component", &Owner);
			if (!Scope.IsOutstanding() || !CanEditActorOwner(&Owner)) return nullptr;
			if (!CanConstructObjectOfClass(Class, DActorComponent::StaticClass())
				|| (Parent && (!IsValid(Parent) || Parent->IsBeingDestroyed() || Parent->HasBegunPlay()
					|| Parent->GetCreationMethod() == EComponentCreationMethod::Generated || Parent->GetOwner() != &Owner || !Owner.OwnsComponent(Parent)))) return nullptr;
			DObjectForceRegistration(Class);
			const auto Name = Class->GetDefaultObjectName().empty() ? Class->GetName() : Class->GetDefaultObjectName();
			auto* Component = NewObject<DActorComponent>(Class, &Owner, UniqueName(Owner, FName(Name)),
				EObjectFlags::Transactional | EObjectFlags::Transient);
			if (!Component) return nullptr;
			if (IsValid(&Owner) && IsValid(Component)) Owner.RemoveOwnedComponent(Component);
			if (!IsValid(Component) || !ValidateEditTarget(Context, nullptr, &Owner)
				|| (Parent && (!IsValid(Parent) || !Owner.OwnsComponent(Parent) || Parent->IsBeingDestroyed())))
			{
				if (IsValid(Component)) MarkObjectHierarchyAsGarbage(Component);
				return nullptr;
			}
			auto* Scene = Cast<DSceneComponent>(Component);
			DSceneComponent* Destination = Scene ? (Parent ? Parent : Owner.GetRootComponent()) : nullptr;
			FTransform Relative = Scene && !Parent ? Scene->GetRelativeTransform() : FTransform{};
			if (Scene && !Parent && Destination)
			{
				Scene->UpdateComponentToWorld();
				Relative = FTransform::MakeRelative(Scene->GetWorldTransform(), Destination->GetWorldTransform());
			}
			if (!PublishInstance(Owner, *Component, Destination, Relative, false))
			{
				if (IsValid(Component) && !Owner.OwnsComponent(Component)) MarkObjectHierarchyAsGarbage(Component);
				return nullptr;
			}
			return Component;

		});
	}

	struct DEditorActorSubsystem::FComponentCopy
	{
		TObjectKey<DLevel> Level;
		struct FNode
		{
			TStrongObjectPtr<DActorComponent> Snapshot;
			std::optional<size_t> Parent;
		};
		std::vector<FNode> Nodes;
	};

	auto DEditorActorSubsystem::CopyComponents(AActor& Owner, std::span<DActorComponent* const> Sources,
		const FActorEditContext& Context) -> bool
	{
		return RunActorEdit(Context, nullptr, &Owner, [&] {
			auto Editable = [&](DActorComponent* Part) {
				return IsValid(Part) && Owner.OwnsComponent(Part) && !Part->IsBeingDestroyed()
					&& Part->GetCreationMethod() != EComponentCreationMethod::Generated;
			};
			if (Sources.empty() || !std::ranges::all_of(Sources, Editable)) return false;
			// Start only at outermost selections, even when a descendant was picked first.
			std::unordered_set<DActorComponent*> Selected(Sources.begin(), Sources.end());
			std::vector<DObject*> Roots;
			std::vector<FName> Names;
			std::vector<std::optional<size_t>> Parents;
			auto Append = [&](DActorComponent* Part, std::optional<size_t> Parent) {
				Roots.push_back(Part);
				Names.push_back(Part->GetFName());
				Parents.push_back(Parent);
			};
			for (const auto& Entry : Owner.GetComponents())
			{
				if (!Selected.contains(Entry.Get())) continue;
				auto* Scene = Cast<DSceneComponent>(Entry.Get());
				auto* Parent = Scene ? Scene->GetAttachParent() : nullptr;
				while (Parent && Editable(Parent) && !Selected.contains(Parent)) Parent = Parent->GetAttachParent();
				if (!Editable(Parent)) Append(Entry.Get(), {});
			}
			for (size_t I = 0; I < Roots.size(); ++I)
				if (auto* Scene = Cast<DSceneComponent>(Roots[I]))
					for (const auto& Child : Scene->GetAttachChildren())
						if (Editable(Child.Get()) && Child->GetAttachParent() == Scene) Append(Child.Get(), I);

			std::unordered_map<DObject*, DObject*> Copies;
			TStrongObjectPtr<DObject> Outer(NewObject<DObject>(GetTransientPackage(), NAME_None, EObjectFlags::Transient));
			if (!Outer.Get() || !DuplicateTransientObjectGroup(Roots, *Outer.Get(), Names, Copies)
				|| !ValidateEditTarget(Context, nullptr, &Owner)) return false;
			auto Data = std::make_shared<FComponentCopy>();
			Data->Level = TObjectKey(Owner.GetLevel());
			for (size_t I = 0; I < Roots.size(); ++I)
			{
				if (!IsValid(Roots[I]) || !Editable(Cast<DActorComponent>(Roots[I]))) return false;
				auto* Part = Cast<DActorComponent>(Copies.at(Roots[I]));
				if (auto* Scene = Cast<DSceneComponent>(Part); Scene && Scene->GetAttachParent())
					Scene->DetachFromComponent(EDetachmentTransformRule::KeepRelative);
				Data->Nodes.push_back({TStrongObjectPtr<DActorComponent>(Part), Parents[I]});
			}
			ComponentClipboard = std::move(Data);
			return true;
		});
	}

	auto DEditorActorSubsystem::CanPasteComponent(const AActor& Owner) const -> bool
	{
		return ComponentClipboard && Owner.GetLevel() && ComponentClipboard->Level.ResolveObjectPtr() == Owner.GetLevel()
			&& std::ranges::all_of(ComponentClipboard->Nodes, [](const auto& Node) { return IsValid(Node.Snapshot.Get()); });
	}

	namespace
	{
		auto CloneInstance(AActor& Owner, DActorComponent* Source, FName Name, DSceneComponent* Parent,
			bool Transient, const std::function<bool()>& StillCurrent) -> DActorComponent*
		{
			auto Copy = StaticDuplicateObjectEx({.SourceObject = Source, .DestOuter = &Owner,
				.DestName = UniqueName(Owner, Name), .ApplyFlags = EObjectFlags::Transient});
			if (!Copy) return nullptr;
			auto* Component = Cast<DActorComponent>(*Copy);
			if (auto* Scene = Cast<DSceneComponent>(Component); Scene && Scene->GetAttachParent())
				Scene->DetachFromComponent(EDetachmentTransformRule::KeepRelative);
			// Duplication and PostLoad can retire the source or destination.
			if (!IsValid(Component) || !StillCurrent() || (Parent && (!IsValid(Parent) || !Owner.OwnsComponent(Parent)
				|| Parent->IsBeingDestroyed() || Parent->GetCreationMethod() == EComponentCreationMethod::Generated)))
			{
				if (IsValid(Component)) MarkObjectHierarchyAsGarbage(Component);
				return nullptr;
			}
			auto* Scene = Cast<DSceneComponent>(Source);
			if (!PublishInstance(Owner, *Component, Parent, Scene ? Scene->GetRelativeTransform() : FTransform{}, Transient))
			{
				if (IsValid(Component) && !Owner.OwnsComponent(Component)) MarkObjectHierarchyAsGarbage(Component);
				return nullptr;
			}
			return Component;
		}
	}

	auto DEditorActorSubsystem::DuplicateComponent(AActor& Owner, DActorComponent* Source,
		const FActorEditContext& Context) -> DActorComponent*
	{
		return RunActorEdit(Context, nullptr, &Owner, [&]() -> DActorComponent*
		{
			FScopedTransaction Scope("Component", "Duplicate component", &Owner);
			auto Current = [&] {
				return ValidateEditTarget(Context, nullptr, &Owner) && IsValid(Source)
					&& Owner.IsInstanceComponent(Source) && Owner.GetRootComponent() != Source;
			};
			if (!Scope.IsOutstanding() || !Current()) return nullptr;
			auto* Scene = Cast<DSceneComponent>(Source);
			return CloneInstance(Owner, Source, Source->GetFName(), Scene ? Scene->GetAttachParent() : nullptr,
				Source->HasAnyObjectFlags(EObjectFlags::Transient), Current);
		});
	}

	auto DEditorActorSubsystem::PasteComponents(AActor& Owner, DSceneComponent* Parent,
		const FActorEditContext& Context) -> std::vector<DActorComponent*>
	{
		return RunActorEdit(Context, nullptr, &Owner, [&]() -> std::vector<DActorComponent*> {
			if (!CanPasteComponent(Owner)) return {};
			auto Data = ComponentClipboard;
			auto ValidParent = [&](DSceneComponent* Scene) {
				return !Scene || (IsValid(Scene) && Owner.OwnsComponent(Scene) && !Scene->HasBegunPlay()
					&& !Scene->IsBeingDestroyed() && Scene->GetCreationMethod() != EComponentCreationMethod::Generated);
			};
			if (!ValidParent(Parent)) return {};
			std::vector<DObject*> Roots;
			std::vector<FName> Names;
			std::unordered_set<FName> Reserved;
			for (const auto& Node : Data->Nodes)
			{
				auto* Source = Node.Snapshot.Get();
				Roots.push_back(Source);
				Names.push_back(UniqueName(Owner, Source->GetFName(), nullptr, Reserved));
				Reserved.insert(Names.back());
			}
			std::unordered_map<DObject*, DObject*> Copies;
			if (!DuplicateTransientObjectGroup(Roots, Owner, Names, Copies)) return {};
			std::vector<DActorComponent*> Parts;
			// Publication callbacks may collect objects that are still waiting to be registered.
			std::vector<TStrongObjectPtr<DActorComponent>> Prepared;
			for (auto* Source : Roots)
			{
				auto* Part = Cast<DActorComponent>(Copies.at(Source));
				Prepared.emplace_back(Part);
				Parts.push_back(Part);
			}
			auto Current = [&] {
				return ComponentClipboard == Data && ValidateEditTarget(Context, nullptr, &Owner);
			};
			auto Discard = [&] {
				for (auto* Part : Parts | std::views::reverse)
				{
					if (!IsValid(Part)) continue;
					if (IsValid(&Owner) && Owner.IsInstanceComponent(Part)) Owner.SetInstanceComponentPresence(Part, false, false);
					if (IsValid(Part)) MarkObjectHierarchyAsGarbage(Part);
				}
			};
			if (!Current())
			{
				Discard();
				return {};
			}
			FScopedTransaction Scope("Component", "Paste components", &Owner);
			auto Publish = [&](size_t I) {
				if (!Scope.IsOutstanding() || !Current() || !IsValid(Parts[I]) || !IsValid(Roots[I])) return false;
				const auto Index = Data->Nodes[I].Parent;
				auto* Scene = Cast<DSceneComponent>(Roots[I]);
				auto* Target = Parent ? Parent : Owner.GetRootComponent();
				if (Index)
				{
					if (!IsValid(Parts[*Index]) || !Owner.IsInstanceComponent(Parts[*Index])) return false;
					Target = Cast<DSceneComponent>(Parts[*Index]);
				}
				return (!Scene || ValidParent(Target)) && PublishInstance(Owner, *Parts[I], Scene ? Target : nullptr,
					Scene ? Scene->GetRelativeTransform() : FTransform{}, false);
			};
			for (size_t I = 0; I < Parts.size(); ++I)
			{
				if (Publish(I)) continue;
				Discard();
				Scope.Cancel();
				return {};
			}
			return Parts;
		});
	}

	auto DEditorActorSubsystem::RenameComponent(AActor& Owner, DActorComponent* Component, FName RequestedName,
		const FActorEditContext& Context) -> bool
	{
		return RunActorEdit(Context, nullptr, &Owner, [&]() -> bool
		{
			const auto InvalidComponent = [&] {
				return !IsValid(Component) || Component->IsTemplateObject()
				|| Component->GetOwner() != &Owner || !Owner.OwnsComponent(Component)
				|| Component->GetCreationMethod() == EComponentCreationMethod::Generated;
			};
			if (RequestedName.IsNone() || InvalidComponent()) return false;
			const FName Name = UniqueName(Owner, RequestedName, Component);
			if (Name == Component->GetFName()) return true;
			FScopedTransaction Recording("ComponentRename", "Rename component", Component);
			if (!Recording.IsOutstanding() || !CanEditActorOwner(&Owner) || InvalidComponent()) return false;
			Component->SetFlags(EObjectFlags::Transactional);
			(void)Component->Modify();
			return Component->Rename(Name, nullptr, ERenameFlags::DoNotDirty);

		});
	}

	auto DEditorActorSubsystem::CanReparentComponent(AActor& Owner, DSceneComponent* Component, DSceneComponent* Parent) -> bool
	{
		auto Eligible = [&Owner](DSceneComponent* Part) {
			return IsValid(Part) && !Part->IsBeingDestroyed() && !Part->HasBegunPlay()
				&& Part->GetOwner() == &Owner && Owner.OwnsComponent(Part)
				&& Part->GetCreationMethod() != EComponentCreationMethod::Generated;
		};
		return Eligible(Component) && Owner.GetRootComponent() != Component
			&& (!Parent || (Eligible(Parent) && Parent != Component && !Parent->IsAttachedTo(Component)));
	}

	auto DEditorActorSubsystem::CanMakeComponentRoot(AActor& Owner, DSceneComponent* Component) -> bool
	{
		if (!CanReparentComponent(Owner, Component, nullptr)) return false;
		auto* Root = Owner.GetRootComponent();
		if (!Root) return true;
		if (!IsValid(Root) || !Owner.OwnsComponent(Root) || Root->IsBeingDestroyed() || Root->HasBegunPlay()
			|| Root->GetCreationMethod() == EComponentCreationMethod::Generated) return false;
		auto* External = Root->GetAttachParent();
		return !External || (IsValid(External) && External->GetOwner() != &Owner && !External->IsBeingDestroyed()
			&& !External->HasBegunPlay() && !External->IsAttachedTo(Component));
	}

	auto DEditorActorSubsystem::MakeComponentRoot(AActor& Owner, DSceneComponent* Component, const FActorEditContext& Context) -> bool
	{
		return RunActorEdit(Context, nullptr, &Owner, [&] {
			if (!CanMakeComponentRoot(Owner, Component)) return false;
			FScopedTransaction Scope("Component", "Make root component", &Owner);
			if (!Scope.IsOutstanding() || !CanEditActorOwner(&Owner) || !CanMakeComponentRoot(Owner, Component)) return false;
			auto* Previous = Owner.GetRootComponent();
			auto* External = Previous ? Previous->GetAttachParent() : nullptr;
			Owner.SetFlags(EObjectFlags::Transactional);
			Component->SetFlags(EObjectFlags::Transactional);
			if (Previous) Previous->SetFlags(EObjectFlags::Transactional);
			Owner.Modify(); // Includes the previous root.
			Component->Modify();
			if (!CanEditActorOwner(&Owner) || Owner.GetRootComponent() != Previous
				|| !CanMakeComponentRoot(Owner, Component) || (Previous && Previous->GetAttachParent() != External)) return false;
			// Break the descendant path before reversing it. Preserve the Actor's external attachment.
			if (Component->GetAttachParent()) Component->DetachFromComponent(EDetachmentTransformRule::KeepWorld);
			if (External && !Component->AttachToComponent(External, EAttachmentTransformRule::KeepWorld)) return false;
			if (!Owner.SetRootComponent(Component)) return false;
			return !Previous || Previous->AttachToComponent(Component, EAttachmentTransformRule::KeepWorld);
		});
	}

	auto DEditorActorSubsystem::ReparentComponent(AActor& Owner, DSceneComponent* Component, DSceneComponent* Parent,
		const FActorEditContext& Context) -> bool
	{
		return RunActorEdit(Context, nullptr, &Owner, [&]() -> bool
		{
			if (!CanReparentComponent(Owner, Component, Parent)) return false;
			if (Component->GetAttachParent() == Parent) return true;
			FScopedTransaction Scope("ComponentAttachment", "Reparent component", Component);
			if (!Scope.IsOutstanding() || !CanEditActorOwner(&Owner) || !CanReparentComponent(Owner, Component, Parent)) return false;
			Component->SetFlags(EObjectFlags::Transactional);
			(void)Component->Modify();
			return Parent ? Component->AttachToComponent(Parent, EAttachmentTransformRule::KeepWorld)
				: Component->DetachFromComponent(EDetachmentTransformRule::KeepWorld);

		});
	}

	auto DEditorActorSubsystem::DeleteComponent(AActor& Owner, DActorComponent* Component,
		const FActorEditContext& Context) -> bool
	{
		return RunActorEdit(Context, nullptr, &Owner, [&]() -> bool
		{
			const auto InvalidComponent = [&] {
				return !IsValid(Component) || !Owner.IsInstanceComponent(Component)
				|| Component->GetCreationMethod() == EComponentCreationMethod::Generated;
			};
			if (InvalidComponent()) return false;
			FScopedTransaction Scope("Component", "Delete component", &Owner);
			if (!Scope.IsOutstanding() || !CanEditActorOwner(&Owner) || InvalidComponent()) return false;
			Owner.SetFlags(EObjectFlags::Transactional);
			Owner.Modify(false);
			Component->SetFlags(EObjectFlags::Transactional);
			Component->Modify(false);
			if (auto* Scene = Cast<DSceneComponent>(Component))
				for (const auto& Child : Scene->GetAttachChildren())
					if (Child) { Child->SetFlags(EObjectFlags::Transactional); Child->Modify(false); }
			if (!Owner.SetInstanceComponentPresence(Component, false)) return false;
			Component->SetTransient(true);
			return CanEditActorOwner(&Owner) && !Owner.OwnsComponent(Component);

		});
	}
}
