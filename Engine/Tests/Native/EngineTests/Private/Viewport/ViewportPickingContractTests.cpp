#include "LevelEditorModeTestHost.h"
#include "Editor/EditorActorSubsystemTestSupport.h"
#include "Workspace/LevelEditorContext.h"
#include "Panels/WorldOutlinerRangeSelection.h"
#include "Panels/MonaWorldOutliner.h"
#include "Panels/MonaDetails.h"
#include "Editor/EditorHistoryCommands.h"
#include "PropertyEditor/RetainedPropertyLayout.h"
#include "Widgets/MonaWidgetRoot.h"
#include "Widgets/MTreeView.h"
#include "Widgets/MWindow.h"
#include "Workspace/LevelEditorCommands.h"

#include "ViewportTestSupport.h"
#include "EditorSupportDelegates.h"
#include "Asset/AssetCompilingManager.h"
#include "Texture/Texture2D.h"
#include "DObject/PropertyChange.h"
#include "Editor/EditorTransactionTestSupport.h"
#include "Components/SplineMeshComponent.h"
#include "EditorModeManager.h"
#include "StaticMesh/StaticMesh.h"
#include "StaticMesh/StaticMeshBuild.h"
#include "StaticMesh/StaticMeshResources.h"
#include "Viewport/ViewportPickingService.h"


namespace
{
	struct FFakePickingState
	{
		std::vector<Durin::FHitProxyRenderRequest> Requests;
		std::function<void()> DuringPick;
		std::shared_ptr<const Durin::FHitProxyMap> Map;
		bool bReturnHit = true;
		double Distance = 3.0;
		std::optional<uint32> Token;
	};

	class FImmediatePickingBackend final : public Durin::LevelEditor::IViewportPickingBackend
	{
	public:
		explicit FImmediatePickingBackend(std::shared_ptr<FFakePickingState> InState) : State(std::move(InState)) {}
		auto GetHitProxyMap(Durin::FSceneInterface*, Durin::FHitProxyRenderRequest Request) -> std::shared_ptr<const Durin::FHitProxyMap> override
		{
			const uint32 Token = !State->bReturnHit ? 0u : State->Token.value_or(!Request.Primitives.empty()
				? Request.Primitives.front().Id.Value : !Request.Overlays.empty() ? Request.Overlays.front().Id.Value : 0u);
			const auto Map = State->Map ? State->Map : MakeHitProxyTestMap(Request.View, Token, float(State->Distance));
			State->Requests.push_back(std::move(Request));
			if (State->DuringPick) State->DuringPick();
			return Map;
		}
	private:
		std::shared_ptr<FFakePickingState> State;
	};

	struct FPickingFixture
	{
		Durin::Tests::FActorEditorFixture Editor;
		Durin::DWorld* World = nullptr;
		Durin::DLevel* Level = nullptr;
		Durin::AStaticMeshActor* Actor = nullptr;
		Durin::LevelEditor::FLevelEditorViewportClient Client;
		Durin::FSceneView View;

		explicit FPickingFixture(Durin::DObject* MeshOuter = nullptr)
		{
			World = Editor.GetWorld();
			Level = World->GetCurrentLevel();
			Durin::DStaticMesh* Mesh = Durin::DStaticMesh::CreateDebugTriangle(MeshOuter ? MeshOuter : Level);
			Actor = Level->SpawnActor<Durin::AStaticMeshActor>("Target");
			expect_ne(Actor, nullptr);
			Actor->GetStaticMeshComponent()->SetStaticMesh(Mesh);
			Actor->GetStaticMeshComponent()->SetWorldLocation(
				Client.GetCameraTransform().GetLocation() + Client.GetCameraTransform().GetForwardVector() * 3.0);
			Client.InitializeForLevel(Level);
			expect_true(Client.BuildViewMatrices(800, 600, View));
		}


	private:
		static auto expect_true(bool Value) -> void { if (!Value) throw std::runtime_error("fixture setup failed"); }
		template<typename T> static auto expect_ne(T* Value, std::nullptr_t) -> void
		{
			if (!Value) throw std::runtime_error("fixture setup failed");
		}
	};

}
TEST(FViewportPickingContractTests, RejectsOutsideViewAndPreservesExactPrimitiveIdentity)
{
	using namespace Durin::LevelEditor;
	FPickingFixture Fixture;
	auto State = std::make_shared<FFakePickingState>();
	Fixture.Client.SetPickingBackendForTesting(std::make_unique<FImmediatePickingBackend>(State));
	EXPECT_EQ(Fixture.Client.PickViewport(Fixture.Level, Fixture.View, {-1.0f, 300.0f}).Status, EViewportPickStatus::Invalid);
	EXPECT_TRUE(State->Requests.empty());
	const auto Pick = Fixture.Client.PickViewport(Fixture.Level, Fixture.View, {400.0f, 300.0f});
	ASSERT_EQ(Pick.Status, EViewportPickStatus::Completed);
	ASSERT_TRUE(Pick.Hit);
	EXPECT_EQ(Pick.Hit->Kind, EViewportPickHitKind::SceneGeometry);
	EXPECT_EQ(Pick.Hit->Actor.Get(), Fixture.Actor);
	EXPECT_EQ(Pick.Hit->Component.Get(), Fixture.Actor->GetStaticMeshComponent());
	EXPECT_EQ(Pick.Hit->PrimitiveId, Fixture.Actor->GetStaticMeshComponent()->GetPrimitiveComponentId());
}

