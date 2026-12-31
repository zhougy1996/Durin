#include "../StaticMesh/DebugTriangle.h"
#include "LevelEditorModeTestHost.h"
#include "AssetRegistry/Scan.h"
#include "BufferVisualizationData.h"
#include "BufferVisualizationLayout.h"
#include "Misc/MountPathTestSupport.h"
#include "Misc/Paths.h"
#include "Components/SplineMeshComponent.h"
#include "NativeDObjectTestSupport.h"
#include "DObject/Class.h"
#include "DObject/Package.h"
#include "ViewportTestSupport.h"
#include "Viewport/ViewportPickingService.h"
#include "Editor/EditorTransactionTestSupport.h"
#include "Actors/GameMode.h"
#include "Actors/PostProcessVolume.h"
#include "Actors/PlayerController.h"
#include "Actors/PlayerStart.h"
#include "EditorModeManager.h"
#include "Math/Operations.h"
#include "IRendererModule.h"

namespace Durin
{
	struct FEditModeProbe
	{
		int EnterCount = 0;
		int ExitCount = 0;
		int ForcedExitCount = 0;
		int TickCount = 0;
	};

	class DProbeEditMode final : public LevelEditor::DEdMode
	{
		static auto GetPrivateStaticClass() -> DClass*;
		DECLARE_CLASS(DProbeEditMode, LevelEditor::DEdMode, DProbeEditMode::GetPrivateStaticClass)
		DEFINE_DEFAULT_OBJECT_INITIALIZER_CONSTRUCTOR_CALL(DProbeEditMode)
	public:
		explicit DProbeEditMode(const FObjectInitializer& Initializer) : Super(Initializer, {"Probe", "Probe", 10}) {}
		inline static bool bAvailable = true;
		bool CanActivate(const LevelEditor::ILevelEditor&) const override { return bAvailable; }
		auto Enter(Durin::LevelEditor::ILevelEditor&) -> void override { ++Probe->EnterCount; }
		auto Exit(Durin::LevelEditor::ILevelEditor&, bool bForced) -> void override { ++Probe->ExitCount; Probe->ForcedExitCount += bForced; }
		auto Tick(Durin::LevelEditor::ILevelEditor&, Durin::LevelEditor::FLevelEditorViewportClient&, const Durin::FSceneView&,
			Durin::LevelEditor::FLevelEditorViewportInput&, Durin::DTransactor*) -> bool override { ++Probe->TickCount; return true; }
		std::shared_ptr<FEditModeProbe> Probe = std::make_shared<FEditModeProbe>();
	};
	auto DProbeEditMode::GetPrivateStaticClass() -> DClass*
	{
		static DClass* Class = nullptr;
		if (!Class)
			GetPrivateStaticClassBody("", "DProbeEditMode", Class, nullptr, sizeof(DProbeEditMode), alignof(DProbeEditMode),
				EClassFlags::None, InternalConstructor<DProbeEditMode>, &LevelEditor::DEdMode::StaticClass);
		return Class;
	}
}

namespace
{
	auto SimulateFlyNavigation(
		Durin::LevelEditor::FLevelEditorViewportClient& Client,
		Durin::DLevel* Level,
		float DeltaSeconds,
		int32 FrameCount
	) -> void
	{
		Durin::LevelEditor::FLevelEditorViewportInput Input;
		Input.DeltaSeconds = DeltaSeconds;
		Input.bHovered = true;
		Input.bFocused = true;
		Input.bRightMouseDown = true;
		Input.bMoveForward = true;
		Input.MouseDelta = {90.0f * DeltaSeconds, -30.0f * DeltaSeconds};
		for (int32 Frame = 0; Frame < FrameCount; ++Frame)
		{
			Input.bRightMousePressed = Frame == 0;
			Client.Update(Level, nullptr, Input);
		}
	}
}

TEST(FLevelViewportTests, OverviewPartitionsOddAndTinyRects)
{
	using namespace Durin;
	for (const FSceneViewRect Rect : {FSceneViewRect{7, 9, 63, 61}, FSceneViewRect{2, 1, 3, 2}})
		for (uint32 Y = Rect.Y; Y < Rect.Y + Rect.Height; ++Y)
			for (uint32 X = Rect.X; X < Rect.X + Rect.Width; ++X)
			{
				int Hits = 0;
				for (size_t I = 0; I < 16; ++I)
				{
					const auto Tile = GetBufferVisualizationTileRect(Rect, I);
					Hits += X >= Tile.X && X < Tile.X + Tile.Width && Y >= Tile.Y && Y < Tile.Y + Tile.Height;
				}
				ASSERT_EQ(Hits, 1);
			}
}

TEST(FLevelViewportTests, BufferInspectionRejectsLabelsBordersAndStaleExtents)
{
	using namespace Durin;
	const FSceneViewRect Source{10, 5, 63, 61};
	const auto Tile = GetBufferVisualizationTileRect({10, 5, 127, 125}, 5);
	EXPECT_FALSE(GetBufferVisualizationPixel(Tile, Source, {int32(Tile.X), int32(Tile.Y)}, 2, 8));
	EXPECT_FALSE(GetBufferVisualizationPixel(Tile, Source, {int32(Tile.X + 3), int32(Tile.Y + Tile.Height - 5)}, 2, 8));
	const auto Pixel = GetBufferVisualizationPixel(Tile, Source, {int32(Tile.X + 3), int32(Tile.Y + 3)}, 2, 8);
	ASSERT_TRUE(Pixel);
	EXPECT_EQ(Pixel->x, 6);
	EXPECT_EQ(Pixel->y, 6);
	EXPECT_FALSE(GetBufferVisualizationPixel(Source, Source, {9, 5}));
	EXPECT_EQ(GetBufferVisualizationPixel(Source, Source, {72, 65}), FIntPoint(62, 60));
	LevelEditor::FLevelEditorViewportClient Client;
	auto Settings = Client.GetViewSettings();
	Settings.bVisualizeBuffer = true;
	Settings.BufferVisualizationRange = {.25f, .75f};
	Client.SetViewSettings(Settings);
	Client.UpdateBufferCapture(64, 64);
	auto Resized = Client.InspectBuffer("BaseColor", {1, 2});
	EXPECT_TRUE(Client.IsCapturingBuffers());
	Client.UpdateBufferCapture(96, 64);
	EXPECT_EQ(Resized->GetState(), EBufferCaptureState::Canceled);
	EXPECT_FALSE(Client.IsCapturingBuffers());
	std::shared_ptr<FBufferVisualizationCapture> Detached;
	{
		LevelEditor::FLevelEditorViewportClient Other;
		Detached = Other.InspectBuffer("BaseColor", {1, 1});
		EXPECT_EQ(Other.GetViewSettings().BufferVisualizationRange, FVector2f(0, 1));
	}
	EXPECT_EQ(Detached->GetState(), EBufferCaptureState::Canceled);
	Client.InspectBuffer("BaseColor", {2, 3});
	Client.ExitBufferVisualization();
	EXPECT_FALSE(Client.IsCapturingBuffers());
}

TEST(FLevelViewportTests, BufferSelectionIsLocalAndPreservesShadingAndRasterModes)
{
	using namespace Durin;
	Testing::RegisterMountPointForTests("/Engine/", FPaths::EngineContentDir());
	ASSERT_TRUE(RefreshAssetRegistry());
	auto& Data = GetBufferVisualizationData();
	struct FCleanup
	{
		~FCleanup() { GetBufferVisualizationData().Shutdown(); }
	} Cleanup;
	LevelEditor::FLevelEditorViewportClient Client, Other;
	for (const auto Mode : {ERenderMode::Lit, ERenderMode::Unlit, ERenderMode::Lit})
		for (const auto Raster : {ERasterMode::Solid, ERasterMode::Wireframe})
		{
			auto Settings = Client.GetViewSettings();
			Settings.Mode.RenderMode = Mode;
			Settings.Mode.RasterMode = Raster;
			Client.SetViewSettings(Settings);
			ASSERT_TRUE(Client.ChangeBufferVisualizationMode("M_PP_Specular"));
			EXPECT_TRUE(Client.IsBufferVisualizationModeSelected("Specular"));
			EXPECT_FALSE(Client.ChangeBufferVisualizationMode("NotABuffer"));
			EXPECT_EQ(Client.GetCurrentBufferVisualizationModeDisplayName(), "Specular");
			EXPECT_FALSE(Other.GetViewSettings().bVisualizeBuffer);
			ASSERT_TRUE(Client.ChangeBufferVisualizationMode("DeviceDepth"));
			EXPECT_TRUE(Client.IsBufferVisualizationModeSelected("M_PP_DeviceDepth"));
			ASSERT_TRUE(Client.ChangeBufferVisualizationMode({}));
			EXPECT_TRUE(Client.IsBufferVisualizationModeSelected({}));
			ASSERT_TRUE(Client.ChangeBufferVisualizationMode(Data.GetOverviewMaterials()[1]));
			EXPECT_TRUE(Client.IsBufferVisualizationModeSelected("Specular"));
			ASSERT_TRUE(Client.ChangeBufferVisualizationMode({}));
			EXPECT_EQ(Data.GetOverviewMaterials()[1], FName("Specular"));
			Client.ExitBufferVisualization();
			EXPECT_FALSE(Client.GetViewSettings().bVisualizeBuffer);
			EXPECT_EQ(Client.GetViewSettings().Mode.RenderMode, Mode);
			EXPECT_EQ(Client.GetViewSettings().Mode.RasterMode, Raster);
		}
}

