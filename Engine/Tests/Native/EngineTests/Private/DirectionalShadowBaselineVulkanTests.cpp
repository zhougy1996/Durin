#include "DirectionalShadowTestSupport.h"
#include "Engine/Level.h"
#include "WorldPartition/WorldPartition.h"

static Durin::Testing::FSandboxSceneEnvironments Environments;

static void CheckCellCaster(Durin::Tests::FBoxScene& Scene)
{
	using namespace Durin;
	auto& World = Scene.World;
	Scene.CenterBox.SetActorHiddenInGame(true);
	FByteBuffer Empty, Partial, Visible, Removed;
	ASSERT_NO_FATAL_FAILURE(Scene.Capture(Empty));

	auto* Cell = NewObject<DWorldPartitionCell>(&World);
	FSoftObjectPath Path;
	ASSERT_TRUE(FSoftObjectPath::TryCreate("/Engine/Tests/ShadowCell.ShadowCell", Path));
	ASSERT_TRUE(Cell->SetWorldAsset(TSoftObjectPtr<DWorld>(Path)));
	Cell->PlayCellSource = NewObject<DWorld>(Cell);
	auto* Source = Cell->PlayCellSource->InitializePersistentLevel();
	auto* Caster = Source->SpawnActor<AStaticMeshActor>("CellCaster");
	ASSERT_TRUE(Caster);
	ASSERT_TRUE(Caster->SetActorTransform(Scene.CenterBox.GetActorTransform()));
	auto* Mesh = Caster->GetStaticMeshComponent();
	Mesh->SetStaticMesh(Scene.CenterBox.GetStaticMeshComponent()->GetStaticMesh());
	Mesh->SetRenderInMainPass(false);
	Mesh->SetCastShadow(true);
	ASSERT_TRUE(World.AddStreamingLevel(Cell));
	Cell->SetShouldBeLoaded(true);
	Cell->SetShouldBeVisible(true);
	const auto Budget = World.LevelStreamingActorsUpdateTimeLimit;
	World.LevelStreamingActorsUpdateTimeLimit = 1.e-6;
	for (int Step = 0; Step < 8 && Cell->GetCurrentState() != DLevelStreaming::ECurrentState::MakingVisible; ++Step)
		World.UpdateLevelStreaming();
	ASSERT_EQ(Cell->GetCurrentState(), DLevelStreaming::ECurrentState::MakingVisible);
	auto* Instance = Cast<AStaticMeshActor>(Cell->GetLoadedLevel()->FindActorByName("CellCaster"));
	ASSERT_TRUE(Instance && Instance->GetStaticMeshComponent()->HasSceneProxy());
	// Capture ticks the world. Pause association while the registered caster is still hidden.
	World.LevelStreamingActorsUpdateTimeLimit = 0;
	ASSERT_NO_FATAL_FAILURE(Scene.Capture(Partial));
	EXPECT_TRUE(Partial == Empty);
	World.LevelStreamingActorsUpdateTimeLimit = Budget;
	World.UpdateLevelStreaming();
	ASSERT_TRUE(Cell->IsLevelVisible());
	ASSERT_NO_FATAL_FAILURE(Scene.Capture(Visible));
	EXPECT_LT(Tests::SumRGB(Visible), Tests::SumRGB(Empty));
	Cell->SetShouldBeVisible(false);
	World.UpdateLevelStreaming();
	ASSERT_NO_FATAL_FAILURE(Scene.Capture(Removed));
	EXPECT_TRUE(Removed == Empty);
}

TEST(FDirectionalShadowBaselineVulkanTests, CastShadowsDarkensTheReceiverAndCanBeRestored)
{
	using namespace Durin;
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
