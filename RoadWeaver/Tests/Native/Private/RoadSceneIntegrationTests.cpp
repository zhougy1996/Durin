#include "NativeCookFixture.h"
#include "NativeTestEnvironments.h"
#include "NativeAssetEnvironment.h"
#include "NativeAssetBuildEnvironment.h"
#include "Engine/World.h"
#include "Tasks/TaskScheduler.h"
#include "WorldPartition/WorldPartitionCook.h"
#include "Engine/StreamableManager.h"
#include "Asset/Load.h"
#include "AssetRegistry/Catalog.h"
#include "DObject/Package.h"
#include "DObject/StrongObjectPtr.h"
#include "Misc/UnifiedError.h"
#include "NativeAssetRuntimeTestSupport.h"
#include "NativePackageUnloadTestSupport.h"
#include "RoadNet/RoadPropertyEditValidation.h"
#include "RoadNet/RoadNetActor.h"
#include "RoadNet/RoadNetBuilder.h"
#include "Components/SplineMeshComponent.h"
#include "StaticMesh/StaticMesh.h"
#include "Asset/PackageSerialization.h"
#include "Asset/PackageInventory.h"
#include "Engine/Level.h"
#include "Actors/CameraActor.h"
#include "Actors/PlayerStart.h"
#include "Actors/GameMode.h"
#include "Actors/Pawn.h"
#include "DObject/DurinPropertyTypes.h"

namespace Durin::Testing
{
#if DURIN_WITH_EDITOR
	static TAssetBuildTestEnvironments<> Environments;
#else
	static TTestEnvironments<FAssetEnvironment> Environments;
#endif
}

#if DURIN_WITH_EDITOR
#include "Asset/AssetCompilingManager.h"
#include "Asset/Cook.h"
#include "AssetForge/Builtins/StaticMeshImportData.h"
#include "Modules/ModuleManager.h"
#include "Physics/BodySetup.h"
#include "StaticMesh/StaticMeshCompilation.h"
#include "StaticMesh/StaticMeshSource.h"
#endif
#include "DObject/Package.h"
#include "Math/Operations.h"
#include "Asset/Asset.h"
#include "Asset/Mutation.h"
#include "NativeDObjectTestSupport.h"
#include "NativeTestSupport.h"
#include "Misc/MountPathTestSupport.h"
#include "DObject/Class.h"
#include "DObject/Property.h"
#include <gtest/gtest.h>

using namespace Durin;
using namespace Durin::RoadNet;

namespace
{
	// A persisted actor-to-actor property, registered only in this test executable.
	class ALinkedMarker final : public APlayerStart
	{
	public:
		using APlayerStart::APlayerStart;
		TObjectPtr<AActor> Peer;
		TObjectPtr<AActor> TransientPeer;
		static auto __DefaultConstructor(const FObjectInitializer& I) -> void { new (I.GetObj()) ALinkedMarker(I); }
		static auto StaticClassNoRegister() -> DClass*
		{
			static DClass* Class = [] {
				auto* C = new DClass(EC_StaticConstructor, "ALinkedMarker", sizeof(ALinkedMarker), alignof(ALinkedMarker),
					EObjectFlags::NoFlags, EClassFlags::None, EClassCastFlags::DClass, &InternalConstructor<ALinkedMarker>);
				C->SetSuperStructBase(APlayerStart::StaticClass());
				C->Register(DClass::StaticClass, "", "ALinkedMarker");
				return C;
			}();
			return Class;
		}
		static auto StaticClass() -> DClass*
		{
			using namespace DurinCodeGen;
			static const auto Property = FObjectPropertyParams::ObjectPtr<AActor>("Peer",
				EPropertyFlags::None, 1, STRUCT_OFFSET_UINT16(ALinkedMarker, Peer), &AActor::StaticClass);
			static const auto Transient = FObjectPropertyParams::ObjectPtr<AActor>("TransientPeer",
				EPropertyFlags::Transient, 1, STRUCT_OFFSET_UINT16(ALinkedMarker, TransientPeer), &AActor::StaticClass);
			static const FPropertyParamsBase* Properties[]{&Property, &Transient};
			static const FClassParams Params{&StaticClassNoRegister, "ALinkedMarker", "ALinkedMarker", Properties, std::size(Properties)};
			static DClass* Class = ConstructDClass(Params);
			return Class;
		}
	};
	auto Definition() -> FDefinition
	{
		FRoadNetBuilder Builder;
		FRoad Road;
		Road.StartNodeId = Builder.AddNode("A", {0, 0, 0});
		Road.EndNodeId = Builder.AddNode("B", {100, 0, 0});
		Road.ReferenceLine.SetPoints({FSplinePoint({0, 0, 0}), FSplinePoint({100, 0, 0})});
		FLaneSection Section;
		Section.EndDistanceMeters = 100;
		Section.Lanes = {{.Index = 1}, {.Index = -1, .Direction = ELaneDirection::AgainstReferenceLine}};
		Road.LaneSections = {Section};
		Builder.AddRoad(Road);
		return Builder.TakeDefinition();
	}
}

