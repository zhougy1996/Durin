#include "WorldPartition/WorldPartitionCook.h"

#include "Asset/PackageSerialization.h"
#include "DObject/ObjectGroupDuplication.h"
#include "DObject/CookLifecycle.h"
#if DURIN_WITH_EDITOR
#include "TargetPlatform.h"
#endif
#include "DObject/ObjectLifecycle.h"
#include "DObject/Package.h"
#include "Engine/World.h"
#include "Serialization/BinaryFormat.h"
#include "Actors/CameraActor.h"

namespace Durin
{
	namespace
	{
		using FCoordinate = std::pair<int32, int32>;
		struct FContribution
		{
			FGuid Id;
			FPartitionBounds Bounds;
			FWorldPartitionFragment Fragment;
			AActor* WholeActor;
		};
		auto CheckBounds(FPartitionBounds B) -> void
		{
			if (!std::isfinite(B.Min.x) || !std::isfinite(B.Min.y) || !std::isfinite(B.Max.x)
				|| !std::isfinite(B.Max.y) || B.Min.x > B.Max.x || B.Min.y > B.Max.y)
				throw std::runtime_error("Invalid World Partition actor bounds.");
		}
		auto CellAxis(double Value, double Origin, double Size, bool ExclusiveEnd = false) -> int32
		{
			const double GridPosition = (Value - Origin) / Size;
			const double Index = ExclusiveEnd ? std::ceil(GridPosition) - 1. : std::floor(GridPosition);
			if (!std::isfinite(Index) || Index < std::numeric_limits<int32>::min() || Index > std::numeric_limits<int32>::max())
				throw std::runtime_error("World Partition coordinate is out of range.");
			return static_cast<int32>(Index);
		}
		auto WorldBounds(const FWorldPartitionActorDesc& Desc) -> FPartitionBounds
		{
			CheckBounds({Desc.LocalMin, Desc.LocalMax});
			const auto Matrix = Desc.Actor->GetActorTransform().ToMatrix();
			FPartitionBounds B{FVector2(std::numeric_limits<double>::max()), FVector2(std::numeric_limits<double>::lowest())};
			for (double X : {Desc.LocalMin.x, Desc.LocalMax.x})
				for (double Y : {Desc.LocalMin.y, Desc.LocalMax.y})
				{
					const FVector2 P(Matrix * FVector4(X, Y, 0., 1.));
					B.Min = glm::min(B.Min, P);
					B.Max = glm::max(B.Max, P);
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
			uint64 Position = 0;
		};

		struct FGroup
		{
			size_t Parent;
			size_t Count = 1;
			FPartitionBounds Bounds;
		};
		auto BuildIndex(const DWorldPartition& Partition, DLevel& Level, const ITargetPlatform* CookTarget, bool RetainEditorOnly)
		{
			std::map<FCoordinate, std::vector<FContribution>> Index;
			std::set<FGuid> Ids;
			std::unordered_map<AActor*, size_t> Actors;
			std::vector<FGroup> Groups;
			std::vector<std::optional<FWorldPartitionFragmentSource>> Sources;
			const double Size = Partition.CellSize;
			if (!std::isfinite(Size) || Size <= 0.) throw std::runtime_error("Invalid World Partition cell size.");
			size_t Contributions = 0;
			for (const auto& Desc : Partition.ActorDescs)
			{
				auto* Actor = Desc.Actor.Get();
				const FGuid ActorId = Actor ? Actor->GetActorGuid() : FGuid{};
				if (!Actor || !Level.ContainsActor(Actor) || !Actors.emplace(Actor, Groups.size()).second
					|| !ActorId.IsValid() || !Ids.insert(ActorId).second || Level.GetPrimaryCameraActor() == Actor)
					throw std::runtime_error("Invalid or duplicate World Partition actor descriptor.");
				const IWorldPartitionFragmentProvider* Provider = nullptr;
				ForEachModularFeature<IWorldPartitionFragmentProvider>([&](auto& Candidate) {
					if (!Candidate.Supports(*Actor)) return;
					if (Provider) throw std::runtime_error("Multiple partition providers claim " + Actor->GetObjectPath());
					Provider = &Candidate;
				});
				auto& Source = Sources.emplace_back();
				if (Provider) Source = Provider->Prepare(Desc, Partition);
				const auto B = Source ? Source->Bounds : WorldBounds(Desc);
				CheckBounds(B);
				Groups.push_back({Groups.size(), 1, B});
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
			for (const auto& Source : Level.GetActors())
				if (IsObjectIncludedForCook(Source.Get(), CookTarget)) Enqueue(Source.Get(), Source.Get());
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
					Groups[A].Bounds.Min = glm::min(Groups[A].Bounds.Min, Groups[B].Bounds.Min);
					Groups[A].Bounds.Max = glm::max(Groups[A].Bounds.Max, Groups[B].Bounds.Max);
				}
			}
			for (size_t I = 0; I < Groups.size(); ++I)
			{
				const auto& Desc = Partition.ActorDescs[I];
				auto* Actor = Desc.Actor.Get();
				const auto& Group = Groups[Root(I)];
				const auto& B = Group.Bounds;
				// A referenced actor needs one runtime identity, including actors that
				// would otherwise be represented by independent provider fragments.
				const auto* Provider = Group.Count == 1 && Sources[I] ? &*Sources[I] : nullptr;
				auto First = Provider ? B.Min : .5 * B.Min + .5 * B.Max;
				auto Last = Provider ? B.Max : First;
				auto Range = [&](double Min, double Max, double Origin) {
					const auto Begin = CellAxis(Min, Origin, Size);
					return std::pair{Begin, std::max(Begin, CellAxis(Max, Origin, Size, Max > Min))};
				};
				const auto [X0, X1] = Range(First.x, Last.x, Partition.GridOrigin.x);
				const auto [Y0, Y1] = Range(First.y, Last.y, Partition.GridOrigin.y);
				for (int64 X = X0; X <= X1; ++X)
					for (int64 Y = Y0; Y <= Y1; ++Y)
					{
						if (++Contributions > 65536) throw std::runtime_error("World Partition contribution limit exceeded.");
						const auto Start = Partition.GridOrigin + FVector2(X, Y) * Size;
						const FPartitionBounds Intersection = Provider
							? FPartitionBounds{glm::max(Start, B.Min), glm::min(Start + Size, B.Max)} : B;
						FWorldPartitionFragment Fragment;
						if (Provider)
						{
							Fragment = Provider->Describe(Intersection);
							if (!Fragment.Populate) continue;
						}
						Index[{static_cast<int32>(X), static_cast<int32>(Y)}].push_back(
							{Actor->GetActorGuid(), Intersection, std::move(Fragment), Provider ? nullptr : Actor});
					}
			}
			return Index;
		}

