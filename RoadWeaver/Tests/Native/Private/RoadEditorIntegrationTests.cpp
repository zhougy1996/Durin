#include "EditorEngineTestSupport.h"
#include "Input/GameInputState.h"
#include "Components/CameraComponent.h"
#include "RoadWalk.h"
#include "Actors/StaticMeshActor.h"
#include "Components/StaticMeshComponent.h"
#include "StaticMesh/StaticMeshResources.h"
#include "AssetForge/Builtins/StaticMeshImportData.h"
#include "NativeAssetBuildTestSupport.h"
#include "NativePackageUnloadTestSupport.h"
#include "Threading/TaskRuntime.h"
#include "Misc/UnifiedError.h"
#include "Misc/FileHelper.h"
#include "AssetRegistry/Scan.h"
#include "Asset/PackageSerialization.h"
#include "Asset/Load.h"
#include "Engine/World.h"
#include "Modules/ModuleManager.h"
#include "WorldPartition/WorldPartitionSubsystem.h"
#include "NativePropertyControlTestSupport.h"
#include "NativeAssetRuntimeTestSupport.h"
#include "RoadNet/RoadNetActor.h"
#include "RoadNet/RoadNetBuilder.h"
#include "Editor/EditorEngine.h"
#include "Transactions/Transaction.h"
#include "Transactions/Transactor.h"
#include "Components/SplineMeshComponent.h"
#include "DObject/Class.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/Package.h"
#include "DObject/Property.h"
#include "DObject/StrongObjectPtr.h"
#include "StaticMesh/StaticMesh.h"
#include "NativeDObjectTestSupport.h"
#include "NativeTestSupport.h"
#include "Misc/MountPathTestSupport.h"

#include <gtest/gtest.h>

namespace Durin
{
	struct FGameInputStateTestAccess
	{
		static void Focus(FGameInputState& Input) { Input.SetEnabled(true); Input.SetFocused(true); }
		static void Key(FGameInputState& Input, EKey Key, bool Down) { Input.SetKey(Key, Down); }
		static void Finish(FGameInputState& Input) { Input.FinishGameTick(); }
	};
}

namespace
{
	using namespace Durin;
	using namespace Durin::RoadNet;

	class FRoadEditorIntegrationTests : public testing::TestWithParam<bool>
	{
	protected:
		auto SetUp() -> void override
		{
			Testing::InitializeAssetSystemForTests();
			Mounts.emplace();
			Testing::RegisterMountPointForTests("/RoadEditor/",
				Testing::CreateTestFixtureDirectory("RoadEditor").generic_string() + "/");
			const std::string PackageName = "Network" + FGuid::NewGuid().ToString();
			FPackagePath Path;
			ASSERT_TRUE(FPackagePath::TryCreate("/RoadEditor/" + PackageName, Path));
			Package = CreatePackage(Path);
			PackageRoot = TStrongObjectPtr<DObject>(Package);
			Asset = NewObject<DRoadNet>(Package, "Network", EObjectFlags::Transactional);
			Draft = NewObject<DRoadNet>(Asset, "Draft");
			Editor = NewObject<DEditorEngine>(Durin::GetTransientPackage(), "RoadEditor");
			ASSERT_TRUE(Editor->ActivateEditor());
			Transactor = static_cast<DTransBuffer*>(Editor->GetTransactor());
			Property = Asset->GetClass()->FindPropertyByName(FName("Definition"));
			ASSERT_NE(Property, nullptr);

			FRoadNetBuilder Builder;
			FRoad Road;
			Road.StartNodeId = Builder.AddNode("Start", {0, 0, 0});
			Road.EndNodeId = Builder.AddNode("End", {40, 0, 0});
			Road.ReferenceLine.SetPoints({FSplinePoint({0, 0, 0}), FSplinePoint({40, 0, 0})});
			Road.LaneSections = {{.EndDistanceMeters = 40,
				.Lanes = {{.Index = 1}, {.Index = -1, .Direction = ELaneDirection::AgainstReferenceLine}}}};
			Builder.AddRoad(Road);
			Original = Builder.TakeDefinition();
			Original.Planet.Id = FGuid::NewGuid();
			Original.Planet.Center = {0, 0, -100};
			Original.Planet.RadiusMeters = 100;
			FRoadSurface Surface;
			Surface.Mode = GetParam() ? ERoadSurfaceMode::Sphere : ERoadSurfaceMode::Plane;
			Surface.Origin = GetParam() ? Original.Planet.Center : FVector3(0);
			Surface.RadiusMeters = 100;
			std::string Error;
			ASSERT_TRUE(FitRoadDefinition(Original, Surface, Error)) << Error;
			ASSERT_TRUE(Asset->SetDefinition(Original, Error)) << Error;
			Actor = NewObject<ARoadNetActor>(Package, "Preview");
			Actor->SetPreviewMesh(DStaticMesh::CreateDebugTriangle(Package));
			Actor->SetRoadNet(Asset);
			ASSERT_EQ(Actor->GetGenerationState(), "Ready") << Actor->GetDiagnostic();
			Package->ClearDirty();
		}

