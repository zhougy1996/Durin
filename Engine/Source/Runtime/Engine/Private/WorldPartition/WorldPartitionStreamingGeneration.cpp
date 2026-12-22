#include "WorldPartition/WorldPartitionStreamingGeneration.h"

#include "DObject/Archive.h"
#include "DObject/CookLifecycle.h"
#include "DObject/Property.h"
#include "Engine/Actor.h"
#include "Engine/Level.h"
#include "WorldPartition/WorldPartition.h"

namespace Durin::WorldPartition
{
	namespace
	{
		// Use persistent serialization semantics: weak and soft values never establish
		// residency, and a reference to an owned component is an edge to its actor.
		class FActorReferences final : public FObjectArchive
		{
		public:
			explicit FActorReferences(bool RetainEditorOnly) : FObjectArchive({.Purpose = EArchivePurpose::AuthoredPackage,
				.Capabilities = EArchiveCapability::StructuredFields | EArchiveCapability::RawBytes
					| EArchiveCapability::ObjectReferences | EArchiveCapability::SoftObjectReferences | EArchiveCapability::Position,
				.bPersistent = true, .bFilterEditorOnly = !RetainEditorOnly}) {}
			std::vector<DObject*> Targets;
			auto SerializeRawBytes(FMutableByteView Bytes) -> void override { Position += Bytes.size(); }
			auto Tell() const -> uint64 override { return Position; }
			auto SerializeWeakObjectReference(FWeakObjectPtr&) -> void override {}
			auto SerializeSoftObjectValue(FSoftObjectPath&) -> void override {}
			auto SerializeObjectReference(DObject*& Object) -> void override
			{
				if (Object) Targets.push_back(Object);
			}
		private:
			// Only skip known leaves. Containers, custom codecs and future property kinds
			// still pass through the persistent serializer and its editor-only checks.
			auto OnResolvePropertySaveValue(FProperty& Property, const void*, uint32,
				FArchivePropertySaveValue&) -> EArchivePropertySaveDisposition override
			{
				using enum DurinCodeGen::EPropertyGenFlags;
				switch (Property.GetKind())
				{
				case Bool:
				case Int8: case Int16: case Int32: case Int64:
				case UInt8: case UInt16: case UInt32: case UInt64:
				case Float: case Double:
				case String: case Enum: case Name: case Guid:
				case SoftObject: case WeakObject:
				case Byte: case Blob:
					return EArchivePropertySaveDisposition::Omit;
				default:
					return EArchivePropertySaveDisposition::LiveValue;
				}
			}

			uint64 Position = 0;
		};

		struct FGroup
		{
			AActor* Actor;
			size_t Parent;
			size_t Count = 1;
		};
	}

	auto GenerateStreaming(const DWorldPartition& Partition, const DLevel& Level, const ITargetPlatform* CookTarget,
		bool RetainEditorOnly, std::vector<TObjectPtr<AActor>>& PersistentActors) -> DRuntimePartition::FGeneratedCells
	{
		std::unordered_set<FGuid> Ids;
		std::unordered_map<AActor*, size_t> Actors;
		std::vector<FGroup> Groups;
		std::vector<DRuntimePartition::FActorSet> ActorSets;
		// Unsaved PIE levels can live in a transient package. Filter the level contents only.
		for (const auto& Entry : Level.GetActors())
		{
			auto* Actor = Entry.Get();
			if (!IsObjectIncludedForCook(Actor, CookTarget, &Level)) continue;
			if (!Actor->GetIsSpatiallyLoaded())
			{
				PersistentActors.push_back(Entry);
				continue;
			}
			const FGuid ActorId = Actor->GetActorGuid();
			if (!ActorId.IsValid() || !Ids.insert(ActorId).second)
				throw std::runtime_error("Invalid or duplicate World Partition actor GUID: " + Actor->GetObjectPath());
			const auto Bounds = Actor->GetStreamingBounds(CookTarget);
			if (!Bounds.bIsValid || !Math::IsFinite(Bounds.Min) || !Math::IsFinite(Bounds.Max))
				throw std::runtime_error("Invalid World Partition actor bounds: " + Actor->GetObjectPath());
			Actors.emplace(Actor, Groups.size());
			Groups.push_back({Actor, Groups.size()});
			ActorSets.push_back({Bounds});
		}
		if (Groups.empty()) return {};
		auto Root = [&](size_t I) {
			while (Groups[I].Parent != I) { Groups[I].Parent = Groups[Groups[I].Parent].Parent; I = Groups[I].Parent; }
			return I;
		};
		// Follow serialized references from actor roots. An otherwise unreachable
		// inner can be pruned from a cooked package and must not create a group.
		std::vector<std::pair<DObject*, AActor*>> Pending;
		std::unordered_set<DObject*> Visited;
		auto Enqueue = [&](DObject* Object, AActor* Owner) {
			if (Visited.insert(Object).second) Pending.emplace_back(Object, Owner);
		};
		for (const auto& Group : Groups) Enqueue(Group.Actor, Group.Actor);
		for (const auto& Actor : PersistentActors) Enqueue(Actor.Get(), Actor.Get());
		while (!Pending.empty())
		{
			const auto [Object, Source] = Pending.back();
			Pending.pop_back();
			FActorReferences References(RetainEditorOnly);
			{
				auto Scope = References.EnterObject(*Object);
				Object->Serialize(References);
			}
			if (References.IsError()) throw std::runtime_error("Cannot inspect hard references on " + Object->GetObjectPath());
			const auto From = Actors.find(Source);
			for (auto* Ref : References.Targets)
			{
				if (!IsObjectIncludedForCook(Ref, CookTarget, &Level)) continue;
				auto* Outer = Ref;
				while (Outer && !Cast<AActor>(Outer)) Outer = Outer->GetOuter();
				auto* Target = Cast<AActor>(Outer);
				if (!Target) continue;
				if (Target->GetOuter() == &Level)
					for (auto* Inner = Ref; Inner != Target; Inner = Inner->GetOuter()) Enqueue(Inner, Target);
				const auto To = Actors.find(Target);
				if ((From == Actors.end()) != (To == Actors.end()))
					throw std::runtime_error("Incompatible spatial loading for hard reference: " + Source->GetObjectPath()
						+ " -> " + Target->GetObjectPath());
				if (From == Actors.end()) continue;
				auto A = Root(From->second), B = Root(To->second);
				if (A == B) continue;
				if (Groups[A].Count < Groups[B].Count) std::swap(A, B);
				Groups[B].Parent = A;
				Groups[A].Count += Groups[B].Count;
				ActorSets[A].Bounds.AddBox(ActorSets[B].Bounds);
			}
		}
		for (size_t I = 0; I < Groups.size(); ++I)
		{
			const auto Index = Root(I);
			auto& Set = ActorSets[Index];
			if (Set.Actors.empty()) Set.Actors.reserve(Groups[Index].Count);
			Set.Actors.push_back(Groups[I].Actor);
		}
		return Partition.GetRuntimePartition()->GenerateStreaming(ActorSets);
	}
}
