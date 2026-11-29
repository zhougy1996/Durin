#include "Engine/World.h"
#include "Engine/StreamableManager.h"
#include "Asset/Cook.h"
#include "DObject/StrongObjectPtr.h"
#include "Misc/UnifiedError.h"
#include "NativeAssetRuntimeTestSupport.h"
#include "Physics/BodySetup.h"
#include "NativePackageUnloadTestSupport.h"
#include "RoadNet/RoadPropertyEditValidation.h"
#include "RoadNet/RoadNetActor.h"
#include "RoadNet/RoadNetBuilder.h"
#include "Components/SplineMeshComponent.h"
#include "StaticMesh/StaticMesh.h"
#include "StaticMesh/StaticMeshSource.h"
#include "Asset/PackageSerialization.h"
#include "Asset/PackageInspection.h"
#include "Engine/Level.h"
#include "Actors/CameraActor.h"
#if DURIN_WITH_EDITOR
#include "NativeAssetBuildTestSupport.h"
#include "AssetForge/Builtins/StaticMeshImportData.h"
#endif
#include "DObject/Package.h"
#include "Math/Operations.h"
#include "Asset/Asset.h"
#include "Asset/Mutation.h"
#include "Asset/AssetCompilingManager.h"
#include "StaticMesh/StaticMeshCompilation.h"
#include "Modules/ModuleManager.h"
#include "Threading/TaskRuntime.h"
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

TEST(RoadSceneIntegration, LoadedPreviewMeshFinishesCompilationBeforeConstruction)
{
	InitializeTaskScheduler(2);
	Testing::InitializeAssetSystemForTests();
	if (!FAssetCompilingManager::Get().IsAcceptingRequests())
		InitializeAssetCompilingManager();
	FModuleManager::Get().LoadModuleChecked("MeshBuilder");
	auto* Mesh = NewObject<DStaticMesh>(nullptr, "PendingPreviewMesh");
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
	auto* Asset = NewObject<DRoadNet>(nullptr, "LoadedSceneRoad");
	ASSERT_TRUE(Asset->SetDefinition(Definition(), Error)) << Error;
	auto* Actor = NewObject<ARoadNetActor>(nullptr, "LoadedRoadPreview");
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

TEST(RoadSceneIntegration, RecreationFailureCleanupRecoveryAndDetach)
{
	Testing::InitializeAssetSystemForTests();
	auto* Asset = NewObject<DRoadNet>(nullptr, "SceneRoad");
	std::string Error;
	ASSERT_TRUE(Asset->SetDefinition(Definition(), Error)) << Error;
	auto* Actor = NewObject<ARoadNetActor>(nullptr, "RoadPreview");
	auto* Mesh = DStaticMesh::CreateDebugTriangle();
	Actor->SetPreviewMesh(Mesh);
	Actor->SetRoadNet(Asset);
	ASSERT_EQ(Actor->GetGenerationState(), "Ready") << Actor->GetDiagnostic();
	auto Components = Actor->FindComponentsByClass<DSplineMeshComponent>();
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
	Testing::InitializeAssetSystemForTests();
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
		std::optional<Durin::UnifiedError::FError> LoadedValueError;
		auto LoadedValue = LoadObject<DObject>(Testing::MakePackageLeafAssetObjectPathForTests(Path), nullptr, &LoadedValueError);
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
	Testing::InitializeAssetSystemForTests();
	auto* Asset = NewObject<DRoadNet>(nullptr, "ReflectedRoad");
	auto* Draft = NewObject<DRoadNet>(nullptr, "RoadDraft");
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
	InitializeTaskScheduler(2);
	Testing::InitializeAssetSystemForTests();
	if (!FAssetCompilingManager::Get().IsAcceptingRequests()) InitializeAssetCompilingManager();
	FModuleManager::Get().LoadModuleChecked("MeshBuilder");
	const auto Project = std::filesystem::path(__FILE__).parent_path().parent_path().parent_path().parent_path();
	const auto Root = Testing::CreateTestFixtureDirectory("CheckedInRoadContent");
	std::filesystem::copy(Project / "Content", Root, std::filesystem::copy_options::recursive | std::filesystem::copy_options::overwrite_existing);
	Testing::RegisterMountPointForTests("/Game/", Root.generic_string() + "/");
	Testing::RegisterMountPointForTests("/Engine/", (Project.parent_path() / "Engine/Content").generic_string() + "/", true, false);
	ACameraActor::StaticClass();
	AssetForge::Builtins::DStaticMeshImportData::StaticClass();
	ASSERT_TRUE(RefreshAssetRegistry());
	for (const auto& File : {Root / "Levels/L_RoadNet.dasset", Project.parent_path() / "Engine/Content/Models/SplineBox.dasset"})
	{
		FAssetPackageInspection Info;
		ASSERT_TRUE(InspectAssetPackage(File.generic_string(), Info));
		for (const auto& Object : Info.Objects)
			EXPECT_NE(FindClassByQualifiedName(FName(Object.ClassName)), nullptr) << Object.ClassName;
	}
	FSoftObjectPath ObjectPath;
	ASSERT_TRUE(FSoftObjectPath::TryCreate("/Game/Levels/L_RoadNet.NewLevel", ObjectPath));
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
			EXPECT_TRUE(ValidateDefinition(Actor->GetRoadNet()->GetDefinition())) << Error;
		}
	EXPECT_GT(RoadCount, 0);
	EXPECT_FALSE(Level->GetPackage()->IsDirty());
	EXPECT_TRUE(World->HasAnyObjectFlags(EObjectFlags::Standalone));
	EXPECT_EQ(Level->GetOuter(), World);
	const TWeakObjectPtr<DLevel> WeakLevel(Level);
	CollectGarbage(EObjectFlags::Standalone);
	ASSERT_EQ(WeakLevel.Get(), Level);
	EXPECT_TRUE(EmbeddedRoadNet.IsValid());
	EXPECT_FALSE(Level->GetPackage()->IsDirty());
	{ FAssetWriteResult Report; ASSERT_TRUE(SavePackage(Level->GetPackage(), {}, &Report)) << (Report.Error ? Report.Error->ToString() : std::string{}); }
	EXPECT_FALSE(Level->GetPackage()->IsDirty());
	ASSERT_TRUE(UnloadPackage(Level->GetPackage()));
	EXPECT_FALSE(WeakLevel.IsValid());
	EXPECT_FALSE(EmbeddedRoadNet.IsValid());
}

#endif

TEST(RoadSceneIntegration, ContinuousRoadCellsStreamIndependentlyInCookedRuntime)
{
	Testing::InitializeAssetSystemForTests();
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
			ASSERT_TRUE(Cook.AddPackage(Name, Asset->GetPackage()));
		}
		ASSERT_TRUE(PublishCookContext(Cook, CookRoot));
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
				ASSERT_FALSE(FindResidentPackage(Paths[i]));
				Handle = GetStreamableManager().RequestAsyncLoad(
					Testing::MakePackageLeafAssetObjectPathForTests(Paths[i]), {}, DRoadNet::StaticClass());
				ASSERT_TRUE(Handle);
				const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
				while (!Handle->IsComplete() && std::chrono::steady_clock::now() < Deadline)
					ProcessAsyncLoading();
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