TEST(FViewportPickingContractTests, SwitchingPlayLevelsInvalidatesHitsAndKeepsEditorPrimitiveIdentity)
{
	using namespace Durin;
	using namespace Durin::LevelEditor;
	FPickingFixture Fixture(GetTransientPackage());
	auto* Host = Fixture.Editor.GetEditor();
	auto State = std::make_shared<FFakePickingState>();
	Fixture.Client.SetPickingBackendForTesting(std::make_unique<FImmediatePickingBackend>(State));
	const auto EditorId = Fixture.Actor->GetStaticMeshComponent()->GetPrimitiveComponentId();
	auto Pick = [&](DLevel* Level) {
		return Fixture.Client.PickViewport(Level, Fixture.View, {400.0f, 300.0f});
	};
	ASSERT_TRUE(Pick(Fixture.Level).Hit);
	std::string Error;
	ASSERT_TRUE(Host->StartPlaySession({.SourceLevel = Fixture.Level, .GameMode = nullptr}, &Error)) << Error;
	auto* PlayLevel = Host->GetPlayWorld()->GetCurrentLevel();
	auto* PlayOnly = PlayLevel->SpawnActor<AStaticMeshActor>("PlayOnly");
	ASSERT_NE(PlayOnly, nullptr);
	PlayOnly->GetStaticMeshComponent()->SetStaticMesh(Fixture.Actor->GetStaticMeshComponent()->GetStaticMesh());
	auto PlayHit = Pick(PlayLevel);
	ASSERT_TRUE(PlayHit.Hit);
	EXPECT_NE(PlayHit.Hit->PrimitiveId, EditorId);
	ASSERT_TRUE(Pick(PlayLevel).Hit);
	EXPECT_EQ(State->Requests.size(), 3u);
	Host->RequestStopPlaySession();
	Host->Tick(0.01f, false);
	auto EditorHit = Pick(Fixture.Level);
	ASSERT_TRUE(EditorHit.Hit);
	EXPECT_EQ(State->Requests.size(), 4u);
	EXPECT_EQ(EditorHit.Hit->PrimitiveId, EditorId);
	EXPECT_EQ(EditorHit.Hit->Actor.Get(), Fixture.Actor);
	EXPECT_EQ(State->Requests.back().Primitives.size(), 1u);
}

TEST(FViewportPickingContractTests, SelectabilityBelongsToEachMeshComponent)
{
	using namespace Durin;
	using namespace Durin::LevelEditor;
	FPickingFixture Fixture;
	auto State = std::make_shared<FFakePickingState>();
	Fixture.Client.SetPickingBackendForTesting(std::make_unique<FImmediatePickingBackend>(State));
	auto* First = Fixture.Actor->GetStaticMeshComponent();
	auto* Other = Fixture.Level->SpawnActor<AStaticMeshActor>("Other")->GetStaticMeshComponent();
	Other->SetStaticMesh(First->GetStaticMesh());
	ASSERT_TRUE(First->IsSelectable());
	First->SetSelectable(false);
	const auto Pick = [&] { return Fixture.Client.PickViewport(Fixture.Level, Fixture.View, {400.f, 300.f}); };
	auto Result = Pick();
	ASSERT_TRUE(Result.Hit);
	EXPECT_EQ(Result.Hit->Component.Get(), Other);
	EXPECT_EQ(State->Requests.back().Primitives.size(), 1u);
	Other->SetSelectable(false);
	Result = Pick();
	EXPECT_EQ(Result.Status, EViewportPickStatus::Completed);
	EXPECT_FALSE(Result.Hit);
	First->SetSelectable(true);
	State->DuringPick = [&] { First->SetSelectable(false); };
	EXPECT_EQ(Pick().Status, EViewportPickStatus::Invalid);
}

TEST(FViewportPickingContractTests, ReturnsBlankSpaceImmediately)
{
	using namespace Durin::LevelEditor;
	FPickingFixture Fixture;
	auto State = std::make_shared<FFakePickingState>();
	State->bReturnHit = false;
	Fixture.Client.SetPickingBackendForTesting(std::make_unique<FImmediatePickingBackend>(State));
	const auto Blank = Fixture.Client.PickViewport(Fixture.Level, Fixture.View, {400.f, 300.f});
	EXPECT_EQ(Blank.Status, EViewportPickStatus::Completed);
	EXPECT_FALSE(Blank.Hit);
}

TEST(FViewportPickingContractTests, RejectsTargetsRetiredDuringSynchronousQuery)
{
	using namespace Durin::LevelEditor;
	FPickingFixture Fixture;
	auto State = std::make_shared<FFakePickingState>();
	Fixture.Client.SetPickingBackendForTesting(std::make_unique<FImmediatePickingBackend>(State));
	State->DuringPick = [&] { Fixture.Actor->SetActorHiddenInGame(true); };
	EXPECT_EQ(Fixture.Client.PickViewport(Fixture.Level, Fixture.View, {400.f, 300.f}).Status, EViewportPickStatus::Invalid);
	Fixture.Actor->SetActorHiddenInGame(false);
	State->DuringPick = [&] { EXPECT_TRUE(Fixture.Level->DestroyActor(Fixture.Actor)); Durin::CollectGarbage(Durin::EObjectFlags::Standalone); };
	EXPECT_EQ(Fixture.Client.PickViewport(Fixture.Level, Fixture.View, {400.f, 300.f}).Status, EViewportPickStatus::Invalid);
}