TEST(FLevelViewportEditModeTests, KeepsInstancesPerManagerAndRepairsUnavailableModes)
{
	using namespace Durin;
	DProbeEditMode::bAvailable = true;
	const std::array<DClass*, 1> Classes{DProbeEditMode::StaticClass()};
	DObjectForceRegistration(Classes.front());
	ASSERT_TRUE(Private::CreateClassDefaultObjectsForBatch(Classes));
	Durin::LevelEditor::FLevelEditorContext ContextA;
	Durin::Tests::FLevelEditorModeTestHost ModeHostA(ContextA, NewObject<DAssetEditorSubsystem>());
	Durin::LevelEditor::FLevelEditorContext ContextB;
	Durin::Tests::FLevelEditorModeTestHost ModeHostB(ContextB, ModeHostA.GetAssetEditorSubsystem());
	Durin::LevelEditor::FEditorModeTools ManagerA;
	EXPECT_FALSE(ManagerA.Activate("Probe", ModeHostA));
	EXPECT_TRUE(ModeHostA.GetAssetEditorSubsystem()->GetAvailableModes(ModeHostA).empty());
	ModeHostA.GetAssetEditorSubsystem()->RegisterEditorModes();
	Durin::LevelEditor::FEditorModeTools ManagerB;
	const auto Available = ModeHostA.GetAssetEditorSubsystem()->GetAvailableModes(ModeHostA);
	const auto* ProbeDefault = Cast<LevelEditor::DEdMode>(Classes.front()->GetDefaultObject());
	ASSERT_NE(ProbeDefault, nullptr);
	EXPECT_EQ(std::ranges::count(Available, ProbeDefault), 1);
	EXPECT_TRUE(std::ranges::is_sorted(Available, std::greater{}, [](const auto* Mode) { return Mode->GetModeInfo().Priority; }));
	ASSERT_TRUE(ManagerA.Activate("Probe", ModeHostA));
	ASSERT_TRUE(ManagerB.Activate("Probe", ModeHostB));
	auto* ModeA = Cast<DProbeEditMode>(ManagerA.GetActiveMode());
	ASSERT_NE(ModeA, nullptr);
	auto* ModeB = Cast<DProbeEditMode>(ManagerB.GetActiveMode());
	ASSERT_NE(ModeB, nullptr);
	const auto ProbeA = ModeA->Probe;
	const auto ProbeB = ModeB->Probe;
	EXPECT_TRUE(ManagerA.Activate("Probe", ModeHostA));
	EXPECT_FALSE(ManagerA.Activate("MissingMode", ModeHostA));
	EXPECT_EQ(ManagerA.GetActiveMode(), ModeA);
	EXPECT_EQ(ProbeA->ExitCount, 0);
	EXPECT_EQ(ProbeA->EnterCount, 1);
	EXPECT_EQ(ProbeB->EnterCount, 1);
	EXPECT_NE(ManagerA.GetActiveMode(), ManagerB.GetActiveMode());
	TWeakObjectPtr<LevelEditor::DEdMode> FirstMode(ManagerA.GetActiveMode());
	CollectGarbage(EObjectFlags::Standalone);
	ASSERT_EQ(FirstMode.Get(), ManagerA.GetActiveMode());
	ASSERT_TRUE(FirstMode.IsValid());
	Durin::LevelEditor::FLevelEditorViewportClient Client;
	Durin::FSceneView View;
	ASSERT_TRUE(Client.BuildViewMatrices(800, 600, View));
	Durin::LevelEditor::FLevelEditorViewportInput Input;
	EXPECT_TRUE(ManagerA.Tick(ModeHostA, Client, View, Input, nullptr));
	EXPECT_EQ(ProbeA->TickCount, 1);
	DProbeEditMode::bAvailable = false;
	ModeHostA.OnEndModeTransform = [&](bool bDeactivating) {
		EXPECT_EQ(FirstMode.Get(), ManagerA.GetActiveMode());
		EXPECT_TRUE(bDeactivating);
		EXPECT_EQ(ProbeA->ExitCount, 0);
	};
	ManagerA.Synchronize(ModeHostA);
	ModeHostA.OnEndModeTransform = {};
	EXPECT_EQ(ManagerA.GetActiveModeId(), "Select");
	EXPECT_EQ(ProbeA->ExitCount, 1);
	EXPECT_EQ(ProbeA->ForcedExitCount, 1);
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_FALSE(FirstMode.IsValid());
	DProbeEditMode::bAvailable = true;
	ASSERT_TRUE(Private::ReleaseClassDefaultObjectsForBatch({DProbeEditMode::StaticClass()}));
	EXPECT_FALSE(ManagerA.Activate("Probe", ModeHostA));
	ManagerB.Synchronize(ModeHostB);
	EXPECT_EQ(ManagerB.GetActiveModeId(), "Select");
	EXPECT_EQ(ProbeB->ForcedExitCount, 1);
}

TEST(FLevelEditorViewportClientTests, RightDragSmoothsLookVelocityAndClearsItOnRelease)
{
	Durin::LevelEditor::FLevelEditorViewportClient Client;
	const auto& Camera = Client.GetCameraTransform();
	const auto Yaw = Camera.GetYaw();
	const auto Pitch = Camera.GetPitch();
	Durin::LevelEditor::FLevelEditorViewportInput Input;
	Input.bFocused = Input.bHovered = Input.bRightMousePressed = Input.bRightMouseDown = true;
	Input.DeltaSeconds = 1.f / 60;
	Input.MouseDelta = {20, -10};
	Client.Update(nullptr, nullptr, Input);
	// Original 60 Hz response to a 3 degree yaw and 1.5 degree pitch step.
	EXPECT_NEAR(Camera.GetYaw(), Yaw + .639184, 1.e-5);
	EXPECT_NEAR(Camera.GetPitch(), Pitch + .319592, 1.e-5);

	Input.bRightMousePressed = Input.bHovered = false;
	Input.MouseDelta = {};
	Client.Update(nullptr, nullptr, Input);
	const auto Smoothed = Camera.GetYaw();
	EXPECT_GT(Smoothed, Yaw + .639184);
	EXPECT_LT(Smoothed, Yaw + 3);
	Input.bRightMouseDown = false;
	Client.Update(nullptr, nullptr, Input);
	EXPECT_EQ(Camera.GetYaw(), Smoothed);
	Input.bHovered = Input.bRightMousePressed = Input.bRightMouseDown = true;
	Client.Update(nullptr, nullptr, Input);
	EXPECT_EQ(Camera.GetYaw(), Smoothed);
}

