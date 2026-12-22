#include "WorldPartition/WorldPartitionCook.h"

#include "Asset/PackageSerialization.h"
#include "DObject/ObjectGroupDuplication.h"
#include "DObject/Class.h"
#if DURIN_WITH_EDITOR
#include "TargetPlatform.h"
#endif
#include "DObject/ObjectLifecycle.h"
#include "DObject/Package.h"
#include "Engine/World.h"
#include "WorldPartition/WorldPartitionStreamingGeneration.h"
#include "Serialization/BinaryFormat.h"

namespace Durin
{
	namespace
	{
		FGuid DescribeCell(DWorldPartitionCell& Entry, const std::string& Name, int32 Level,
			const DRuntimePartition::FCellDesc& Cell)
		{
			FSoftObjectPath Asset;
			if (!FSoftObjectPath::TryCreate(Name + "." + Entry.GetFName().ToString(), Asset)
				|| !Entry.SetWorldAsset(TSoftObjectPtr<DWorld>(Asset)))
				throw std::runtime_error("Invalid generated cell path: " + Name);
			const auto Identity = FXxHash128::HashBuffer(Name);
			const FGuid Id(uint32(Identity.HashHigh >> 32), uint32(Identity.HashHigh),
				uint32(Identity.HashLow >> 32), uint32(Identity.HashLow));
			Entry.HierarchicalLevel = Level;
			Entry.BoundsMin = Cell.Bounds.Min;
			Entry.BoundsMax = Cell.Bounds.Max;
			for (auto* Actor : Cell.Actors) Entry.ActorIds.push_back(static_cast<AActor*>(Actor)->GetActorGuid());
			return Id;
		}

