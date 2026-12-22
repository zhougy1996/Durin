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
		void Include(FBox& Bounds, const FBox& Other)
		{
			Bounds.AddPoint(Other.Min);
			Bounds.AddPoint(Other.Max);
		}

		auto WorldBounds(const FWorldPartitionActorDesc& Desc) -> FBox
		{
			const FBox Local(Desc.LocalMin, Desc.LocalMax);
			if (!Local.bIsValid || !Math::IsFinite(Local.Min) || !Math::IsFinite(Local.Max))
				throw std::runtime_error("Invalid World Partition actor bounds.");
			const auto Matrix = Desc.Actor->GetActorTransform().ToMatrix();
			FBox B;
			for (double X : {Local.Min.x, Local.Max.x})
				for (double Y : {Local.Min.y, Local.Max.y})
					for (double Z : {Local.Min.z, Local.Max.z})
					{
						const FVector3 Point(Matrix * FVector4(X, Y, Z, 1.));
						if (!Math::IsFinite(Point)) throw std::runtime_error("Invalid World Partition world bounds.");
						B.AddPoint(Point);
					}
			return B;
		}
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
			size_t Parent;
			size_t Count = 1;
		};
	}

	auto GenerateStreaming(const DWorldPartition& Partition, const DLevel& Level, const ITargetPlatform* CookTarget,
		bool RetainEditorOnly, std::vector<TObjectPtr<AActor>>& PersistentActors) -> DRuntimePartition::FGeneratedCells
	{
		std::set<FGuid> Ids;
		std::unordered_map<AActor*, size_t> Actors;
		std::vector<FGroup> Groups;
		std::vector<DRuntimePartition::FActorSet> ActorSets;
		if (Partition.ActorDescs.size() > 65536) throw std::runtime_error("World Partition actor limit exceeded.");
		ActorSets.reserve(Partition.ActorDescs.size());
		for (const auto& Desc : Partition.ActorDescs)
		{
			auto* Actor = Desc.Actor.Get();
			const FGuid ActorId = Actor ? Actor->GetActorGuid() : FGuid{};
			if (!Actor || !Level.ContainsActor(Actor) || !Actors.emplace(Actor, Groups.size()).second
				|| !ActorId.IsValid() || !Ids.insert(ActorId).second)
				throw std::runtime_error("Invalid or duplicate World Partition actor descriptor.");
			Groups.push_back({Groups.size()});
			ActorSets.push_back({WorldBounds(Desc)});
		}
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
		PersistentActors.reserve(Level.GetActors().size() - Actors.size());
		for (const auto& Source : Level.GetActors())
		{
			if (!Actors.contains(Source.Get())) PersistentActors.push_back(Source);
			if (IsObjectIncludedForCook(Source.Get(), CookTarget)) Enqueue(Source.Get(), Source.Get());
		}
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
				if (!IsObjectIncludedForCook(Ref, CookTarget)) continue;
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
				Include(ActorSets[A].Bounds, ActorSets[B].Bounds);
			}
		}
		for (size_t I = 0; I < Groups.size(); ++I)
		{
			const auto Index = Root(I);
			auto& Set = ActorSets[Index];
			if (Set.Actors.empty()) Set.Actors.reserve(Groups[Index].Count);
			Set.Actors.push_back(Partition.ActorDescs[I].Actor.Get());
		}
		return Partition.GetRuntimePartition()->GenerateStreaming(ActorSets);
	}
}