TEST(FViewportPickingContractTests, ReregisteringSameComponentRejectsOldMapAndRefreshesEachViewport)
{
	using namespace Durin::LevelEditor;
	FPickingFixture Fixture;
	FLevelEditorViewportClient Second;
	Second.InitializeForLevel(Fixture.Level);
	auto FirstState = std::make_shared<FFakePickingState>();
	auto SecondState = std::make_shared<FFakePickingState>();
	Fixture.Client.SetPickingBackendForTesting(std::make_unique<FImmediatePickingBackend>(FirstState));
	Second.SetPickingBackendForTesting(std::make_unique<FImmediatePickingBackend>(SecondState));
	auto Pick = [&](FLevelEditorViewportClient& Client) {
		return Client.PickViewport(Fixture.Level, Fixture.View, {400.f, 300.f});
	};
	ASSERT_TRUE(Pick(Second).Hit);
	auto* Component = Fixture.Actor->GetStaticMeshComponent();
	FirstState->DuringPick = [&] {
		Component->UnregisterComponent();
		Component->RegisterComponent();
	};
	const auto Stale = Pick(Fixture.Client);
	ASSERT_TRUE(Component->IsRegistered());
	EXPECT_EQ(Stale.Status, EViewportPickStatus::Invalid);
	EXPECT_FALSE(Stale.Hit);
	FirstState->DuringPick = {};
	for (auto* Client : {&Fixture.Client, &Second})
	{
		const auto Fresh = Pick(*Client);
		ASSERT_EQ(Fresh.Status, EViewportPickStatus::Completed);
		ASSERT_TRUE(Fresh.Hit);
		EXPECT_EQ(Fresh.Hit->Component.Get(), Component);
	}
	EXPECT_EQ(FirstState->Requests.size(), 2u);
	EXPECT_EQ(SecondState->Requests.size(), 2u);
}

TEST(FViewportPickingContractTests, SwitchingLevelsStopsInvalidationsFromTheOldLevel)
{
	using namespace Durin;
	using namespace Durin::LevelEditor;
	FPickingFixture Fixture;
	auto State = std::make_shared<FFakePickingState>();
	Fixture.Client.SetPickingBackendForTesting(std::make_unique<FImmediatePickingBackend>(State));
	auto* Other = NewObject<DLevel>(Fixture.World, "OtherPickingLevel");
	Fixture.Client.InitializeForLevel(Other);
	const auto Pick = [&] { return Fixture.Client.PickViewport(Other, Fixture.View, {400.f, 300.f}); };
	EXPECT_EQ(Pick().Status, EViewportPickStatus::Completed);
	auto* Component = Fixture.Actor->GetStaticMeshComponent();
	Component->UnregisterComponent();
	Component->RegisterComponent();
	EXPECT_EQ(Pick().Status, EViewportPickStatus::Completed);
	EXPECT_EQ(State->Requests.size(), 1u);
}

TEST(FViewportPickingContractTests, ViewportCommandScopesRespectGizmoAndPlayOwnership)
{
	using namespace Durin;
	using namespace Durin::LevelEditor;
	FPickingFixture Fixture;
	FLevelEditorContext Context;
	Context.EditorHost = Fixture.Editor.GetEditor();
	Context.SynchronizeWorld(Fixture.World);
	auto Commands = std::make_shared<FLevelEditorCommands>(Context, nullptr);
	Fixture.Client.BindCommands(Commands);
	auto& Registry = Commands->Bindings;
	EXPECT_FALSE(Registry.SetActiveChord(Commands->Rotate, Commands->Play.Toggle->ActiveChord));
	EXPECT_FALSE(Registry.SetActiveChord(Commands->Play.Step, Commands->InsertElement->ActiveChord));
	EXPECT_FALSE(Registry.SetActiveChord(Commands->InsertElement, Commands->DeleteSelection->ActiveChord));
	EXPECT_EQ(Registry.ResolveChord("ComponentVisualizer", {EKey::Delete}), Commands->DeleteSelection);
	EXPECT_EQ(Registry.ResolveChord("Viewport", {EKey::F5}), Commands->Play.Toggle);
	EXPECT_FALSE(Registry.ResolveChord("Outliner", {EKey::W}));
	ASSERT_TRUE(Registry.SetActiveChord(Commands->Rotate, {EKey::J}));
	Tests::FLevelEditorModeTestHost Host(Context, NewObject<DAssetEditorSubsystem>());
	Host.GetAssetEditorSubsystem()->RegisterEditorModes();
	FEditorModeTools Manager;
	auto& Gizmo = Fixture.Client.GetTransformGizmo();
	Gizmo.SetMode(ETransformGizmoMode::Translate);
	auto Press = [&](EKey Key, bool Ctrl = false, bool Text = false) {
		FLevelEditorViewportInput Input;
		Input.PressedKeys = {Key};
		Input.bCtrl = Ctrl;
		Input.bWantTextInput = Text;
		Manager.Tick(Host, Fixture.Client, Fixture.View, Input, Fixture.Editor.GetTransactions());
		return Input.PressedKeys.empty();
	};
	EXPECT_FALSE(Press(EKey::E));
	EXPECT_FALSE(Press(EKey::J, true));
	EXPECT_FALSE(Press(EKey::J, false, true));
	EXPECT_FALSE(Press(EKey::F5));
	EXPECT_EQ(Gizmo.GetMode(), ETransformGizmoMode::Translate);
	EXPECT_TRUE(Press(EKey::J));
	EXPECT_EQ(Gizmo.GetMode(), ETransformGizmoMode::Rotate);
	EXPECT_TRUE(Press(EKey::R));
	EXPECT_EQ(Gizmo.GetMode(), ETransformGizmoMode::Scale);
	EXPECT_TRUE(Press(EKey::W));
	EXPECT_EQ(Gizmo.GetMode(), ETransformGizmoMode::Translate);
	EXPECT_FALSE(Fixture.Editor.GetTransactions()->CanUndo());
	Manager.DeactivateAllModes(&Host);
}