#if DURIN_WITH_EDITOR
TEST(RoadSceneIntegration, LoadedPreviewMeshFinishesCompilationBeforeConstruction)
{
	auto* Mesh = NewObject<DStaticMesh>();
	FMeshDescription Geometry;
	Geometry.PolygonGroups.push_back({.Name = "Default", .SourceMaterialIndex = 0, .SourceName = "Default"});
	auto& Section = Geometry.Sections.emplace_back();
	Section.Name = "Triangle";
	Section.Positions = {{-0.5f, -0.5f, 0.0f}, {0.5f, -0.5f, 0.0f}, {0.0f, 0.5f, 0.0f}};
	Section.Indices = {0, 1, 2};
	Section.SourceMaterialIndex = 0;
	std::string Error;
	FStaticMeshSource Source;
	ASSERT_TRUE(Source.Initialize(std::move(Geometry)));
	// Initial publication must supply the authored slot table; ordinary builds retain existing slots.
	ASSERT_TRUE(Mesh->BuildFromSource(EStaticMeshBuildMode::Asynchronous, {.Source = std::move(Source),
		.PreparedMaterialSlots = std::vector<FMeshMaterialSlotDefinition>{{.Name = FName("Default"), .SourceName = "Default", .SourceMaterialIndex = 0}},
		.bPersistDerivedData = false, .bMarkPackageDirty = false})) << Error;
	EXPECT_EQ(Mesh->GetRenderData(), nullptr);
	auto* Asset = NewObject<DRoadNet>();
	ASSERT_TRUE(Asset->SetDefinition(Definition(), Error)) << Error;
	auto* Actor = NewObject<ARoadNetActor>();
	Actor->SetPreviewMesh(Mesh);
	Actor->SetRoadNet(Asset);
	EXPECT_EQ(Mesh->GetCompilationDiagnostic().Status, EStaticMeshCompilationStatus::Succeeded)
		<< FormatStaticMeshCompilationDiagnostic(Mesh->GetCompilationDiagnostic());
	EXPECT_EQ(Actor->GetGenerationState(), "Ready") << Actor->GetDiagnostic();
	Actor->PostLoad();
	const auto Components = Actor->FindComponentsByClass<DSplineMeshComponent>();
	EXPECT_EQ(Components.size(), 1);
	if (!Components.empty())
	{
		const auto State = Components.front()->GetDerivedState();
		EXPECT_TRUE(State && State->IsValid());
	}
	Actor->SetRoadNet(nullptr);
	Actor->SetPreviewMesh(nullptr);
	Actor->BeginDestroy();
	FAssetCompilingManager::Get().FinishCompilationForObject(*Mesh);
	if (auto* Body = Mesh->GetBodySetup()) Body->FinishPhysicsMeshes();
}
#endif

TEST(RoadSceneIntegration, RecreationFailureCleanupRecoveryAndDetach)
{
	auto* Asset = NewObject<DRoadNet>();
	std::string Error;
	ASSERT_TRUE(Asset->SetDefinition(Definition(), Error)) << Error;
	auto* Actor = NewObject<ARoadNetActor>();
	auto* Mesh = DStaticMesh::CreateDebugTriangle();
	Actor->SetPreviewMesh(Mesh);
	Actor->SetRoadNet(Asset);
	ASSERT_EQ(Actor->GetGenerationState(), "Ready") << Actor->GetDiagnostic();
	auto Components = Actor->FindComponentsByClass<DSplineMeshComponent>();
	ASSERT_EQ(Components.size(), 1);
	ASSERT_TRUE(Actor->SetActorLocation({5., 2., 0.}));
	EXPECT_EQ(Actor->FindComponentsByClass<DSplineMeshComponent>().front(), Components.front());
	auto Placement = Actor->GetActorTransform();
	Placement.Scale3D = FVector3(2.);
	ASSERT_TRUE(Actor->SetActorTransform(Placement));
	EXPECT_EQ(Actor->GetGenerationState(), "Error");
	Placement.Scale3D = FVector3(1.);
	ASSERT_TRUE(Actor->SetActorTransform(Placement));
	ASSERT_EQ(Actor->GetGenerationState(), "Ready") << Actor->GetDiagnostic();
	Components = Actor->FindComponentsByClass<DSplineMeshComponent>();
	ASSERT_EQ(Components.size(), 1);
	ASSERT_TRUE(Actor->RerunConstructionScripts());
	EXPECT_NE(Actor->FindComponentsByClass<DSplineMeshComponent>()[0], Components[0]);
	EXPECT_TRUE(Components[0]->IsPendingKill());
	Actor->SetPreviewMesh(nullptr);
	EXPECT_EQ(Actor->GetGenerationState(), "Error");
	EXPECT_FALSE(Actor->GetDiagnostic().empty());
	EXPECT_TRUE(Actor->FindComponentsByClass<DSplineMeshComponent>().empty());
	EXPECT_TRUE(Actor->GetAlignments().empty());
	EXPECT_TRUE(Components[0]->IsPendingKill());
	EXPECT_FALSE(Actor->RerunConstructionScripts());
	Actor->SetPreviewMesh(Mesh);
	ASSERT_EQ(Actor->GetGenerationState(), "Ready") << Actor->GetDiagnostic();
	EXPECT_TRUE(Actor->GetDiagnostic().empty());
	ASSERT_EQ(Actor->FindComponentsByClass<DSplineMeshComponent>().size(), 1);
	EXPECT_NE(Actor->FindComponentsByClass<DSplineMeshComponent>()[0], Components[0]);
	auto Changed = Asset->GetDefinition();
	const auto BeforeMutation = Actor->GetAlignments().front();
	Changed.Roads[0].Name = "Revised";
	Changed.Roads[0].LaneSections[0].Lanes[0].WidthMeters = 5;
	ASSERT_TRUE(Asset->SetDefinition(Changed, Error));
	ASSERT_FALSE(Actor->GetAlignments().empty());
	EXPECT_NE(Actor->GetAlignments().front(), BeforeMutation);
	FRoadSample UpdatedSample;
	ASSERT_TRUE(Actor->GetAlignments().front()->Sample(0, UpdatedSample, Error));
	EXPECT_EQ(UpdatedSample.Lanes.front().MaximumMeters, 5);
	Actor->SetRoadNet(nullptr);
	EXPECT_EQ(Actor->GetGenerationState(), "Empty");
	EXPECT_TRUE(Actor->FindComponentsByClass<DSplineMeshComponent>().empty());
	Actor->BeginDestroy();
}