		void PopulateCell(DLevel& Destination, const DRuntimePartition::FCellDesc& Cell, EDuplicateMode Mode)
		{
			std::unordered_map<DObject*, DObject*> Copies;
			if (auto Copy = DuplicateObjectGroup(Cell.Actors, Destination, Copies, Mode); !Copy)
				throw std::runtime_error("Cannot duplicate partition actors: " + ToString(Copy.error()));
			for (auto* Actor : Cell.Actors)
				if (!Destination.AddActor(Cast<AActor>(Copies.at(Actor)))) throw std::runtime_error("Cannot publish partition actor.");
		}
	}

#if DURIN_WITH_EDITOR
	auto FWorldPartitionCook::DuplicatePlayWorld(DWorld& Source, DPackage& Destination,
		std::unordered_map<DObject*, DObject*>& Copies) -> DWorld*
	{
		auto* Partition = Source.GetWorldPartition();
		DRuntimePartition::FGeneratedCells Cells;
		std::optional<FPIEDuplicationGraph> Graph;
		if (Partition && Source.GetPersistentLevel())
		{
			auto& Level = *Source.GetPersistentLevel();
			// Write the filtered list directly into detached storage, without touching editor fields.
			auto& Actors = Graph.emplace().Replacements[&Level];
			if (!Actors.DefaultConstruct(DLevel::StaticClass()->FindPropertyByName("Actors")))
				throw std::runtime_error("Cannot prepare persistent PIE actors.");
			Cells = WorldPartition::GenerateStreaming(*Partition, Level, nullptr, false, *static_cast<decltype(Level.Actors)*>(Actors.GetValue()));
			for (const auto& [Coord, Cell] : Cells)
				Graph->StreamedRoots.insert(Cell.Actors.begin(), Cell.Actors.end());
		}

		const auto Copy = StaticDuplicateObjectEx({.SourceObject = &Source, .DestOuter = &Destination,
			.DestName = "PlayWorld", .CreatedObjects = &Copies, .DuplicateMode = EDuplicateMode::PIE,
			.PIEGraph = Graph ? &*Graph : nullptr});
		if (!Copy) throw std::runtime_error(ToString(Copy.error()));
		if (Cells.empty()) return static_cast<DWorld*>(*Copy);
		TStrongObjectPtr<DWorld> Play(static_cast<DWorld*>(*Copy));
		// This private PIE graph is published only after one validation pass over all placements.
		Play->StreamingLevels.reserve(Play->StreamingLevels.size() + Cells.size());
		const auto* Package = Source.GetPackage();
		const std::string Prefix = Package && Package->IsAssetPackage() ? Package->GetPackagePath() : "/Temp/PlayWorld";
		for (const auto& [Coord, Cell] : Cells)
		{
			auto* Entry = NewObject<DWorldPartitionCell>(Play.Get(), FName(Cell.Name));
			Entry->InstanceId = DescribeCell(*Entry, Prefix + "_Cells/" + Cell.Name, Coord.Level, Cell);
			Play->StreamingLevels.emplace_back(Entry);
			Entry->PlayCellSource = NewObject<DWorld>(Entry, "CellWorld");
			PopulateCell(*Entry->PlayCellSource->InitializePersistentLevel(), Cell, EDuplicateMode::PIE);
		}
		if (auto Result = Play->ValidateLoadedObjectGraph({.bPrivateGraph = true}); !Result)
			throw std::runtime_error(ToString(Result.error()));
		return Play.Get();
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
		decltype(Level.Actors) PersistentActors;
		const auto Cells = WorldPartition::GenerateStreaming(*Partition, Level, CookTarget, Context.IsRetainingEditorOnlyData(), PersistentActors);
		auto* Source = World.GetPackage();
		struct FRestoreStreamingLevels
		{
			DWorld& World;
			size_t OriginalCount;
			~FRestoreStreamingLevels()
			{
				while (World.StreamingLevels.size() > OriginalCount)
				{
					MarkObjectHierarchyAsGarbage(World.StreamingLevels.back().Get());
					World.StreamingLevels.pop_back();
				}
			}
		} RestoreStreamingLevels{World, World.StreamingLevels.size()};
		for (const auto& [Coord, Cell] : Cells)
		{
			const auto Name = Source->GetPackagePath() + "_Cells/" + Cell.Name;
			FPackagePath Path;
			if (!FPackagePath::TryCreate(Name, Path))
				throw std::runtime_error("Invalid generated cell path: " + Name);
			auto* Entry = NewObject<DWorldPartitionCell>(&World, FName(Cell.Name));
			Entry->InstanceId = DescribeCell(*Entry, Name, Coord.Level, Cell);
			World.StreamingLevels.emplace_back(Entry);
			Context.GeneratedExports.emplace(Path, std::pair{Entry->GetWorldAsset().ToSoftObjectPath(), DWorld::StaticClass()});
			if (FindPackage(Name)) throw std::runtime_error("Generated cell package collision: " + Name);
			auto* Package = CreatePackage(Path, EPackageFlags::CookGenerated);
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
			auto* CellWorld = NewObject<DWorld>(Package, FName(Cell.Name), EObjectFlags::Public);
			auto& CellLevel = *CellWorld->GetPersistentLevel();
			PopulateCell(CellLevel, Cell, EDuplicateMode::Instancing);

			// Include reflected and native state as well as bulk before platform preparation.
			FByteBuffer Bytes, Bulk;
			if (!SerializeAssetPackageClosure(Package, Bytes, Bulk)) throw std::runtime_error("Cannot snapshot " + Name);
			FBinaryWriter Key;
			Key.WriteString("world-partition-cell/2");
			Key.WriteString(Name);
			for (const auto& Id : Entry->ActorIds) Key.WriteGuid(Id);
			Key.WriteHash128(FXxHash128::HashBuffer(Bytes));
			Key.WriteHash128(FXxHash128::HashBuffer(Bulk));
			if (TryReuse(Path, FXxHash128::HashBuffer(Key.GetBytes()))) continue;
			if (auto Result = Context.AddPackage(Package); !Result) return Result;
		}
		// Package preparation also walks Outer children. Hide spatial subtrees only
		// while capturing the source, preserving pre-existing transient flags.
		struct FRestoreActors
		{
			DLevel& Level;
			std::vector<TObjectPtr<AActor>>& Original;
			std::vector<AActor*> Hidden;
			~FRestoreActors()
			{
				Level.Actors.swap(Original);
				Level.InvalidateActorLabels();
				for (auto* Actor : Hidden) Actor->ClearFlags(EObjectFlags::Transient);
			}
		} RestoreActors{Level, PersistentActors};
		Level.Actors.swap(PersistentActors);
		Level.InvalidateActorLabels();
		for (const auto& [Coord, Cell] : Cells)
			for (auto* Object : Cell.Actors)
			{
				RestoreActors.Hidden.push_back(static_cast<AActor*>(Object));
				Object->SetFlags(EObjectFlags::Transient);
			}
		return Context.AddPackage(Source);
	}
}