		auto TearDown() -> void override
		{
			if (Actor) Actor->BeginDestroy();
			if (Transactor) Transactor->Reset();
			if (Editor)
			{
				Editor->PreExit();
				MarkObjectHierarchyAsGarbage(Editor.Get());
				Editor.Reset();
			}
			if (Package)
			{
				PackageRoot.Reset();
				MarkObjectHierarchyAsGarbage(Package);
				CollectGarbage(Durin::EObjectFlags::Standalone);
			}
		}

		auto Capture(const FDefinition& Value) -> FPropertyValueSnapshot
		{
			*Property->ContainerPtrToValuePtr<FDefinition>(Draft) = Value;
			FPropertyValueSnapshot Snapshot;
			EXPECT_TRUE(CapturePropertyValue(Property, Draft, 0, Snapshot));
			return Snapshot;
		}

		auto AddRoad() const -> FDefinition
		{
			auto Changed = Original;
			auto Added = Original.Roads.front();
			Added.Id = FGuid::NewGuid();
			Added.Name = "Added road";
			auto Points = Added.ReferenceLine.GetPoints();
			Added.ReferenceLine.SetPoints(std::move(Points));
			for (auto& Lane : Added.LaneSections.front().Lanes) Lane.Id = FGuid::NewGuid();
			Changed.Roads.push_back(std::move(Added));
			return Changed;
		}

		auto ExpectPreview(const FDefinition& Expected) -> void
		{
			const auto Current = Capture(Asset->GetDefinition());
			EXPECT_EQ(Current, Capture(Expected));
			ASSERT_EQ(Actor->GetGenerationState(), "Ready") << Actor->GetDiagnostic();
			ASSERT_EQ(Actor->GetAlignments().size(), Expected.Roads.size());
			size_t Intervals = 0;
			for (size_t Index = 0; Index < Expected.Roads.size(); ++Index)
			{
				const auto& Alignment = Actor->GetAlignments()[Index];
				Intervals += Alignment->GetIntervals().size();
				FRoadSample Sample;
				std::string Error;
				ASSERT_TRUE(Alignment->Sample(0, Sample, Error)) << Error;
				EXPECT_EQ(Sample.Lanes.front().LaneId, Expected.Roads[Index].LaneSections.front().Lanes.front().Id);
			}
			const auto Components = Actor->FindComponentsByClass<DSplineMeshComponent>();
			ASSERT_EQ(Components.size(), Intervals);
			for (auto* Component : Components)
				EXPECT_TRUE(Component->GetDerivedState() && Component->GetDerivedState()->IsValid());
		}

		std::optional<Testing::FScopedMountRegistryFixture> Mounts;
		DPackage* Package = nullptr;
		DRoadNet* Asset = nullptr;
		DRoadNet* Draft = nullptr;
		ARoadNetActor* Actor = nullptr;
		DTransBuffer* Transactor = nullptr;
		FProperty* Property = nullptr;
		TStrongObjectPtr<DObject> PackageRoot;
		TStrongObjectPtr<DEditorEngine> Editor;
		FDefinition Original;
	};

