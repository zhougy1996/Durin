#include "Actors/EditorActorSubsystem.h"
#include "DObject/StrongObjectPtr.h"
#include "Transactions/Transactor.h"
#include "Actors/ActorEditingScope.h"
#include "Actors/ActorEditingValidation.h"

#include "Components/ActorComponent.h"
#include "Components/SceneComponent.h"
#include "DObject/Class.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/Package.h"
#include "Engine/Actor.h"
#include "Engine/Level.h"
#include "Engine/World.h"

namespace Durin
{
	static auto PrepareActor(DLevel& Level, DClass* Class, FName Name, const FTransform& Transform,
		auto&& ConfigureAndValidate,
		ESpawnActorNameMode NameMode, const std::string& Label) -> std::expected<TStrongObjectPtr<AActor>, std::string>
	{
		if (!CanConstructObjectOfClass(Class, AActor::StaticClass()))
			return std::unexpected(std::string("The actor class is unavailable."));
		DObjectForceRegistration(Class);
		if (Label.find('\0') != std::string::npos) return std::unexpected(std::string("Invalid actor label."));
		const FName Requested = Name.IsNone()
			? FName(Class->GetDefaultObjectName().empty() ? Class->GetName() : Class->GetDefaultObjectName()) : Name;
		Name = Level.ResolveActorName(Requested, Name.IsNone() ? ESpawnActorNameMode::Requested : NameMode);
		if (Name.IsNone()) return std::unexpected(std::string("The requested actor name is occupied."));
		TStrongObjectPtr<AActor> Prepared(NewObject<AActor>(Class, &Level, Name, EObjectFlags::Transactional | EObjectFlags::Transient));
		auto* Raw = Prepared.Get();
		if (!Raw) return std::unexpected(std::string("Actor construction failed."));
		auto Reject = [&](std::string Reason) {
			if (IsValid(Raw))
			{
				require(Raw->Rename(NAME_None, GetTransientPackage(), ERenameFlags::DoNotDirty));
				MarkObjectHierarchyAsGarbage(Raw);
			}
			return std::unexpected(std::move(Reason));
		};
		Raw->SetInitialActorLabel(Level.MakeUniqueActorLabel(Label.empty() ? Requested.ToString() : Label));
		if (!Raw->RerunConstructionScripts()) return Reject("Actor construction scripts failed.");
		Raw->SetActorTransform(Transform);
		try
		{
			auto Result = ConfigureAndValidate(*Raw);
			if (!Result) return Reject(std::move(Result.error()));
		}
		catch (const std::exception& Error) { return Reject(Error.what()); }
		catch (...) { return Reject("Actor configuration threw."); }
		if (!IsValid(Raw)) return Reject("Actor retired during configuration.");
		return Prepared;
	}

	auto DEditorActorSubsystem::SpawnActor(DLevel& Level, DClass* Class, FName Name, const FTransform& Transform,
		const FActorEditContext& Context, std::function<void(AActor&)> Configure, ESpawnActorNameMode NameMode, const std::string& Label,
		std::string* OutError) -> AActor*
	{
		if (OutError) OutError->clear();
		return RunActorEdit(Context, &Level, nullptr, [&]() -> AActor* {
			TStrongObjectPtr<AActor> Spawned;
			{
				FScopedTransaction Scope("Actor", "Add actor", &Level);
				if (!Scope.IsOutstanding())
				{
					if (OutError) *OutError = "Unable to start the actor transaction.";
					return nullptr;
				}
				Spawned.Reset(SpawnConfiguredActor(Level, Class, Name, Transform, Context, Configure, NameMode, Label, OutError));
				if (!Spawned) return nullptr;
			}
			if (IsValid(Spawned.Get()) && Level.ContainsActor(Spawned.Get())) return Spawned.Get();
			if (OutError) *OutError = "Actor removed during publication.";
			return nullptr;
		}, OutError);
	}

