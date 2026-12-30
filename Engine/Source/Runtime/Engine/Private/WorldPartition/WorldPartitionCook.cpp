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
#include "Serialization/MemoryArchive.h"

namespace Durin
{
	namespace
	{
		auto CreateCellStreamer(DWorldPartitionRuntimeHash& Hash, const std::string& MapPath,
			const DRuntimePartition::FCellDesc& Cell, int32 Level) -> DWorldPartitionLevelStreaming*
		{
			return Hash.CreateRuntimeCell(Cell.Name, MapPath + "_Cells/" + Cell.Name,
				Cell.Bounds.Min, Cell.Bounds.Max, Level)->GetLevelStreaming();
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
		auto& Hash = *Play->GetWorldPartition()->GetRuntimeHash();
		const auto* Package = Source.GetPackage();
		const std::string Prefix = Package && Package->IsAssetPackage() ? Package->GetPackagePath() : "/Temp/PlayWorld";
		for (const auto& [Coord, Cell] : Cells)
		{
			auto* Entry = CreateCellStreamer(Hash, Prefix, Cell, Coord.Level);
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
		auto& Hash = *Partition->GetRuntimeHash();
		if (!Hash.GetRuntimeCells().empty()) throw std::invalid_argument("Cannot cook a generated partition.");
		struct FReleaseCatalog
		{
			DWorldPartitionRuntimeHash& Hash;
			~FReleaseCatalog()
			{
				Hash.InvalidateSpatialIndex();
				for (const auto& Cell : Hash.RuntimeCells)
				{
					MarkObjectHierarchyAsGarbage(Cell->GetLevelStreaming());
					MarkObjectHierarchyAsGarbage(Cell.Get());
				}
				Hash.RuntimeCells.clear();
			}
		} ReleaseCatalog{Hash};
		for (const auto& [Coord, Cell] : Cells)
		{
			const auto* Entry = CreateCellStreamer(Hash, Source->GetPackagePath(), Cell, Coord.Level);
			const auto& Asset = Entry->GetWorldAsset().ToSoftObjectPath();
			const auto& Path = Asset.GetPackagePath();
			const auto Name = Path.ToString();
			Context.GeneratedExports.emplace(Path, std::pair{Asset, DWorld::StaticClass()});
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
			FByteBuffer KeyStorage;
			FMemoryWriter Key(KeyStorage);
			Key.WriteString("world-partition-cell/2");
			Key.WriteString(Name);
			for (auto* Actor : Cell.Actors) Key.WriteGuid(static_cast<AActor*>(Actor)->GetActorGuid());
			Key.WriteHash128(FXxHash128::HashBuffer(Bytes));
			Key.WriteHash128(FXxHash128::HashBuffer(Bulk));
			if (TryReuse(Path, FXxHash128::HashBuffer(KeyStorage))) continue;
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