	class RoadPartitionPIE : public testing::Test
	{
	protected:
		std::optional<Testing::FScopedMountRegistryFixture> Mounts;
		std::filesystem::path Content;
		void SetUp() override
		{
			Testing::InitializeAssetSystemForTests();
			Mounts.emplace();
			InitializeTaskScheduler(2);
			if (!FAssetCompilingManager::Get().IsAcceptingRequests()) InitializeAssetCompilingManager();
			FModuleManager::Get().LoadModuleChecked("Engine");
			AssetForge::Builtins::DStaticMeshImportData::StaticClass();
			FModuleManager::Get().LoadModuleChecked("RoadWeaver");
			const auto Project = std::filesystem::path(__FILE__).parent_path().parent_path().parent_path().parent_path();
			Content = Testing::CreateTestFixtureDirectory("RoadPartitionPIE") / "Content";
			std::filesystem::copy(Project / "Content", Content, std::filesystem::copy_options::recursive);
			Testing::RegisterMountPointForTests("/Game/", Content.generic_string() + "/");
			Testing::RegisterMountPointForTests("/Engine/", (Project.parent_path() / "Engine/Content").generic_string() + "/", true, false);
			ASSERT_TRUE(RefreshAssetRegistry());
		}
	};

	TEST_F(RoadPartitionPIE, UnsavedRoadEditAppearsInStreamedCell)
	{
		FSoftObjectPath Path;
		ASSERT_TRUE(FSoftObjectPath::TryCreate("/Game/Levels/L_RoadNet.NewLevel", Path));
		std::optional<UnifiedError::FError> LoadError;
		auto* World = LoadObject<DWorld>(Path, nullptr, &LoadError);
		ASSERT_NE(World, nullptr) << (LoadError ? LoadError->ToString() : "");
		TStrongObjectPtr<DEditorEngine> Editor(NewObject<DEditorEngine>());
		ASSERT_TRUE(Editor->ActivateEditor());
		World->SetWorldType(EWorldType::Editor);
		World->InitializeSubsystems(Editor.Get());
		auto* Level = World->GetPersistentLevel();
		ASSERT_TRUE(World->SetCurrentLevel(Level));
		FEditorEngineTestAccess::SetEditorWorld(*Editor, World);
		auto* Road = Cast<ARoadNetActor>(Level->FindActorByName("RoadNetPreview"));
		ASSERT_TRUE(Road && Road->GetRoadNet());
		const auto MapFile = Content / "Levels/L_RoadNet.dasset";
		const auto Saved = FFileHelper::LoadFileToArray(MapFile);
		ASSERT_TRUE(Saved);
		auto* Net = Road->GetRoadNet();
		auto Definition = Net->GetDefinition();
		auto& Speed = Definition.Roads.front().LaneSections.front().Lanes.front().SpeedLimitMetersPerSecond;
		Speed += 3.;
		std::string Error;
		ASSERT_TRUE(Net->SetDefinition(Definition, Error)) << Error;
		ASSERT_TRUE(World->GetPackage()->IsDirty());
		ASSERT_TRUE(Editor->StartPlaySession(Level, &Error)) << Error;
		auto* Play = Editor->GetPlayWorld();
		ASSERT_EQ(Play->GetStreamingLevels().size(), 3u);
		EXPECT_EQ(Play->GetPersistentLevel()->FindActorByName("RoadNetPreview"), nullptr);
		struct FSource : IWorldPartitionStreamingSourceProvider
		{
			auto GetStreamingSource(FWorldPartitionStreamingSource& Source) const -> bool override
			{ Source = {"Middle", {60., 0., 0.}}; return true; }
		} Source;
		auto* Subsystem = Play->GetSubsystem<DWorldPartitionSubsystem>();
		ASSERT_TRUE(Subsystem && Subsystem->RegisterStreamingSourceProvider(&Source));
		for (int Frame = 0; Frame < 8; ++Frame) Play->Tick({.DeltaSeconds = .01f});
		ASSERT_TRUE(Subsystem->UnregisterStreamingSourceProvider(&Source));
		const auto& Middle = Play->GetStreamingLevels()[1];
		ASSERT_TRUE(Middle->IsLevelVisible()) << Middle->GetLastError();
		auto* Fragment = Cast<ARoadNetActor>(Middle->GetLoadedLevel()->FindActorByName("RoadNetPreview"));
		ASSERT_TRUE(Fragment && Fragment->GetRoadNet());
		EXPECT_EQ(Fragment->GetGenerationState(), "Ready") << Fragment->GetDiagnostic();
		EXPECT_EQ(Fragment->GetConstructionGeneration(), 1u);
		EXPECT_EQ(Fragment->GetPackage(), Play->GetPackage());
		const auto& Section = Fragment->GetRoadNet()->GetRoads().front().LaneSections.front();
		EXPECT_DOUBLE_EQ(Section.EndDistanceMeters, 40.);
		EXPECT_DOUBLE_EQ(Section.Lanes.front().SpeedLimitMetersPerSecond, Speed);
		Editor->StopPlaySession();
		const auto AfterPlay = FFileHelper::LoadFileToArray(MapFile);
		ASSERT_TRUE(AfterPlay);
		EXPECT_EQ(*Saved, *AfterPlay);
		EXPECT_TRUE(World->GetStreamingLevels().empty());
		EXPECT_EQ(Level->FindActorByName("RoadNetPreview"), Road);
		EXPECT_TRUE(World->GetPackage()->IsDirty());
		Editor->PreExit();
		MarkObjectHierarchyAsGarbage(Editor.Get());
		Editor.Reset();
		CollectGarbage(EObjectFlags::Standalone);
		EXPECT_TRUE(Testing::EnsurePackageNotResident(Path.GetPackagePath(), EAssetPackageUnloadPolicy::DiscardUnsaved));
	}

