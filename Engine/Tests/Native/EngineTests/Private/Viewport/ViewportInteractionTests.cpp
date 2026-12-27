#include "LevelEditorModeTestHost.h"
#include "AssetRegistry/Scan.h"
#include "BufferVisualizationData.h"
#include "BufferVisualizationLayout.h"
#include "Misc/MountPathTestSupport.h"
#include "Misc/Paths.h"
#include "Components/SplineMeshComponent.h"
#include "NativeDObjectTestSupport.h"
#include "LevelEditorTransformTargets.h"
#include "Viewport/TransformProxy.h"
#include "DObject/Class.h"
#include "DObject/Package.h"
#include "DObject/ObjectGraphReplacement.h"
#include "Viewport/TransformGizmoStateTarget.h"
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

namespace
{

	class FGestureCommand final : public Durin::FCommandChange
	{
	public:
		explicit FGestureCommand(int& InValue) : Value(InValue) {}
		void Apply(Durin::DObject*) override { Value = 1; }
		void Revert(Durin::DObject*) override { Value = 0; }
		auto ToString() const -> std::string override { return "Gesture test command"; }
	private:
		int& Value;
	};

}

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
	class FProbeTransformTarget final : public std::enable_shared_from_this<FProbeTransformTarget>
	{
	public:
		Durin::TStrongObjectPtr<Durin::DSceneComponent> Owner{
			Durin::NewObject<Durin::DSceneComponent>(Durin::GetTransientPackage(), Durin::NAME_None, Durin::EObjectFlags::Transactional)};
		mutable size_t TransformReads = 0;
		Durin::LevelEditor::FTopologyRevisionReader RevisionReader = nullptr;
		template<typename TSelection>
		auto Bind(TSelection& Selection) -> void
		{
			using namespace Durin::LevelEditor;
			auto Self = shared_from_this();
			FTransformComponentOptions Options;
			Options.Identity = {this};
			Options.Label = "Probe";
			Options.Capabilities = Capabilities;
			Options.bRecordComponentState = bRecordComponentState;
			Options.ReadRevision = RevisionReader;
			Options.Validate = [Self](uint64) { return Self->bValid; };
			if constexpr (std::is_same_v<TSelection, Durin::DTransformProxy>)
				Selection.AddComponentCustom(Owner.Get(), [Self] { return Self->GetTransform(); },
					[Self](const Durin::FTransform& Value) { Self->SetTransform(Value); });
			else
				Selection.AddComponentCustom(Owner.Get(), [Self] { return Self->GetTransform(); },
					[Self](const Durin::FTransform& Value, FTransformGizmoWriteContext Context) { Self->SetTransform(Value, Context); },
					std::move(Options));
		}
		auto GetTransform() const -> Durin::FTransform { ++TransformReads; return Owner->GetRelativeTransform(); }
		void SetTransform(const Durin::FTransform& Value, Durin::LevelEditor::FTransformGizmoWriteContext = {})
		{
			if (Setter) Setter(Value);
			else Owner->SetRelativeTransform(Value);
		}
		void BindPackage(Durin::DPackage* Package)
		{
			const auto Initial = GetTransform();
			Owner.Reset(Durin::NewObject<Durin::DSceneComponent>(Package, "ProbeComponent", Durin::EObjectFlags::Transactional));
			Owner->SetRelativeTransform(Initial);
		}
		std::function<void(const Durin::FTransform&)> Setter;
		Durin::LevelEditor::ETransformGizmoCapability Capabilities = Durin::LevelEditor::ETransformGizmoCapability::All;
		bool bValid = true;
		bool bRecordComponentState = false;
	};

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
	ModeHostA.OnEndModeTransform = [&](const auto& Mode, bool bDeactivating) {
		EXPECT_EQ(&Mode, ManagerA.GetActiveMode());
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

TEST(FTransformProxyTests, SharedFrameRotatesAndScalesAboutTheInitialPivot)
{
	using namespace Durin;
	using namespace Durin::LevelEditor;
	auto First = std::make_shared<FProbeTransformTarget>();
	auto Second = std::make_shared<FProbeTransformTarget>();
	const FVector3 Pivot(5.0, 6.0, 7.0);
	const FQuat Basis = Math::MakeQuaternionFromAxisAngleRadians(Math::HalfPi<FReal>(), FVectorConstants::Up);
	const FVector3 Axis = Basis * FVectorConstants::Forward;
	First->Owner->SetRelativeLocationAndRotation(Pivot + Axis, Basis);
	Second->Owner->SetRelativeLocation(Pivot - Axis);
	TStrongObjectPtr<DTransformProxy> Proxy(NewObject<DTransformProxy>());
	First->Bind(*Proxy.Get());
	Second->Bind(*Proxy.Get());
	Proxy->BeginTransformEditSequence();
	const auto InitialFrame = Proxy->GetTransform();
	auto Frame = InitialFrame;
	Frame.Rotation = Basis * Frame.Rotation;
	Proxy->SetTransform(Frame);
	ExpectVectorNear(First->GetTransform().Translation, Pivot + Basis * Axis);
	ExpectVectorNear(Second->GetTransform().Translation, Pivot - Basis * Axis);
	Frame = InitialFrame;
	Frame.Scale3D = FVector3(2.0);
	Proxy->SetTransform(Frame);
	ExpectVectorNear(First->GetTransform().Translation, Pivot + 2.0 * Axis);
	ExpectVectorNear(Second->GetTransform().Translation, Pivot - 2.0 * Axis);
}

TEST(FTransformProxyTests, ComponentRegistrationBindsTheSelectionPivotAndOriginalComponents)
{
	using namespace Durin;
	TStrongObjectPtr<DSceneComponent> First(NewObject<DSceneComponent>());
	TStrongObjectPtr<DSceneComponent> Second(NewObject<DSceneComponent>());
	Second->SetRelativeLocation(FVector3(4.0, 0.0, 0.0));
	TStrongObjectPtr<DTransformProxy> Proxy(NewObject<DTransformProxy>());
	Proxy->AddComponent(First.Get());
	Proxy->AddComponent(Second.Get());
	auto Frame = Proxy->GetTransform();
	ExpectVectorNear(Frame.Translation, FVector3(2.0, 0.0, 0.0));
	Frame.Translation *= 2.0;
	Proxy->SetTransform(Frame);
	ExpectVectorNear(First->GetWorldTransform().Translation, FVector3(2.0, 0.0, 0.0));
	ExpectVectorNear(Second->GetWorldTransform().Translation, FVector3(6.0, 0.0, 0.0));
}

TEST(FTransformProxyTests, RestoreResetsAllTargetsAfterAnOutsideWrite)
{
	using namespace Durin;
	using namespace Durin::LevelEditor;
	auto First = std::make_shared<FProbeTransformTarget>();
	auto Second = std::make_shared<FProbeTransformTarget>();
	const auto InitialSecond = Second->GetTransform();
	TStrongObjectPtr<DTransformProxy> Proxy(NewObject<DTransformProxy>());
	First->Bind(*Proxy.Get());
	Second->Bind(*Proxy.Get());
	First->Owner->SetRelativeLocation(FVector3(3.0, 0.0, 0.0));
	const auto InitialFirst = First->GetTransform();
	TStrongObjectPtr<DTransformGizmoStateTarget> State(NewObject<DTransformGizmoStateTarget>());
	State->Initialize(Proxy.Get(), {}, "Restore probe targets");
	ASSERT_TRUE(State->BeginUpdate());
	auto Frame = Proxy->GetTransform();
	Frame.Translation.x += 5.0;
	Proxy->SetTransform(Frame);
	Second->Owner->SetRelativeLocation(Second->Owner->GetRelativeLocation() + FVector3(2.0, 0.0, 0.0));
	Proxy->bSetPivotMode = true;
	Frame.Translation.y += 10.0;
	Proxy->SetTransform(Frame);
	Proxy->bSetPivotMode = false;
	State->CancelUpdate();
	EXPECT_EQ(First->GetTransform().Translation, InitialFirst.Translation);
	EXPECT_EQ(Second->GetTransform().Translation, InitialSecond.Translation);
}

TEST(FTransformProxyTests, RejectedGestureLeavesTheOwnersRestoreStateIntact)
{
	using namespace Durin;
	TStrongObjectPtr<DSceneComponent> Component(NewObject<DSceneComponent>());
	TStrongObjectPtr<DTransformProxy> Proxy(NewObject<DTransformProxy>());
	Proxy->AddComponent(Component.Get());
	TStrongObjectPtr<DTransformGizmoStateTarget> Owner(NewObject<DTransformGizmoStateTarget>());
	TStrongObjectPtr<DTransformGizmoStateTarget> Contender(NewObject<DTransformGizmoStateTarget>());
	Owner->Initialize(Proxy.Get(), {}, "Move component");
	Contender->Initialize(Proxy.Get(), {}, "Move same component");
	ASSERT_TRUE(Owner->BeginUpdate());
	const auto Initial = Component->GetWorldTransform();
	auto Moved = Proxy->GetTransform();
	Moved.Translation.x += 5.0;
	Proxy->SetTransform(Moved);
	ASSERT_FALSE(Contender->BeginUpdate());
	Contender->CancelUpdate();
	EXPECT_EQ(Component->GetWorldTransform().Translation, Moved.Translation);
	Owner->CancelUpdate();
	EXPECT_EQ(Component->GetWorldTransform().Translation, Initial.Translation);
	Contender->Initialize(Proxy.Get(), {}, "Move component again");
	ASSERT_TRUE(Contender->BeginUpdate());
	EXPECT_TRUE(Contender->EndUpdate());
}

TEST(FTransformProxyTests, PivotUpdatesKeepComponentsInPlaceAndCustomBindingsCanSkipModify)
{
	using namespace Durin;
	TStrongObjectPtr<DSceneComponent> Component(NewObject<DSceneComponent>(Durin::GetTransientPackage(), NAME_None, EObjectFlags::Transactional));
	TStrongObjectPtr<DTransformProxy> Proxy(NewObject<DTransformProxy>());
	int PivotEvents = 0, TransformEvents = 0;
	Proxy->OnPivotChanged.AddLambda([&](DTransformProxy*, FTransform) { ++PivotEvents; });
	Proxy->OnTransformChanged.AddLambda([&](DTransformProxy*, FTransform) { ++TransformEvents; });
	Proxy->AddComponentCustom(Component.Get(),
		[Owner = Component.Get(), Value = std::make_unique<int>(1)] { EXPECT_EQ(*Value, 1); return Owner->GetWorldTransform(); },
		[Owner = Component.Get()](const FTransform& Value) { Owner->SetWorldTransform(Value); }, 7, false);
	EXPECT_EQ(PivotEvents, 1);
	auto Frame = Proxy->GetTransform();
	Frame.Translation.x = 3.0;
	Proxy->bSetPivotMode = true;
	Proxy->SetTransform(Frame);
	EXPECT_EQ(PivotEvents, 2);
	EXPECT_EQ(TransformEvents, 0);
	EXPECT_EQ(Component->GetWorldTransform().Translation, FVector3(0.0));

	Tests::FTestEditorTransactorOwner History;
	{
		FScopedTransaction Scope("Move a custom transform target");
		Proxy->bSetPivotMode = false;
		Frame.Translation.x += 2.0;
		Proxy->SetTransform(Frame);
	}
	EXPECT_EQ(Component->GetWorldTransform().Translation, FVector3(2.0, 0.0, 0.0));
	EXPECT_EQ(TransformEvents, 1);
	EXPECT_EQ(History->GetQueueLength(), 0u);
}

TEST(FTransformProxyTests, ChangeSourceBracketsEditsWithoutOwningTransaction)
{
	using namespace Durin;
	TStrongObjectPtr<DSceneComponent> Component(NewObject<DSceneComponent>());
	TStrongObjectPtr<DTransformProxy> Proxy(NewObject<DTransformProxy>());
	Proxy->AddComponent(Component.Get());
	int Begins = 0, Ends = 0;
	Proxy->OnBeginTransformEdit.AddLambda([&](DTransformProxy*) { ++Begins; EXPECT_EQ(GUndo, nullptr); });
	Proxy->OnEndTransformEdit.AddLambda([&](DTransformProxy*) { ++Ends; EXPECT_EQ(GUndo, nullptr); });
	FTransformProxyChangeSource Source(Proxy.Get());
	EXPECT_EQ(Source.GetChangeTarget(), Proxy.Get());
	EXPECT_EQ(Source.GetChangeDescription(), "Transform");
	EXPECT_EQ(Begins, 0);
	Source.BeginChange();
	auto Frame = Proxy->GetTransform();
	Frame.Translation.x = 2.0;
	Proxy->SetTransform(Frame);
	Source.CancelChange();
	EXPECT_EQ(Component->GetWorldTransform().Translation, Frame.Translation);
	EXPECT_EQ(Source.EndChange(), nullptr);
	Source.BeginChange();
	auto Change = Source.EndChange();
	ASSERT_TRUE(Change);
	EXPECT_FALSE(Change->HasExpired(Proxy.Get()));
	auto* RetainedProxy = Proxy.Get();
	RetainedProxy->MarkAsGarbage();
	EXPECT_TRUE(Change->HasExpired(RetainedProxy));
	EXPECT_EQ(Begins, 2);
	EXPECT_EQ(Ends, 2);
}

TEST(FTransformGizmoTests, EndNotificationCanCancelBeforeStateTargetCommits)
{
	using namespace Durin;
	TStrongObjectPtr<DSceneComponent> Component(NewObject<DSceneComponent>(Durin::GetTransientPackage(), NAME_None, EObjectFlags::Transactional));
	TStrongObjectPtr<DTransformProxy> Proxy(NewObject<DTransformProxy>());
	TStrongObjectPtr<DTransformGizmoStateTarget> State(NewObject<DTransformGizmoStateTarget>());
	Proxy->AddComponent(Component.Get());
	Tests::FTestEditorTransactorOwner History;
	Proxy->OnBeginTransformEdit.AddLambda([](DTransformProxy*) { EXPECT_NE(GUndo, nullptr); });
	int Ends = 0;
	Proxy->OnEndTransformEdit.AddLambda([&](DTransformProxy*) {
		EXPECT_NE(GUndo, nullptr);
		++Ends;
		State->RequestCancel();
	});
	State->Initialize(Proxy.Get(), FTransformGizmoTransactionProvider(History.Get()), "Move component");
	ASSERT_TRUE(State->BeginUpdate());
	auto Frame = Proxy->GetTransform();
	Frame.Translation.x = 2.0;
	Proxy->SetTransform(Frame);
	EXPECT_FALSE(State->EndUpdate());
	State->CancelUpdate();
	EXPECT_FALSE(State->IsCancelPending());
	EXPECT_EQ(GUndo, nullptr);
	EXPECT_EQ(Ends, 1);
	EXPECT_EQ(Component->GetWorldTransform().Translation, FVector3(0.0));
	EXPECT_EQ(History->GetQueueLength(), 0u);
}

TEST(FTransformProxyTests, PerObjectRotationKeepsOffsetsAndRotatesEachComponent)
{
	using namespace Durin;
	TStrongObjectPtr<DSceneComponent> First(NewObject<DSceneComponent>());
	TStrongObjectPtr<DSceneComponent> Second(NewObject<DSceneComponent>());
	Second->SetRelativeLocation(FVector3(4.0, 0.0, 0.0));
	TStrongObjectPtr<DTransformProxy> Proxy(NewObject<DTransformProxy>());
	Proxy->AddComponent(First.Get());
	Proxy->AddComponent(Second.Get());
	Proxy->bRotatePerObject = true;
	auto Frame = Proxy->GetTransform();
	Frame.Translation.y += 2.0;
	Frame.Rotation = Math::MakeQuaternionFromAxisAngleRadians(Math::HalfPi<FReal>(), FVectorConstants::Up);
	Proxy->SetTransform(Frame);
	ExpectVectorNear(First->GetWorldTransform().Translation, FVector3(0.0, 2.0, 0.0));
	ExpectVectorNear(Second->GetWorldTransform().Translation, FVector3(4.0, 2.0, 0.0));
	for (const auto* Component : {First.Get(), Second.Get()})
		ExpectVectorNear(Component->GetWorldTransform().Rotation * FVectorConstants::Forward, Frame.Rotation * FVectorConstants::Forward);
}

TEST(FTransformGizmoTests, ManipulatesGenericTargetsAndCommitsWithoutActorKnowledge)
{
	Durin::LevelEditor::FLevelEditorViewportClient Client;
	Durin::FSceneView View;
	ASSERT_TRUE(Client.BuildViewMatrices(800, 600, View));
	auto Target = std::make_shared<FProbeTransformTarget>();
	Target->Owner->SetRelativeLocation(Client.GetCameraTransform().GetLocation() + Client.GetCameraTransform().GetForwardVector() * 5.0);
	Durin::LevelEditor::FTransformGizmoTargetSet Targets;
	Target->Bind(Targets);
	auto& Gizmo = Client.GetTransformGizmo();
	Durin::Tests::FTestEditorTransactorOwner Transactions;
	Durin::LevelEditor::FLevelEditorViewportInput Input;
	Input.ViewportSize = {800.0f, 600.0f};
	ASSERT_TRUE(Gizmo.Update(Targets, View, Input, Transactions.Get()));
	Durin::FSceneView OverlayView = View;
	Gizmo.AppendOverlayPrimitives(OverlayView);
	ASSERT_FALSE(OverlayView.OverlayPrimitives.empty());
	const Durin::FVector3 InitialLocation = Target->GetTransform().Translation;
	const Durin::FVector3 HandlePoint = Durin::FVector3(OverlayView.OverlayPrimitives.front().LocalToWorld * Durin::FVector4(0.65, 0.0, 0.0, 1.0));
	Durin::FVector2f CenterScreen;
	Durin::FVector2f HandleScreen;
	ASSERT_TRUE(Durin::SceneViewProjection::ProjectWorldToViewport(View, InitialLocation, CenterScreen));
	ASSERT_TRUE(Durin::SceneViewProjection::ProjectWorldToViewport(View, HandlePoint, HandleScreen));
	Input.bFocused = true;
	Input.bHovered = true;
	Input.bLeftMousePressed = true;
	Input.bLeftMouseDown = true;
	Input.MousePosition = HandleScreen;
	ASSERT_TRUE(Gizmo.Update(Targets, View, Input, Transactions.Get()));
	ASSERT_TRUE(Gizmo.IsDragging());
	Input.bLeftMousePressed = false;
	Input.MousePosition += Durin::Math::Normalize(HandleScreen - CenterScreen) * 30.0f;
	ASSERT_TRUE(Gizmo.Update(Targets, View, Input, Transactions.Get()));
	EXPECT_GT(Durin::Math::Length(Target->GetTransform().Translation - InitialLocation), 0.001);
	Input.bLeftMouseDown = false;
	ASSERT_TRUE(Gizmo.Update(Targets, View, Input, Transactions.Get()));
	ASSERT_TRUE(Transactions->CanUndo());
	EXPECT_EQ(Transactions->GetUndoContext(false).Description, "Translate 'Probe'");
	const auto DraggedTransform = Target->GetTransform();
	ASSERT_TRUE(Transactions->Undo());
	ExpectVectorNear(Target->GetTransform().Translation, InitialLocation);
	ASSERT_TRUE(Transactions->Redo());
	Target->bValid = false;
	ASSERT_TRUE(Transactions->Undo());
	ExpectVectorNear(Target->GetTransform().Translation, InitialLocation);
	ExpectVectorNear(Gizmo.GetActiveTarget()->GetTransform().Translation, DraggedTransform.Translation);
	EXPECT_EQ(Transactions->GetUndoCount(), 1u);
	Target->bValid = true;
	Target->Capabilities = Durin::LevelEditor::ETransformGizmoCapability::Translate;
	Targets.Targets.clear();
	Target->Bind(Targets);
	Gizmo.SetActiveTarget(nullptr);
	Gizmo.SetMode(Durin::LevelEditor::ETransformGizmoMode::Rotate);
	ASSERT_TRUE(Gizmo.Update(Targets, View, {}, Transactions.Get()));
	Durin::FSceneView UnsupportedView = View;
	Gizmo.AppendOverlayPrimitives(UnsupportedView);
	EXPECT_TRUE(UnsupportedView.OverlayPrimitives.empty());
}

TEST(FLevelEditorViewportClientTests, RightDragAppliesEachDeltaOnceIncludingTheReleaseFrame)
{
	Durin::LevelEditor::FLevelEditorViewportClient Client;
	const auto& Camera = Client.GetCameraTransform();
	const auto Yaw = Camera.GetYaw();
	const auto Pitch = Camera.GetPitch();
	Durin::LevelEditor::FLevelEditorViewportInput Input;
	Input.bFocused = Input.bHovered = Input.bRightMousePressed = Input.bRightMouseDown = true;
	Input.MouseDelta = {20, -10};
	Client.Update(nullptr, nullptr, Input);
	EXPECT_NEAR(Camera.GetYaw(), Yaw + 3, 1.e-5);
	EXPECT_NEAR(Camera.GetPitch(), Pitch + 1.5, 1.e-5);

	Input.bRightMousePressed = Input.bHovered = false;
	Input.DeltaSeconds = 1.f / 60;
	Input.MouseDelta = {};
	Client.Update(nullptr, nullptr, Input);
	EXPECT_NEAR(Camera.GetYaw(), Yaw + 3, 1.e-5);
	Input.bRightMouseDown = false;
	Input.MouseDelta = {-20, 10};
	Client.Update(nullptr, nullptr, Input);
	EXPECT_FALSE(Client.IsFlyNavigating());
	EXPECT_NEAR(Camera.GetYaw(), Yaw, 1.e-5);
	EXPECT_NEAR(Camera.GetPitch(), Pitch, 1.e-5);
}

TEST(FLevelEditorViewportClientTests, RightDragSmoothsSparsePixelsAndSettlesExactlyOnRelease)
{
	Durin::LevelEditor::FLevelEditorViewportClient Client;
	const auto& Camera = Client.GetCameraTransform();
	const auto Start = Camera.GetYaw();
	Durin::LevelEditor::FLevelEditorViewportInput Input;
	Input.bFocused = Input.bRightMousePressed = Input.bRightMouseDown = true;
	Input.DeltaSeconds = 1.f / 120;
	Input.MouseDelta = {1, 0};
	Client.Update(nullptr, nullptr, Input);
	const auto First = Camera.GetYaw();
	EXPECT_GT(First, Start);
	EXPECT_LT(First, Start + .15);
	Input.bRightMousePressed = false;
	Input.MouseDelta = {};
	Client.Update(nullptr, nullptr, Input);
	EXPECT_GT(Camera.GetYaw(), First);
	EXPECT_LT(Camera.GetYaw(), Start + .15);

	Input.MouseDelta = {99, 0};
	Client.Update(nullptr, nullptr, Input);
	EXPECT_GT(Camera.GetYaw(), Start + 14.7);
	Input.bRightMouseDown = false;
	Input.MouseDelta = {};
	Client.Update(nullptr, nullptr, Input);
	EXPECT_NEAR(Camera.GetYaw(), Start + 15, 1.e-5);
	Client.Update(nullptr, nullptr, Input);
	EXPECT_NEAR(Camera.GetYaw(), Start + 15, 1.e-5);
}

TEST(FLevelEditorViewportClientTests, CombinesLookAndMovementConsistentlyAcrossFrameRates)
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

TEST(FLevelEditorViewportClientTests, SupportsDirectLocalAndWorldCameraMovement)
{
	Durin::LevelEditor::FLevelEditorViewportClient Client;
	const Durin::FVector3 InitialLocation = Client.GetCameraTransform().GetLocation();
	const Durin::FVector3 Forward = Client.GetCameraTransform().GetForwardVector();
	Client.MoveCameraLocal({25.0, 0.0, 0.0});
	ExpectVectorNear(Client.GetCameraTransform().GetLocation(), InitialLocation + Forward * 25.0);
	Client.SetCameraLocation({100.0, 200.0, 300.0});
	ExpectVectorNear(Client.GetCameraTransform().GetLocation(), {100.0, 200.0, 300.0});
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
	Client.SetPickingBackendForTesting(std::move(Backend));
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
	Client.SetPickingBackendForTesting(std::move(Backend));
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
		return Client.GetTransformGizmo().Update(MakeActorTransformGizmoTargets(Context.GetMutableSelectionSet()), InputView, GestureInput, Transactions);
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
	ModeHost.OnEndModeTransform = [&](const auto& Mode, bool bDeactivating) { Client.EndModeTransform(Mode, ModeHost, bDeactivating); };
	Durin::LevelEditor::FEditorModeTools Modes;
	ModeHost.GetAssetEditorSubsystem()->RegisterEditorModes();
	Modes.Tick(ModeHost, Client, TranslateView, DragInput, TransformTransactions.Get());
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
	EXPECT_EQ(Edit->GetRecordCount(), 3u);
	for (auto* Object : Edit->GetTransactionObjects())
		EXPECT_EQ(Durin::Cast<Durin::DTransformProxy>(Object), nullptr);
	EXPECT_FALSE(Edit->ContainsObject(Actor));
	EXPECT_FALSE(Edit->ContainsObject(Peer));
	EXPECT_TRUE(Edit->ContainsObject(Actor->GetRootComponent()));
	EXPECT_TRUE(Edit->ContainsObject(Peer->GetRootComponent()));
	const auto Dragged = Actor->GetActorTransform().Translation;
	EXPECT_GT(Durin::Math::Length(Dragged - InitialLocation), 0.001);
	ExpectVectorNear(Peer->GetActorTransform().Translation, Dragged);
	Context.GetMutableSelectionSet().SelectActor(Third);
	ASSERT_TRUE(UpdateActorGizmo(TranslateView, Input, TransformTransactions.Get()));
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
	Durin::DStaticMesh* Mesh = Durin::DStaticMesh::CreateDebugTriangle(Level);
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

namespace
{
	struct FGizmoGestureProbe
	{
		Durin::LevelEditor::FLevelEditorViewportClient Client;
		Durin::FSceneView View;
		Durin::DCombinedTransformGizmo& Gizmo = Client.GetTransformGizmo();
		Durin::LevelEditor::FLevelEditorViewportInput Input;
		Durin::LevelEditor::FTransformGizmoTargetSet Targets;
		std::vector<std::shared_ptr<FProbeTransformTarget>> Objects;
		Durin::FVector2f Motion;
		auto Initialize(size_t Count, bool bRecordComponentState = false) -> bool
		{
			if (!Client.BuildViewMatrices(800, 600, View)) return false;
			for (size_t Index = 0; Index < Count; ++Index)
			{
				auto Target = std::make_shared<FProbeTransformTarget>();
				Target->bRecordComponentState = bRecordComponentState;
				Target->Owner->SetRelativeLocation(Client.GetCameraTransform().GetLocation() + Client.GetCameraTransform().GetForwardVector() * 5.0);
				Objects.push_back(Target); Target->Bind(Targets);
			}
			return AimAtHandle();
		}
		bool AimAtHandle()
		{
			Gizmo.Update(Targets, View, {}, nullptr);
			auto Overlay = View; Gizmo.AppendOverlayPrimitives(Overlay);
			if (Overlay.OverlayPrimitives.empty()) return false;
			const auto& Matrix = Overlay.OverlayPrimitives.front().LocalToWorld;
			Durin::FVector2f Center, Handle;
			if (!Durin::SceneViewProjection::ProjectWorldToViewport(View, Durin::FVector3(Matrix[3]), Center)
				|| !Durin::SceneViewProjection::ProjectWorldToViewport(View, Durin::FVector3(Matrix * Durin::FVector4(0.65, 0, 0, 1)), Handle)) return false;
			Input.bFocused = Input.bHovered = Input.bLeftMousePressed = Input.bLeftMouseDown = true;
			Input.ViewportSize = {800, 600}; Input.MousePosition = Handle;
			Motion = Durin::Math::Normalize(Handle - Center) * 30.0f;
			return true;
		}
		auto Begin(Durin::DTransactor* Buffer) -> void
		{
			Targets.Targets.clear();
			for (const auto& Object : Objects) Object->Bind(Targets);
			Gizmo.Update(Targets, View, Input, Buffer);
		}
		auto Move(Durin::DTransactor* Buffer) -> void
		{ Input.bLeftMousePressed = false; Input.MousePosition += Motion; Gizmo.Update(Targets, View, Input, Buffer); }
		auto Release(Durin::DTransactor* Buffer) -> void
		{ Input.bLeftMouseDown = false; Gizmo.Update(Targets, View, Input, Buffer); }
	};
}

TEST(FTransformGizmoTests, DragParametersMatchTheDisplayedHandles)
{
	using namespace Durin;
	using namespace Durin::LevelEditor;
	const auto Drag = [](ETransformGizmoMode Mode, size_t ShapeIndex, const FVector3& Start,
		const FVector3& End, const auto& Check) {
		FGizmoGestureProbe Probe;
		ASSERT_TRUE(Probe.Initialize(1));
		Tests::FTestEditorTransactorOwner History;
		Probe.Gizmo.SetMode(Mode);
		auto Display = Probe.View;
		Probe.Gizmo.AppendOverlayPrimitives(Display);
		ASSERT_LT(ShapeIndex, Display.OverlayPrimitives.size());
		const auto& Geometry = Display.OverlayPrimitives[ShapeIndex].LocalToWorld;
		FVector2f EndPixel;
		ASSERT_TRUE(SceneViewProjection::ProjectWorldToViewport(Probe.View, FVector3(Geometry * FVector4(Start, 1.0)), Probe.Input.MousePosition));
		ASSERT_TRUE(SceneViewProjection::ProjectWorldToViewport(Probe.View, FVector3(Geometry * FVector4(End, 1.0)), EndPixel));
		Probe.Motion = EndPixel - Probe.Input.MousePosition;
		const auto Initial = Probe.Objects[0]->GetTransform();
		Probe.Begin(History.Get());
		ASSERT_TRUE(Probe.Gizmo.IsDragging());
		Probe.Move(History.Get());
		Probe.Release(History.Get());
		Check(Initial, Probe.Objects[0]->GetTransform(), Geometry);
		ASSERT_TRUE(History->Undo());
		ExpectVectorNear(Probe.Objects[0]->GetTransform().Translation, Initial.Translation);
		ExpectVectorNear(Probe.Objects[0]->GetTransform().Scale3D, Initial.Scale3D);
		ExpectVectorNear(Probe.Objects[0]->GetTransform().Rotation * FVectorConstants::Up, Initial.Rotation * FVectorConstants::Up);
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
}

TEST(FTransformGizmoTests, CenterScaleTakesPriorityOverAxisHandles)
{
	using namespace Durin;
	FGizmoGestureProbe Probe;
	ASSERT_TRUE(Probe.Initialize(1));
	Tests::FTestEditorTransactorOwner History;
	Probe.Gizmo.SetMode(LevelEditor::ETransformGizmoMode::Scale);
	ASSERT_TRUE(SceneViewProjection::ProjectWorldToViewport(Probe.View, Probe.Objects[0]->GetTransform().Translation, Probe.Input.MousePosition));
	Probe.Motion = {0, -56};
	Probe.Begin(History.Get());
	ASSERT_TRUE(Probe.Gizmo.IsDragging());
	Probe.Move(History.Get());
	Probe.Release(History.Get());
	ExpectVectorNear(Probe.Objects[0]->GetTransform().Scale3D, {1.5, 1.5, 1.5}, 0.001);
}

namespace
{
	using namespace Durin;
	using namespace Durin::LevelEditor;
	struct FDeltaInteraction final : IComponentVisualizerInteraction
	{
		void HandleElementClick(ILevelEditor&, DActorComponent&, const FEditorSubElementSelection&,
			const FSceneView&, const FLevelEditorViewportInput&) const override {}
		FTransformGizmoTargetSet GetGizmoTargets(const ILevelEditor&) const override { return {}; }
		void TrackingStarted(ILevelEditor&, const FViewportClient&, const FTransformGizmoTargetSet&, const FTransform&, bool) const override
		{
			EXPECT_NE(GUndo, nullptr);
		}
		bool HandleInputDelta(const FViewportClient& Client, FViewportTransformDelta& Delta) const override { return Apply(Client, Delta); }
		void TrackingStopped(const FViewportClient&, EVisualizerTrackingEnd End) const override
		{
			EXPECT_EQ(GUndo, nullptr);
			LastEnd = End;
			if (End == EVisualizerTrackingEnd::CanceledWithoutReplay && Restore) Restore();
			++Stops;
		}
		std::function<bool(const FViewportClient&, FViewportTransformDelta&)> Apply;
		std::function<void()> Restore;
		mutable EVisualizerTrackingEnd LastEnd{};
		mutable int Stops = 0;
	};
}

TEST(FTransformGizmoTests, VisualizerConsumesOrAdjustsEachSnappedViewportDeltaOnce)
{
	using namespace Durin;
	using namespace Durin::LevelEditor;
	FGizmoGestureProbe Probe;
	ASSERT_TRUE(Probe.Initialize(1));
	Tests::FTestEditorTransactorOwner History;
	const auto Before = Probe.Objects.front()->GetTransform().Translation;
	const auto After = Before + FVector3(0.0, 2.0, 0.0);
	FLevelEditorContext Context;
	Tests::FLevelEditorModeTestHost Host(Context, NewObject<DAssetEditorSubsystem>());
	Probe.Gizmo.GetSnapSettings().bEnabled = true;
	Probe.Gizmo.GetSnapSettings().Translation = 0.01f;
	auto Interaction = std::make_shared<FDeltaInteraction>();
	ASSERT_TRUE(Probe.Gizmo.Update(Probe.Targets, Probe.View, Probe.Input, History.Get(), Interaction, &Host, &Probe.Client));
	ASSERT_TRUE(Probe.Gizmo.IsDragging());
	Probe.Input.bLeftMousePressed = false;
	const auto PressPosition = Probe.Input.MousePosition;
	Probe.Input.MousePosition += Probe.Motion;
	int TransformEvents = 0;
	Probe.Gizmo.GetActiveTarget()->OnTransformChanged.AddLambda([&](DTransformProxy*, FTransform) { ++TransformEvents; });
	FVector3 FirstStep{};
	int DeltaCalls = 0;
	Interaction->Apply = [&](const FViewportClient& Client, FViewportTransformDelta& Delta) {
		EXPECT_EQ(&Client, &Probe.Client);
		FirstStep = Delta.Translation;
		EXPECT_GT(Math::Length(FirstStep), 0.0);
		++DeltaCalls;
		return true;
	};
	ASSERT_TRUE(Probe.Gizmo.Update(Probe.Targets, Probe.View, Probe.Input, History.Get()));
	ASSERT_TRUE(Probe.Gizmo.Update(Probe.Targets, Probe.View, Probe.Input, History.Get()));
	EXPECT_EQ(DeltaCalls, 1);
	EXPECT_EQ(TransformEvents, 0);
	Interaction->Apply = [&](const FViewportClient& Client, FViewportTransformDelta& Delta) {
		EXPECT_EQ(&Client, &Probe.Client);
		ExpectVectorNear(Delta.Translation, -FirstStep);
		Delta.Translation = After - Before;
		return false;
	};
	Probe.Input.MousePosition = PressPosition;
	ASSERT_TRUE(Probe.Gizmo.Update(Probe.Targets, Probe.View, Probe.Input, History.Get()));
	EXPECT_EQ(TransformEvents, 1);
	Probe.Release(History.Get());
	EXPECT_EQ(Interaction->Stops, 1);
	EXPECT_EQ(Interaction->LastEnd, EVisualizerTrackingEnd::Committed);
	ExpectVectorNear(Probe.Objects.front()->GetTransform().Translation, After);
	ASSERT_EQ(History->GetQueueLength(), 1u);
	ASSERT_TRUE(History->Undo());
	ExpectVectorNear(Probe.Objects.front()->GetTransform().Translation, Before);
	ASSERT_TRUE(History->Redo());
	ExpectVectorNear(Probe.Objects.front()->GetTransform().Translation, After);
}

TEST(FTransformGizmoTests, AlternatingVisualizerAndProxyWritesShareOneUndoOrCancel)
{
	using namespace Durin;
	using namespace Durin::LevelEditor;
	for (bool bRecordComponent : {false, true})
	for (auto End : {EVisualizerTrackingEnd::Committed, EVisualizerTrackingEnd::CanceledWithReplay,
		EVisualizerTrackingEnd::CanceledWithoutReplay})
	{
		FGizmoGestureProbe Probe;
		SCOPED_TRACE(::testing::Message() << "component snapshot=" << bRecordComponent << " end=" << static_cast<int>(End));
		ASSERT_TRUE(Probe.Initialize(1, bRecordComponent));
		const auto& Target = Probe.Objects.front();
		const auto Before = Target->GetTransform().Translation;
		const FVector3 Step(0.0, 1.0, 0.0);
		Tests::FTestEditorTransactorOwner History;
		FLevelEditorContext Context;
		Tests::FLevelEditorModeTestHost Host(Context);
		auto Interaction = std::make_shared<FDeltaInteraction>();
		Interaction->Restore = [&] { Target->Owner->SetRelativeLocation(Before); };
		int FrameCount = 0;
		Interaction->Apply = [&](const FViewportClient&, FViewportTransformDelta& Delta) {
			Delta.Translation = Step;
			if (++FrameCount % 2) return false;
			Target->Owner->Modify();
			Target->Owner->SetRelativeLocation(Target->GetTransform().Translation + Step);
			return true;
		};
		ASSERT_TRUE(Probe.Gizmo.Update(Probe.Targets, Probe.View, Probe.Input, History.Get(), Interaction, &Host, &Probe.Client));
		for (int Frame = 1; Frame <= 4; ++Frame)
		{
			Probe.Move(History.Get());
			ASSERT_EQ(FrameCount, Frame);
			ExpectVectorNear(Target->GetTransform().Translation, Before + Step * static_cast<double>(Frame));
		}
		if (End != EVisualizerTrackingEnd::Committed)
		{
			if (End == EVisualizerTrackingEnd::CanceledWithoutReplay) History->Cancel();
			Probe.Gizmo.CancelUpdate();
			EXPECT_EQ(History->GetQueueLength(), 0u);
			EXPECT_EQ(Interaction->LastEnd, End);
			ExpectVectorNear(Target->GetTransform().Translation, Before);
		}
		else
		{
			Probe.Release(History.Get());
			EXPECT_EQ(Interaction->LastEnd, EVisualizerTrackingEnd::Committed);
			ASSERT_EQ(History->GetQueueLength(), 1u);
			ASSERT_TRUE(History->Undo());
			ExpectVectorNear(Target->GetTransform().Translation, Before);
			ASSERT_TRUE(History->Redo());
			ExpectVectorNear(Target->GetTransform().Translation, Before + Step * 4.0);
		}
		EXPECT_FALSE(Probe.Gizmo.IsDragging());
		EXPECT_EQ(Interaction->Stops, 1);
	}
}

TEST(FTransformGizmoTests, ReleaseRecordsOneProxyChangeForTheSelection)
{
	using namespace Durin;
	FGizmoGestureProbe Probe;
	ASSERT_TRUE(Probe.Initialize(3));
	Probe.Objects[2]->Owner = Probe.Objects[0]->Owner;
	Tests::FTestEditorTransactorOwner Buffer;
	const auto Before = Probe.Objects.front()->GetTransform();
	Probe.Begin(Buffer.Get());
	ASSERT_TRUE(Buffer->IsActive());
	const auto Id = GUndo->GetContext().TransactionId;
	EXPECT_EQ(static_cast<FTransaction*>(GUndo)->GetRecordCount(), 0u);
	Probe.Move(Buffer.Get());
	ASSERT_TRUE(Buffer->IsActive());
	EXPECT_FALSE(GUndo->ContainsObject(Probe.Gizmo.GetActiveTarget()));
	EXPECT_EQ(Buffer->GetQueueLength(), 1u);
	EXPECT_EQ(Buffer->GetTransaction(0), GUndo);
	const auto After = Probe.Objects.front()->GetTransform();
	ASSERT_NE(After.Translation, Before.Translation);
	Probe.Release(Buffer.Get());
	ASSERT_EQ(Buffer->GetQueueLength(), 1u);
	const auto* Entry = Buffer->GetTransaction(0);
	ASSERT_NE(Entry, nullptr);
	EXPECT_EQ(Entry->GetId(), Id);
	EXPECT_FALSE(Buffer->IsActive());
	ASSERT_EQ(Entry->GetRecordCount(), 3u);
	EXPECT_TRUE(Entry->ContainsObject(Probe.Objects[0]->Owner.Get()));
	EXPECT_TRUE(Entry->ContainsObject(Probe.Objects[1]->Owner.Get()));
	CollectGarbage(EObjectFlags::Standalone);
	ASSERT_TRUE(Buffer->Undo());
	for (const auto& Target : Probe.Objects) ExpectVectorNear(Target->GetTransform().Translation, Before.Translation);
	ASSERT_TRUE(Buffer->Redo());
	for (const auto& Target : Probe.Objects) ExpectVectorNear(Target->GetTransform().Translation, After.Translation);
	Probe.Objects[0]->bValid = false;
	ASSERT_TRUE(Buffer->Undo());
	for (const auto& Target : Probe.Objects) ExpectVectorNear(Target->GetTransform().Translation, Before.Translation);
}

TEST(FTransformGizmoTests, CancelPivotDragRestoresProxyWithoutMovingItsComponent)
{
	using namespace Durin;
	FGizmoGestureProbe Probe;
	ASSERT_TRUE(Probe.Initialize(1));
	Tests::FTestEditorTransactorOwner History;
	auto* Proxy = Probe.Gizmo.GetActiveTarget();
	ASSERT_NE(Proxy, nullptr);
	const auto BeforePivot = Proxy->GetTransform().Translation;
	const auto BeforeComponent = Probe.Objects.front()->GetTransform().Translation;
	Proxy->bSetPivotMode = true;
	Probe.Begin(History.Get());
	ASSERT_TRUE(Probe.Gizmo.IsDragging());
	ASSERT_EQ(Probe.Gizmo.GetActiveTarget(), Proxy);
	Probe.Move(History.Get());
	EXPECT_NE(Proxy->GetTransform().Translation, BeforePivot);
	EXPECT_EQ(Probe.Objects.front()->GetTransform().Translation, BeforeComponent);
	Probe.Gizmo.CancelUpdate();
	EXPECT_FALSE(Probe.Gizmo.IsDragging());
	EXPECT_EQ(Proxy->GetTransform().Translation, BeforePivot);
	EXPECT_EQ(Probe.Objects.front()->GetTransform().Translation, BeforeComponent);
	EXPECT_EQ(History->GetQueueLength(), 0u);
}

TEST(FTransformGizmoTests, ConsecutiveDragsUseTheRestoredSelectionFrame)
{
	using namespace Durin;
	FGizmoGestureProbe Probe;
	ASSERT_TRUE(Probe.Initialize(2));
	Tests::FTestEditorTransactorOwner Buffer;
	auto* Proxy = Probe.Gizmo.GetActiveTarget();
	ASSERT_NE(Proxy, nullptr);
	Probe.Begin(Buffer.Get());
	Probe.Move(Buffer.Get());
	Probe.Release(Buffer.Get());
	const auto FirstFrame = Proxy->GetTransform();
	const auto FirstPosition = Probe.Objects[0]->GetTransform().Translation;
	ASSERT_TRUE(Probe.AimAtHandle());
	Probe.Begin(Buffer.Get());
	ASSERT_EQ(Probe.Gizmo.GetActiveTarget(), Proxy);
	Probe.Move(Buffer.Get());
	Probe.Release(Buffer.Get());
	ASSERT_EQ(Buffer->GetQueueLength(), 2u);
	const auto SecondId = Buffer->GetUndoContext().TransactionId;
	const auto SecondPosition = Probe.Objects[0]->GetTransform().Translation;
	ASSERT_TRUE(Buffer->Undo());
	ExpectVectorNear(Proxy->GetTransform().Translation, FirstFrame.Translation);
	ExpectVectorNear(Probe.Objects[0]->GetTransform().Translation, FirstPosition);
	auto Overlay = Probe.View;
	Probe.Gizmo.AppendOverlayPrimitives(Overlay);
	ASSERT_FALSE(Overlay.OverlayPrimitives.empty());
	ExpectVectorNear(FVector3(Overlay.OverlayPrimitives.front().LocalToWorld[3]), FirstFrame.Translation);

	ASSERT_TRUE(Probe.AimAtHandle());
	Probe.Begin(Buffer.Get());
	ASSERT_TRUE(Probe.Gizmo.IsDragging());
	EXPECT_EQ(Buffer->FindTransactionIndex(SecondId), INDEX_NONE);
	ExpectVectorNear(Proxy->GetTransform().Translation, FirstFrame.Translation);
	Probe.Move(Buffer.Get());
	Probe.Gizmo.CancelUpdate();
	ExpectVectorNear(Proxy->GetTransform().Translation, FirstFrame.Translation);
	ExpectVectorNear(Probe.Objects[0]->GetTransform().Translation, FirstPosition);
	ASSERT_EQ(Buffer->GetRedoContext().TransactionId, SecondId);
	ASSERT_TRUE(Buffer->Redo());
	ExpectVectorNear(Probe.Objects[0]->GetTransform().Translation, SecondPosition);
}

TEST(FTransformGizmoTests, RebasedDragAfterClampingUndoesThroughEachOriginalProxy)
{
	using namespace Durin;
	FGizmoGestureProbe Probe;
	ASSERT_TRUE(Probe.Initialize(2));
	Tests::FTestEditorTransactorOwner Buffer;
	for (auto& Object : Probe.Objects) Object->Owner->ClearFlags(EObjectFlags::Transactional);
	auto* Original = Probe.Gizmo.GetActiveTarget();
	const auto Start = Original->GetTransform();
	const auto OriginalPosition = Probe.Objects[1]->GetTransform().Translation;
	Probe.Objects[1]->Setter = [](const FTransform&) {};
	Probe.Begin(Buffer.Get());
	Probe.Move(Buffer.Get());
	Probe.Release(Buffer.Get());
	const auto FirstFrame = Original->GetTransform();
	ASSERT_NE(Start.Translation, FirstFrame.Translation);
	ExpectVectorNear(Probe.Objects[1]->GetTransform().Translation, OriginalPosition);

	Probe.Objects[1]->Setter = {};
	ASSERT_TRUE(Probe.AimAtHandle());
	Probe.Begin(Buffer.Get());
	auto* Rebased = Probe.Gizmo.GetActiveTarget();
	ASSERT_NE(Rebased, Original);
	ExpectVectorNear(Rebased->GetTransform().Translation, FirstFrame.Translation);
	Probe.Move(Buffer.Get());
	Probe.Release(Buffer.Get());
	const auto SecondPosition = Probe.Objects[1]->GetTransform().Translation;
	ASSERT_NE(SecondPosition, OriginalPosition);
	ASSERT_EQ(Buffer->GetQueueLength(), 2u);
	ASSERT_TRUE(Buffer->Undo());
	EXPECT_EQ(Probe.Gizmo.GetActiveTarget(), Rebased);
	ExpectVectorNear(Rebased->GetTransform().Translation, FirstFrame.Translation);
	ExpectVectorNear(Probe.Objects[1]->GetTransform().Translation, OriginalPosition);
	ASSERT_TRUE(Buffer->Undo());
	EXPECT_EQ(Probe.Gizmo.GetActiveTarget(), Original);
	ExpectVectorNear(Original->GetTransform().Translation, Start.Translation);
	ExpectVectorNear(Probe.Objects[1]->GetTransform().Translation, OriginalPosition);
	ExpectVectorNear(Probe.Objects[0]->GetTransform().Translation, Start.Translation);
	Probe.Objects[1]->Setter = [](const FTransform&) {};
	ASSERT_TRUE(Buffer->Redo());
	EXPECT_EQ(Probe.Gizmo.GetActiveTarget(), Original);
	ExpectVectorNear(Probe.Objects[1]->GetTransform().Translation, OriginalPosition);
	Probe.Objects[1]->Setter = {};
	ASSERT_TRUE(Buffer->Redo());
	EXPECT_EQ(Probe.Gizmo.GetActiveTarget(), Rebased);
	ExpectVectorNear(Probe.Objects[1]->GetTransform().Translation, SecondPosition);
}

TEST(FTransformGizmoTests, SuccessiveScaleSequencesApplyOnlyTheNewScaleRatio)
{
	using namespace Durin;
	FGizmoGestureProbe Probe;
	ASSERT_TRUE(Probe.Initialize(1));
	auto* Proxy = Probe.Gizmo.GetActiveTarget();
	for (double Scale : {2.0, 3.0})
	{
		Proxy->BeginTransformEditSequence();
		auto Frame = Proxy->GetTransform();
		Frame.Scale3D = FVector3(Scale);
		Proxy->SetTransform(Frame);
		Proxy->EndTransformEditSequence();
		ExpectVectorNear(Probe.Objects.front()->GetTransform().Scale3D, Frame.Scale3D);
	}
}

TEST(FTransformGizmoTests, UndoAfterSelectionChangeDrivesOnlyTheOriginalTargets)
{
	using namespace Durin;
	FGizmoGestureProbe Probe;
	ASSERT_TRUE(Probe.Initialize(1));
	Tests::FTestEditorTransactorOwner Buffer;
	Probe.Objects[0]->Owner->ClearFlags(EObjectFlags::Transactional);
	auto* Original = Probe.Gizmo.GetActiveTarget();
	const auto Before = Original->GetTransform();
	Probe.Begin(Buffer.Get());
	Probe.Move(Buffer.Get());
	Probe.Release(Buffer.Get());
	ASSERT_NE(Original->GetTransform().Translation, Before.Translation);
	const auto After = Original->GetTransform();
	const auto PreviousTargets = Probe.Targets;
	auto Other = std::make_shared<FProbeTransformTarget>();
	Other->Owner->SetRelativeLocation(Before.Translation + FVectorConstants::Right);
	Probe.Targets.Targets.clear();
	Other->Bind(Probe.Targets);
	ASSERT_TRUE(Probe.Gizmo.Update(Probe.Targets, Probe.View, {}, Buffer.Get()));
	auto* Current = Probe.Gizmo.GetActiveTarget();
	ASSERT_NE(Current, Original);
	const auto OtherPosition = Other->GetTransform().Translation;
	ASSERT_TRUE(Buffer->Undo());
	ExpectVectorNear(Probe.Objects[0]->GetTransform().Translation, Before.Translation);
	ExpectVectorNear(Other->GetTransform().Translation, OtherPosition);
	ExpectVectorNear(Original->GetTransform().Translation, Before.Translation);
	EXPECT_EQ(Probe.Gizmo.GetActiveTarget(), Current);
	auto Overlay = Probe.View;
	Probe.Gizmo.AppendOverlayPrimitives(Overlay);
	ASSERT_FALSE(Overlay.OverlayPrimitives.empty());
	ExpectVectorNear(FVector3(Overlay.OverlayPrimitives.front().LocalToWorld[3]), Other->GetTransform().Translation);
	ASSERT_TRUE(Buffer->Redo());
	ExpectVectorNear(Probe.Objects[0]->GetTransform().Translation, After.Translation);
	ExpectVectorNear(Other->GetTransform().Translation, OtherPosition);
	ASSERT_TRUE(Probe.Gizmo.Update(PreviousTargets, Probe.View, {}, Buffer.Get()));
	EXPECT_NE(Probe.Gizmo.GetActiveTarget(), Original);
}

TEST(FTransformGizmoTests, RegistersSharedTopologyOnFirstWriteAndOnlyReadsFrameAtRelease)
{
	using namespace Durin;
	FGizmoGestureProbe Probe;
	ASSERT_TRUE(Probe.Initialize(2));
	static size_t RevisionReads;
	static uint64 Revision;
	RevisionReads = 0;
	Revision = 1;
	Probe.Objects[1]->Owner = Probe.Objects[0]->Owner;
	for (auto& Element : Probe.Objects)
		Element->RevisionReader = [](const DObject&, uint64) { ++RevisionReads; return Revision; };

	LevelEditor::FTransformGizmoTargetSet Targets;
	for (const auto& Element : Probe.Objects) Element->Bind(Targets);
	ASSERT_TRUE(Probe.Gizmo.Update(Targets, Probe.View, {}, nullptr));
	TStrongObjectPtr<DTransformProxy> Proxy(Probe.Gizmo.GetActiveTarget());
	ASSERT_NE(Proxy.Get(), nullptr);
	Tests::FTestEditorTransactorOwner Buffer;
	ASSERT_GE(Buffer->Begin("TransformGizmo", "Move two elements"), 0);
	FTransformProxyChangeSource Source(Proxy.Get(), Buffer->GetHistoryId(), "Translate");
	Source.BeginChange();
	const auto OriginalLocation = Probe.Objects.front()->GetTransform().Translation;
	auto Frame = Proxy->GetTransform();
	Frame.Translation += FVectorConstants::Right;
	Proxy->SetTransform(Frame);
	EXPECT_EQ(RevisionReads, 1u);
	Proxy->SetTransform(Frame);
	for (auto& Element : Probe.Objects) Element->TransformReads = 0;
	++Revision; // A change before release must invalidate the original topology.
	auto Change = Source.EndChange();
	for (const auto& Element : Probe.Objects) EXPECT_EQ(Element->TransformReads, 0u);
	EXPECT_EQ(RevisionReads, 1u);
	Durin::GUndo->StoreUndo(Proxy.Get(), std::move(Change));
	Buffer->End();
	ASSERT_EQ(Buffer->GetQueueLength(), 1u);
	EXPECT_EQ(Buffer->GetTransaction(0)->GetRecordCount(), 2u); // One shared owner snapshot and one proxy change.

	RevisionReads = 0;
	ASSERT_TRUE(Buffer->Undo());
	EXPECT_EQ(RevisionReads, 1u);
	ExpectVectorNear(Probe.Objects.front()->GetTransform().Translation, OriginalLocation);
	ExpectVectorNear(Proxy->GetTransform().Translation, Frame.Translation);
}

TEST(FTransformGizmoTests, MixedSelectionReplaysComponentsWithAndWithoutSnapshots)
{
	using namespace Durin;
	FGizmoGestureProbe Probe;
	ASSERT_TRUE(Probe.Initialize(2));
	auto& First = *Probe.Objects[0];
	auto& Second = *Probe.Objects[1];
	const auto BeforeFirst = First.GetTransform();
	const auto BeforeSecond = Second.GetTransform();
	Second.Owner->ClearFlags(EObjectFlags::Transactional);
	Tests::FTestEditorTransactorOwner Buffer;
	Probe.Begin(Buffer.Get());
	Probe.Move(Buffer.Get());
	const auto AfterFirst = First.GetTransform();
	const auto AfterSecond = Second.GetTransform();
	ASSERT_NE(AfterFirst.Translation, BeforeFirst.Translation);
	ASSERT_NE(AfterSecond.Translation, BeforeSecond.Translation);
	Probe.Release(Buffer.Get());
	ASSERT_EQ(Buffer->GetQueueLength(), 1u);
	const auto* Entry = Buffer->GetTransaction(0);
	ASSERT_NE(Entry, nullptr);
	EXPECT_TRUE(Entry->ContainsObject(First.Owner.Get()));
	EXPECT_FALSE(Entry->ContainsObject(Second.Owner.Get()));
	EXPECT_EQ(Entry->GetRecordCount(), 2u);
	ASSERT_TRUE(Buffer->Undo());
	ExpectVectorNear(First.GetTransform().Translation, BeforeFirst.Translation);
	ExpectVectorNear(Second.GetTransform().Translation, BeforeSecond.Translation);
	ASSERT_TRUE(Buffer->Redo());
	ExpectVectorNear(First.GetTransform().Translation, AfterFirst.Translation);
	ExpectVectorNear(Second.GetTransform().Translation, AfterSecond.Translation);
}

TEST(FTransformGizmoTests, DestroyingAnActiveGizmoCancelsItsRecording)
{
	using namespace Durin;
	Tests::FTestEditorTransactorOwner Buffer;
	std::shared_ptr<FProbeTransformTarget> Target;
	FTransform Initial;
	{
		FGizmoGestureProbe Probe;
		ASSERT_TRUE(Probe.Initialize(1));
		Target = Probe.Objects.front();
		Initial = Target->GetTransform();
		Probe.Begin(Buffer.Get());
		ASSERT_TRUE(Buffer->IsActive());
		CollectGarbage(EObjectFlags::Standalone);
		Probe.Move(Buffer.Get());
		ASSERT_NE(Target->GetTransform().Translation, Initial.Translation);
	}
	EXPECT_FALSE(Buffer->IsActive());
	EXPECT_FALSE(Buffer->CanUndo());
	ExpectVectorNear(Target->GetTransform().Translation, Initial.Translation);
}

TEST(FTransformGizmoTests, TargetInvalidatedDuringWriteCancelsGestureAndRestoresSurvivors)
{
	using namespace Durin;
	FGizmoGestureProbe Probe;
	ASSERT_TRUE(Probe.Initialize(2));
	Tests::FTestEditorTransactorOwner Buffer;
	const auto& Survivor = Probe.Objects.front();
	const auto Initial = Survivor->GetTransform();
	Probe.Begin(Buffer.Get());
	Probe.Move(Buffer.Get());
	ASSERT_NE(Survivor->GetTransform().Translation, Initial.Translation);

	auto* Expiring = Probe.Objects.back().get();
	const auto LastTransform = Expiring->GetTransform();
	Expiring->Setter = [Expiring](const FTransform&) { Expiring->bValid = false; };
	Probe.Move(Buffer.Get());

	EXPECT_FALSE(Expiring->bValid);
	EXPECT_FALSE(Probe.Gizmo.IsDragging());
	EXPECT_FALSE(Buffer->IsActive());
	EXPECT_EQ(Buffer->GetQueueLength(), 0u);
	ExpectVectorNear(Survivor->GetTransform().Translation, Initial.Translation);
	ExpectVectorNear(Expiring->GetTransform().Translation, LastTransform.Translation);
}

TEST(FTransformGizmoTests, EscapeRestoresTheEntireSelectionIncludingOutsideWrites)
{
	using namespace Durin;
	FGizmoGestureProbe Probe;
	ASSERT_TRUE(Probe.Initialize(2));
	Tests::FTestEditorTransactorOwner Buffer;
	const auto Initial = Probe.Objects[1]->GetTransform();
	for (const auto& Target : Probe.Objects) Target->Owner->ClearFlags(EObjectFlags::Transactional);
	Probe.Begin(Buffer.Get());
	Probe.Move(Buffer.Get());
	const auto Released = Probe.Objects[1]->GetTransform();
	Probe.Release(Buffer.Get());
	ASSERT_EQ(Buffer->GetQueueLength(), 1u);
	ASSERT_EQ(Buffer->GetTransaction(0)->GetRecordCount(), 1u);
	ASSERT_TRUE(Buffer->Undo());
	const auto RedoId = Buffer->GetRedoContext().TransactionId;

	ASSERT_TRUE(Probe.AimAtHandle());
	Probe.Begin(Buffer.Get());
	Probe.Move(Buffer.Get());
	auto* First = Probe.Objects[0].get();
	First->Owner->SetRelativeLocation(First->Owner->GetRelativeLocation() + FVector3(100, 200, 300));
	size_t RestoreWrites = 0;
	First->Setter = [&, First](const FTransform& Value) {
		++RestoreWrites;
		EXPECT_FALSE(GIsTransacting);
		EXPECT_EQ(GUndo, nullptr);
		First->Owner->SetRelativeTransform(Value);
	};
	size_t CanceledRecords = std::numeric_limits<size_t>::max();
	const auto Listener = Buffer->OnTransactionStateChanged().AddLambda(
		[&](const FTransactionContext&, ETransactionStateEventType Event) {
			if (Event == ETransactionStateEventType::TransactionCanceled) CanceledRecords = static_cast<FTransaction*>(GUndo)->GetRecordCount();
		});
	Probe.Input.bCancel = true;
	const bool bCanceled = Probe.Gizmo.Update(Probe.Targets, Probe.View, Probe.Input, Buffer.Get());
	First->Setter = {};
	Buffer->OnTransactionStateChanged().Remove(Listener);
	ASSERT_TRUE(bCanceled);
	EXPECT_EQ(CanceledRecords, 0u);
	EXPECT_FALSE(Buffer->IsActive());
	EXPECT_EQ(RestoreWrites, 1u);
	for (const auto& Target : Probe.Objects) ExpectVectorNear(Target->GetTransform().Translation, Initial.Translation);
	EXPECT_FALSE(Buffer->CanUndo());
	EXPECT_EQ(Buffer->GetRedoContext().TransactionId, RedoId);
	ASSERT_TRUE(Buffer->Redo());
	for (const auto& Target : Probe.Objects) ExpectVectorNear(Target->GetTransform().Translation, Released.Translation);
}

TEST(FTransformGizmoTests, EscapeUsesSnapshotsOnlyForTargetsLeftUnrestoredByReplay)
{
	using namespace Durin;
	FGizmoGestureProbe Probe;
	ASSERT_TRUE(Probe.Initialize(2));
	Tests::FTestEditorTransactorOwner History;
	for (auto& Target : Probe.Objects) Target->bRecordComponentState = true;
	const auto Initial = Probe.Objects.front()->GetTransform();
	Probe.Begin(History.Get());
	ASSERT_NE(GUndo, nullptr);
	int CommandValue = 1;
	auto* CommandTarget = Probe.Objects.back()->Owner.Get();
	GUndo->StoreUndo(CommandTarget, std::make_unique<FGestureCommand>(CommandValue));
	ASSERT_TRUE(GUndo->ContainsObject(CommandTarget));
	Probe.Move(History.Get());
	ASSERT_EQ(static_cast<FTransaction*>(GUndo)->GetRecordCount(), 2u);
	ASSERT_TRUE(GUndo->ContainsObject(Probe.Objects.front()->Owner.Get()));
	ASSERT_NE(CommandTarget->GetRelativeLocation(), Initial.Translation);

	std::array<size_t, 2> RestoreWrites{};
	for (size_t Index = 0; Index < Probe.Objects.size(); ++Index)
		Probe.Objects[Index]->Setter = [&, Index](const FTransform& Value) {
			++RestoreWrites[Index];
			EXPECT_EQ(GUndo, nullptr);
			Probe.Objects[Index]->Owner->SetRelativeTransform(Value);
		};
	Probe.Input.bCancel = true;
	const bool bCanceled = Probe.Gizmo.Update(Probe.Targets, Probe.View, Probe.Input, History.Get());
	for (const auto& Target : Probe.Objects) Target->Setter = {};
	ASSERT_TRUE(bCanceled);

	EXPECT_EQ(CommandValue, 0);
	EXPECT_EQ(RestoreWrites[0], 0u);
	EXPECT_EQ(RestoreWrites[1], 1u);
	for (const auto& Target : Probe.Objects) ExpectVectorNear(Target->GetTransform().Translation, Initial.Translation);
	EXPECT_EQ(History->GetQueueLength(), 0u);
}

TEST(FTransformGizmoTests, CommandSubmissionFailureLeavesGestureAvailableForCancellation)
{
	using namespace Durin;
	Tests::FTestEditorTransactorOwner History;
	FTransformGizmoTransactionProvider Provider(History.Get());
	ASSERT_TRUE(Provider.BeginUndoTransaction("Failed command"));
	int Value = 1;
	EXPECT_FALSE(Provider.EmitObjectChange(nullptr, std::make_unique<FGestureCommand>(Value)));
	EXPECT_TRUE(Provider.IsRecording());
	Provider.CancelUndoTransaction(true);
	EXPECT_FALSE(History->IsActive());
	EXPECT_EQ(History->GetQueueLength(), 0u);
}

TEST(FTransformGizmoTests, EscapeRestoresBeforeAnOutsideWriteThatPrecedesTheFirstPreview)
{
	using namespace Durin;
	FGizmoGestureProbe Probe;
	ASSERT_TRUE(Probe.Initialize(1));
	Tests::FTestEditorTransactorOwner History;
	auto& Owner = *Probe.Objects.front()->Owner;
	const auto Initial = Owner.GetRelativeLocation();

	Probe.Begin(History.Get());
	ASSERT_TRUE(Probe.Gizmo.IsDragging());
	Owner.SetRelativeLocation(Initial + FVector3(100, 200, 300));
	Probe.Move(History.Get());
	ASSERT_NE(GUndo, nullptr);
	ASSERT_TRUE(GUndo->ContainsObject(&Owner));
	Probe.Input.bCancel = true;
	ASSERT_TRUE(Probe.Gizmo.Update(Probe.Targets, Probe.View, Probe.Input, History.Get()));

	ExpectVectorNear(Owner.GetRelativeLocation(), Initial);
	EXPECT_FALSE(Probe.Gizmo.IsDragging());
	EXPECT_EQ(History->GetQueueLength(), 0u);
}

TEST(FTransformGizmoTests, UndoAndRedoDriveEachTargetThroughItsSetter)
{
	FGizmoGestureProbe Probe;
	ASSERT_TRUE(Probe.Initialize(2));
	Durin::Tests::FTestEditorTransactorOwner Buffer;
	const auto Before = Probe.Objects.front()->GetTransform();
	Probe.Begin(Buffer.Get());
	Probe.Move(Buffer.Get());
	const auto After = Probe.Objects.front()->GetTransform();
	Probe.Release(Buffer.Get());
	size_t Writes = 0;
	for (auto& Target : Probe.Objects)
		Target->Setter = [Owner = Target->Owner, &Writes](const Durin::FTransform& Value) {
			++Writes;
			Owner->SetRelativeTransform(Value);
		};
	ASSERT_TRUE(Buffer->Undo());
	for (auto& Target : Probe.Objects) ExpectVectorNear(Target->GetTransform().Translation, Before.Translation);
	ASSERT_TRUE(Buffer->Redo());
	for (auto& Target : Probe.Objects) ExpectVectorNear(Target->GetTransform().Translation, After.Translation);
	EXPECT_EQ(Writes, 4u);
}

class FGizmoReinstancingTests : public testing::TestWithParam<bool> {};

TEST_P(FGizmoReinstancingTests, ReplacementExpiresOnlyTheGestureInMixedHistory)
{
	using namespace Durin;
	FGizmoGestureProbe Probe;
	ASSERT_TRUE(Probe.Initialize(1));
	auto& Target = *Probe.Objects.front();
	Tests::FTestEditorTransactorOwner Buffer;
	int Neighbor = 0;
	const auto Prefix = Tests::RecordTestEdit(*Buffer.Get(), std::make_unique<FGestureCommand>(Neighbor));
	Buffer->SetUndoBarrier();
	const auto Before = Target.GetTransform();
	Probe.Begin(Buffer.Get());
	Probe.Move(Buffer.Get());
	auto* Proxy = Probe.Gizmo.GetActiveTarget();
	Probe.Release(Buffer.Get());
	const auto After = Target.GetTransform();
	ASSERT_NE(Before.Translation, After.Translation);
	const auto Gesture = Buffer->GetUndoContext().TransactionId;
	ASSERT_EQ(Buffer->GetTransaction(1)->GetRecordCount(), 2u);
	const auto Suffix = Tests::RecordTestEdit(*Buffer.Get(), std::make_unique<FGestureCommand>(Neighbor));
	ASSERT_TRUE(Buffer->Undo());

	const bool bReplaceProxy = GetParam();
	auto* Component = Target.Owner.Get();
	auto* SnapshotTarget = Component;
	FObjectReplacementMap::FEntry Entry;
	if (bReplaceProxy)
		Entry = {Proxy, NewObject<DTransformProxy>(Proxy->GetOuter())};
	else
	{
		SnapshotTarget = NewObject<DSceneComponent>(Component->GetOuter());
		SnapshotTarget->SetRelativeTransform(After);
		Entry = {Component, SnapshotTarget};
	}
	FObjectReplacementMap Map;
	ASSERT_TRUE(Map.BuildFromObjects(std::span(&Entry, 1)));
	auto ExpectHistory = [&] {
		EXPECT_EQ(Buffer->GetQueueLength(), 3u);
		EXPECT_EQ(Buffer->GetUndoCount(), 1u);
		EXPECT_EQ(Buffer->GetCurrentUndoBarrier(), 1);
		EXPECT_EQ(Buffer->FindTransactionIndex(Prefix), 0);
		EXPECT_EQ(Buffer->GetUndoContext().TransactionId, Gesture);
		EXPECT_EQ(Buffer->GetRedoContext().TransactionId, Suffix);
	};
	ExpectHistory();
	OnObjectsReinstanced().Broadcast(Map);
	ExpectHistory();
	size_t Writes = 0;
	Target.Setter = [&](const FTransform&) { ++Writes; };
	ASSERT_TRUE(IsValid(Component));
	ASSERT_TRUE(Buffer->Undo());
	ExpectVectorNear(SnapshotTarget->GetRelativeLocation(), Before.Translation);
	EXPECT_FALSE(Buffer->CanUndo());
	ASSERT_TRUE(Buffer->Redo());
	ExpectVectorNear(SnapshotTarget->GetRelativeLocation(), After.Translation);
	ExpectHistory();
	EXPECT_TRUE(IsValid(Component));
	EXPECT_EQ(Writes, 0u);
}

INSTANTIATE_TEST_SUITE_P(FTransformGizmoTests, FGizmoReinstancingTests, testing::Bool(),
	[](const testing::TestParamInfo<bool>& Info) { return Info.param ? "Proxy" : "Component"; });

TEST(FTransformGizmoTests, EmptyGestureUndoAndRedoNeverWriteComponents)
{
	FGizmoGestureProbe Probe;
	ASSERT_TRUE(Probe.Initialize(1));
	Durin::Tests::FTestEditorTransactorOwner Buffer;
	Probe.Objects.front()->Setter = [](const Durin::FTransform&) {
		ADD_FAILURE() << "Empty gesture wrote a component";
	};
	Probe.Begin(Buffer.Get());
	Probe.Release(Buffer.Get());
	ASSERT_EQ(Buffer->GetQueueLength(), 1u);
	EXPECT_EQ(Buffer->GetTransaction(0)->GetRecordCount(), 1u);
	ASSERT_TRUE(Buffer->Undo());
	ASSERT_TRUE(Buffer->Redo());
}

TEST(FTransformGizmoTests, ClampedWriteDirtiesPackageAndRecordsFrame)
{
	FGizmoGestureProbe Probe;
	ASSERT_TRUE(Probe.Initialize(1));
	Durin::Tests::FTestEditorTransactorOwner Buffer;
	auto* Package = MakeRevisionTestPackage("ClampedGizmoEdit");
	Probe.Objects[0]->BindPackage(Package);
	Package->ClearDirty();
	Probe.Objects[0]->Setter = [Package](const Durin::FTransform&) { if (!Durin::GIsTransacting) EXPECT_TRUE(Package->IsDirty()); };
	Probe.Begin(Buffer.Get());
	EXPECT_FALSE(Package->IsDirty());
	auto* Proxy = Probe.Gizmo.GetActiveTarget();
	const auto Before = Proxy->GetTransform();
	Probe.Move(Buffer.Get());
	const auto After = Proxy->GetTransform();
	ASSERT_NE(Before.Translation, After.Translation);
	Probe.Release(Buffer.Get());
	ASSERT_EQ(Buffer->GetQueueLength(), 1u);
	EXPECT_TRUE(Package->IsDirty());
	ASSERT_TRUE(Buffer->Undo());
	ExpectVectorNear(Proxy->GetTransform().Translation, Before.Translation);
	EXPECT_FALSE(Package->IsDirty());
	ASSERT_TRUE(Buffer->Redo());
	ExpectVectorNear(Proxy->GetTransform().Translation, After.Translation);
	EXPECT_TRUE(Package->IsDirty());
}

TEST(FTransformGizmoTests, UndoRestoresPackageCheckpointFromFirstWrite)
{
	for (const bool bInitiallyDirty : {false, true})
	{
		FGizmoGestureProbe Probe;
		ASSERT_TRUE(Probe.Initialize(1));
		Durin::Tests::FTestEditorTransactorOwner Buffer;
		auto* Package = MakeRevisionTestPackage("GizmoCheckpoint");
		Probe.Objects[0]->BindPackage(Package);
		Package->ClearDirty();
		if (bInitiallyDirty) Package->MarkDirty();
		const auto Initial = Probe.Objects[0]->GetTransform();
		Probe.Begin(Buffer.Get());
		Probe.Move(Buffer.Get());
		EXPECT_TRUE(Package->IsDirty());
		Package->MarkDirty(); // A later write does not replace the first capture.
		Probe.Release(Buffer.Get());
		ASSERT_TRUE(Buffer->Undo());
		ExpectVectorNear(Probe.Objects[0]->GetTransform().Translation, Initial.Translation);
		EXPECT_EQ(Package->IsDirty(), bInitiallyDirty);
		ASSERT_TRUE(Buffer->Redo());
		EXPECT_TRUE(Package->IsDirty());
	}
}

TEST(FTransformGizmoTests, HistoryFreePreviewMarksSharedOwnerOnEachMove)
{
	for (const bool bCancel : {false, true})
	{
		FGizmoGestureProbe Probe;
		ASSERT_TRUE(Probe.Initialize(2));
		auto* Package = MakeRevisionTestPackage("UnrecordedGizmoEdit");
		Probe.Objects[0]->BindPackage(Package);
		Probe.Objects[1]->Owner = Probe.Objects[0]->Owner;
		const auto Initial = Probe.Objects[0]->GetTransform();
		Package->ClearDirty();
		Probe.Begin(nullptr);
		EXPECT_FALSE(Package->IsDirty());
		Probe.Move(nullptr);
		EXPECT_TRUE(Package->IsDirty());
		Package->ClearDirty();
		Probe.Move(nullptr);
		EXPECT_TRUE(Package->IsDirty());
		const auto Preview = Probe.Objects[0]->GetTransform();
		ASSERT_NE(Preview.Translation, Initial.Translation);
		if (bCancel) Probe.Gizmo.CancelUpdate();
		else Probe.Release(nullptr);
		EXPECT_FALSE(Probe.Gizmo.IsDragging());
		ExpectVectorNear(Probe.Objects[0]->GetTransform().Translation, bCancel ? Initial.Translation : Preview.Translation);
		EXPECT_TRUE(Package->IsDirty());
	}
}

TEST(FTransformGizmoTests, DiscardedHistoryLeavesReleasedTransformAppliedAndDirty)
{
	FGizmoGestureProbe Probe;
	ASSERT_TRUE(Probe.Initialize(1));
	Durin::Tests::FTestEditorTransactorOwner Buffer;
	auto* Package = MakeRevisionTestPackage("DiscardedGizmoEdit");
	Package->SetPlayInEditor(true);
	Probe.Objects.front()->BindPackage(Package);
	Package->ClearDirty();
	const auto Initial = Probe.Objects.front()->GetTransform();
	Probe.Begin(Buffer.Get());
	Probe.Move(Buffer.Get());
	const auto Preview = Probe.Objects.front()->GetTransform();
	ASSERT_NE(Initial.Translation, Preview.Translation);
	ASSERT_TRUE(Package->IsDirty());
	Probe.Input.bLeftMouseDown = false;
	EXPECT_TRUE(Probe.Gizmo.Update(Probe.Targets, Probe.View, Probe.Input, Buffer.Get()));
	EXPECT_FALSE(Probe.Gizmo.IsDragging());
	EXPECT_FALSE(Buffer->CanUndo());
	EXPECT_TRUE(Package->IsDirty());
	ExpectVectorNear(Probe.Objects.front()->GetTransform().Translation, Preview.Translation);
}

TEST(FTransformGizmoTests, RedoUsesReleasedFrameAfterAnOutsideWriteDuringDrag)
{
	FGizmoGestureProbe Probe;
	ASSERT_TRUE(Probe.Initialize(1));
	Durin::Tests::FTestEditorTransactorOwner Buffer;
	const auto Before = Probe.Objects[0]->GetTransform();
	Probe.Begin(Buffer.Get());
	Probe.Move(Buffer.Get());
	const auto Released = Probe.Objects[0]->GetTransform().Translation;
	Probe.Objects[0]->Owner->SetRelativeLocation(Probe.Objects[0]->Owner->GetRelativeLocation() + Durin::FVector3(100, 200, 300));
	Probe.Release(Buffer.Get());
	EXPECT_FALSE(Probe.Gizmo.IsDragging());
	ASSERT_TRUE(Buffer->Undo());
	ExpectVectorNear(Probe.Objects[0]->GetTransform().Translation, Before.Translation);
	ASSERT_TRUE(Buffer->Redo());
	ExpectVectorNear(Probe.Objects[0]->GetTransform().Translation, Released);
}

TEST(FTransformGizmoTests, RedoUsesReleasedFrameAfterAnOutsideWriteBeforeUndo)
{
	using namespace Durin;
	FGizmoGestureProbe Probe;
	ASSERT_TRUE(Probe.Initialize(1));
	Tests::FTestEditorTransactorOwner Buffer;
	auto& Owner = *Probe.Objects.front()->Owner;
	const auto Before = Owner.GetRelativeLocation();
	Probe.Begin(Buffer.Get());
	Probe.Move(Buffer.Get());
	Probe.Release(Buffer.Get());
	const auto Released = Owner.GetRelativeLocation();
	const auto Outside = Released + FVector3(100, 200, 300);
	Owner.SetRelativeLocation(Outside);
	ASSERT_TRUE(Buffer->Undo());
	ExpectVectorNear(Owner.GetRelativeLocation(), Before);
	ASSERT_TRUE(Buffer->Redo());
	ExpectVectorNear(Owner.GetRelativeLocation(), Released);
}

TEST(FTransformGizmoTests, ForeignRecordingDefersRestoreWithoutJoiningItsHistory)
{
	using namespace Durin;
	FGizmoGestureProbe Probe;
	ASSERT_TRUE(Probe.Initialize(2));
	Tests::FTestEditorTransactorOwner Buffer;
	TStrongObjectPtr<DSceneComponent> ForeignComponent(NewObject<DSceneComponent>(Durin::GetTransientPackage(), NAME_None, EObjectFlags::Transactional));
	const auto Initial = Probe.Objects[0]->GetTransform();
	Probe.Begin(Buffer.Get());
	Probe.Move(Buffer.Get());
	const auto Preview = Probe.Objects[1]->GetTransform();
	auto* First = Probe.Objects[0].get();
	bool bReplaceRecording = true;
	uint64 ForeignOperation = 0;
	First->Setter = [&](const FTransform& Value) {
		First->Owner->SetRelativeTransform(Value);
		if (!std::exchange(bReplaceRecording, false)) return;
		Buffer->Cancel();
		ASSERT_EQ(Buffer->Begin("ForeignEdit", "Foreign edit"), 0);
		ForeignOperation = GUndo->GetContext().OperationId;
		ForeignComponent->Modify();
		ForeignComponent->SetRelativeLocation(FVector3(10.0, 0.0, 0.0));
	};
	Probe.Move(Buffer.Get());
	ASSERT_NE(GUndo, nullptr);
	ASSERT_NE(ForeignOperation, 0u);
	EXPECT_EQ(GUndo->GetContext().OperationId, ForeignOperation);
	EXPECT_TRUE(Probe.Gizmo.IsDragging());
	ExpectVectorNear(Probe.Objects[1]->GetTransform().Translation, Preview.Translation);

	Buffer->End();
	EXPECT_TRUE(Probe.Gizmo.Update(Probe.Targets, Probe.View, Probe.Input, Buffer.Get()));
	EXPECT_FALSE(Probe.Gizmo.IsDragging());
	for (const auto& Target : Probe.Objects) ExpectVectorNear(Target->GetTransform().Translation, Initial.Translation);
	ASSERT_EQ(Buffer->GetQueueLength(), 1u);
	EXPECT_EQ(Buffer->GetTransaction(0)->GetRecordCount(), 1u);
	ASSERT_TRUE(Buffer->Undo());
	ExpectVectorNear(ForeignComponent->GetRelativeLocation(), FVector3(0.0));
	for (const auto& Target : Probe.Objects) ExpectVectorNear(Target->GetTransform().Translation, Initial.Translation);
}

TEST(FTransformGizmoTests, ShutdownReleasesDeferredCaptureWithoutWritingIntoReplacement)
{
	using namespace Durin;
	Tests::FTestEditorTransactorOwner History;
	FGizmoGestureProbe Probe;
	ASSERT_TRUE(Probe.Initialize(1));
	Probe.Begin(History.Get());
	Probe.Move(History.Get());
	ASSERT_TRUE(Probe.Gizmo.IsDragging());
	const auto Preview = Probe.Objects.front()->GetTransform();
	History->Cancel();
	ASSERT_EQ(History->Begin("ForeignEdit", "Replacement"), 0);
	const auto Operation = GUndo->GetContext().OperationId;
	Probe.Gizmo.CancelUpdate();
	EXPECT_TRUE(Probe.Gizmo.IsDragging());
	Probe.Gizmo.Shutdown();
	EXPECT_FALSE(Probe.Gizmo.IsDragging());
	EXPECT_EQ(Probe.Gizmo.GetActiveTarget(), nullptr);
	ASSERT_NE(GUndo, nullptr);
	EXPECT_EQ(GUndo->GetContext().OperationId, Operation);
	History->End();
	EXPECT_FALSE(History->CanUndo());
	ExpectVectorNear(Probe.Objects.front()->GetTransform().Translation, Preview.Translation);
}

TEST(FTransformGizmoTests, CancelDuringBindingCaptureAbortsBeforeOpeningTheTransaction)
{
	using namespace Durin;
	FGizmoGestureProbe Probe;
	ASSERT_TRUE(Probe.Initialize(1));
	auto* Component = Probe.Objects.front()->Owner.Get();
	bool bRequestedCancel = false;
	Probe.Targets.Targets.clear();
	Probe.Targets.AddComponentCustom(Component, [&] {
		if (!bRequestedCancel && Probe.Gizmo.IsDragging())
		{
			bRequestedCancel = true;
			Probe.Gizmo.CancelUpdate();
		}
		return Component->GetWorldTransform();
	}, [Component](const FTransform& Frame, LevelEditor::FTransformGizmoWriteContext) { Component->SetWorldTransform(Frame); });
	ASSERT_TRUE(Probe.AimAtHandle());
	auto* OriginalProxy = Probe.Gizmo.GetActiveTarget();
	Tests::FTestEditorTransactorOwner History;
	int Starts = 0;
	const auto Listener = History->OnTransactionStateChanged().AddLambda([&](const auto&, ETransactionStateEventType Event) {
		if (Event == ETransactionStateEventType::TransactionStarted) ++Starts;
	});
	EXPECT_FALSE(Probe.Gizmo.Update(Probe.Targets, Probe.View, Probe.Input, History.Get()));
	History->OnTransactionStateChanged().Remove(Listener);
	EXPECT_TRUE(bRequestedCancel);
	EXPECT_EQ(Starts, 0);
	EXPECT_FALSE(Probe.Gizmo.IsDragging());
	EXPECT_EQ(Probe.Gizmo.GetActiveTarget(), OriginalProxy);
	EXPECT_EQ(GUndo, nullptr);
	EXPECT_EQ(History->GetQueueLength(), 0u);

	ASSERT_TRUE(Probe.Gizmo.Update(Probe.Targets, Probe.View, Probe.Input, History.Get()));
	ASSERT_TRUE(Probe.Gizmo.IsDragging());
	Probe.Move(History.Get());
	Probe.Release(History.Get());
	EXPECT_EQ(History->GetQueueLength(), 1u);
}

TEST(FTransformGizmoTests, CancelFromEditBeginClosesTheSequenceAndDiscardsTheTransaction)
{
	using namespace Durin;
	FGizmoGestureProbe Probe;
	ASSERT_TRUE(Probe.Initialize(1));
	Tests::FTestEditorTransactorOwner History;
	auto* Proxy = Probe.Gizmo.GetActiveTarget();
	int Begins = 0, Ends = 0;
	Proxy->OnBeginTransformEdit.AddLambda([&](DTransformProxy*) {
		++Begins;
		EXPECT_TRUE(History->IsActive());
		Probe.Gizmo.CancelUpdate();
	});
	Proxy->OnEndTransformEdit.AddLambda([&](DTransformProxy*) { ++Ends; });
	Probe.Begin(History.Get());
	EXPECT_EQ(Begins, 1);
	EXPECT_EQ(Ends, 1);
	EXPECT_FALSE(Probe.Gizmo.IsDragging());
	EXPECT_FALSE(History->IsActive());
	EXPECT_EQ(History->GetQueueLength(), 0u);
}

TEST(FTransformGizmoTests, RejectedTransactionDoesNotStartAnEditSequence)
{
	using namespace Durin;
	FGizmoGestureProbe Probe;
	ASSERT_TRUE(Probe.Initialize(1));
	Tests::FTestEditorTransactorOwner Buffer;
	auto* Proxy = Probe.Gizmo.GetActiveTarget();
	ASSERT_NE(Proxy, nullptr);
	int Begins = 0;
	Proxy->OnBeginTransformEdit.AddLambda([&](DTransformProxy*) { ++Begins; });
	const auto Listener = Buffer->OnTransactionStateChanged().AddLambda(
		[&](const FTransactionContext&, ETransactionStateEventType Event) {
			if (Event == ETransactionStateEventType::TransactionStarted) Buffer->Cancel();
		});
	const auto Initial = Probe.Objects[0]->GetTransform();

	Probe.Begin(Buffer.Get());
	Buffer->OnTransactionStateChanged().Remove(Listener);

	EXPECT_EQ(Begins, 0);
	EXPECT_FALSE(Probe.Gizmo.IsDragging());
	EXPECT_FALSE(Buffer->IsActive());
	EXPECT_EQ(Buffer->GetQueueLength(), 0u);
	ExpectVectorNear(Probe.Objects[0]->GetTransform().Translation, Initial.Translation);
}

TEST(FTransformGizmoTests, IdleGizmoYieldsToPropertyRecordingWithoutReportingFailure)
{
	FGizmoGestureProbe Probe;
	ASSERT_TRUE(Probe.Initialize(1));
	const auto Before = Probe.Objects.front()->GetTransform().Translation;
	Durin::Tests::FTestEditorTransactorOwner Buffer;
	ASSERT_GE(Buffer->Begin("ReflectedProperty", "Edit Color"), 0);
	EXPECT_TRUE(Probe.Gizmo.Update(Probe.Targets, Probe.View, Probe.Input, Buffer.Get()));
	EXPECT_TRUE(Probe.Gizmo.Update(Probe.Targets, Probe.View, Probe.Input, Buffer.Get()));
	EXPECT_FALSE(Probe.Gizmo.IsDragging());
	EXPECT_FALSE(Probe.Gizmo.IsHovered());
	EXPECT_EQ(Probe.Objects.front()->GetTransform().Translation, Before);
	EXPECT_TRUE(Buffer->IsActive());
	EXPECT_EQ(Buffer->End(), 1);
	EXPECT_FALSE(Buffer->CanUndo());

	// A fresh press after the other host finishes must be able to acquire capture.
	ASSERT_TRUE(Probe.AimAtHandle());
	Probe.Begin(Buffer.Get());
	ASSERT_TRUE(Probe.Gizmo.IsDragging());
	Probe.Move(Buffer.Get());
	Probe.Release(Buffer.Get());
	EXPECT_FALSE(Buffer->IsActive());
	EXPECT_NE(Probe.Objects.front()->GetTransform().Translation, Before);
	ASSERT_EQ(Buffer->GetQueueLength(), 1u);
	ASSERT_TRUE(Buffer->Undo());
	EXPECT_EQ(Probe.Objects.front()->GetTransform().Translation, Before);
}