		FGuid DescribeCell(DWorldPartitionCell& Entry, const std::string& Name, const std::vector<FContribution>& Items)
		{
			FSoftObjectPath Asset;
			if (!FSoftObjectPath::TryCreate(Name + "." + Entry.GetFName().ToString(), Asset)
				|| !Entry.SetWorldAsset(TSoftObjectPtr<DWorld>(Asset)))
				throw std::runtime_error("Invalid generated cell path: " + Name);
			const auto Identity = FXxHash128::HashBuffer(Name);
			const FGuid Id(uint32(Identity.HashHigh >> 32), uint32(Identity.HashHigh),
				uint32(Identity.HashLow >> 32), uint32(Identity.HashLow));
			Entry.BoundsMin = Items.front().Bounds.Min;
			Entry.BoundsMax = Items.front().Bounds.Max;
			for (const auto& Item : Items)
			{
				Entry.BoundsMin = glm::min(Entry.BoundsMin, Item.Bounds.Min);
				Entry.BoundsMax = glm::max(Entry.BoundsMax, Item.Bounds.Max);
				Entry.ActorIds.push_back(Item.Id);
			}
			return Id;
		}

		auto PopulateCell(DLevel& Destination, const std::vector<FContribution>& Items, const std::vector<DObject*>& Roots, EDuplicateMode Mode) -> size_t
		{
			for (const auto& Item : Items)
				if (!Item.WholeActor) Item.Fragment.Populate(Destination);
			const size_t GeneratedCount = Destination.GetActors().size();
			if (!Roots.empty())
			{
				std::unordered_map<DObject*, DObject*> Copies;
				if (auto Copy = DuplicateObjectGroup(Roots, Destination, Copies, Mode); !Copy)
					throw std::runtime_error("Cannot duplicate partition actors: " + ToString(Copy.error()));
				for (auto* Actor : Roots)
					if (!Destination.AddActor(Cast<AActor>(Copies.at(Actor)))) throw std::runtime_error("Cannot publish partition actor.");
			}
			return GeneratedCount;
		}

	}

#if DURIN_WITH_EDITOR
	auto FWorldPartitionCook::PreparePlayWorld(DWorld& Source, DWorld& Play, std::unordered_map<DObject*, DObject*>& Copies) -> void
	{
		const auto* Partition = Source.GetWorldPartition();
		if (!Partition || Partition->ActorDescs.empty()) return;
		auto Index = BuildIndex(*Partition, *Source.GetPersistentLevel(), nullptr, false);
		const auto* Package = Source.GetPackage();
		const std::string Prefix = Package && Package->IsAssetPackage() ? Package->GetPackagePath() : "/Temp/PlayWorld";
		for (auto& [Coord, Items] : Index)
		{
			std::ranges::sort(Items, {}, &FContribution::Id);
			const auto Leaf = std::format("Cell_{}_{}", Coord.first, Coord.second);
			auto* Entry = NewObject<DWorldPartitionCell>(&Play, FName(Leaf));
			Entry->PlayGridCoordinate = Coord;
			Entry->InstanceId = DescribeCell(*Entry, Prefix + "_Cells/" + Leaf, Items);
			if (!Play.AddStreamingLevel(Entry)) throw std::runtime_error("Invalid PIE cell placement: " + Leaf);
			Entry->PlayCellSource = NewObject<DWorld>(Entry, "CellWorld");
			std::vector<DObject*> Roots;
			for (const auto& Item : Items)
				if (Item.WholeActor) Roots.push_back(Item.WholeActor);
			PopulateCell(*Entry->PlayCellSource->InitializePersistentLevel(), Items, Roots, EDuplicateMode::PIE);
		}

		// Generated fragments have no one-to-one editor counterpart for Keep Simulation Changes.
		std::unordered_set<DObject*> SpatialActors;
		for (const auto& Desc : Partition->ActorDescs) SpatialActors.insert(Copies.at(Desc.Actor.Get()));
		Play.GetWorldPartition()->ActorDescs.clear();
		std::erase_if(Play.GetPersistentLevel()->Actors, [&](const auto& Actor) { return SpatialActors.contains(Actor.Get()); });
		std::erase_if(Copies, [&](const auto& Pair) {
			for (auto* Object = Pair.second; Object; Object = Object->GetOuter())
				if (SpatialActors.contains(Object)) return true;
			return false;
		});
		for (auto* Actor : SpatialActors) MarkObjectHierarchyAsGarbage(Actor);
	}
#endif