	TEST_F(RoadPartitionPIE, WalkAcrossCellsAndBackWithKeyboard)
	{
		FSoftObjectPath Path;
		ASSERT_TRUE(FSoftObjectPath::TryCreate("/Game/Levels/L_RoadWalk.L_RoadWalk", Path));
		auto* World = LoadObject<DWorld>(Path);
		ASSERT_TRUE(World);
		TStrongObjectPtr<DEditorEngine> Editor(NewObject<DEditorEngine>());
		ASSERT_TRUE(Editor->ActivateEditor());
		World->SetWorldType(EWorldType::Editor);
		World->InitializeSubsystems(Editor.Get());
		auto* Level = World->GetPersistentLevel();
		ASSERT_TRUE(World->SetCurrentLevel(Level));
		FEditorEngineTestAccess::SetEditorWorld(*Editor, World);
		std::string Error;
		ASSERT_TRUE(FEditorEngineTestAccess::StartPlaySession(*Editor, {.SourceLevel = Level},
			ARoadWalkGameMode::StaticClass(), &Error)) << Error;
		auto* Play = Editor->GetPlayWorld();
		auto* Pawn = Play->GetDefaultPawn();
		ASSERT_TRUE(Cast<ARoadWalkPawn>(Pawn));
		ASSERT_EQ(Play->GetLocalPlayerController()->GetViewTarget(), Pawn);
		auto* Camera = Pawn->FindComponentByClass<DCameraComponent>();
		ASSERT_TRUE(Camera && Camera == Editor->GetActiveCameraComponent());
		const auto Initial = Pawn->GetActorTransform().Translation;
		const auto Eye = Camera->GetWorldLocation();
		FGameInputState Input;
		FGameInputStateTestAccess::Focus(Input);
		auto Tick = [&](int Frames) {
			for (int I = 0; I < Frames; ++I)
			{
				Play->Tick({.DeltaSeconds = 1.f / 30.f, .GameInput = &Input});
				FGameInputStateTestAccess::Finish(Input);
			}
		};
		auto Walk = [&](EKey Key, int Frames) {
			FGameInputStateTestAccess::Key(Input, Key, true);
			Tick(Frames);
			FGameInputStateTestAccess::Key(Input, Key, false);
			Tick(5);
		};
		// Find the south edge of the entrance grid square in the actual PIE camera submission.
		auto EntranceOutline = [&]() -> std::optional<FSimpleElementLine> {
			const auto View = FEditorEngineTestAccess::BuildMainSceneView(*Editor, 800, 600);
			for (const auto& Element : View.SimpleElements.GetElements())
				if (const auto* Line = std::get_if<FSimpleElementLine>(&Element.Value);
					Line && Element.DepthPriorityGroup == ESceneDepthPriorityGroup::Foreground
					&& glm::distance(Line->Start, FVector3(.2, -19.8, .05)) < .001
					&& glm::distance(Line->End, FVector3(39.8, -19.8, .05)) < .001)
					return *Line;
			return std::nullopt;
		};
		Tick(5);
		auto* Entrance = Play->GetStreamingLevels().front().Get();
		ASSERT_TRUE(Entrance->IsLevelVisible());
		const auto VisibleEdge = EntranceOutline();
		ASSERT_TRUE(VisibleEdge);
		EXPECT_EQ(VisibleEdge->Color, FVector4f(.1f, 1.f, .2f, 1.f));
		Play->GetWorldPartition()->bShowPlayCellBounds = false;
		EXPECT_FALSE(EntranceOutline());
		Play->GetWorldPartition()->bShowPlayCellBounds = true;
		Walk(EKey::W, 375);
		EXPECT_NEAR(Pawn->GetActorTransform().Translation.x - Initial.x, 150., .001);
		EXPECT_NEAR(Camera->GetWorldLocation().x - Eye.x, 150., .001);
		EXPECT_FALSE(Entrance->IsLevelLoaded());
		const auto UnloadedEdge = EntranceOutline();
		ASSERT_TRUE(UnloadedEdge);
		EXPECT_EQ(UnloadedEdge->Style.Pattern, ESimpleElementLinePattern::Dashed);
		EXPECT_EQ(UnloadedEdge->Color, FVector4f(.55f, .55f, .55f, 1.f));
		Walk(EKey::D, 30);
		EXPECT_NEAR(Pawn->GetActorTransform().Translation.y - Initial.y, 12., .001);
		Walk(EKey::A, 30);
		// Drive the authored bends with the same keyboard path, including the turn back toward -X.
		auto WalkTo = [&](FVector3 Target) {
			for (int Frame = 0; Frame < 600; ++Frame)
			{
				const auto Delta = Target - Pawn->GetActorTransform().Translation;
				FGameInputStateTestAccess::Key(Input, EKey::W, Delta.x > .4);
				FGameInputStateTestAccess::Key(Input, EKey::S, Delta.x < -.4);
				FGameInputStateTestAccess::Key(Input, EKey::D, Delta.y > .4);
				FGameInputStateTestAccess::Key(Input, EKey::A, Delta.y < -.4);
				if (std::max(std::abs(Delta.x), std::abs(Delta.y)) <= .4)
				{
					Tick(4);
					return true;
				}
				Tick(1);
			}
			return false;
		};
		auto* Network = Cast<ARoadNetActor>(Level->FindActorByName("RoadNetPreview"));
		ASSERT_TRUE(Network && Network->GetRoadNet());
		ASSERT_EQ(World->GetWorldPartition()->ActorDescs.size(), 1u);
		ASSERT_EQ(std::ranges::count_if(Level->GetActors(), [](const auto& A) { return Cast<ARoadNetActor>(A.Get()) != nullptr; }), 1);
		auto Fragment = [](DLevelStreaming* Cell) -> AStaticMeshActor* {
			return Cell && Cell->IsLevelVisible() ? Cast<AStaticMeshActor>(Cell->GetLoadedLevel()->FindActorByName("RoadNetPreview")) : nullptr;
		};
		// Compare the actual rendered LOD's cut vertices in world space, including road width and thickness.
		auto Seam = [&](DLevelStreaming* Cell, int Axis, double Plane) {
			std::vector<FVector3> Points;
			if (auto* Actor = Fragment(Cell))
			{
				auto* Mesh = Actor->GetStaticMeshComponent()->GetStaticMesh();
				if (!Mesh || !Mesh->EnsureRenderDataLoadedBlocking()) { ADD_FAILURE() << "Missing cell render mesh"; return Points; }
				const auto Transform = Actor->GetActorTransform();
				for (const auto& Local : Mesh->GetRenderData()->LODResources.front().VertexBuffers.PositionVertexBuffer.GetPositions())
				{
					const auto P = Transform.Translation + FVector3(Local) * Transform.Scale3D;
					if (std::abs(P[Axis] - Plane) < .0001 && std::ranges::none_of(Points,
						[&](const auto& Existing){ return glm::distance(Existing, P) < .0001; })) Points.push_back(P);
				}
			}
			return Points;
		};
		auto SameSeam = [](const auto& A, const auto& B) {
			return A.size() >= 2 && A.size() == B.size() && std::ranges::all_of(A, [&](const auto& P) {
				return std::ranges::any_of(B, [&](const auto& Q){ return glm::distance(P, Q) < .0001; });
			});
		};
		// The outbound bend crosses x=160 within row 0; keep watching these same two cells on return.
		auto FindCell = [&](int X, int Y) -> DWorldPartitionCell* {
			for (const auto& Entry : Play->GetStreamingLevels())
				if (auto* Cell = Cast<DWorldPartitionCell>(Entry.Get()); Cell && Cell->PlayGridCoordinate == std::pair{X,Y})
					return Cell;
			return nullptr;
		};
		auto* Before = FindCell(3, 0);
		auto* After = FindCell(4, 0);
		ASSERT_TRUE(Before && After);
		constexpr double Plane = 160.;
		std::vector<FVector3> OriginalSeam;
		FObjectKey AfterIdentity;
		bool IndependentlyUnloaded = false;
		std::vector<FVector3> Stations;
		double RouteLength = 0.;
		for (const auto& Road : Network->GetRoadNet()->GetRoads())
		{
			const auto Curve = Road.ReferenceLine.BuildEvaluationData();
			ASSERT_TRUE(Curve);
			const auto Length = Curve->GetLocalLength();
			RouteLength += Length;
			const int Steps = static_cast<int>(std::ceil(Length / 3.));
			for (int Step = 1; Step <= Steps; ++Step)
			{
				const auto Position = Curve->EvaluateAtLocalDistance(Length * Step / Steps).Position;
				ASSERT_TRUE(WalkTo(Position));
				if (OriginalSeam.empty() && Fragment(Before) && Fragment(After))
				{
					OriginalSeam = Seam(Before, 0, Plane);
					ASSERT_TRUE(SameSeam(OriginalSeam, Seam(After, 0, Plane)));
					AfterIdentity = FObjectKey(Fragment(After));
				}
				if (!IndependentlyUnloaded && !OriginalSeam.empty() && !Before->IsLevelLoaded() && Fragment(After))
				{
					EXPECT_EQ(FObjectKey(Fragment(After)), AfterIdentity);
					EXPECT_TRUE(SameSeam(OriginalSeam, Seam(After, 0, Plane)));
					IndependentlyUnloaded = true;
				}
				Stations.push_back(Position);
			}
		}
		ASSERT_TRUE(IndependentlyUnloaded);
		ASSERT_FALSE(Before->IsLevelLoaded());
		ASSERT_FALSE(After->IsLevelLoaded());
		bool Rejoined = false;
		EXPECT_GT(RouteLength, 700.);
		EXPECT_FALSE(Entrance->IsLevelLoaded());
		for (auto It = Stations.rbegin(); It != Stations.rend(); ++It)
		{
			ASSERT_TRUE(WalkTo(*It));
			if (!Rejoined && Fragment(Before) && Fragment(After))
			{
				EXPECT_NE(FObjectKey(Fragment(After)), AfterIdentity);
				EXPECT_TRUE(SameSeam(OriginalSeam, Seam(Before, 0, Plane)));
				EXPECT_TRUE(SameSeam(OriginalSeam, Seam(After, 0, Plane)));
				Rejoined = true;
			}
		}
		EXPECT_TRUE(Rejoined);
		ASSERT_TRUE(WalkTo(Initial));
		EXPECT_LT(glm::distance(Pawn->GetActorTransform().Translation, Initial), .6);
		EXPECT_TRUE(Entrance->IsLevelVisible());
		const auto ReturnedEdge = EntranceOutline();
		ASSERT_TRUE(ReturnedEdge);
		EXPECT_EQ(ReturnedEdge->Color, VisibleEdge->Color);
		EXPECT_EQ(ReturnedEdge->Style.Pattern, ESimpleElementLinePattern::Solid);
		Editor->StopPlaySession();
		Editor->PreExit();
		MarkObjectHierarchyAsGarbage(Editor.Get());
		Editor.Reset();
		CollectGarbage(EObjectFlags::Standalone);
		EXPECT_TRUE(Testing::EnsurePackageNotResident(Path.GetPackagePath(), EAssetPackageUnloadPolicy::DiscardUnsaved));
	}

