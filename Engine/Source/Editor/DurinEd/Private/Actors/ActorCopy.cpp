#include "Actors/ActorCopy.h"
#include "Serialization/BinaryArchiveFormatter.h"
#include "Actors/ActorEditingScope.h"
#include "Actors/ActorEditingValidation.h"
#include "Components/MeshComponent.h"
#include "Components/SplineComponent.h"
#include "DObject/DObjectArray.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/Package.h"
#include "DObject/PropertyChange.h"
#include "DObject/StrongObjectPtr.h"
#include "ScopedSuspendRerunConstructionScripts.h"

namespace Durin
{
	// Positive slots address local objects, negative slots address external references. Zero is null.
	struct DEditorActorSubsystem::FActorCopy::FWriter final : FObjectMemoryWriter
	{
		explicit FWriter(FActorCopy& InCopy)
			: FObjectMemoryWriter(InCopy.Bytes, EArchivePurpose::EditableCopy), Copy(InCopy) {}

		auto Add(DObject* Object, uint32 Outer) -> uint32
		{
			const uint32 Slot = static_cast<uint32>(Sources.size() + 1);
			if (!Slots.emplace(Object, Slot).second) return 0;
			Sources.push_back({Object, Outer ? Current.Root : Slot});
			Copy.Objects.push_back({Object->GetClass(), Object->GetFName(), Outer,
				FOverridableManager::GetOverriddenProperties(*Object)});
			return Slot;
		}

		// Only descend from the current Actor, even if another Actor's inner already has a slot.
		auto AddChild(DObject* Object) -> uint32
		{
			if (!Object) return 0;
			if (auto It = Slots.find(Object); It != Slots.end())
			{
				const int32 Slot = It->second;
				return Slot > 0 && Sources[Slot - 1].Root == Current.Root ? Slot : 0;
			}
			if (auto* Component = Cast<DActorComponent>(Object);
				Component && Component->GetCreationMethod() == EComponentCreationMethod::Generated) return 0;
			const auto Outer = AddChild(Object->GetOuter());
			return Outer ? Add(Object, Outer) : 0;
		}

		auto Reference(DObject* Value) -> int32
		{
			if (!Value) return 0;
			auto* Actor = Cast<AActor>(Value);
			if (!Actor && !Cast<DPackage>(Value->GetOuter()))
			{
				if (auto Slot = AddChild(Value)) return static_cast<int32>(Slot);
				return Reject(Value);
			}
			if (auto It = Slots.find(Value); It != Slots.end()) return It->second;
			if (Actor)
			{
				if (!CanEditActorOwner(Actor) || Actor->GetLevel() != Copy.SourceLevel.Get()) return Reject(Value);
				Copy.External.emplace_back(TWeakObjectPtr<AActor>(Actor));
			}
			else
			{
				FSoftObjectPtr Asset;
				if (Value->IsMapAsset() || !Asset.TrySetObject(Value)) return Reject(Value);
				Copy.External.emplace_back(FAsset{Asset.ToSoftObjectPath(), Value->GetClass()});
			}
			const int32 Slot = -static_cast<int32>(Copy.External.size());
			Slots.emplace(Value, Slot);
			return Slot;
		}

		auto Reject(DObject* Value) -> int32
		{
			Fail(EArchiveFailureCode::InvalidObjectReference, std::format("Unsupported reference from {} to {}",
				Current.Object->GetObjectPath(), Value->GetObjectPath()));
			return 0;
		}

		auto SerializeObjectReference(DObject*& Value) -> void override
		{
			const auto Path = GetSerializedPropertyChain().GetSegments();
			const bool bBoundary = BoundaryParent && Value == BoundaryParent && Path.size() == 1 && Path.front().Name == FName("AttachParent");
			int32 Slot = bBoundary ? 0 : Reference(Value);
			*this << Slot;
		}

		FActorCopy& Copy;
		std::unordered_map<DObject*, int32> Slots;
		struct FSource { DObject* Object; uint32 Root; };
		std::vector<FSource> Sources;
		FSource Current{};
		DSceneComponent* BoundaryParent = nullptr;
	};