TEST(RoadSceneIntegration, AssetRoundTripPreservesIdsAndRejectedMutationDirtyState)
{
	const auto Root = Testing::CreateTestFixtureDirectory("RoadPackages");
	Testing::RegisterMountPointForTests("/RoadTests/", Root.generic_string() + "/");
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/RoadTests/Network", Path));
	DRoadNet* Asset = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
	auto Value = Definition();
	std::string Error;
	ASSERT_TRUE(Asset->SetDefinition(Value, Error));
	ASSERT_TRUE(SavePackage(Asset->GetPackage()));
	EXPECT_FALSE(Asset->GetPackage()->IsDirty());
	auto Invalid = Value;
	Invalid.Roads[0].LaneSections[0].Lanes[1].Id = Invalid.Roads[0].LaneSections[0].Lanes[0].Id;
	EXPECT_FALSE(Asset->SetDefinition(Invalid, Error));
	EXPECT_FALSE(Asset->GetPackage()->IsDirty());
	EXPECT_EQ(Asset->GetRoads()[0].LaneSections[0].Lanes[1].Id, Value.Roads[0].LaneSections[0].Lanes[1].Id);
	ASSERT_TRUE(UnloadPackage(Path));
	DObject* Loaded = nullptr;
	{
		auto LoadedValue = LoadObject<DObject>(Testing::MakePackageLeafAssetObjectPathForTests(Path), Durin::EObjectLoadFlags::NoWarn);
		Loaded = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	Asset = Cast<DRoadNet>(Loaded);
	ASSERT_NE(Asset, nullptr);
	EXPECT_EQ(Asset->GetRoads()[0].Id, Value.Roads[0].Id);
	EXPECT_EQ(Asset->GetRoads()[0].ReferenceLine.GetPoints(), Value.Roads[0].ReferenceLine.GetPoints());
	EXPECT_EQ(Asset->GetSchemaVersion(), RoadNetSchemaVersion);
	ASSERT_TRUE(UnloadPackage(Path));
}

TEST(RoadSceneIntegration, ReflectedDraftRejectsBeforeApplyAndReplayNotifies)
{
	auto* Asset = NewObject<DRoadNet>();
	auto* Draft = NewObject<DRoadNet>();
	std::string Error;
	ASSERT_TRUE(Asset->SetDefinition(Definition(), Error));
	auto* Property = Asset->GetClass()->FindPropertyByName(FName("Definition"));
	ASSERT_NE(Property, nullptr);
	auto* Candidate = Property->ContainerPtrToValuePtr<FDefinition>(Draft);
	*Candidate = Asset->GetDefinition();
	Candidate->Roads[0].LaneSections[0].StartDistanceMeters = 1;
	FPropertyEditProposal Proposal{.MemberProperty = Property, .LeafProperty = Property,
		.DraftRootProperty = Property, .DraftRootContainer = Draft, .DraftLeafContainer = Draft};
	int Notifications = 0;
	const auto Listener = Asset->AddMutationListener([&] { ++Notifications; });
	const auto Validation = Asset->PreEditChangeProperty(Proposal);
	EXPECT_EQ(Validation.error().Code, EObjectValidationError::PropertyRejected);
	EXPECT_EQ(Validation.error().PropertyName, "Definition");
	const auto Cause = std::dynamic_pointer_cast<const FRoadPropertyEditCause>(Validation.error().Cause);
	ASSERT_TRUE(Cause);
	const auto* DefinitionError = std::get_if<FRoadDefinitionError>(&Cause->Error);
	ASSERT_NE(DefinitionError, nullptr);
	EXPECT_EQ(DefinitionError->Code, ERoadDefinitionError::InvalidSection);
	EXPECT_EQ(DefinitionError->SectionIndex, 0u);
	EXPECT_EQ(Notifications, 0);
	EXPECT_EQ(Asset->GetRoads()[0].LaneSections[0].StartDistanceMeters, 0);
	*Candidate = Asset->GetDefinition();
	ASSERT_TRUE(Asset->PreEditChangeProperty(Proposal));
	Asset->PostEditChangeProperty({.MemberProperty = Property, .Origin = EPropertyChangeOrigin::Undo});
	EXPECT_EQ(Notifications, 0);
	Asset->PostEditUndo();
	EXPECT_EQ(Notifications, 1);
	Asset->PostEditChangeProperty({.MemberProperty = Property, .Origin = EPropertyChangeOrigin::Redo});
	EXPECT_EQ(Notifications, 1);
	Asset->PostEditUndo();
	EXPECT_EQ(Notifications, 2);
	Asset->RemoveMutationListener(Listener);
}

#if DURIN_WITH_EDITOR
TEST(RoadSceneIntegration, CheckedInRoadLevelLoadsAndSurvivesGC)
{
	std::optional<Durin::UnifiedError::FError> ResultError;
	const auto Project = std::filesystem::path(__FILE__).parent_path().parent_path().parent_path().parent_path();
	const auto Root = Testing::CreateTestFixtureDirectory("CheckedInRoadContent");
	std::filesystem::copy(Project / "Content", Root, std::filesystem::copy_options::recursive | std::filesystem::copy_options::overwrite_existing);
	Testing::RegisterMountPointForTests("/Game/", Root.generic_string() + "/");
	Testing::RegisterMountPointForTests("/Engine/", (Project.parent_path() / "Engine/Content").generic_string() + "/", true, false);
	ACameraActor::StaticClass();
	AssetForge::Builtins::DStaticMeshImportData::StaticClass();
	ASSERT_TRUE(RefreshAssetRegistry());
	for (const auto& File : {Root / "Levels/L_RoadNet.dmap", Project.parent_path() / "Engine/Content/Models/SplineBox.dasset"})
	{
		FPackagePath Identity;
		ASSERT_TRUE(FPackagePath::TryCreate(File.filename() == "L_RoadNet.dmap"
			? "/Game/Levels/L_RoadNet" : "/Engine/Models/SplineBox", Identity));
		const auto Info = ReadAssetPackageInventory(File.generic_string(), Identity);
		ASSERT_TRUE(Info);
		for (const auto& Object : Info->Exports)
			EXPECT_NE(FindClassByQualifiedName(FName(Object.ClassName)), nullptr) << Object.ClassName;
	}
	FSoftObjectPath ObjectPath;
	ASSERT_TRUE(FSoftObjectPath::TryCreate("/Game/Levels/L_RoadNet.L_RoadNet", ObjectPath));
	FSoftObjectPath Resolved;
	ASSERT_TRUE(ResolveLevelPackage(ObjectPath.GetPackagePath(), Resolved));
	EXPECT_EQ(Resolved, ObjectPath);
	DObject* Loaded = nullptr;
	const auto Result = LoadObject<DObject>(ObjectPath, nullptr, &ResultError);
	Loaded = Result;
	ASSERT_TRUE(Result) << (ResultError ? ResultError->ToString() : "");
	auto* World = Cast<DWorld>(Loaded);
	ASSERT_NE(World, nullptr);
	auto* Level = World->GetPersistentLevel();
	ASSERT_NE(Level, nullptr);
	std::string Error;
	int RoadCount = 0;
	TWeakObjectPtr<DRoadNet> EmbeddedRoadNet;
	for (const auto& Item : Level->GetActors())
		if (auto* Actor = Cast<ARoadNetActor>(Item.Get()))
		{
			++RoadCount;
			EXPECT_FALSE(Actor->HasAnyObjectFlags(EObjectFlags::Standalone));
			EXPECT_EQ(Actor->GetGenerationState(), "Ready") << Actor->GetDiagnostic();
			ASSERT_NE(Actor->GetRoadNet(), nullptr);
			EXPECT_FALSE(Actor->GetRoadNet()->HasAnyObjectFlags(EObjectFlags::Standalone));
			EmbeddedRoadNet = TWeakObjectPtr<DRoadNet>(Actor->GetRoadNet());
			const auto& Value = Actor->GetRoadNet()->GetDefinition();
			EXPECT_FALSE(Value.Planet.bRadialUp);
			EXPECT_EQ(Value.Planet.ReferenceUp, FVector3(0, 0, 1));
			ASSERT_EQ(Value.Roads.size(), 1u);
			for (const auto& Node : Value.Nodes) EXPECT_EQ(Node.Position.z, 0.);
			const auto* Partition = World->GetWorldPartition();
			ASSERT_NE(Partition, nullptr);
			ASSERT_EQ(Partition->ActorDescs.size(), 1u);
			EXPECT_EQ(Partition->ActorDescs.front().Actor.Get(), Actor);
			EXPECT_TRUE(Actor->GetActorGuid().IsValid());
			EXPECT_TRUE(ValidateDefinition(Actor->GetRoadNet()->GetDefinition())) << Error;
		}
	EXPECT_NE(Cast<APlayerStart>(Level->FindActorByName("PlayerStart")), nullptr);
	EXPECT_GT(RoadCount, 0);
	EXPECT_FALSE(Level->GetPackage()->IsDirty());
	EXPECT_TRUE(World->HasAnyObjectFlags(EObjectFlags::Standalone));
	EXPECT_EQ(Level->GetOuter(), World);
	const TWeakObjectPtr<DLevel> WeakLevel(Level);
	CollectGarbage(EObjectFlags::Standalone);
	ASSERT_EQ(WeakLevel.Get(), Level);
	EXPECT_TRUE(EmbeddedRoadNet.IsValid());
	EXPECT_FALSE(Level->GetPackage()->IsDirty());
	{ const auto Report = SavePackageDetailed(Level->GetPackage()); ASSERT_TRUE(Report) << (Report.Error ? Report.Error->ToString() : std::string{}); }
	EXPECT_FALSE(Level->GetPackage()->IsDirty());
	ASSERT_TRUE(UnloadPackage(Level->GetPackage()));
	EXPECT_FALSE(WeakLevel.IsValid());
	EXPECT_FALSE(EmbeddedRoadNet.IsValid());
}

TEST(RoadSceneIntegration, WholeSpatialActorsShareHomeCellAndPreserveNegativeCoordinates)
{
	const auto Root = Testing::CreateTestFixtureDirectory("WholeActorCells");
	Testing::FScopedMountRegistryFixture Mounts;
	Testing::RegisterMountPointForTests("/Game/", (Root / "Content").generic_string() + "/");
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/Game/Spatial", Path));
	DWorld* Map = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Map));
	auto* Partition = Map->CreateWorldPartition();
	auto* Level = Map->GetPersistentLevel();
	ASSERT_TRUE(Level->SpawnActor<APlayerStart>("PersistentMarker"));
	for (const auto& [Name, X] : std::initializer_list<std::pair<const char*, double>>{
		{"Negative", -3.}, {"First", 3.}, {"Second", 8.}})
	{
		auto* Marker = Level->SpawnActor<APlayerStart>(Name);
		ASSERT_TRUE(Marker->SetActorLocation({X, 0, 0}));
		Partition->ActorDescs.push_back({.Actor = Marker,
			.LocalMin = {-1.,-1.}, .LocalMax = {1.,1.}});
	}
	const auto Original = Level->GetActors();
	// Reuse every cell so cancellation occurs during source capture, after selection.
	FCookContext Canceled(ECookTargetPlatform::Win64, ECookTargetProfile::Game);
	Canceled.SetCancellationCheck([] { return true; });
	const auto Failed = FWorldPartitionCook::Capture(*Map, Canceled, [](const FPackagePath&, FXxHash128) { return true; });
	EXPECT_EQ(Failed.Error.Code, ECookPlanError::Canceled);
	EXPECT_EQ(Level->GetActors(), Original);
	EXPECT_TRUE(Map->GetStreamingLevels().empty());
	for (const auto& Desc : Partition->ActorDescs)
		EXPECT_FALSE(Desc.Actor->HasAnyObjectFlags(EObjectFlags::Transient));

	FCookContext Context(ECookTargetPlatform::Win64, ECookTargetProfile::Game);
	auto Result = FWorldPartitionCook::Capture(*Map, Context, [](const FPackagePath&, FXxHash128) { return false; });
	ASSERT_TRUE(Result) << FormatCookPlanError(Result.Error);
	EXPECT_EQ(Level->GetActors(), Original);
	EXPECT_TRUE(Map->GetStreamingLevels().empty());
	const auto Published = Durin::Testing::PublishCookFixture(Context, Root / "Cook");
	ASSERT_TRUE(Published);
	auto Check = [&](const char* Package, const std::set<std::string>& Expected) {
		FPackagePath Identity;
		ASSERT_TRUE(FPackagePath::TryCreate("/Game/" + std::filesystem::path(Package).replace_extension().generic_string(), Identity));
		const auto Inspected = ReadAssetPackageInventory((Root / "Cook/Game" / Package).generic_string(), Identity);
		ASSERT_TRUE(Inspected) << Inspected.error().ToString();
		ASSERT_EQ(Inspected->Header.TopLevelAssets.size(), 1u);
		EXPECT_TRUE(EnumHasAnyFlags(Inspected->Header.PackageFlags, EPackageFlags::ContainsMap));
		EXPECT_EQ(EnumHasAnyFlags(Inspected->Header.PackageFlags, EPackageFlags::CookGenerated), Identity != Path);
		EXPECT_TRUE(Inspected->Header.TopLevelAssets.front().TagsAndValues.empty());
		std::set<std::string> Markers;
		for (const auto& Object : Inspected->Exports)
			if (Object.ClassName == "Durin::APlayerStart") Markers.emplace(Object.ObjectName);
		EXPECT_EQ(Markers, Expected);
	};
	Check("Spatial.dmap", {"PersistentMarker"});
	Check("Spatial_Cells/Cell_-1_0.dasset", {"Negative"});
	Check("Spatial_Cells/Cell_0_0.dasset", {"First", "Second"});
	ASSERT_TRUE(UnloadPackage(Path, EAssetPackageUnloadPolicy::DiscardUnsaved));
}