	TEST_P(FRoadEditorIntegrationTests, StructuralPropertyCommitUndoRedoRestoresGraphPreviewAndSavedRevision)
	{
		const auto Changed = AddRoad();
		ASSERT_TRUE(ValidateDefinition(Changed));
		Durin::PropertyEditor::FPropertyControl Session;
		ASSERT_TRUE(Session.BeginGesture(Durin::PropertyEditor::MakePropertyHandle(FPropertyEditTarget::ForMember(Asset, Property)), true));
		ASSERT_TRUE(Durin::Testing::ApplyControlInput(Session, Capture(Changed)));
		ExpectPreview(Changed);
		ASSERT_TRUE(Session.Finish(false));
		EXPECT_EQ((Transactor->GetQueueLength() - Transactor->GetUndoCount()), 1u);
		EXPECT_TRUE(Package->IsDirty());
		ASSERT_TRUE(Transactor->Undo());
		ExpectPreview(Original);
		EXPECT_FALSE(Package->IsDirty());
		ASSERT_TRUE(Transactor->Redo());
		ExpectPreview(Changed);
		EXPECT_TRUE(Package->IsDirty());
	}

	TEST_P(FRoadEditorIntegrationTests, InterruptedStructuralEditRemainsUndoable)
	{
		Durin::PropertyEditor::FPropertyControl Session;
		ASSERT_TRUE(Session.BeginGesture(Durin::PropertyEditor::MakePropertyHandle(FPropertyEditTarget::ForMember(Asset, Property)), true));
		ASSERT_TRUE(Durin::Testing::ApplyControlInput(Session, Capture(AddRoad())));
		ASSERT_EQ(Actor->GetAlignments().size(), 2u);
		ASSERT_TRUE(Session.Finish(true));
		EXPECT_TRUE(Package->IsDirty());
		ASSERT_EQ(Transactor->GetQueueLength(), 1u);
		ASSERT_TRUE(Transactor->Undo());
		ExpectPreview(Original);
	}