TEST(FViewportPickingContractTests, SelectModeSharesClipboardAndKeepsDuplicateLocal)
{
	FPickingFixture Fixture;
	auto* Transactions = Fixture.Editor.GetTransactions();
	Durin::LevelEditor::FLevelEditorContext Context;
	Durin::Tests::FLevelEditorModeTestHost ModeHost(Context, Durin::NewObject<Durin::DAssetEditorSubsystem>());
	Context.EditorHost = Fixture.Editor.GetEditor();
	Context.SynchronizeWorld(Fixture.World);
	auto* Source = Fixture.Level->SpawnActor<Durin::ACameraActor>("Source");
	Context.GetMutableSelectionSet().SelectActor(Source);
	Durin::LevelEditor::FEditorModeTools Manager;
	ModeHost.GetAssetEditorSubsystem()->RegisterEditorModes();
	Durin::LevelEditor::FLevelEditorViewportInput Input;
	auto Commands = std::make_shared<Durin::LevelEditor::FLevelEditorCommands>(Context, nullptr);
	Fixture.Client.BindCommands(Commands);
	Input.bCtrl = true;
	Input.PressedKeys = {Durin::EKey::C};
	ASSERT_TRUE(Manager.Tick(ModeHost, Fixture.Client, Fixture.View, Input, Transactions));
	EXPECT_EQ(Context.GetPrimarySelectedActor(), Source);
	EXPECT_FALSE(Transactions->CanUndo());
	Source->SetActorHiddenInGame(true);
	auto* Other = Fixture.Level->SpawnActor<Durin::AActor>("Other");
	Context.GetMutableSelectionSet().SelectActor(Other);
	ASSERT_TRUE(Commands->Bindings.SetActiveChord(Commands->Duplicate, {Durin::EKey::J, Durin::EKeyModFlags::Control}));
	Input.PressedKeys = {Durin::EKey::D};
	Manager.Tick(ModeHost, Fixture.Client, Fixture.View, Input, Transactions);
	EXPECT_EQ(Context.GetPrimarySelectedActor(), Other);
	EXPECT_FALSE(Transactions->CanUndo());
	Input.PressedKeys = {Durin::EKey::J};
	ASSERT_TRUE(Manager.Tick(ModeHost, Fixture.Client, Fixture.View, Input, Transactions));
	auto* Copy = Context.GetPrimarySelectedActor();
	ASSERT_NE(Copy, nullptr);
	EXPECT_NE(Copy, Other);
	EXPECT_FALSE(Copy->GetRootComponent());
	EXPECT_TRUE(Fixture.Level->ContainsActor(Copy));
	auto State = std::make_shared<FFakePickingState>();
	Fixture.Client.SetPickingBackendForTesting(std::make_unique<FImmediatePickingBackend>(State));
	const auto Pick = [&] { return Fixture.Client.PickViewport(Fixture.Level, Fixture.View, {400.f, 300.f}); };
	ASSERT_TRUE(Pick().Hit);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_FALSE(Fixture.Level->ContainsActor(Copy));
	ASSERT_TRUE(Pick().Hit);
	ASSERT_TRUE(Transactions->Redo());
	ASSERT_TRUE(Pick().Hit);
	EXPECT_EQ(State->Requests.size(), 3u);
	EXPECT_TRUE(Fixture.Level->ContainsActor(Copy));
	Context.GetMutableSelectionSet().SelectActor(Copy);
	Input.PressedKeys = {Durin::EKey::Delete};
	Manager.Tick(ModeHost, Fixture.Client, Fixture.View, Input, Transactions);
	EXPECT_TRUE(Fixture.Level->ContainsActor(Copy));
	Input.bCtrl = false;
	Input.PressedKeys = {Durin::EKey::Delete};
	ASSERT_TRUE(Manager.Tick(ModeHost, Fixture.Client, Fixture.View, Input, Transactions));
	EXPECT_FALSE(Fixture.Level->ContainsActor(Copy));
	EXPECT_TRUE(Context.GetSelectedActors().empty());
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_TRUE(Fixture.Level->ContainsActor(Copy));
	Context.GetMutableSelectionSet().ClearSelection();
	Input.bCtrl = true;
	Input.PressedKeys = {Durin::EKey::V};
	Input.bWantTextInput = true;
	Manager.Tick(ModeHost, Fixture.Client, Fixture.View, Input, Transactions);
	EXPECT_TRUE(Context.GetSelectedActors().empty());
	Input.bWantTextInput = false;
	ASSERT_TRUE(Manager.Tick(ModeHost, Fixture.Client, Fixture.View, Input, Transactions));
	auto* Pasted = Durin::Cast<Durin::ACameraActor>(Context.GetPrimarySelectedActor());
	ASSERT_TRUE(Pasted);
	EXPECT_FALSE(Pasted->IsHidden());
	Input.PressedKeys = {Durin::EKey::V};
	ASSERT_TRUE(Manager.Tick(ModeHost, Fixture.Client, Fixture.View, Input, Transactions));
	auto* Second = Context.GetPrimarySelectedActor();
	ASSERT_TRUE(Second);
	EXPECT_NE(Second->GetActorGuid(), Pasted->GetActorGuid());
	ASSERT_TRUE(Transactions->Undo());
	Context.SynchronizeWorld(Fixture.World);
	EXPECT_TRUE(Context.GetSelectedActors().empty());
	EXPECT_TRUE(Fixture.Level->ContainsActor(Pasted));
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_TRUE(Fixture.Level->ContainsActor(Second));
	Manager.DeactivateAllModes(&ModeHost);
}