TEST(RoadSceneIntegration, HardReferencesBundleAcrossCellsAndSurviveStreaming)
{
	const auto Root = Testing::CreateTestFixtureDirectory("PartitionActorReferences");
	Testing::FScopedMountRegistryFixture Mounts;
	Testing::RegisterMountPointForTests("/Game/", (Root / "Content").generic_string() + "/");
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/Game/Linked", Path));
	DWorld* Map = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Map));
	auto* Level = Map->GetPersistentLevel();
	ASSERT_TRUE(Level->SpawnActor<APlayerStart>("PlayerStart"));
	auto* Partition = Map->CreateWorldPartition();
	auto Spatial = [&](const char* Name, double X) {
		auto* Actor = Level->SpawnActor<ALinkedMarker>(Name);
		EXPECT_TRUE(Actor->SetActorLocation({X,0,0}));
		Partition->ActorDescs.push_back({.Actor = Actor});
		return Actor;
	};
	auto* A = Spatial("West", 5);
	auto* B = Spatial("East", 95);
	auto* C = Spatial("Middle", 55);
	const auto Cook = Root / "Cook";
	auto Capture = [&](std::vector<std::string> Expected, bool Publish) {
		FCookContext Context(ECookTargetPlatform::Win64, ECookTargetProfile::Game);
		std::vector<std::string> Cells;
		auto Result = FWorldPartitionCook::Capture(*Map, Context, [&](const FPackagePath& Cell, FXxHash128) {
			Cells.emplace_back(Cell.GetPackageName());
			return false;
		});
		ASSERT_TRUE(Result) << FormatCookPlanError(Result.Error);
		EXPECT_EQ(Cells, Expected);
		if (Publish) ASSERT_TRUE(Durin::Testing::PublishCookFixture(Context, Cook));
	};
	A->TransientPeer = B;
	ASSERT_NO_FATAL_FAILURE(Capture({"Cell_0_0","Cell_1_0","Cell_2_0"}, false));
	A->Peer = Level->FindActorByName("PlayerStart");
	{
		FCookContext Context(ECookTargetPlatform::Win64, ECookTargetProfile::Game);
		EXPECT_THROW(FWorldPartitionCook::Capture(*Map, Context, [](const FPackagePath&, FXxHash128) { return false; }), std::runtime_error);
	}
	A->Peer = B;
	ASSERT_NO_FATAL_FAILURE(Capture({"Cell_1_0"}, false));
	B->Peer = A;
	ASSERT_TRUE(C->GetRootComponent()->AttachToComponent(B->GetRootComponent(), EAttachmentTransformRule::KeepWorld));
	std::ranges::reverse(Partition->ActorDescs);
	ASSERT_NO_FATAL_FAILURE(Capture({"Cell_1_0"}, true));
	ASSERT_TRUE(UnloadPackage(Path, EAssetPackageUnloadPolicy::DiscardUnsaved));
	Testing::FScopedAssetRuntimeForTests Runtime;
	Testing::RegisterMountPointForTests("/Game/", (Cook / "Game").generic_string() + "/");
	ASSERT_TRUE(Runtime.RestartCooked(Cook));
	auto* Source = LoadObject<DWorld>(Testing::MakePackageLeafAssetObjectPathForTests(Path));
	ASSERT_TRUE(Source);
	const auto Copy = DuplicateObject(Source, GetTransientPackage(), "PartitionRuntime");
	ASSERT_TRUE(Copy) << ToString(Copy.error());
	TStrongObjectPtr<DWorld> Host(*Copy);
	Host->InitWorld({.Type = EWorldType::Game});
	ASSERT_TRUE(Host->ActivatePersistentLevel());
	Host->BeginPlay({.GameModeClass = AGameMode::StaticClass()});
	ASSERT_TRUE(Host->GetDefaultPawn());
	ASSERT_EQ(Host->GetStreamingLevels().size(), 1u);
	auto* Cell = Cast<DWorldPartitionCell>(Host->GetStreamingLevels().front().Get());
	ASSERT_TRUE(Cell);
	const auto CellPath = Cell->GetWorldAsset().ToSoftObjectPath();
	auto CheckGenerated = [&] {
		const auto Query = CaptureAssetQuerySnapshot();
		const auto* Data = Query.FindPackageExact(CellPath.GetPackagePath());
		ASSERT_TRUE(Data);
		EXPECT_EQ(Data->PackageFlags, EPackageFlags::ContainsMap | EPackageFlags::CookGenerated);
		const auto* Export = Query.FindAssetExact(CellPath.GetAssetPath());
		ASSERT_TRUE(Export);
		EXPECT_TRUE(Export->IsMapAsset());
		EXPECT_FALSE(Export->FindTag("Durin.MapRole"));
		EXPECT_FALSE(Export->FindTag("Durin.PackageFlags"));
		FSoftObjectPath SelectedMap;
		EXPECT_FALSE(ResolveLevelPackage(CellPath.GetPackagePath(), SelectedMap));
	};
	ASSERT_NO_FATAL_FAILURE(CheckGenerated());
	auto* CellSource = LoadObject<DWorld>(CellPath);
	ASSERT_TRUE(CellSource);
	EXPECT_TRUE(EnumHasAnyFlags(CellSource->GetPackage()->GetPackageFlags(), EPackageFlags::CookGenerated));
	ASSERT_NO_FATAL_FAILURE(CheckGenerated());
	EXPECT_EQ(Cell->ActorIds.size(), 3u);
	EXPECT_EQ(Cell->BoundsMin.x, 5.);
	EXPECT_EQ(Cell->BoundsMax.x, 95.);
	auto Visit = [&](double X, bool Visible) {
		ASSERT_TRUE(Host->GetDefaultPawn()->SetActorLocation({X,0,0}));
		const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
		do {
			ProcessAsyncLoading();
			Host->Tick({.DeltaSeconds = 1.f / 60});
			if (Cell->GetCurrentState() == DLevelStreaming::ECurrentState::FailedToLoad) FAIL() << Cell->GetLastError();
			if (Visible ? Cell->IsLevelVisible() : !Cell->IsLevelLoaded()) return;
		} while (std::chrono::steady_clock::now() < Deadline);
		FAIL() << "Streaming timeout at " << X;
	};
	auto CheckLinks = [&]() {
		auto* Instance = Cell->GetLoadedLevel();
		ASSERT_TRUE(Instance);
		auto* West = Instance->FindActorByName("West");
		auto* East = Instance->FindActorByName("East");
		auto* Middle = Instance->FindActorByName("Middle");
		ASSERT_TRUE(West && East && Middle);
		ASSERT_TRUE(West->IsA(ALinkedMarker::StaticClass()) && East->IsA(ALinkedMarker::StaticClass()));
		EXPECT_EQ(static_cast<ALinkedMarker*>(West)->Peer.Get(), East);
		EXPECT_EQ(static_cast<ALinkedMarker*>(East)->Peer.Get(), West);
		EXPECT_EQ(Middle->GetRootComponent()->GetAttachParent(), East->GetRootComponent());
	};
	ASSERT_NO_FATAL_FAILURE(Visit(5, true));
	ASSERT_NO_FATAL_FAILURE(CheckLinks());
	TWeakObjectPtr<AActor> OldWest(Cell->GetLoadedLevel()->FindActorByName("West"));
	TWeakObjectPtr<AActor> OldEast(Cell->GetLoadedLevel()->FindActorByName("East"));
	ASSERT_NO_FATAL_FAILURE(Visit(95, true));
	EXPECT_EQ(OldWest.Get(), Cell->GetLoadedLevel()->FindActorByName("West"));
	ASSERT_NO_FATAL_FAILURE(Visit(150, false));
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_FALSE(OldWest.IsValid());
	EXPECT_FALSE(OldEast.IsValid());
	ASSERT_NO_FATAL_FAILURE(Visit(95, true));
	ASSERT_NO_FATAL_FAILURE(CheckLinks());
	Host->CleanupWorld();
}