	auto DEditorActorSubsystem::FActorCopy::Export(DLevel& Level, std::span<AActor* const> Selection)
		-> std::optional<FActorCopy>
	{
		if (Selection.empty() || !ResolveEditorTransactor(true)) return {};
		FActorCopy Copy;
		Copy.SourceLevel = &Level;
		FWriter Writer(Copy);
		for (auto* Actor : Selection)
			if (!CanEditActorOwner(Actor) || Actor->GetLevel() != &Level || !Writer.Add(Actor, 0)) return {};
		for (uint32 Index = 0; Index < Writer.Sources.size(); ++Index)
		{
			Writer.Current = Writer.Sources[Index]; // Serialization can grow Sources.
			const auto& [Object, Root] = Writer.Current;
			auto* Owner = Selection[Root - 1];
			if (Object == Owner)
				for (const auto& Component : Owner->GetComponents())
					if (Component->GetCreationMethod() == EComponentCreationMethod::Native)
						Writer.AddChild(Component.Get());

			Writer.BoundaryParent = nullptr;
			if (auto* Scene = Cast<DSceneComponent>(Object))
			{
				auto* Parent = Scene->GetAttachParent();
				if (Parent && Parent->GetOwner() != Owner)
				{
					Writer.BoundaryParent = Parent;
					auto* Actor = Scene == Owner->GetRootComponent() ? Parent->GetOwner() : nullptr;
					const auto It = Writer.Slots.find(Actor);
					const uint32 Slot = It != Writer.Slots.end() && It->second > 0 ? It->second : 0;
					Copy.Boundaries.push_back({Index + 1, Scene->GetWorldTransform(), Actor ? Root : 0, Slot, Slot ? nullptr : Actor});
				}
			}
			{
				auto Scope = Writer.EnterObject(*Object);
				Durin::FBinaryArchiveFormatter Formatter(Writer);
				Durin::SerializeObject(Formatter, *Object);
			}
			if (Writer.IsError()) return {};
			Copy.Objects[Index].End = Writer.Tell();
		}
		return Copy;
	}

	struct DEditorActorSubsystem::FActorCopy::FReader final : FObjectMemoryReader
	{
		FReader(FByteView Bytes, DLevel& InLevel) : FObjectMemoryReader(Bytes, EArchivePurpose::EditableCopy), Level(InLevel) {}

		~FReader() override
		{
			for (auto& Actor : Actors)
				if (IsValid(Actor.Get()) && !Level.ContainsActor(Actor.Get()))
				{
					require(Actor->Rename(NAME_None, GetTransientPackage(), ERenameFlags::DoNotDirty));
					MarkObjectHierarchyAsGarbage(Actor.Get());
				}
		}

		auto SerializeObjectReference(DObject*& Value) -> void override
		{
			int32 Slot = 0;
			*this << Slot;
			if (IsError()) return;
			const auto& Table = Slot < 0 ? External : Local;
			const auto Index = Slot < 0 ? -int64(Slot) : int64(Slot);
			if (Index >= Table.size()) return Fail(EArchiveFailureCode::InvalidObjectReference, "Invalid Actor copy slot.");
			Value = Table[Index];
		}

		auto GetRemainingPayloadBytes() const -> uint64 override { return End - Tell(); }