TEST(FViewportPickingContractTests, SelectModeAppliesCtrlIntentWithinInputEvent)
{
	FPickingFixture Fixture;
	auto State = std::make_shared<FFakePickingState>();
	Fixture.Client.SetPickingBackendForTesting(std::make_unique<FImmediatePickingBackend>(State));
	auto* Existing = Fixture.Level->SpawnActor<Durin::ACameraActor>("Existing");
	Durin::FTransform ExistingTransform;
	ExistingTransform.Translation = {1000.0, 1000.0, 1000.0};
	Existing->SetActorTransform(ExistingTransform);
	Durin::LevelEditor::FLevelEditorContext Context;
	Durin::Tests::FLevelEditorModeTestHost ModeHost(Context, Durin::NewObject<Durin::DAssetEditorSubsystem>());
	Context.SynchronizeWorld(Fixture.World);
	Context.GetMutableSelectionSet().SelectActor(Existing);
	Durin::LevelEditor::FEditorModeTools Manager;
	ModeHost.GetAssetEditorSubsystem()->RegisterEditorModes();
	Durin::LevelEditor::FLevelEditorViewportInput Input;
	Input.bRequestSelection = true;
	Input.bCtrl = true;
	Input.MousePosition = {400.0f, 300.0f};
	ASSERT_TRUE(Manager.Tick(ModeHost, Fixture.Client, Fixture.View, Input, nullptr));
	EXPECT_TRUE(Context.IsActorSelected(Existing));
	EXPECT_TRUE(Context.IsActorSelected(Fixture.Actor));
	Input = {};
	EXPECT_FALSE(Manager.Tick(ModeHost, Fixture.Client, Fixture.View, Input, nullptr));
	EXPECT_EQ(State->Requests.size(), 1u);
	Manager.DeactivateAllModes(&ModeHost);
}

TEST(FViewportPickingContractTests, ViewportClickSeedsReverseOutlinerRange)
{
	using namespace Durin::LevelEditor;
	FPickingFixture Fixture;
	auto State = std::make_shared<FFakePickingState>();
	Fixture.Client.SetPickingBackendForTesting(std::make_unique<FImmediatePickingBackend>(State));
	auto* First = Fixture.Level->SpawnActor<Durin::AActor>("FirstRow");
	auto* Middle = Fixture.Level->SpawnActor<Durin::AActor>("MiddleRow");
	ASSERT_TRUE(First && Middle);
	FLevelEditorContext Context;
	Durin::Tests::FLevelEditorModeTestHost ModeHost(Context, Durin::NewObject<Durin::DAssetEditorSubsystem>());
	FWorldOutlinerRangeSelection Outliner(Context.GetMutableSelectionSet());
	Context.SynchronizeWorld(Fixture.World);
	FEditorModeTools Manager;
	ModeHost.GetAssetEditorSubsystem()->RegisterEditorModes();
	FLevelEditorViewportInput Input;
	Input.bRequestSelection = true;
	Input.MousePosition = {400.0f, 300.0f};
	ASSERT_TRUE(Manager.Tick(ModeHost, Fixture.Client, Fixture.View, Input, nullptr));
	ASSERT_EQ(Context.GetPrimarySelectedActor(), Fixture.Actor);
	std::vector<Durin::AActor*> VisibleActors{First};
	Outliner.RequestRange(First);
	EXPECT_EQ(Context.GetPrimarySelectedActor(), Fixture.Actor);
	VisibleActors.push_back(Middle);
	VisibleActors.push_back(Fixture.Actor);
	Outliner.ApplyPendingRange(VisibleActors);
	ASSERT_EQ(Context.GetSelectedActors().size(), 3u);
	EXPECT_EQ(Context.GetSelectedActors()[0].Get(), First);
	EXPECT_EQ(Context.GetSelectedActors()[1].Get(), Middle);
	EXPECT_EQ(Context.GetSelectedActors()[2].Get(), Fixture.Actor);
	EXPECT_EQ(Context.GetPrimarySelectedActor(), First);
	Manager.DeactivateAllModes(&ModeHost);
}