	auto DEditorActorSubsystem::SpawnConfiguredActor(DLevel& Level, DClass* Class, FName Name, const FTransform& Transform,
		const FActorEditContext& Context, const std::function<void(AActor&)>& Configure, ESpawnActorNameMode NameMode,
		const std::string& Label, std::string* OutError) -> AActor*
	{
		auto Prepared = PrepareActor(Level, Class, Name, Transform, [&](AActor& Actor) -> std::expected<void, std::string> {
			if (Configure) Configure(Actor);
			std::string Reason;
			if (!ValidateEditTarget(Context, &Level, nullptr, &Reason)) return std::unexpected(std::move(Reason));
			return {};
		}, NameMode, Label);
		if (!Prepared)
		{
			if (OutError) *OutError = Prepared.error();
			return nullptr;
		}
		auto* Actor = Prepared->Get();
		Level.SetFlags(EObjectFlags::Transactional);
		Level.Modify(false);
		if (IsValid(Actor)) Actor->SetTransient(false);
		if (Level.AddActor(Actor))
		{
			if (IsValid(Actor) && Level.ContainsActor(Actor)) return Actor;
			if (OutError) *OutError = "Actor removed during publication.";
			return nullptr;
		}
		if (IsValid(Actor) && !Level.ContainsActor(Actor)) MarkObjectHierarchyAsGarbage(Actor);
		if (OutError) *OutError = "Actor unavailable for publication.";
		return nullptr;
	}
	auto DEditorActorSubsystem::DestroyActors(DLevel& Level, std::span<AActor* const> Actors, const FActorEditContext& Context) -> bool
	{
		return RunActorEdit(Context, &Level, nullptr, [&]() -> bool
		{
			if (Actors.empty()) return false;
			FScopedTransaction Scope("Actor", "Delete actors", &Level);
			if (!Scope.IsOutstanding() || !CanEditActorLevel(&Level)) return false;
			std::unordered_set<AActor*> Unique;
			for (AActor* Actor : Actors)
				if (!IsValid(Actor) || !Level.ContainsActor(Actor) || Actor->IsBeingDestroyed() || Actor->HasBegunPlay() || !Unique.insert(Actor).second) return false;
			std::vector<DSceneComponent*> BoundaryChildren;
			for (const auto& Actor : Level.GetActors())
				for (const auto& Component : Actor->GetComponents())
					if (auto* Child = Cast<DSceneComponent>(Component.Get()); Child && Child->GetAttachParent()
						&& Unique.contains(Actor.Get()) != Unique.contains(Child->GetAttachParent()->GetOwner()))
						BoundaryChildren.push_back(Child);

			Level.SetFlags(EObjectFlags::Transactional);
			Level.Modify(false);
			for (auto* Actor : Actors)
			{
				if (!IsValid(Actor)) return false;
				Actor->SetFlags(EObjectFlags::Transactional);
				Actor->DObject::Modify(false);
			}
			for (auto* Child : BoundaryChildren)
			{
				if (!IsValid(Child)) return false;
				Child->SetFlags(EObjectFlags::Transactional);
				Child->Modify(false);
			}
			for (auto* Child : BoundaryChildren)
			{
				if (!CanEditActorLevel(&Level) || !IsValid(Child)
					|| !Child->DetachFromComponent(EDetachmentTransformRule::KeepWorld)) return false;
			}
			for (auto* Actor : Actors | std::views::reverse)
			{
				if (!CanEditActorLevel(&Level) || !IsValid(Actor)) return false;
				// Removal notifications may cancel history and collect after the Level releases its reference.
				TStrongObjectPtr<AActor> Removing(Actor);
				if (!Level.RemoveActor(Actor) || !IsValid(Actor) || Level.ContainsActor(Actor)) return false;
				Actor->SetTransient(true);
				if (!CanEditActorLevel(&Level)) return false;
			}
			return true;

		});
	}
	auto DEditorActorSubsystem::SetActorLabel(DLevel& Level, AActor* Actor, const std::string& Label,
		const FActorEditContext& Context, bool bMakeUnique) -> bool
	{
		return RunActorEdit(Context, &Level, nullptr, [&]() -> bool
		{
			if (!IsValid(Actor) || !Level.ContainsActor(Actor) || Actor->IsTemplateObject() || Label.find('\0') != std::string::npos) return false;
			const auto* Class = Actor->GetClass();
			std::string Resolved = Label.empty()
				? (Class->GetDefaultObjectName().empty() ? Class->GetName() : Class->GetDefaultObjectName()) : Label;
			if (bMakeUnique) Resolved = Level.MakeUniqueActorLabel(Resolved, Actor);
			if (Actor->GetActorLabel() == Resolved) return true;
			FScopedTransaction Recording("ActorLabel", "Set actor label", Actor);
			if (!Recording.IsOutstanding() || !CanEditActorOwner(Actor) || Actor->GetOuter() != &Level) return false;
			Actor->SetFlags(EObjectFlags::Transactional);
			return Actor->SetActorLabel(Resolved);
		});
	}

	auto DEditorActorSubsystem::RenameActor(DLevel& Level, AActor* Actor, FName Name, const FActorEditContext& Context, ESpawnActorNameMode NameMode) -> bool
	{
		return RunActorEdit(Context, &Level, nullptr, [&]() -> bool
		{
			if (!IsValid(Actor) || !Level.ContainsActor(Actor) || Actor->IsTemplateObject() || Name.IsNone()) return false;
			Name = Level.ResolveActorName(Name, NameMode, Actor);
			if (Name.IsNone()) return false;
			if (Actor->GetFName() == Name) return true;
			FScopedTransaction Recording("ActorRename", "Rename actor", Actor);
			if (!Recording.IsOutstanding() || !CanEditActorOwner(Actor) || Actor->GetOuter() != &Level) return false;
			Actor->SetFlags(EObjectFlags::Transactional);
			(void)Actor->Modify();
			return Level.RenameActor(Actor, Name, ESpawnActorNameMode::RequiredReturnNull, ERenameFlags::DoNotDirty);

		});
	}
}