		auto Prepare(const FActorCopy& Copy) -> bool
		{
			Local.reserve(Copy.Objects.size() + 1);
			External.reserve(Copy.External.size() + 1);
			for (const auto& Reference : Copy.External)
			{
				if (auto* Asset = std::get_if<FAsset>(&Reference))
				{
					auto* Class = Asset->Class.Get();
					if (!Class) { bStaleClass = true; return false; }
					auto* Target = FSoftObjectPtr(Asset->Path).Get(Class);
					if (!Target) return false;
					External.push_back(Target);
				}
				else
				{
					auto* Actor = std::get<TWeakObjectPtr<AActor>>(Reference).Get();
					if (!CanEditActorOwner(Actor) || Actor->GetLevel() != &Level) return false;
					External.push_back(Actor);
				}
			}

			// All Actors precede their children. Complete the table before reading any forward references.
			for (const auto& Entry : Copy.Objects)
			{
				auto* Class = Entry.Class.Get();
				if (!Class) { bStaleClass = true; return false; }
				DObject* Object;
				if (!Entry.Outer)
				{
					auto* Actor = NewObject<AActor>(Class, &Level, Level.MakeUniqueActorName(Entry.Name),
						EObjectFlags::Transactional | EObjectFlags::Transient);
					if (!Actor) return false;
					Actors.emplace_back(Actor);
					Object = Actor;
				}
				else
				{
					auto* Outer = Local[Entry.Outer];
					Object = GDObjectArray.FindObjectWithOuter(Outer, Entry.Name);
					if (!Object) Object = NewObject(Class, Outer, Entry.Name, EObjectFlags::Transactional);
					if (!Object || Object->GetClass() != Class) return false;
					// Drop any constructor reverse link before the archive replaces AttachParent.
					if (auto* Scene = Cast<DSceneComponent>(Object); Scene && Scene->GetAttachParent())
						Scene->DetachFromComponent(EDetachmentTransformRule::KeepRelative);
				}
				Local.push_back(Object);
			}

			std::vector<std::string> Labels;
			for (size_t Index = 0; Index < Copy.Objects.size(); ++Index)
			{
				auto* Object = Local[Index + 1];
				auto* Actor = Index < Actors.size() ? Actors[Index].Get() : nullptr;
				const auto Guid = Actor ? Actor->ActorGuid : FGuid{};
				End = Copy.Objects[Index].End;
				{
					auto Scope = EnterObject(*Object);
					FBinaryArchiveFormatter Formatter(*this);
					Durin::SerializeObject(Formatter, *Object);
				}
				if (IsError() || GetRemainingPayloadBytes()) return false;
				if (Actor)
				{
					Actor->ActorGuid = Guid;
					if (Actor->FolderId.IsValid() && !std::ranges::contains(Level.GetActorFolders(), Actor->FolderId, &FActorFolder::Id))
						Actor->FolderId = {};
					Labels.push_back(Level.MakeUniqueActorLabel(Actor->GetActorLabel(), nullptr, Labels));
					if (!Actor->SetInitialActorLabel(Labels.back())) return false;
				}
			}
			for (size_t Index = 0; Index < Copy.Objects.size(); ++Index)
			{
				auto* Object = Local[Index + 1];
				if (!Object->ValidateLoadedObjectGraph({})) return false;
				const auto& Overrides = Copy.Objects[Index].Overrides;
				if (!Overrides) FOverridableManager::ResetOverriddenProperties(*Object);
				else if (!FOverridableManager::RestoreOverriddenPropertyOperation(*Object, Overrides->GetEntries())) return false;
			}

			for (const auto& Link : Copy.Boundaries)
			{
				// The archive changed relative fields without updating the world cache.
				auto* Scene = static_cast<DSceneComponent*>(Local[Link.Component]);
				Scene->UpdateComponentToWorld();
				Scene->SetWorldTransform(Link.World);
			}
			for (auto& Actor : Actors)
			{
				if (!IsValid(Actor.Get())) return false;
				Actor->ResetOwnedComponents();
				{
					FScopedSuspendRerunConstructionScripts Suspend(*Actor, false);
					for (const auto& Component : Actor->GetComponentsSnapshot())
					{
						if (!IsValid(Component.Get())) return false;
						if (auto* Scene = Cast<DSceneComponent>(Component.Get()))
						{
							if (auto* Parent = Scene->GetAttachParent())
							{
								if (!Scene->AttachToComponent(Parent, EAttachmentTransformRule::KeepRelative)) return false;
							}
							else Scene->UpdateComponentToWorld();
						}
						if (Cast<DSplineComponent>(Component.Get()) || Cast<DMeshComponent>(Component.Get()))
							Component->PostEditChangeProperty({});
					}
				}
				if (!IsValid(Actor.Get()) || !Actor->RerunConstructionScripts()) return false;
			}
			return true;
		}