TEST(FViewportPickingContractTests, ViewportPickAndRetainedOutlinerShareDetailsSelectionWithoutReplay)
{
	using namespace Durin;
	using namespace Durin::LevelEditor;
	FPickingFixture Fixture;
	Fixture.Client.SetPickingBackendForTesting(std::make_unique<FImmediatePickingBackend>(std::make_shared<FFakePickingState>()));
	auto* First = Fixture.Level->SpawnActor<AActor>("Alpha");
	ASSERT_TRUE(First);
	FLevelEditorContext Context;
	Context.SynchronizeWorld(Fixture.World);
	auto& Selection = Context.GetMutableSelectionSet();
	Tests::FLevelEditorModeTestHost Host(Context, NewObject<DAssetEditorSubsystem>());
	Host.GetAssetEditorSubsystem()->RegisterEditorModes();
	FEditorModeTools Manager;
	FMonaWidgetRoot Root;
	auto Window = std::make_shared<MWindow>();
	ASSERT_TRUE(Root.SetSurface({480, 360}, 1));
	ASSERT_TRUE(Root.SetContent(Window));
	auto Commands = std::make_shared<FLevelEditorCommands>(Context, [&](const AActor* Actor) { Fixture.Client.FocusActor(Actor); });
	auto Panel = std::make_shared<FMonaWorldOutliner>(Context, [] { return true; }, Commands);
	ASSERT_TRUE(Panel->Attach(Window));
	FEditorHistoryCommands History({}, {});
	auto Details = std::make_shared<FMonaDetails>(Host, Context, PropertyEditor::BuildVisibleDetailRows,
		[] { return true; }, History);
	FMonaWidgetRoot DetailsRoot;
	auto DetailsWindow = std::make_shared<MWindow>();
	ASSERT_TRUE(DetailsRoot.SetSurface({380, 480}, 1));
	ASSERT_TRUE(DetailsRoot.SetContent(DetailsWindow));
	Details->Attach(DetailsWindow, *Fixture.Editor.GetTransactions());
	Details->Refresh();
	auto Key = [&](EKey Code) { return DetailsRoot.Dispatch({EMonaInput::KeyDown, {}, Code}); };
	EXPECT_FALSE(Key(EKey::Tab));
	Root.Update();
	auto Tree = Panel->GetTree();
	int Events = 0;
	auto Handle = Selection.OnActorSelectionApplied.AddLambda([&](AActor*) { ++Events; });
	FLevelEditorViewportInput Input;
	Input.bRequestSelection = true;
	Input.MousePosition = {400.0f, 300.0f};
	ASSERT_TRUE(Manager.Tick(Host, Fixture.Client, Fixture.View, Input, nullptr));
	ASSERT_EQ(Context.GetPrimarySelectedActor(), Fixture.Actor);
	Details->Refresh();
	DetailsRoot.Update();
	ASSERT_TRUE(Key(EKey::Tab));
	ASSERT_TRUE(Key(EKey::Tab));
	ASSERT_EQ(DetailsRoot.GetFocus()->GetName(), FName("Search Components"));
	ASSERT_TRUE(Key(EKey::Tab));
	auto Picker = std::dynamic_pointer_cast<MTreeView>(DetailsRoot.GetFocus());
	ASSERT_TRUE(Picker);
	EXPECT_EQ(Picker->GetSelectedItems(), std::vector<FMonaListItemId>{{1}});
	ASSERT_TRUE(Key(EKey::Down));
	Details->Refresh();
	Panel->Refresh();
	Root.Update();
	EXPECT_EQ(Selection.GetSelectedComponent(), Fixture.Actor->GetStaticMeshComponent());
	EXPECT_EQ(Tree->GetSelectedItems().size(), 1u);
	EXPECT_EQ(Events, 1);
	ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::KeyDown, .Key = EKey::F}));
	EXPECT_EQ(Events, 1);
	ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::KeyDown, .Key = EKey::Home}));
	EXPECT_EQ(Context.GetPrimarySelectedActor(), First);
	Details->Refresh();
	EXPECT_FALSE(Selection.GetSelectedComponent());
	Details->Focus();
	EXPECT_TRUE(std::dynamic_pointer_cast<MEditableText>(DetailsRoot.GetFocus()));
	Panel->Refresh();
	EXPECT_EQ(Events, 2);
	EXPECT_FALSE(Fixture.Editor.GetTransactions()->CanUndo());
	Selection.OnActorSelectionApplied.Remove(Handle);
	Manager.DeactivateAllModes(&Host);
}

TEST(FViewportPickingContractTests, KeepsViewportQueriesAndCacheInvalidationIndependent)
{
	using namespace Durin::LevelEditor;
	FPickingFixture Fixture;
	FLevelEditorViewportClient SecondClient;
	SecondClient.InitializeForLevel(Fixture.Level);
	auto FirstState = std::make_shared<FFakePickingState>();
	auto SecondState = std::make_shared<FFakePickingState>();
	Fixture.Client.SetPickingBackendForTesting(std::make_unique<FImmediatePickingBackend>(FirstState));
	SecondClient.SetPickingBackendForTesting(std::make_unique<FImmediatePickingBackend>(SecondState));
	FirstState->bReturnHit = false;
	EXPECT_FALSE(Fixture.Client.PickViewport(Fixture.Level, Fixture.View, {400.f,300.f}).Hit);
	EXPECT_TRUE(SecondClient.PickViewport(Fixture.Level, Fixture.View, {400.f,300.f}).Hit);
	Fixture.Client.InitializeForLevel(Fixture.Level);
	EXPECT_FALSE(Fixture.Client.PickViewport(Fixture.Level, Fixture.View, {400.f,300.f}).Hit);
	EXPECT_TRUE(SecondClient.PickViewport(Fixture.Level, Fixture.View, {400.f,300.f}).Hit);
	EXPECT_EQ(FirstState->Requests.size(), 2u);
	EXPECT_EQ(SecondState->Requests.size(), 1u);
}

TEST(FViewportPickingContractTests, TextureCompletionInvalidatesThePickMadeDuringCompilation)
{
	using namespace Durin;
	using namespace Durin::LevelEditor;
	FPickingFixture Fixture;
	auto State = std::make_shared<FFakePickingState>();
	Fixture.Client.SetPickingBackendForTesting(std::make_unique<FImmediatePickingBackend>(State));
	const auto Pick = [&] { return Fixture.Client.PickViewport(Fixture.Level, Fixture.View, {400.f, 300.f}); };
	auto* Texture = NewObject<DTexture2D>();
	ASSERT_TRUE(Pick().Hit);
	Texture->PostEditChangeProperty({.ChangeType = EPropertyChangeType::Interactive});
	ASSERT_TRUE(Pick().Hit);
	ASSERT_EQ(State->Requests.size(), 2u);
	State->bReturnHit = false;
	FAssetCompilingManager::Get().OnAssetPostCompile().Broadcast({FName("Durin.Texture"), {FWeakObjectPtr(Texture)}});
	const auto Updated = Pick();
	EXPECT_EQ(Updated.Status, EViewportPickStatus::Completed);
	EXPECT_FALSE(Updated.Hit);
}