	auto FWorldPartitionCook::Capture(DWorld& World, FCookContext& Context, const FTryReuse& TryReuse) -> FCookPlanResult
	{
		if (!World.GetWorldPartition() || !World.GetPersistentLevel() || !World.GetPackage() || !TryReuse)
			throw std::invalid_argument("World Partition capture requires an authored partition World and a cache callback.");
		auto& Level = *World.GetPersistentLevel();
		auto* Partition = World.GetWorldPartition();
		const ITargetPlatform* CookTarget = nullptr;
#if DURIN_WITH_EDITOR
		CookTarget = ResolveTargetPlatform(Context.GetTargetPlatform());
#endif
		auto Index = BuildIndex(*Partition, Level, CookTarget, Context.IsRetainingEditorOnlyData());
		auto* Source = World.GetPackage();
		struct FRestore
		{
			DWorld& World;
			DLevel& Level;
			std::vector<TObjectPtr<AActor>> Actors;
			size_t OriginalCount;
			std::vector<AActor*> Hidden;
			~FRestore()
			{
				for (auto* Actor : Hidden) Actor->ClearFlags(EObjectFlags::Transient);
				Level.Actors = std::move(Actors);
				while (World.StreamingLevels.size() > OriginalCount)
				{
					MarkObjectHierarchyAsGarbage(World.StreamingLevels.back().Get());
					World.StreamingLevels.pop_back();
				}
			}
		} Restore{World, Level, Level.Actors, World.StreamingLevels.size()};
		for (auto& [Coord, Items] : Index)
		{
			std::ranges::sort(Items, {}, &FContribution::Id);
			const auto Leaf = std::format("Cell_{}_{}", Coord.first, Coord.second);
			const auto Name = Source->GetPackagePath() + "_Cells/" + Leaf;
			FPackagePath Path;
			if (!FPackagePath::TryCreate(Name, Path))
				throw std::runtime_error("Invalid generated cell path: " + Name);
			auto* Entry = NewObject<DWorldPartitionCell>(&World, FName(Leaf));
			Entry->InstanceId = DescribeCell(*Entry, Name, Items);
			World.StreamingLevels.emplace_back(Entry);
			Context.GeneratedExports.emplace(Path, std::pair{Entry->GetWorldAsset().ToSoftObjectPath(), DWorld::StaticClass()});
			FBinaryWriter Key;
			Key.WriteString("world-partition-cell/1");
			Key.WriteString(Name);
			std::vector<DObject*> Roots;
			for (const auto& Item : Items)
			{
				Key.WriteGuid(Item.Id);
				Key.WriteHash128(Item.Fragment.ContentKey);
				if (Item.WholeActor) Roots.push_back(Item.WholeActor);
			}
			if (Roots.empty() && TryReuse(Path, FXxHash128::HashBuffer(Key.GetBytes()))) continue;
			if (FindPackage(Name)) throw std::runtime_error("Generated cell package collision: " + Name);
			auto* Package = CreatePackage(Path);
			if (!Package) throw std::runtime_error("Cannot create " + Name);
			struct FRelease
			{
				DPackage* Package;
				~FRelease()
				{
					MarkObjectHierarchyAsGarbage(Package);
					Package->RetireGarbageRegistration();
				}
			} Release{Package};
			auto* Cell = NewObject<DWorld>(Package, FName(Leaf), EObjectFlags::Public);
			auto& CellLevel = *Cell->GetPersistentLevel();
			[[maybe_unused]] const size_t GeneratedCount = PopulateCell(CellLevel, Items, Roots, EDuplicateMode::Instancing);
#if DURIN_WITH_EDITORONLY_DATA
			CellLevel.AssignGeneratedActorGuids(GeneratedCount);
#endif
			if (!Roots.empty())
			{
				// Whole actors can have arbitrary reflected and native state. Key the complete
				// isolated authoring graph and bulk before invoking platform preparation.
				FByteBuffer Bytes, Bulk;
				if (!SerializeAssetPackageClosure(Package, Bytes, Bulk)) throw std::runtime_error("Cannot snapshot " + Name);
				Key.WriteHash128(FXxHash128::HashBuffer(Bytes));
				Key.WriteHash128(FXxHash128::HashBuffer(Bulk));
				if (TryReuse(Path, FXxHash128::HashBuffer(Key.GetBytes()))) continue;
			}
			if (auto Result = Context.AddPackage(Name, Package); !Result) return Result;
		}
		for (const auto& Desc : Partition->ActorDescs)
		{
			auto* Actor = Desc.Actor.Get();
			if (!Actor->HasAnyObjectFlags(EObjectFlags::Transient))
			{
				Restore.Hidden.push_back(Actor);
				Actor->SetFlags(EObjectFlags::Transient);
			}
			std::erase_if(Level.Actors, [Actor](auto& Ref) { return Ref.Get() == Actor; });
		}
		return Context.AddPackage(Source->GetPackagePath(), Source);
	}
}