TEST(FLevelEditorViewportClientTests, SmoothsCombinedFlyNavigationConsistentlyAcrossFrameRates)
{
	Durin::DWorld* World = Durin::NewObject<Durin::DWorld>();
	EXPECT_TRUE(World->InitWorld());
	Durin::DLevel* Level = World->GetPersistentLevel();
	Durin::LevelEditor::FLevelEditorViewportClient SixtyHzClient;
	Durin::LevelEditor::FLevelEditorViewportClient OneTwentyHzClient;

	SimulateFlyNavigation(SixtyHzClient, Level, 1.0f / 60.0f, 60);
	SimulateFlyNavigation(OneTwentyHzClient, Level, 1.0f / 120.0f, 120);

	EXPECT_NEAR(
		SixtyHzClient.GetCameraTransform().GetYaw(),
		OneTwentyHzClient.GetCameraTransform().GetYaw(),
		1.e-4
	);
	EXPECT_NEAR(
		SixtyHzClient.GetCameraTransform().GetPitch(),
		OneTwentyHzClient.GetCameraTransform().GetPitch(),
		1.e-4
	);
	ExpectVectorNear(
		SixtyHzClient.GetCameraTransform().GetLocation(),
		OneTwentyHzClient.GetCameraTransform().GetLocation(),
		1.e-3
	);
}

TEST(FLevelEditorViewportClientTests, CapsFlyMovementAcrossAnAbnormallyLongFrame)
{
	Durin::DWorld* World = Durin::NewObject<Durin::DWorld>();
	EXPECT_TRUE(World->InitWorld());
	Durin::DLevel* Level = World->GetPersistentLevel();
	Durin::LevelEditor::FLevelEditorViewportClient Client;
	const Durin::FVector3 InitialLocation = Client.GetCameraTransform().GetLocation();
	Durin::LevelEditor::FLevelEditorViewportInput Input;
	Input.DeltaSeconds = 1.0f;
	Input.bHovered = true;
	Input.bFocused = true;
	Input.bRightMousePressed = true;
	Input.bRightMouseDown = true;
	Input.bMoveForward = true;

	Client.Update(Level, nullptr, Input);

	const double Distance = Durin::Math::Length(Client.GetCameraTransform().GetLocation() - InitialLocation);
	EXPECT_GT(Distance, 0.0);
	EXPECT_LE(Distance, 5.0 / 30.0);
}

TEST(FLevelEditorViewportClientTests, AdjustsAndClampsFlySpeed)
{
	Durin::LevelEditor::FLevelEditorViewportClient Client;
	Client.SetMovementSpeed(10.0f);
	EXPECT_FLOAT_EQ(Client.GetMovementSpeed(), 10.0f);
	Durin::LevelEditor::FLevelEditorViewportInput Input;
	Input.bHovered = true;
	Input.bFocused = true;
	Input.bRightMousePressed = true;
	Input.bRightMouseDown = true;
	Input.MouseWheel = 1.0f;
	Client.Update(nullptr, nullptr, Input);
	EXPECT_FLOAT_EQ(Client.GetMovementSpeed(), 12.0f);
	Client.SetMovementSpeed(-1.0f);
	EXPECT_FLOAT_EQ(Client.GetMovementSpeed(), 0.05f);
	Client.SetMovementSpeed(20000.0f);
	EXPECT_FLOAT_EQ(Client.GetMovementSpeed(), 10000.0f);
}

TEST(FLevelEditorViewportClientTests, ScrollsPastTheOrbitPivotAlongTheViewDirection)
{
	Durin::LevelEditor::FLevelEditorViewportClient Client;
	const Durin::FVector3 Pivot(200.0, 300.0, 400.0);
	Client.FocusLocation(Pivot);
	const Durin::FVector3 Start = Client.GetCameraTransform().GetLocation();
	const Durin::FVector3 Forward = Client.GetCameraTransform().GetForwardVector();
	const Durin::FVector3 Step = Forward * 1.25;
	Durin::LevelEditor::FLevelEditorViewportInput Input;
	Input.bHovered = true;
	Input.bFocused = true;
	Input.MouseWheel = 1.0f;
	Client.Update(nullptr, nullptr, Input);
	ExpectVectorNear(Client.GetCameraTransform().GetLocation(), Start + Step);
	ExpectVectorNear(Client.GetCameraTransform().GetOrbitPivot(), Pivot);

	for (int Index = 0; Index < 4; ++Index) Client.Update(nullptr, nullptr, Input);
	ExpectVectorNear(Client.GetCameraTransform().GetLocation(), Pivot + Step);
	EXPECT_GT(Durin::Math::Dot(Client.GetCameraTransform().GetOrbitPivot() - Client.GetCameraTransform().GetLocation(), Forward), 0.0);

	Input.MouseWheel = -1.0f;
	Client.Update(nullptr, nullptr, Input);
	ExpectVectorNear(Client.GetCameraTransform().GetLocation(), Pivot);
}

TEST(FLevelEditorViewportClientTests, AltRightDragDolliesWithoutPassingTheOrbitPivot)
{
	Durin::LevelEditor::FLevelEditorViewportClient Client;
	const Durin::FVector3 Pivot(200.0, 300.0, 400.0);
	Client.FocusLocation(Pivot);
	const Durin::FVector3 Forward = Client.GetCameraTransform().GetForwardVector();
	const float FlySpeed = Client.GetMovementSpeed();
	Durin::LevelEditor::FLevelEditorViewportInput Input;
	Input.bHovered = true;
	Input.bFocused = true;
	Input.bAlt = true;
	Input.bRightMousePressed = true;
	Input.bRightMouseDown = true;
	Input.MouseDelta = {10.0f, -200.0f};
	Input.MouseWheel = 1.0f;
	Client.Update(nullptr, nullptr, Input);
	EXPECT_FALSE(Client.IsFlyNavigating());
	EXPECT_FLOAT_EQ(Client.GetMovementSpeed(), FlySpeed);
	ExpectVectorNear(Client.GetCameraTransform().GetLocation(), Pivot - Forward * 0.05);
	ExpectVectorNear(Client.GetCameraTransform().GetOrbitPivot(), Pivot);

	Input.bRightMousePressed = false;
	Input.MouseDelta = {0.0f, 50.0f};
	Client.Update(nullptr, nullptr, Input);
	ExpectVectorNear(Client.GetCameraTransform().GetLocation(), Pivot - Forward * 0.55);
}

TEST(FLevelEditorViewportClientTests, SubmitsVisualizerForActorWithoutStaticMeshAsHitProxies)
{
	auto& Registry = Durin::LevelEditor::FLevelEditorCustomizationRegistry::Get();
	FCustomizationGuard Guard{Registry.RegisterComponentVisualizer(Durin::DCameraComponent::StaticClass(), std::make_shared<FTestComponentVisualizer>())};
	ASSERT_TRUE(Guard.Handle);
	Durin::DWorld* World = Durin::NewObject<Durin::DWorld>();
	EXPECT_TRUE(World->InitWorld());
	Durin::DLevel* Level = World->GetPersistentLevel();
	Durin::LevelEditor::FLevelEditorViewportClient Client;
	Durin::ACameraActor* Camera = Level->SpawnActor<Durin::ACameraActor>("Camera");
	ASSERT_NE(Camera, nullptr);
	Camera->GetCameraComponent()->SetWorldLocation(Client.GetCameraTransform().GetLocation() + Client.GetCameraTransform().GetForwardVector() * 5.0);
	Durin::FSceneView PickView;
	ASSERT_TRUE(Client.BuildViewMatrices(800, 600, PickView));
	auto Backend = std::make_unique<FCaptureHitProxyBackend>();
	auto* Capture = Backend.get();
	Durin::LevelEditor::FViewportPickingTestAccess::SetBackend(Client, std::move(Backend));
	const Durin::LevelEditor::FViewportPickResult Pick = Client.PickViewport(Level, PickView, {400.0f, 300.0f});
	ASSERT_EQ(Pick.Status, Durin::LevelEditor::EViewportPickStatus::Completed);
	ASSERT_FALSE(Capture->Captured.Overlays.empty());
	ASSERT_TRUE(Pick.Hit);
	EXPECT_EQ(Pick.Hit->Actor.Get(), Camera);
	EXPECT_EQ(Pick.Hit->Kind, Durin::LevelEditor::EViewportPickHitKind::EditorVisualization);
	EXPECT_FALSE(Capture->Captured.Overlays.front().bForeground);
}