	TEST_P(FRoadEditorIntegrationTests, InvalidStructuralDraftIsAtomicAndLeavesNoHistory)
	{
		auto Invalid = AddRoad();
		Invalid.Roads.back().LaneSections.front().Lanes.front().Id = Original.Roads.front().LaneSections.front().Lanes.front().Id;
		const auto Before = Actor->GetAlignments().front();
		Durin::PropertyEditor::FPropertyControl Session;
		ASSERT_TRUE(Session.BeginGesture(Durin::PropertyEditor::MakePropertyHandle(FPropertyEditTarget::ForMember(Asset, Property)), true));
		EXPECT_FALSE(Durin::Testing::ApplyControlInput(Session, Capture(Invalid)));
		EXPECT_TRUE(Session.Finish(false));
		ExpectPreview(Original);
		EXPECT_EQ(Actor->GetAlignments().front(), Before);
		EXPECT_FALSE(Package->IsDirty());
		EXPECT_EQ(Transactor->GetQueueLength(), 0u);
	}

	TEST_P(FRoadEditorIntegrationTests, ScopedWholeObjectStructuralEditReplaysThroughRoadValidation)
	{
		const auto Changed = AddRoad();
		std::string Error;
		{
			Durin::FScopedTransaction Transaction("road", "Add road using Modify", nullptr);
			ASSERT_TRUE(Asset->Modify());
			ASSERT_TRUE(Asset->SetDefinition(Changed, Error)) << Error;
		}
		ExpectPreview(Changed);
		ASSERT_TRUE(Transactor->Undo());
		ExpectPreview(Original);
		ASSERT_TRUE(Transactor->Redo());
		ExpectPreview(Changed);
	}

	INSTANTIATE_TEST_SUITE_P(Surfaces, FRoadEditorIntegrationTests, testing::Bool(),
		[](const testing::TestParamInfo<bool>& Info) { return Info.param ? "Sphere" : "Plane"; });
}