TEST(RoadSceneIntegration, MiddleSectionEditChangesOnlyMiddlePartitionCell)
{
	Testing::FScopedMountRegistryFixture Mounts;
	FModuleManager::Get().LoadModuleChecked("RoadWeaver");
	const auto Project = std::filesystem::path(__FILE__).parent_path().parent_path().parent_path().parent_path();
	const auto Root = Testing::CreateTestFixtureDirectory("PartitionIncremental");
	const auto Content = Root / "Content";
	std::filesystem::copy(Project / "Content", Content, std::filesystem::copy_options::recursive);
	Testing::RegisterMountPointForTests("/Game/", Content.generic_string() + "/");
	Testing::RegisterMountPointForTests("/Engine/", (Project.parent_path() / "Engine/Content").generic_string() + "/", true, false);
	ASSERT_TRUE(RefreshAssetRegistry());
	FSoftObjectPath Map;
	ASSERT_TRUE(FSoftObjectPath::TryCreate("/Game/Levels/L_RoadNet.L_RoadNet", Map));
	auto* World = LoadObject<DWorld>(Map);
	ASSERT_NE(World, nullptr);
	auto* RoadActor = Cast<ARoadNetActor>(World->GetPersistentLevel()->FindActorByName("RoadNetPreview"));
	ASSERT_NE(RoadActor, nullptr);
	auto* Net = RoadActor->GetRoadNet();
	ASSERT_NE(Net, nullptr);
	auto Value = Net->GetDefinition();
	auto& Road = Value.Roads.front();
	const auto Template = Road.LaneSections.front();
	Road.LaneSections.clear();
	double Start = 0.;
	for (double End : {45., 75., 100.})
	{
		auto Section = Template;
		Section.StartDistanceMeters = Start;
		Section.EndDistanceMeters = End;
		for (size_t i = 0; i < Section.Lanes.size(); ++i)
		{
			auto& Lane = Section.Lanes[i];
			Lane.Id = FGuid(0xc011, 0, static_cast<uint32>(End), static_cast<uint32>(i + 1));
			if (!Road.LaneSections.empty())
			{
				auto From = Road.LaneSections.back().Lanes[i].Id;
				auto To = Lane.Id;
				if (Lane.Direction == ELaneDirection::AgainstReferenceLine) std::swap(From, To);
				Road.SectionTransitions.push_back({From, To});
			}
		}
		Road.LaneSections.push_back(std::move(Section));
		Start = End;
	}

	std::string Error;
	std::map<std::string, FXxHash128> Keys;
	auto Capture = [&](std::vector<std::string>& Misses) {
		FCookContext Context(ECookTargetPlatform::Win64, ECookTargetProfile::Game);
		const auto Result = FWorldPartitionCook::Capture(*World, Context, [&](const FPackagePath& Path, FXxHash128 Key) {
			const auto Name = Path.GetPackageName();
			auto [It, Inserted] = Keys.emplace(std::string(Name), Key);
			if (!Inserted && It->second == Key) return true;
			It->second = Key;
			Misses.emplace_back(Name);
			return false;
		});
		ASSERT_TRUE(Result) << FormatCookPlanError(Result.Error);
		EXPECT_TRUE(World->GetStreamingLevels().empty());
		EXPECT_TRUE(World->GetPersistentLevel()->ContainsActor(RoadActor));
	};
	ASSERT_TRUE(Net->SetDefinition(Value, Error)) << Error;
	ASSERT_TRUE(SavePackage(World->GetPackage()));
	const auto SourceFile = Content / "Levels/L_RoadNet.dmap";
	std::filesystem::copy_file(SourceFile, Root / "Before.dmap");
	std::vector<std::string> Misses;
	ASSERT_NO_FATAL_FAILURE(Capture(Misses));
	EXPECT_EQ(Misses, (std::vector<std::string>{"Cell_0_0", "Cell_1_0", "Cell_2_0"}));
	Road.LaneSections[1].Lanes.front().SpeedLimitMetersPerSecond = 8.;
	ASSERT_TRUE(Net->SetDefinition(Value, Error)) << Error;
	ASSERT_TRUE(SavePackage(World->GetPackage()));
	std::filesystem::copy_file(SourceFile, Root / "After.dmap");
	Misses.clear();
	ASSERT_NO_FATAL_FAILURE(Capture(Misses));
	EXPECT_EQ(Misses, (std::vector<std::string>{"Cell_1_0"}));
	ASSERT_TRUE(UnloadPackage(World->GetPackage()));
}