TEST(FLevelEditorViewportClientTests, SubmitsPlayerStartActorVisualizerWithoutSceneGeometryAsHitProxies)
{
	auto& Registry = Durin::LevelEditor::FLevelEditorCustomizationRegistry::Get();
	FCustomizationGuard Guard{Registry.RegisterActorVisualizer(
		Durin::APlayerStart::StaticClass(), Durin::LevelEditor::CreatePlayerStartActorVisualizer())};
	ASSERT_TRUE(Guard.Handle);
	Durin::DWorld* World = Durin::NewObject<Durin::DWorld>();
	EXPECT_TRUE(World->InitWorld());
	Durin::DLevel* Level = World->GetPersistentLevel();
	Durin::LevelEditor::FLevelEditorViewportClient Client;
	auto* PlayerStart = Level->SpawnActor<Durin::APlayerStart>("PlayerStart");
	ASSERT_NE(PlayerStart, nullptr);
	PlayerStart->GetRootComponent()->SetWorldLocation(
		Client.GetCameraTransform().GetLocation() + Client.GetCameraTransform().GetForwardVector() * 5.0);
	Durin::FSceneView PickView;
	ASSERT_TRUE(Client.BuildViewMatrices(800, 600, PickView));
	auto Backend = std::make_unique<FCaptureHitProxyBackend>();
	auto* Capture = Backend.get();
	Durin::LevelEditor::FViewportPickingTestAccess::SetBackend(Client, std::move(Backend));
	const Durin::LevelEditor::FViewportPickResult Pick =
		Client.PickViewport(Level, PickView, {400.0f, 300.0f});
	ASSERT_EQ(Pick.Status, Durin::LevelEditor::EViewportPickStatus::Completed);
	ASSERT_FALSE(Capture->Captured.Overlays.empty());
	ASSERT_TRUE(Pick.Hit);
	EXPECT_EQ(Pick.Hit->Actor.Get(), PlayerStart);
	EXPECT_EQ(Pick.Hit->Kind, Durin::LevelEditor::EViewportPickHitKind::EditorVisualization);
	EXPECT_TRUE(Capture->Captured.Overlays.front().bForeground);
}

TEST(FLevelEditorViewportClientTests, ResetsIndependentViewUnlessSavedStateExists)
{
	Durin::DWorld* World = Durin::NewObject<Durin::DWorld>();
	EXPECT_TRUE(World->InitWorld());
	Durin::DLevel* Level = World->GetPersistentLevel();
	Durin::ACameraActor* Camera = Level->SpawnActor<Durin::ACameraActor>("Camera");
	ASSERT_NE(Camera, nullptr);
	Camera->GetCameraComponent()->SetWorldLocation({100.0, 200.0, 300.0});
	Durin::LevelEditor::FLevelEditorViewportClient Client;
	Client.InitializeForLevel(Level);
	ExpectVectorNear(Client.GetCameraTransform().GetLocation(), Durin::LevelEditor::FLevelViewportCameraState{}.Location);
	EXPECT_FLOAT_EQ(Client.GetNearClip(), Durin::LevelEditor::FLevelEditorViewportClient::DefaultNearClip);
	EXPECT_FLOAT_EQ(Client.GetFarClip(), Durin::LevelEditor::FLevelEditorViewportClient::DefaultFarClip);
	Durin::LevelEditor::FLevelViewportCameraState Saved;
	Saved.Location = {8.0, 9.0, 10.0};
	Saved.OrbitPivot = {1.0, 2.0, 3.0};
	Saved.NearClip = 2.0f;
	Saved.FarClip = 10000.0f;
	Saved.ViewFadeStart = 7000.0f;
	Saved.ViewRenderDistance = 9000.0f;
	Client.InitializeForLevel(Level, &Saved);
	ExpectVectorNear(Client.GetCameraTransform().GetLocation(), Saved.Location);
	EXPECT_FLOAT_EQ(Client.GetNearClip(), Saved.NearClip);
	EXPECT_FLOAT_EQ(Client.GetFarClip(), Saved.FarClip);
	EXPECT_FLOAT_EQ(Client.GetViewFadeStart(), Saved.ViewFadeStart);
	EXPECT_FLOAT_EQ(Client.GetViewRenderDistance(), Saved.ViewRenderDistance);
	Client.InitializeForLevel(Level);
	EXPECT_FLOAT_EQ(Client.GetNearClip(), Durin::LevelEditor::FLevelEditorViewportClient::DefaultNearClip);
	EXPECT_FLOAT_EQ(Client.GetFarClip(), Durin::LevelEditor::FLevelEditorViewportClient::DefaultFarClip);
}

