#include "DirectionalShadowTestSupport.h"
#include "Engine/Level.h"
#include "Rendering/SceneInterface.h"
#include "Modules/ModuleManager.h"
#include "WorldPartition/WorldPartition.h"
#include "World/ScopedCellSource.h"

static Durin::Testing::FSandboxSceneEnvironments Environments;

static void CheckCellCaster(Durin::Tests::FBoxScene& Scene)
{
	using namespace Durin;
	auto& World = Scene.World;
	Scene.CenterBox.SetActorHiddenInGame(true);
	FByteBuffer Empty, Hidden, Visible, Removed;
	ASSERT_NO_FATAL_FAILURE(Scene.Capture(Empty));

	Testing::FScopedCellSource Demand(World, "ShadowCell");
	auto* Cell = Demand.Streaming;
	Cell->PlayCellSource = NewObject<DWorld>(Cell);
	auto* Source = Cell->PlayCellSource->InitializePersistentLevel();
	auto* Caster = Source->SpawnActor<AStaticMeshActor>("CellCaster");
	ASSERT_TRUE(Caster);
	ASSERT_TRUE(Caster->SetActorTransform(Scene.CenterBox.GetActorTransform()));
	auto* Mesh = Caster->GetStaticMeshComponent();
	Mesh->SetStaticMesh(Scene.CenterBox.GetStaticMeshComponent()->GetStaticMesh());
	Mesh->SetRenderInMainPass(false);
	Mesh->SetCastShadow(true);
	ASSERT_TRUE(Demand.Subsystem);
	ASSERT_TRUE(Testing::AdvanceCellUntil(World, *Cell, [&] { return Cell->IsLevelVisible(); })) << Cell->GetLastError();
	auto* Level = Cell->GetLoadedLevel();
	auto* Instance = Cast<AStaticMeshActor>(Level->FindActorByName("CellCaster"));
	ASSERT_TRUE(Instance && Instance->GetStaticMeshComponent()->HasSceneProxy());
	// Hold registration fixed while exercising shadow visibility across scene publications.
	World.GetRenderScene()->UpdateLevelVisibility(FObjectKey(Level), false);
	ASSERT_NO_FATAL_FAILURE(Scene.Capture(Hidden));
	EXPECT_TRUE(Hidden == Empty);
	World.GetRenderScene()->UpdateLevelVisibility(FObjectKey(Level), true);
	ASSERT_NO_FATAL_FAILURE(Scene.Capture(Visible));
	EXPECT_LT(Tests::SumRGB(Visible), Tests::SumRGB(Empty));
	Demand.Source.TargetState = EStreamingSourceTargetState::Loaded;
	ASSERT_TRUE(Testing::AdvanceCellUntil(World, *Cell, [&] { return !Level->GetWorld(); }));
	ASSERT_NO_FATAL_FAILURE(Scene.Capture(Removed));
	EXPECT_TRUE(Removed == Empty);
}

TEST(FDirectionalShadowBaselineVulkanTests, CastShadowsDarkensTheReceiverAndCanBeRestored)
{
	using namespace Durin;
	FModuleManager::Get().LoadModuleChecked("Engine");
	Tests::WithBoxScene(640, 360, [](Tests::FBoxScene& Scene) {
		FByteBuffer Shadowed, Unshadowed, Restored;
		ASSERT_NO_FATAL_FAILURE(Scene.Capture(Shadowed));
		Scene.Light.SetCastShadows(false);
		ASSERT_NO_FATAL_FAILURE(Scene.Capture(Unshadowed));
		EXPECT_LT(Tests::SumRGB(Shadowed), Tests::SumRGB(Unshadowed));
		Scene.Light.SetCastShadows(true);
		ASSERT_NO_FATAL_FAILURE(Scene.Capture(Restored));
		EXPECT_EQ(Restored, Shadowed);
		ASSERT_NO_FATAL_FAILURE(CheckCellCaster(Scene));
	});
}