TEST(FViewportPickingContractTests, MissingRendererFailsWithoutCpuFallback)
{
	FPickingFixture Fixture;
	EXPECT_EQ(Fixture.Client.PickViewport(Fixture.Level, Fixture.View, {400.f,300.f}).Status, Durin::LevelEditor::EViewportPickStatus::Failed);
}

TEST(FViewportPickingContractTests, ResolvesOverlayElementAndRejectsRetiredHandle)
{
	using namespace Durin;
	using namespace Durin::LevelEditor;
	FPickingFixture Fixture;
	auto State = std::make_shared<FFakePickingState>();
	FViewportPickingService Service;
	Service.SetBackendForTesting(std::make_unique<FImmediatePickingBackend>(State));
	Service.SetLevel(Fixture.Level);
	FEditorVisualizationBox Box;
	Box.Actor = Fixture.Actor;
	Box.Component = Fixture.Actor->GetStaticMeshComponent();
	Box.WorldPosition = Fixture.Actor->GetStaticMeshComponent()->GetWorldLocation();
	Box.Element = {EEditorSubElementKind::Point, 3};
	FEditorVisualizationCollector Collector;
	Collector.AddBox(Box);
	const FViewportPickRequest Request{.Level=Fixture.Level, .View=Fixture.View,
		.ViewportPosition={400.f,300.f}, .Layers=EViewportPickLayer::EditorVisualization};
	const auto Collect = [&]() -> const auto& { return Collector; };
	const auto Pick = Service.Pick(Request, Collect);
	ASSERT_EQ(Pick.Status, EViewportPickStatus::Completed);
	ASSERT_TRUE(Pick.Hit);
	EXPECT_EQ(Pick.Hit->Element, Box.Element);
	EXPECT_EQ(Pick.Hit->Component.Get(), Box.Component.Get());
	ASSERT_EQ(State->Requests.back().Overlays.size(), 1u);
	const auto& Overlay = State->Requests.back().Overlays.front();
	EXPECT_TRUE(Overlay.bForeground);
	EXPECT_NEAR((Overlay.Vertices[1].ClipPosition.x - Overlay.Vertices[0].ClipPosition.x) * 400.f,
		Box.SizePixels + 2.f*Box.HitPaddingPixels, 0.01f);
	Service.InvalidateHitProxies();
	State->DuringPick = [&] {
		Fixture.Actor->GetStaticMeshComponent()->UnregisterComponent();
		Fixture.Actor->GetStaticMeshComponent()->RegisterComponent();
	};
	EXPECT_EQ(Service.Pick(Request, Collect).Status, EViewportPickStatus::Invalid);
	State->DuringPick = {};
	Fixture.Actor->GetStaticMeshComponent()->SetSelectable(false);
	const auto Ignored = Service.Pick(Request, Collect);
	EXPECT_EQ(Ignored.Status, EViewportPickStatus::Completed);
	EXPECT_FALSE(Ignored.Hit);
}

TEST(FViewportPickingContractTests, WholeMapSharesImmutablePixelsAndRetainsIndependentSnapshots)
{
	using namespace Durin;
	const std::array Values{FHitProxyPixel{{11}, 0.f}, FHitProxyPixel{{12}, 0.f}, FHitProxyPixel{{13}, 0.f}, FHitProxyPixel{{14}, 0.f}};
	FByteBuffer Bytes(sizeof(Values));
	std::memcpy(Bytes.data(), Values.data(), Bytes.size());
	const auto First = FHitProxyMap::Create(2, 2, std::move(Bytes));
	ASSERT_TRUE(First);
	auto Second = First;
	FHitProxyPixel Pixel;
	ASSERT_TRUE(First->ReadPixel(0, 0, Pixel));
	EXPECT_EQ(Pixel.Id.Value, 11u);
	ASSERT_TRUE(Second->ReadPixel(1, 1, Pixel));
	EXPECT_EQ(Pixel.Id.Value, 14u);
	EXPECT_FALSE(First->ReadPixel(2, 0, Pixel));
	EXPECT_FALSE(First->ReadPixel(0, 2, Pixel));
	Second = FHitProxyMap::Create(1, 1, FByteBuffer(sizeof(FHitProxyPixel)));
	ASSERT_TRUE(Second->ReadPixel(0, 0, Pixel));
	EXPECT_EQ(Pixel.Id.Value, 0u);
	ASSERT_TRUE(First->ReadPixel(1, 0, Pixel));
	EXPECT_EQ(Pixel.Id.Value, 12u);
}