TEST(FTransformGizmoTests, BuildsNativeOverlayForSelectedActorModes)
{
	Durin::DPackage* Package = MakeRevisionTestPackage("GizmoPackage");
	Durin::DWorld* World = Durin::NewObject<Durin::DWorld>(Package, "GizmoWorld");
	EXPECT_TRUE(World->InitWorld({.Type = Durin::EWorldType::Editor}));
	ASSERT_EQ(Package->FindTopLevelAsset(World->GetFName()), World);
	Durin::DLevel* Level = World->GetPersistentLevel();
	Durin::ACameraActor* Actor = Level->SpawnActor<Durin::ACameraActor>("Selected");
	ASSERT_NE(Actor, nullptr);
	Durin::LevelEditor::FLevelEditorContext Context;
	Durin::Tests::FLevelEditorModeTestHost ModeHost(Context, Durin::NewObject<Durin::DAssetEditorSubsystem>());
	Context.SynchronizeWorld(World);
	Context.GetMutableSelectionSet().SelectActor(Actor);
	Durin::LevelEditor::FLevelEditorViewportClient Client;
	Durin::FSceneView View;
	ASSERT_TRUE(Client.CalcSceneView(800, 600, View));
	Durin::LevelEditor::FLevelEditorViewportInput Input;
	Input.ViewportSize = {800.0f, 600.0f};
	const auto UpdateActorGizmo = [&](const Durin::FSceneView& InputView, const Durin::LevelEditor::FLevelEditorViewportInput& GestureInput, Durin::DTransactor* Transactions) {
		return Client.UpdateTransform(ModeHost, InputView, GestureInput, Transactions);
	};
	UpdateActorGizmo(View, Input, nullptr);

	Durin::FSceneView TranslateView;
	ASSERT_TRUE(Client.CalcSceneView(800, 600, TranslateView));
	EXPECT_GE(TranslateView.OverlayPrimitives.size(), 6u);
	ASSERT_FALSE(TranslateView.OverlayPrimitives.empty());
	ExpectVectorNear(Durin::FVector3(TranslateView.OverlayPrimitives.front().LocalToWorld[3]), Actor->GetActorTransform().Translation);
	const Durin::FVector3 InitialLocation = Actor->GetActorTransform().Translation;
	const Durin::FVector3 XHandlePoint = Durin::FVector3(TranslateView.OverlayPrimitives.front().LocalToWorld * Durin::FVector4(0.65, 0.0, 0.0, 1.0));
	Durin::FVector2f CenterScreen;
	Durin::FVector2f HandleScreen;
	ASSERT_TRUE(Client.ProjectWorldToViewport(InitialLocation, {800.0f, 600.0f}, CenterScreen));
	ASSERT_TRUE(Client.ProjectWorldToViewport(XHandlePoint, {800.0f, 600.0f}, HandleScreen));
	Durin::Tests::FTestEditorTransactorOwner TransformTransactions;
	Package->ClearDirty();
	Durin::LevelEditor::FLevelEditorViewportInput DragInput;
	DragInput.bFocused = true;
	DragInput.bHovered = true;
	DragInput.bLeftMousePressed = true;
	DragInput.bLeftMouseDown = true;
	DragInput.ViewportSize = {800.0f, 600.0f};
	DragInput.MousePosition = HandleScreen;
	ModeHost.OnEndModeTransform = [&](bool bDeactivating) { Client.EndModeTransform(bDeactivating); };
	Durin::LevelEditor::FEditorModeTools Modes;
	ModeHost.GetAssetEditorSubsystem()->RegisterEditorModes();
	const auto BeforePress = Client.GetCameraTransform().GetLocation();
	DragInput.MouseWheel = 1.0f;
	Client.ProcessInput(ModeHost, Modes, TransformTransactions.Get(), DragInput, 800, 600);
	ExpectVectorNear(Client.GetCameraTransform().GetLocation(), BeforePress);
	DragInput.MouseWheel = 0.0f;
	ASSERT_TRUE(Client.GetTransformGizmo().IsDragging());
	DragInput.bLeftMousePressed = false;
	const auto PreviousCamera = Client.GetCameraTransform().GetLocation();
	Client.MoveCameraLocal({0, 0.35, 0});
	DragInput.ViewportSize = {960, 400};
	Durin::FSceneView InputView;
	ASSERT_TRUE(Client.BuildViewMatrices(960, 400, InputView));
	const Durin::FVector3 Delta = Durin::FVectorConstants::Forward * 0.5;
	ASSERT_TRUE(Durin::SceneViewProjection::ProjectWorldToViewport(InputView, XHandlePoint + Delta, DragInput.MousePosition));
	UpdateActorGizmo(InputView, DragInput, TransformTransactions.Get());
	ExpectVectorNear(Actor->GetActorTransform().Translation, InitialLocation + Delta, 0.001);
	Durin::FSceneView DraggedView;
	ASSERT_TRUE(Client.CalcSceneView(960, 400, DraggedView));
	EXPECT_EQ(DraggedView.ViewProjectionMatrix, InputView.ViewProjectionMatrix);
	ExpectVectorNear(Durin::FVector3(DraggedView.OverlayPrimitives.front().LocalToWorld[3]), Actor->GetActorTransform().Translation);
	EXPECT_TRUE(Package->IsDirty());
	Modes.DeactivateAllModes();
	EXPECT_EQ(Modes.GetActiveMode(), nullptr);
	EXPECT_FALSE(Client.GetTransformGizmo().IsDragging());
	ExpectVectorNear(Actor->GetActorTransform().Translation, InitialLocation);
	EXPECT_FALSE(Package->IsDirty());
	EXPECT_FALSE(TransformTransactions->CanUndo());

	Client.SetCameraLocation(PreviousCamera);
	DragInput.ViewportSize = {800, 600};
	DragInput.bCancel = false;
	DragInput.bLeftMousePressed = true;
	DragInput.bLeftMouseDown = true;
	DragInput.MousePosition = HandleScreen;
	ASSERT_GE(TransformTransactions->Begin("Property", "Edit Color"), 0);
	ASSERT_FALSE(UpdateActorGizmo(TranslateView, DragInput, TransformTransactions.Get()));
	EXPECT_FALSE(Client.GetTransformGizmo().IsDragging());
	EXPECT_FALSE(Client.GetTransformGizmo().IsHovered());
	EXPECT_TRUE(TransformTransactions->IsActive());
	TransformTransactions->End();
	UpdateActorGizmo(TranslateView, DragInput, TransformTransactions.Get());
	ASSERT_TRUE(Client.GetTransformGizmo().IsDragging());
	DragInput.bLeftMousePressed = false;
	DragInput.bLeftMouseDown = false;
	UpdateActorGizmo(TranslateView, DragInput, TransformTransactions.Get());
	EXPECT_FALSE(Package->IsDirty());
	EXPECT_FALSE(TransformTransactions->CanUndo());
	EXPECT_EQ(TransformTransactions->GetQueueLength(), 0u);

	auto* Peer = Level->SpawnActor<Durin::ACameraActor>("Peer");
	ASSERT_NE(Peer, nullptr);
	auto* Third = Level->SpawnActor<Durin::ACameraActor>("OtherSelection");
	ASSERT_NE(Third, nullptr);
	const Durin::FVector3 ThirdLocation(7.0, 3.0, 5.0);
	ASSERT_TRUE(Third->SetActorLocation(ThirdLocation));
	Context.GetMutableSelectionSet().SetSelectedActors({Actor, Peer}, Actor);
	Package->ClearDirty();
	DragInput.bCancel = false;
	DragInput.bLeftMousePressed = true;
	DragInput.bLeftMouseDown = true;
	DragInput.MousePosition = HandleScreen;
	UpdateActorGizmo(TranslateView, DragInput, TransformTransactions.Get());
	ASSERT_TRUE(Client.GetTransformGizmo().IsDragging());
	DragInput.bLeftMousePressed = false;
	DragInput.MousePosition += Durin::Math::Normalize(HandleScreen - CenterScreen) * 30.0f;
	UpdateActorGizmo(TranslateView, DragInput, TransformTransactions.Get());
	DragInput.bLeftMouseDown = false;
	UpdateActorGizmo(TranslateView, DragInput, TransformTransactions.Get());
	EXPECT_TRUE(Package->IsDirty());
	EXPECT_EQ(TransformTransactions->GetUndoContext().Description, "Translate 2 Actors");
	const auto* Edit = TransformTransactions->GetTransaction(0);
	ASSERT_NE(Edit, nullptr);
	EXPECT_TRUE(Edit->ContainsObject(Package));
	EXPECT_FALSE(Edit->ContainsObject(Actor));
	EXPECT_FALSE(Edit->ContainsObject(Peer));
	EXPECT_TRUE(Edit->ContainsObject(Actor->GetRootComponent()));
	EXPECT_TRUE(Edit->ContainsObject(Peer->GetRootComponent()));
	const auto Dragged = Actor->GetActorTransform().Translation;
	EXPECT_GT(Durin::Math::Length(Dragged - InitialLocation), 0.001);
	ExpectVectorNear(Peer->GetActorTransform().Translation, Dragged);
	Context.GetMutableSelectionSet().SelectActor(Third);
	ASSERT_FALSE(UpdateActorGizmo(TranslateView, Input, TransformTransactions.Get()));
	ASSERT_TRUE(TransformTransactions->Undo());
	EXPECT_FALSE(Package->IsDirty());
	ExpectVectorNear(Actor->GetActorTransform().Translation, InitialLocation);
	ExpectVectorNear(Peer->GetActorTransform().Translation, InitialLocation);
	ExpectVectorNear(Third->GetActorTransform().Translation, ThirdLocation);
	ASSERT_TRUE(TransformTransactions->Redo());
	ExpectVectorNear(Actor->GetActorTransform().Translation, Dragged);
	ExpectVectorNear(Peer->GetActorTransform().Translation, Dragged);
	ExpectVectorNear(Third->GetActorTransform().Translation, ThirdLocation);
	Context.GetMutableSelectionSet().SelectActor(Actor);
	EXPECT_TRUE(Package->IsDirty());

	Client.GetTransformGizmo().SetMode(Durin::LevelEditor::ETransformGizmoMode::Rotate);
	Durin::FSceneView RotateView;
	ASSERT_TRUE(Client.CalcSceneView(800, 600, RotateView));
	EXPECT_EQ(RotateView.OverlayPrimitives.size(), 3u);
	Client.GetTransformGizmo().SetMode(Durin::LevelEditor::ETransformGizmoMode::Scale);
	EXPECT_EQ(Client.GetTransformGizmo().GetSpace(), Durin::LevelEditor::ETransformGizmoSpace::World);
	EXPECT_EQ(Client.GetTransformGizmo().GetEffectiveSpace(), Durin::LevelEditor::ETransformGizmoSpace::Local);
	Client.GetTransformGizmo().SetSpace(Durin::LevelEditor::ETransformGizmoSpace::Parent);
	EXPECT_EQ(Client.GetTransformGizmo().GetSpace(), Durin::LevelEditor::ETransformGizmoSpace::Parent);
	EXPECT_EQ(Client.GetTransformGizmo().GetEffectiveSpace(), Durin::LevelEditor::ETransformGizmoSpace::Local);
	Actor->GetRootComponent()->SetWorldRotation(Durin::Math::MakeQuaternionFromAxisAngleRadians(
		Durin::Math::HalfPi<Durin::FReal>(), Durin::FVectorConstants::Up));
	Context.GetMutableSelectionSet().SetSelectedActors({Peer, Actor}, Actor);
	UpdateActorGizmo(RotateView, Input, nullptr);
	Durin::FSceneView ScaleView;
	ASSERT_TRUE(Client.CalcSceneView(800, 600, ScaleView));
	EXPECT_EQ(ScaleView.OverlayPrimitives.size(), 7u);
	ASSERT_FALSE(ScaleView.OverlayPrimitives.empty());
	ExpectVectorNear(
		Durin::Math::Normalize(Durin::FVector3(ScaleView.OverlayPrimitives.front().LocalToWorld[0])),
		Durin::FVectorConstants::Right);
	Client.GetTransformGizmo().SetMode(Durin::LevelEditor::ETransformGizmoMode::Translate);
	EXPECT_EQ(Client.GetTransformGizmo().GetEffectiveSpace(), Durin::LevelEditor::ETransformGizmoSpace::Parent);

	Durin::ACameraActor* Parent = Level->SpawnActor<Durin::ACameraActor>("Parent");
	ASSERT_NE(Parent, nullptr);
	Actor->GetRootComponent()->SetWorldRotation(Durin::FQuatConstants::Identity);
	Parent->GetRootComponent()->SetWorldRotation(Durin::Math::MakeQuaternionFromAxisAngleRadians(
		Durin::Math::HalfPi<Durin::FReal>(), Durin::FVectorConstants::Up));
	Context.GetMutableSelectionSet().SelectActor(Actor);
	ASSERT_TRUE(Actor->AttachToActor(Parent, Durin::EAttachmentTransformRule::KeepWorld));
	UpdateActorGizmo(ScaleView, Input, nullptr);
	Durin::FSceneView ParentView;
	ASSERT_TRUE(Client.CalcSceneView(800, 600, ParentView));
	ASSERT_FALSE(ParentView.OverlayPrimitives.empty());
	ExpectVectorNear(
		Durin::Math::Normalize(Durin::FVector3(ParentView.OverlayPrimitives.front().LocalToWorld[0])),
		Durin::FVectorConstants::Right);
	auto* Replacement = Durin::Cast<Durin::DSceneComponent>(Actor->AddInstanceComponent(Durin::DSceneComponent::StaticClass(), "ReplacementRoot"));
	ASSERT_NE(Replacement, nullptr);
	ASSERT_TRUE(Actor->SetRootComponent(Replacement));
	ASSERT_TRUE(TransformTransactions->Undo());
	ExpectVectorNear(Peer->GetActorTransform().Translation, InitialLocation);
	EXPECT_EQ(Actor->GetRootComponent(), Replacement);
}