		DLevel& Level;
		bool bStaleClass = false;
		uint64 End = 0;
		std::vector<TStrongObjectPtr<AActor>> Actors;
		std::vector<DObject*> Local{nullptr};
		std::vector<DObject*> External{nullptr};
	};

	auto DEditorActorSubsystem::FActorCopy::Import(DEditorActorSubsystem& Editor, DLevel& Level, const FActorEditContext& Context) const
		-> std::vector<TObjectPtr<AActor>>
	{
		FReader Reader(Bytes, Level);
		if (!Reader.Prepare(*this))
		{
			if (Reader.bStaleClass && Editor.Clipboard.get() == this) Editor.Clipboard.reset();
			return {};
		}
		if (!Editor.ValidateEditTarget(Context, &Level, nullptr)) return {};
		auto& Actors = Reader.Actors;
		FScopedTransaction Scope("Actor", "Import actors", &Level);
		if (!Scope.IsOutstanding() || !CanEditActorLevel(&Level)) return {};
		Level.SetFlags(EObjectFlags::Transactional);
		Level.Modify(false);
		for (auto& Actor : Actors)
		{
			if (!IsValid(Actor.Get()) || !CanEditActorLevel(&Level)) continue;
			Actor->SetTransient(false);
			Level.AddActor(Actor.Get());
		}
		for (const auto& Link : Boundaries)
		{
			if (!Link.Child) continue; // Non-root components stay detached.
			auto* Child = Actors[Link.Child - 1].Get();
			auto* Parent = Link.Parent ? Actors[Link.Parent - 1].Get() : Link.Original.Get();
			if (!CanEditActorOwner(Child) || !CanEditActorOwner(Parent) || Parent->GetLevel() != &Level) continue;
			TWeakObjectPtr<DSceneComponent> Root = Child->GetRootComponent();
			if (auto* Component = Root.Get())
			{
				Component->SetFlags(EObjectFlags::Transactional);
				Component->Modify(false);
				if (Root.Get() && CanEditActorOwner(Child) && Child->GetRootComponent() == Component
					&& CanEditActorOwner(Parent) && IsValid(Parent->GetRootComponent()))
					Component->AttachToComponent(Parent->GetRootComponent(), EAttachmentTransformRule::KeepWorld);
			}
		}
		std::vector<TObjectPtr<AActor>> Result;
		for (auto& Actor : Actors)
			if (IsValid(Actor.Get()) && Level.ContainsActor(Actor.Get())) Result.emplace_back(Actor.Get());
		return Result;
	}

	auto DEditorActorSubsystem::Deinitialize() noexcept -> void
	{
		Clipboard.reset();
		ComponentClipboard.reset();
	}

	auto DEditorActorSubsystem::CopyActors(DLevel& Level, std::span<AActor* const> Actors, const FActorEditContext& Context) -> bool
	{
		return RunActorEdit(Context, &Level, nullptr, [&] {
			auto Copy = FActorCopy::Export(Level, Actors);
			if (!Copy) return false;
			Clipboard = std::make_shared<FActorCopy>(std::move(*Copy));
			return true;
		});
	}

	auto DEditorActorSubsystem::PasteActors(DLevel& Level, const FActorEditContext& Context) -> std::vector<TObjectPtr<AActor>>
	{
		return RunActorEdit(Context, &Level, nullptr, [&]() -> std::vector<TObjectPtr<AActor>> {
			if (!Clipboard || !ResolveEditorTransactor(true)) return {};
			if (Clipboard->SourceLevel.Get() != &Level)
			{
				Clipboard.reset();
				return {};
			}
			const auto Copy = Clipboard; // Publication callbacks may shut down the editor.
			return Copy->Import(*this, Level, Context);
		});
	}

	auto DEditorActorSubsystem::DuplicateActors(DLevel& Level, std::span<AActor* const> Actors, const FActorEditContext& Context)
		-> std::vector<TObjectPtr<AActor>>
	{
		return RunActorEdit(Context, &Level, nullptr, [&]() -> std::vector<TObjectPtr<AActor>> {
			const auto Copy = FActorCopy::Export(Level, Actors);
			if (!Copy) return {};
			return Copy->Import(*this, Level, Context);
		});
	}
}