TEST(FViewportPickingContractTests, MapCreationValidatesExtentAndExactByteCount)
{
	using namespace Durin;
	EXPECT_FALSE(FHitProxyMap::Create(0, 1, {}));
	EXPECT_FALSE(FHitProxyMap::Create(1, 0, {}));
	EXPECT_FALSE(FHitProxyMap::Create(2, 2, FByteBuffer(4 * sizeof(FHitProxyPixel) - 1)));
	EXPECT_FALSE(FHitProxyMap::Create(2, 2, FByteBuffer(4 * sizeof(FHitProxyPixel) + 1)));
	EXPECT_FALSE(FHitProxyMap::Create(std::numeric_limits<uint32>::max(), std::numeric_limits<uint32>::max(), {}));
	EXPECT_FALSE(FHitProxyMap::IsValidExtent(std::numeric_limits<uint64>::max(), 1));
	EXPECT_FALSE(FHitProxyMap::IsValidExtent(8193, 1));
	EXPECT_FALSE(FHitProxyMap::IsValidExtent(1, 8193));
	EXPECT_FALSE(FHitProxyMap::IsValidExtent(8192, 1025));
	EXPECT_TRUE(FHitProxyMap::IsValidExtent(8192, 1024));
	EXPECT_TRUE(FHitProxyMap::Create(8192, 1, FByteBuffer(8192 * sizeof(FHitProxyPixel))));
}

TEST(FViewportPickingContractTests, DecodesGpuIdAndDistanceWordsIntoTypedPixel)
{
	using namespace Durin;
	const std::array<uint32, 2> Encoded{0xabcdef12u, 0x40800000u};
	FByteBuffer Bytes(sizeof(Encoded));
	std::memcpy(Bytes.data(), Encoded.data(), Bytes.size());
	const auto Map = FHitProxyMap::Create(1, 1, std::move(Bytes));
	ASSERT_TRUE(Map);
	FHitProxyPixel Pixel;
	ASSERT_TRUE(Map->ReadPixel(0, 0, Pixel));
	EXPECT_EQ(Pixel.Id.Value, 0xabcdef12u);
	EXPECT_EQ(Pixel.Distance, 4.f);
}

TEST(FViewportPickingContractTests, RejectsUnknownBackendTokensAndInvalidDistances)
{
	using namespace Durin::LevelEditor;
	FPickingFixture Fixture;
	auto State = std::make_shared<FFakePickingState>();
	Fixture.Client.SetPickingBackendForTesting(std::make_unique<FImmediatePickingBackend>(State));
	State->Token = std::numeric_limits<uint32>::max();
	EXPECT_EQ(Fixture.Client.PickViewport(Fixture.Level, Fixture.View, {400.f,300.f}).Status, EViewportPickStatus::Failed);
	State->Token.reset();
	State->Distance = std::numeric_limits<double>::quiet_NaN();
	EXPECT_EQ(Fixture.Client.PickViewport(Fixture.Level, Fixture.View, {400.f,300.f}).Status, EViewportPickStatus::Failed);
}

TEST(FViewportPickingContractTests, SamplesRequestedPixelFromWholeMap)
{
	using namespace Durin;
	using namespace Durin::LevelEditor;
	FPickingFixture Fixture;
	auto State = std::make_shared<FFakePickingState>();
	Fixture.Client.SetPickingBackendForTesting(std::make_unique<FImmediatePickingBackend>(State));
	FSceneView View = Fixture.View;
	View.ViewRect.Width = View.ViewRect.Height = 2;
	const std::array Values{FHitProxyPixel{{1}, 3.f}, FHitProxyPixel{}, FHitProxyPixel{}, FHitProxyPixel{{1}, 4.f}};
	FByteBuffer Bytes(sizeof(Values));
	std::memcpy(Bytes.data(), Values.data(), Bytes.size());
	State->Map = FHitProxyMap::Create(2, 2, std::move(Bytes));
	const auto First = Fixture.Client.PickViewport(Fixture.Level, View, {0.f, 0.f}, EViewportPickLayer::SceneGeometry);
	ASSERT_TRUE(First.Hit);
	EXPECT_EQ(First.Hit->Actor.Get(), Fixture.Actor);
	EXPECT_EQ(First.Hit->Distance, 3.0);
	const auto Blank = Fixture.Client.PickViewport(Fixture.Level, View, {1.f, 0.f}, EViewportPickLayer::SceneGeometry);
	EXPECT_EQ(Blank.Status, EViewportPickStatus::Completed);
	EXPECT_FALSE(Blank.Hit);
	const auto Last = Fixture.Client.PickViewport(Fixture.Level, View, {1.f, 1.f}, EViewportPickLayer::SceneGeometry);
	ASSERT_TRUE(Last.Hit);
	EXPECT_EQ(Last.Hit->Distance, 4.0);
	EXPECT_EQ(State->Requests.size(), 1u);
	Fixture.Actor->GetStaticMeshComponent()->SetWorldLocation({1., 2., 3.});
	Fixture.Actor->GetStaticMeshComponent()->SetWorldLocation({2., 2., 3.});
	const auto Pick = [&] { return Fixture.Client.PickViewport(Fixture.Level, View, {0.f, 0.f}, EViewportPickLayer::SceneGeometry); };
	ASSERT_TRUE(Pick().Hit);
	ASSERT_TRUE(Pick().Hit);
	EXPECT_EQ(State->Requests.size(), 2u);
	View.ViewProjectionMatrix[3][0] += 0.1;
	ASSERT_TRUE(Pick().Hit);
	EXPECT_EQ(State->Requests.size(), 3u);
	FEditorSupportDelegates::RedrawAllViewports.Broadcast();
	FByteBuffer Dynamic(sizeof(Values));
	std::memcpy(Dynamic.data(), Values.data(), Dynamic.size());
	State->Map = FHitProxyMap::Create(2, 2, std::move(Dynamic), true);
	ASSERT_TRUE(Pick().Hit);
	ASSERT_TRUE(Pick().Hit);
	EXPECT_EQ(State->Requests.size(), 5u);
}