TEST(FLevelEditorViewportClientTests, BuildsComponentOrientedSelectionBounds)
{
	Durin::DWorld* World = Durin::NewObject<Durin::DWorld>();
	EXPECT_TRUE(World->InitWorld());
	Durin::DLevel* Level = World->GetPersistentLevel();
	Durin::DStaticMesh* Mesh = Durin::Testing::CreateDebugTriangle(Level);
	Durin::AStaticMeshActor* Actor = Level->SpawnActor<Durin::AStaticMeshActor>("SelectedMesh");
	ASSERT_NE(Actor, nullptr);
	Durin::DStaticMeshComponent* Component = Actor->GetStaticMeshComponent();
	Component->SetStaticMesh(Mesh);
	Component->SetWorldLocation({3.0, 4.0, 5.0});
	Component->SetWorldRotation(Durin::Math::MakeQuaternionFromAxisAngleDegrees(
		35.0, Durin::FVector3(0.0, 0.0, 1.0)));
	Component->SetWorldScale3D({2.0, 0.5, 1.5});

	auto* Spline = Durin::Cast<Durin::DSplineMeshComponent>(
		Actor->AddInstanceComponent(Durin::DSplineMeshComponent::StaticClass(), "SelectionSpline"));
	ASSERT_NE(Spline, nullptr);
	auto Params = Spline->GetSplineMeshParams();
	Params.EndPosition = {25.0, 10.0, 5.0};
	Spline->SetSplineMeshParams(Params, false);
	Spline->SetStaticMesh(Mesh);
	const auto State = Spline->GetDerivedState();
	ASSERT_TRUE(State && State->IsValid());

	std::vector<Durin::TObjectPtr<Durin::AActor>> Selection;
	Selection.emplace_back(Actor);
	Durin::LevelEditor::FLevelEditorViewportClient Client;
	Client.SetSelectedActors(Selection, Actor);
	Durin::FSceneView View;
	ASSERT_TRUE(Client.CalcSceneView(800, 600, View));
	std::vector<const Durin::FSimpleElementLine*> BoundsLines;
	for (const Durin::FSimpleElement& Element : View.SimpleElements.GetElements())
	{
		if (Element.Type == Durin::ESimpleElementType::Line
			&& Element.DepthPriorityGroup
				== Durin::ESceneDepthPriorityGroup::World)
		{
			BoundsLines.push_back(
				&std::get<Durin::FSimpleElementLine>(Element.Value));
		}
	}
	// Flat debug geometry collapses four box edges; PDI rejects those zero-length lines.
	ASSERT_GE(BoundsLines.size(), 8u);
	const Durin::FStaticMeshRenderData* RenderData = Mesh->GetRenderData();
	ASSERT_NE(RenderData, nullptr);
	const Durin::FMatrix LocalToWorld = Component->GetRenderMatrix();
	const Durin::FVector3 ExpectedMin = Durin::FVector3(
		LocalToWorld * Durin::FVector4(RenderData->LocalBounds.Min, 1.0));
	const Durin::FVector3 ExpectedMax = Durin::FVector3(
		LocalToWorld * Durin::FVector4(RenderData->LocalBounds.Max, 1.0));
	const auto ContainsPoint = [&BoundsLines](const Durin::FVector3& Expected) {
		return std::ranges::any_of(BoundsLines, [&Expected](const auto* Line) {
			return Durin::Math::Length(Line->Start - Expected) < 1.e-6
				|| Durin::Math::Length(Line->End - Expected) < 1.e-6;
		});
	};
	EXPECT_TRUE(ContainsPoint(ExpectedMin));
	EXPECT_TRUE(ContainsPoint(ExpectedMax));
	const auto SplineToWorld = Spline->GetRenderMatrix();
	EXPECT_TRUE(ContainsPoint(Durin::FVector3(SplineToWorld * Durin::FVector4(State->ConservativeLocalBounds.Min, 1.0))));
	EXPECT_TRUE(ContainsPoint(Durin::FVector3(SplineToWorld * Durin::FVector4(State->ConservativeLocalBounds.Max, 1.0))));
	EXPECT_TRUE(std::ranges::all_of(BoundsLines, [](const auto* Line) {
		return Line->Color == Durin::FVector4f(1.0f, 0.72f, 0.19f, 1.0f);
	}));
}