// The fixture cooks its cell packages before switching the runtime to cooked mode.
TEST(RoadSceneIntegration, ContinuousRoadCellsStreamIndependentlyInCookedRuntime)
{
	Testing::FScopedMountRegistryFixture MountRegistry;
	const auto Root = Testing::CreateTestFixtureDirectory("RoadCellCook");
	const auto CookRoot = std::filesystem::absolute(Root / "Cook");
	Testing::RegisterMountPointForTests("/Game/", (Root / "Content").generic_string() + "/");

	const auto Source = Definition();
	const auto& Road = Source.Roads.front();
	std::string Error;
	std::shared_ptr<const FRoadAlignment> Alignment;
	ASSERT_TRUE(FRoadAlignment::Build(Road, Source.Planet, Alignment, Error)) << Error;
	FPackagePath SourcePath;
	ASSERT_TRUE(FPackagePath::TryCreate("/Game/CompleteRoad", SourcePath));
	DRoadNet* SourceAsset = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(SourcePath, SourceAsset));
	ASSERT_TRUE(SourceAsset->SetDefinition(Source, Error)) << Error;
	ASSERT_TRUE(SavePackage(SourceAsset->GetPackage()));

	const std::array Stations{0., 40., 80., 100.};
	std::array<FNode, 4> Nodes;
	std::array<FRoadSample, 4> Samples;
	for (size_t i = 0; i < Nodes.size(); ++i)
	{
		ASSERT_TRUE(Alignment->Sample(Stations[i], Samples[i], Error)) << Error;
		Nodes[i].Position = Samples[i].Position;
		Nodes[i].Id = FGuid(0x43454c4c, 0, 0, static_cast<uint32>(i + 1));
	}
	Nodes.front().Id = Road.StartNodeId;
	Nodes.back().Id = Road.EndNodeId;
	std::array<FPackagePath, 3> Paths;
	{
		FCookContext Cook(ECookTargetPlatform::Win64, ECookTargetProfile::Game);
		for (size_t i = 0; i < Paths.size(); ++i)
		{
			const auto Name = std::format("/Game/RoadCell{}", i);
			ASSERT_TRUE(FPackagePath::TryCreate(Name, Paths[i]));
			FDefinition Cell;
			Cell.Planet = Source.Planet;
			Cell.Nodes = {Nodes[i], Nodes[i + 1]};
			auto& Fragment = Cell.Roads.emplace_back(Road);
			Fragment.StartNodeId = Cell.Nodes.front().Id;
			Fragment.EndNodeId = Cell.Nodes.back().Id;
			Fragment.ReferenceLine.SetPoints({FSplinePoint(Nodes[i].Position), FSplinePoint(Nodes[i + 1].Position)});
			Fragment.LaneSections.front().EndDistanceMeters = Stations[i + 1] - Stations[i];
			DRoadNet* Asset = nullptr;
			ASSERT_TRUE(CreatePackageLeafAssetForTesting(Paths[i], Asset));
			ASSERT_TRUE(Asset->SetDefinition(Cell, Error)) << Error;
			ASSERT_TRUE(SavePackage(Asset->GetPackage()));
			const auto Added = Cook.AddPackage(Asset->GetPackage());
			ASSERT_TRUE(Added) << FormatCookPlanError(Added.Error);
		}
		ASSERT_TRUE(Durin::Testing::PublishCookFixture(Cook, CookRoot));
	}

	ASSERT_TRUE(Testing::EnsurePackageNotResident(SourcePath));
	for (const auto& Path : Paths) ASSERT_TRUE(Testing::EnsurePackageNotResident(Path));
	Testing::FScopedAssetRuntimeForTests Runtime;
	Testing::RegisterMountPointForTests("/Game/", (CookRoot / "Game").generic_string() + "/");
	ASSERT_TRUE(Runtime.RestartCooked(CookRoot));

	std::array<std::shared_ptr<FStreamableHandle>, 3> Handles;
	// Bit i identifies the package expected to be resident at this stop.
	struct FStop { double X; unsigned ResidentMask; };
	for (const auto [X, ResidentMask] : std::initializer_list<FStop>{
		{10, 1}, {40, 3}, {65, 2}, {80, 6}, {95, 4}, {80, 6}, {65, 2}, {40, 3}, {10, 1}, {-20, 0}})
	{
		SCOPED_TRACE(X);
		std::array<DRoadNet*, 3> Previous{};
		for (size_t i = 0; i < Paths.size(); ++i)
		{
			const bool Wanted = Stations[i] <= X + 5 && X - 5 <= Stations[i + 1];
			auto& Handle = Handles[i];
			if (Handle) Previous[i] = Cast<DRoadNet>(Handle->GetLoadedAsset());
			if (Wanted && !Handle)
			{
				SCOPED_TRACE(Paths[i].ToString());
				ASSERT_FALSE(FindResidentPackage(Paths[i]));
				Handle = GetStreamableManager().RequestAsyncLoad(
					Testing::MakePackageLeafAssetObjectPathForTests(Paths[i]), {}, DRoadNet::StaticClass());
				ASSERT_TRUE(Handle);
				const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
				while (!Handle->IsComplete() && std::chrono::steady_clock::now() < Deadline)
					ProcessAsyncLoading();
				const auto& Error = Handle->GetError();
				ASSERT_FALSE(Error.has_value()) << Error->ToString();
				ASSERT_TRUE(Handle->HasLoadCompleted());
			}
			if (!Wanted && Handle)
			{
				Handle->ReleaseHandle();
				Handle.reset();
				ASSERT_TRUE(Testing::EnsurePackageNotResident(Paths[i]));
			}
		}
		EXPECT_FALSE(FindResidentPackage(SourcePath));
		for (size_t i = 0; i < Paths.size(); ++i)
		{
			const auto& Handle = Handles[i];
			const bool ExpectedResident = (ResidentMask & (1u << i)) != 0;
			EXPECT_EQ(FindResidentPackage(Paths[i]) != nullptr, ExpectedResident);
			ASSERT_EQ(Handle != nullptr, ExpectedResident);
			if (!Handle) continue;
			auto* Asset = Cast<DRoadNet>(Handle->GetLoadedAsset());
			ASSERT_NE(Asset, nullptr);
			if (Previous[i]) EXPECT_EQ(Asset, Previous[i]);
			ASSERT_EQ(Asset->GetRoads().size(), 1u);
			const auto& Fragment = Asset->GetRoads().front();
			EXPECT_EQ(Fragment.Id, Road.Id);
			EXPECT_EQ(Fragment.StartNodeId, Nodes[i].Id);
			EXPECT_EQ(Fragment.EndNodeId, Nodes[i + 1].Id);
			std::shared_ptr<const FRoadAlignment> Local;
			ASSERT_TRUE(FRoadAlignment::Build(Fragment, Asset->GetDefinition().Planet, Local, Error)) << Error;
			for (size_t Edge : {i, i + 1})
			{
				FRoadSample Sample;
				ASSERT_TRUE(Local->Sample(Stations[Edge] - Stations[i], Sample, Error)) << Error;
				EXPECT_EQ(Sample.Position, Samples[Edge].Position);
				ASSERT_EQ(Sample.Lanes.size(), Samples[Edge].Lanes.size());
				for (size_t j = 0; j < Sample.Lanes.size(); ++j)
				{
					EXPECT_EQ(Sample.Lanes[j].LaneId, Samples[Edge].Lanes[j].LaneId);
					EXPECT_EQ(Sample.Lanes[j].MinimumMeters, Samples[Edge].Lanes[j].MinimumMeters);
					EXPECT_EQ(Sample.Lanes[j].MaximumMeters, Samples[Edge].Lanes[j].MaximumMeters);
				}
			}
		}
	}
}
#endif