TEST(FViewportSelectionTests, PrefersViewportClientThenPlayerViewAndFallsBackToPawnEyes)
{
	FTestEngine Engine;
	FTestViewportClient Client;
	Client.SetViewSettings({
		.Mode = {
			.RenderMode = Durin::ERenderMode::Unlit,
			.RasterMode = Durin::ERasterMode::Wireframe,
		},
		.PostProcess = {.bEnableFXAA = false, .ExposureEV = -2.0f},
		.DirectionalShadow = {
			.bAllowContactShadows = false,
			.DiagnosticMode =
				Durin::EDirectionalShadowDiagnosticMode::CascadeIndex,
		},
	});
	auto ClientViewport = Durin::FSceneViewport::CreateOffscreen(&Client);
	Engine.SetTestViewport(ClientViewport);
	const Durin::FSceneView ClientView = Engine.BuildMainSceneView(640, 480);
	ExpectVectorNear(ClientView.ViewLocation, {11.0, 12.0, 13.0});
	EXPECT_FALSE(ClientView.Settings.PostProcess.bEnableFXAA);
	EXPECT_FALSE(ClientView.Settings.DirectionalShadow.bAllowContactShadows);
	EXPECT_FLOAT_EQ(ClientView.Settings.PostProcess.ExposureEV, -2.0f);
	EXPECT_EQ(ClientView.Settings.Mode.RenderMode, Durin::ERenderMode::Unlit);
	EXPECT_EQ(ClientView.Settings.Mode.RasterMode, Durin::ERasterMode::Wireframe);
	EXPECT_EQ(
		ClientView.Settings.DirectionalShadow.DiagnosticMode,
		Durin::EDirectionalShadowDiagnosticMode::CascadeIndex);

	Client.SetViewSettings({});
	EXPECT_EQ(ClientView.Settings.Mode.RenderMode, Durin::ERenderMode::Unlit);
	EXPECT_EQ(
		Engine.BuildMainSceneView(640, 480).Settings.Mode.RenderMode,
		Durin::ERenderMode::Lit);

	Durin::DWorld* World = Durin::NewObject<Durin::DWorld>(&Engine, "ViewportTestWorld");
	EXPECT_TRUE(World->InitWorld());
	Durin::DLevel* Level = World->GetPersistentLevel();
	Durin::ACameraActor* CameraActor = Level->SpawnActor<Durin::ACameraActor>("Camera");
	ASSERT_NE(CameraActor, nullptr);
	CameraActor->GetCameraComponent()->SetWorldLocation({7.0, 8.0, 9.0});
	CameraActor->bAutoActivateForPlayer = true;
	Durin::ACameraActor* ControllerCamera = Level->SpawnActor<Durin::ACameraActor>("ControllerCamera");
	ASSERT_NE(ControllerCamera, nullptr);
	ControllerCamera->GetCameraComponent()->SetWorldLocation({21.0, 22.0, 23.0});
	ASSERT_NE(Level->SpawnActor<Durin::APlayerStart>("Start"), nullptr);
	ASSERT_TRUE(World->TryStartPlay(Durin::AGameMode::StaticClass()));
	ASSERT_TRUE(World->GetLocalPlayerController());
	EXPECT_EQ(World->GetLocalPlayerController()->GetViewTarget(), CameraActor);
	World->GetLocalPlayerController()->SetViewTarget(ControllerCamera);
	ASSERT_EQ(World->GetPlayState(), Durin::EWorldPlayState::Playing);
	ASSERT_TRUE(Engine.SetWorld(World));
	Durin::FViewportClient FallbackClient;
	FallbackClient.SetViewSettings({
		.Mode = {
			.RenderMode = Durin::ERenderMode::Unlit,
			.RasterMode = Durin::ERasterMode::Wireframe,
		},
		.PostProcess = {.bEnableFXAA = false, .ExposureEV = 1.5f},
		.DirectionalShadow = {
			.bAllowContactShadows = false,
			.DiagnosticMode =
				Durin::EDirectionalShadowDiagnosticMode::CascadeIndex,
		},
	});
	Engine.SetTestViewport(Durin::FSceneViewport::CreateOffscreen(&FallbackClient));
	const Durin::FSceneView FallbackView = Engine.BuildMainSceneView(640, 480);
	EXPECT_TRUE(FallbackView.bDiscardHistory);
	EXPECT_FALSE(Engine.BuildMainSceneView(640, 480).bDiscardHistory);
	ExpectVectorNear(FallbackView.ViewLocation, {21.0, 22.0, 23.0});
	EXPECT_FALSE(FallbackView.Settings.PostProcess.bEnableFXAA);
	EXPECT_FALSE(FallbackView.Settings.DirectionalShadow.bAllowContactShadows);
	EXPECT_FLOAT_EQ(FallbackView.Settings.PostProcess.ExposureEV, 1.5f);
	EXPECT_EQ(FallbackView.Settings.Mode.RenderMode, Durin::ERenderMode::Unlit);
	EXPECT_EQ(FallbackView.Settings.Mode.RasterMode, Durin::ERasterMode::Wireframe);
	EXPECT_EQ(
		FallbackView.Settings.DirectionalShadow.DiagnosticMode,
		Durin::EDirectionalShadowDiagnosticMode::CascadeIndex);

	ASSERT_TRUE(World->DestroyActor(ControllerCamera));
	const auto SwitchedCamera = Engine.BuildMainSceneView(640, 480);
	ExpectVectorNear(SwitchedCamera.ViewLocation, {0.0, 0.0, 0.0});
	EXPECT_TRUE(SwitchedCamera.bDiscardHistory);
	EXPECT_FALSE(Engine.BuildMainSceneView(640, 480).bDiscardHistory);
	Engine.SetTestViewport(nullptr);
	ExpectVectorNear(Engine.BuildMainSceneView(640, 480).ViewLocation, {0.0, 0.0, 0.0});
	World->EndPlay();
	ASSERT_TRUE(Engine.SetWorld(nullptr));
	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FViewportSelectionTests, WorldThenCameraExposureMatchesPreviewAndResetsPerView)
{
	using namespace Durin;
	FTestEngine Engine;
	auto* World = NewObject<DWorld>(&Engine, "ExposureWorld");
	ASSERT_TRUE(World->InitWorld());
	auto* Actor = World->SpawnActor<ACameraActor>();
	auto* Volume = World->SpawnActor<APostProcessVolume>();
	ASSERT_TRUE(Actor && Volume);
	Actor->bAutoActivateForPlayer = true;
	ASSERT_TRUE(Engine.SetWorld(World));
	auto* Camera = Actor->GetCameraComponent();
	Camera->PostProcessSettings.bOverride_ExposureEV = true;
	Camera->PostProcessSettings.ExposureEV = 3.f;
	Volume->Settings.bOverride_ExposureEV = true;
	Volume->Settings.ExposureEV = 2.f;
	Volume->BlendWeight = .5f;
	Volume->BlendRadius = 0.;
	LevelEditor::FCameraPreviewViewportClient Preview;
	Preview.SetCamera(Camera);
	const auto CheckViews = [&](float Expected) {
		EXPECT_FLOAT_EQ(Engine.BuildMainSceneView(640, 480).Settings.PostProcess.ExposureEV, Expected);
		FSceneView View;
		ASSERT_TRUE(Preview.CalcSceneView(640, 480, View));
		EXPECT_FLOAT_EQ(View.Settings.PostProcess.ExposureEV, Expected);
	};
	CheckViews(3.f);
	Camera->PostProcessBlendWeight = .25f;
	CheckViews(1.5f);
	Camera->PostProcessBlendWeight = 0.f;
	CheckViews(1.f);
	FSceneViewFamily Family;
	for (double X : {0., 10.})
	{
		FSceneViewInitOptions Options(Family);
		Options.PostProcessWorld = World;
		Options.ViewLocation.x = X;
		AddSceneView(std::move(Options));
	}
	ASSERT_EQ(Family.GetViews().size(), 2u);
	EXPECT_FLOAT_EQ(Family.GetViews()[0].Settings.PostProcess.ExposureEV, 1.f);
	EXPECT_FLOAT_EQ(Family.GetViews()[1].Settings.PostProcess.ExposureEV, 0.f);
	Camera->SetWorldLocation({10., 0., 0.});
	CheckViews(0.f);
	Volume->SetUnbound(true);
	CheckViews(1.f);
	ASSERT_TRUE(World->DestroyActor(Volume));
	CheckViews(0.f);
	ASSERT_TRUE(Engine.SetWorld(nullptr));
	MarkObjectHierarchyAsGarbage(World);
	CollectGarbage(EObjectFlags::Standalone);
}

TEST(FViewportSelectionTests, ConstrainedCameraBuildsCenteredContentRect)
{
	FTestEngine Engine;
	Durin::DWorld* World = Durin::NewObject<Durin::DWorld>(&Engine, "ConstrainedViewportWorld");
	EXPECT_TRUE(World->InitWorld());
	Durin::DLevel* Level = World->GetPersistentLevel();
	Durin::ACameraActor* CameraActor = Level->SpawnActor<Durin::ACameraActor>("Camera");
	ASSERT_NE(CameraActor, nullptr);
	CameraActor->bAutoActivateForPlayer = true;
	ASSERT_TRUE(Engine.SetWorld(World));

	Durin::FSceneView View = Engine.BuildMainSceneView(800, 600);
	EXPECT_EQ(View.ViewRect.X, 0u);
	EXPECT_EQ(View.ViewRect.Y, 0u);
	EXPECT_EQ(View.ViewRect.Width, 800u);
	EXPECT_EQ(View.ViewRect.Height, 600u);

	CameraActor->GetCameraComponent()->SetAspectRatio(Durin::ECameraAspectRatioMode::Ratio16By9, 16.0f / 9.0f);
	View = Engine.BuildMainSceneView(800, 600);
	EXPECT_EQ(View.ViewRect.X, 0u);
	EXPECT_EQ(View.ViewRect.Y, 75u);
	EXPECT_EQ(View.ViewRect.Width, 800u);
	EXPECT_EQ(View.ViewRect.Height, 450u);
	EXPECT_FLOAT_EQ(View.AspectRatioConstraint, 16.0f / 9.0f);
	ASSERT_TRUE(Engine.SetWorld(nullptr));
	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FCameraPreviewViewportClientTests, BuildsViewFromAssignedCameraAndRejectsMissingCamera)
{
	Durin::DWorld* World = Durin::NewObject<Durin::DWorld>();
	EXPECT_TRUE(World->InitWorld());
	Durin::DLevel* Level = World->GetPersistentLevel();
	Durin::ACameraActor* CameraActor = Level->SpawnActor<Durin::ACameraActor>("PreviewCamera");
	ASSERT_NE(CameraActor, nullptr);
	CameraActor->GetCameraComponent()->SetWorldLocation({3.0, 4.0, 5.0});

	Durin::LevelEditor::FCameraPreviewViewportClient Client;
	Durin::FSceneView View;
	EXPECT_FALSE(Client.CalcSceneView(320, 180, View));
	Client.SetCamera(CameraActor->GetCameraComponent());
	ASSERT_TRUE(Client.CalcSceneView(320, 180, View));
	EXPECT_EQ(View.ViewRect.Width, 320u);
	EXPECT_EQ(View.ViewRect.Height, 180u);
	ExpectVectorNear(View.ViewLocation, {3.0, 4.0, 5.0});
	CameraActor->GetCameraComponent()->SetAspectRatio(Durin::ECameraAspectRatioMode::Ratio4By3, 4.0f / 3.0f);
	Durin::FSceneViewFamily Family;
	Durin::FSceneViewInitOptions Options(Family);
	const Durin::FSceneViewRect AssignedRect{320, 0, 320, 180};
	Options.UnconstrainedViewRect = AssignedRect;
	ASSERT_TRUE(Client.CalcSceneViewInitOptions(320, 180, Options));
	AddSceneView(std::move(Options));
	ASSERT_EQ(Family.GetViews().size(), 1u);
	const auto& Submitted = Family.GetViews().front();
	EXPECT_EQ(Submitted.UnconstrainedViewRect, AssignedRect);
	EXPECT_EQ(Submitted.ViewRect, Durin::FSceneViewRect{});
	ExpectVectorNear(Submitted.ViewLocation, {3.0, 4.0, 5.0});
	EXPECT_EQ(Submitted.ViewProjectionMatrix, Submitted.ProjectionMatrix * Submitted.ViewMatrix);
	EXPECT_NEAR(std::abs(Submitted.ProjectionMatrix[2][1] / Submitted.ProjectionMatrix[1][0]), 4.0f / 3.0f, 1.e-5f);
}

TEST(FTransformGizmoTests, EdgeOnTranslationPlaneDoesNotCaptureItsProjectedExtension)
{
	using namespace Durin;
	using namespace Durin::LevelEditor;
	auto* World = NewObject<DWorld>();
	ASSERT_TRUE(World->InitWorld({.Type = EWorldType::Editor}));
	auto* Actor = World->GetPersistentLevel()->SpawnActor<ACameraActor>("EdgeOn");
	ASSERT_NE(Actor, nullptr);
	FLevelEditorContext Context;
	Tests::FLevelEditorModeTestHost Host(Context, NewObject<DAssetEditorSubsystem>());
	Context.SynchronizeWorld(World);
	Context.GetMutableSelectionSet().SelectActor(Actor);
	FLevelEditorViewportClient Client;
	Client.SetCameraPose(Actor->GetActorTransform().Translation - FVectorConstants::Forward * 5.0, FQuatConstants::Identity);
	FSceneView View;
	ASSERT_TRUE(Client.BuildViewMatrices(800, 600, View));
	FLevelEditorViewportInput Input;
	Input.bHovered = Input.bFocused = Input.bLeftMousePressed = Input.bLeftMouseDown = true;
	Input.MousePosition = {650, 300};
	EXPECT_FALSE(Client.UpdateTransform(Host, View, Input, nullptr));
	EXPECT_FALSE(Client.GetTransformGizmo().IsHovered());
	EXPECT_FALSE(Client.GetTransformGizmo().IsDragging());
	// The same line still contains a usable Y axis.
	Input.MousePosition = {480, 300};
	EXPECT_TRUE(Client.UpdateTransform(Host, View, Input, nullptr));
	EXPECT_TRUE(Client.GetTransformGizmo().IsDragging());
	Client.EndModeTransform(true);
}

TEST(FTransformGizmoTests, DragParametersMatchTheDisplayedHandles)
{
	using namespace Durin;
	using namespace Durin::LevelEditor;
	const auto Drag = [](ETransformGizmoMode Mode, size_t ShapeIndex, const FVector3& Start,
		const FVector3& End, const auto& Check, bool bUniform = false) {
		auto* World = NewObject<DWorld>();
		ASSERT_TRUE(World->InitWorld({.Type = EWorldType::Editor}));
		auto* Actor = World->GetPersistentLevel()->SpawnActor<ACameraActor>("DragTarget");
		ASSERT_NE(Actor, nullptr);
		FLevelEditorContext Context;
		Tests::FLevelEditorModeTestHost Host(Context, NewObject<DAssetEditorSubsystem>());
		Context.SynchronizeWorld(World);
		Context.GetMutableSelectionSet().SelectActor(Actor);
		Tests::FTestEditorTransactorOwner History;
		FLevelEditorViewportClient Client;
		FSceneView View;
		ASSERT_TRUE(Client.BuildViewMatrices(800, 600, View));
		const auto& Camera = Client.GetCameraTransform();
		ASSERT_TRUE(Actor->SetActorLocation(Camera.GetLocation() + Camera.GetForwardVector() * 5.0));
		const auto Initial = Actor->GetActorTransform();
		auto& Gizmo = Client.GetTransformGizmo();
		Gizmo.SetMode(Mode);
		FLevelEditorViewportInput Input;
		const auto Tick = [&] { return Client.UpdateTransform(Host, View, Input, History.Get()); };
		ASSERT_FALSE(Tick());
		auto Display = View;
		Gizmo.AppendOverlayPrimitives(Display);
		ASSERT_LT(ShapeIndex, Display.OverlayPrimitives.size());
		const auto& Geometry = Display.OverlayPrimitives[ShapeIndex].LocalToWorld;
		FVector2f EndPixel;
		ASSERT_TRUE(SceneViewProjection::ProjectWorldToViewport(View, FVector3(Geometry * FVector4(Start, 1.0)), Input.MousePosition));
		if (bUniform) EndPixel = Input.MousePosition + FVector2f(0, -56);
		else
		{
			ASSERT_TRUE(SceneViewProjection::ProjectWorldToViewport(View, FVector3(Geometry * FVector4(End, 1.0)), EndPixel));
		}
		Input.bFocused = Input.bHovered = Input.bLeftMousePressed = Input.bLeftMouseDown = true;
		ASSERT_TRUE(Tick());
		ASSERT_TRUE(Gizmo.IsDragging());
		Input.bLeftMousePressed = false;
		Input.MousePosition = EndPixel;
		ASSERT_TRUE(Tick());
		Input.bLeftMouseDown = false;
		ASSERT_TRUE(Tick());
		Check(Initial, Actor->GetActorTransform(), Geometry);
		ASSERT_TRUE(History->Undo());
		ExpectVectorNear(Actor->GetActorTransform().Translation, Initial.Translation);
		ExpectVectorNear(Actor->GetActorTransform().Scale3D, Initial.Scale3D);
		ExpectVectorNear(Actor->GetActorTransform().Rotation * FVectorConstants::Up, Initial.Rotation * FVectorConstants::Up);
	};

	// Drag across the interior of the XY plane in its own overlay coordinates.
	Drag(ETransformGizmoMode::Translate, 3, {0.5, 0.5, 0}, {1.5, 1.5, 0}, [](auto Before, auto After, const auto& Geometry) {
		ExpectVectorNear(After.Translation - Before.Translation, FVector3(Geometry[0]) + FVector3(Geometry[1]), 0.001);
	});
	// The first ring rotates around X. Stay clear of its intersections with the other rings.
	Drag(ETransformGizmoMode::Rotate, 0, {0, 0.8, 0.6}, {0, -0.6, 0.8}, [](auto, auto After, const auto&) {
		ExpectVectorNear(After.Rotation * FVectorConstants::Right, FVectorConstants::Up, 0.001);
	});
	Drag(ETransformGizmoMode::Scale, 0, {0.65, 0, 0}, {1.15, 0, 0}, [](auto, auto After, const auto&) {
		ExpectVectorNear(After.Scale3D, {1.5, 1, 1}, 0.001);
	});
	// The center box must win over the three overlapping axis handles.
	Drag(ETransformGizmoMode::Scale, 6, {0, 0, 0}, {}, [](auto, auto After, const auto&) {
		ExpectVectorNear(After.Scale3D, {1.5, 1.5, 1.5}, 0.001);
	}, true);
}
