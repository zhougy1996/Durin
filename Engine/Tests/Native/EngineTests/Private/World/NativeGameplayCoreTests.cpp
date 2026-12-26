#include "GameplayTestSupport.h"
#include "Actors/GameState.h"
#include "Actors/PlayerState.h"
#include "Collision/CollisionDebugSubsystem.h"
#include "EndPlayReasonTestSupport.h"
#include "WorldTestSupport.h"
#include "MapChangeTestAccess.h"
#include "KeepSimulationChanges.h"
#include "Misc/MountPathTestSupport.h"
#include "Misc/Paths.h"
#include "Materials/MaterialShaderInventoryTestSupport.h"
#include "DObject/AssetPath.h"

#include "DObject/Class.h"
#include "DObject/Package.h"
#include "Editor/EditorEngineTestSupport.h"
#include "Transactions/Transactor.h"
#include "Editor/EditorTransactionTestSupport.h"
#include "Client/ViewportClient.h"
#include "Engine/GameEngine.h"
#include "Engine/ProjectConfig.h"
#include "Actors/Controller.h"
#include "Actors/GameMode.h"
#include "Actors/PlayerController.h"
#include "Engine/Level.h"
#include "Modules/ModuleManager.h"
#include "Engine/ProjectGameSettings.h"
#include "Engine/AssetManagerTypes.h"
#include "Collision/CollisionTypes.h"
#include "Engine/MapChange.h"
#include "Project/Project.h"
#include "Interfaces/IProjectManager.h"
#include "Gameplay/PawnControlIntent.h"
#include "Input/GameInputState.h"
#include "Window/GenericWindow.h"

namespace Durin
{

	struct FEngineInputTestAccess
	{
		static auto IsTarget(const DEngine& Engine, const std::shared_ptr<FGenericWindow>& Window) -> bool
		{
			return Engine.GameInputWindow.lock() == Window;
		}
	};

	struct FGameEngineTestAccess
	{
		static auto KeyDown(DGameEngine& Engine, const std::shared_ptr<FGenericWindow>& Window, EKey Key, bool bRepeat = false) -> bool
		{
			return Engine.HandleGameInputKeyDown(Window, Key, bRepeat);
		}

		static auto Focus(DGameEngine& Engine, const std::shared_ptr<FGenericWindow>& Window, bool bFocused) -> void
		{
			Engine.HandleGameInputWindowFocus(Window, bFocused);
		}

		static auto MouseDown(DGameEngine& Engine, const std::shared_ptr<FGenericWindow>& Window, EMouseButton Button) -> bool
		{
			return Engine.HandleGameInputMouseDown(Window, Button);
		}

		static auto Close(DGameEngine& Engine, const std::shared_ptr<FGenericWindow>& Window) -> void
		{
			Engine.HandleGameInputWindowClose(Window);
		}
	};

	struct FGameInputStateTestAccess
	{
		static auto EnableAndFocus(FGameInputState& Input) -> void
		{
			Input.SetEnabled(true);
			Input.SetFocused(true);
		}
		static auto SetFocused(FGameInputState& Input, bool bFocused) -> void { Input.SetFocused(bFocused); }
		static auto SetEnabled(FGameInputState& Input, bool bEnabled) -> void { Input.SetEnabled(bEnabled); }
		static auto SetKey(FGameInputState& Input, EKey Key, bool bDown) -> void { Input.SetKey(Key, bDown); }
		static auto SetMousePosition(FGameInputState& Input, FVector2d Position) -> void { Input.SetMousePosition(Position); }
		static auto FinishTick(FGameInputState& Input) -> void { Input.FinishGameTick(); }
	};
}

namespace
{
	using namespace GameplayTestSupport;

	class FFocusedTestWindow final : public Durin::FGenericWindow
	{
	public:
		auto IsFocused() const -> bool override { return bFocused; }
		auto SetFocused(bool bInFocused) -> void { bFocused = bInFocused; }

	private:
		bool bFocused = true;
	};

	class FGameStartupTests : public testing::Test
	{
	protected:
		auto SetUp() -> void override
		{
			ASSERT_FALSE(Durin::HasCurrentProject());
			Engine.Reset(Durin::NewObject<Durin::DGameEngine>());
			Window = std::make_shared<FFocusedTestWindow>();
			Engine->SetGameInputWindow(Window);
		}
		auto TearDown() -> void override
		{
			if (Engine)
			{
				Engine->PreExit();
				Durin::MarkObjectHierarchyAsGarbage(Engine.Get());
				Engine.Reset();
				Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
			}
			if (bSelectedProject)
			{
				(void)Durin::InitializeCurrentProject({.bOpenProjectBrowser = true});
				std::string Error;
				EXPECT_TRUE(Durin::ReloadProjectConfig(Error)) << Error;
			}
		}
		Durin::TStrongObjectPtr<Durin::DGameEngine> Engine;
		std::shared_ptr<FFocusedTestWindow> Window;
		bool bSelectedProject = false;
	};

	class FIntentMovementComponent final : public Durin::DPawnMovementComponent
	{
	public:
		explicit FIntentMovementComponent(const Durin::FObjectInitializer& Initializer)
			: Durin::DPawnMovementComponent(Initializer)
		{
		}

		auto GetUpdateCount() const -> uint32 { return UpdateCount; }
		auto GetLastIntent() const -> const Durin::FPawnControlIntent& { return LastIntent; }

	protected:
		auto PerformMovement(const Durin::FPawnControlIntent& Intent, float) -> void override
		{
			LastIntent = Intent;
			++UpdateCount;
		}

	private:
		Durin::FPawnControlIntent LastIntent;
		uint32 UpdateCount = 0;
	};

	class FIntentPawn final : public Durin::APawn
	{
	public:
		explicit FIntentPawn(const Durin::FObjectInitializer& Initializer)
			: Durin::APawn(Initializer)
		{
		}

		auto SelectMovement(Durin::DPawnMovementComponent* Movement) -> bool
		{
			return SetMovementComponent(Movement);
		}
		auto WasPossessedAtBeginPlay() const -> bool { return bWasPossessedAtBeginPlay; }
		auto GetBeginPlayTransform() const -> const Durin::FTransform& { return BeginPlayTransform; }
		inline static std::function<void(FIntentPawn&)> BeginPlayCallback;

	protected:
		auto BeginPlay() -> void override
		{
			bWasPossessedAtBeginPlay = GetController() != nullptr;
			BeginPlayTransform = GetActorTransform();
			Durin::APawn::BeginPlay();
			if (BeginPlayCallback) BeginPlayCallback(*this);
		}

	private:
		Durin::FTransform BeginPlayTransform;
		bool bWasPossessedAtBeginPlay = false;
	};

	auto IntentPawnClass() -> Durin::DClass*
	{
		return GetTestClass<FIntentPawn, Durin::APawn>("Durin::Tests::FIntentPawn");
	}

	auto IntentMovementClass() -> Durin::DClass*
	{
		return GetTestClass<FIntentMovementComponent, Durin::DPawnMovementComponent>("Durin::Tests::FIntentMovementComponent");
	}

	struct FIntentPawnCallbackScope
	{
		~FIntentPawnCallbackScope() { FIntentPawn::BeginPlayCallback = {}; }
	};

	class FIntentGameMode final : public Durin::AGameMode
	{
	public:
		explicit FIntentGameMode(const Durin::FObjectInitializer& Initializer)
			: Durin::AGameMode(Initializer)
		{
		}

		inline static std::function<void()> OnStart;
		auto StartPlay() -> void override
		{
			if (OnStart) OnStart();
			AGameMode::StartPlay();
		}
		auto GetPlayerControllerClass() const -> Durin::DClass* override { return IntentControllerClass(); }
		auto GetDefaultPawnClass() const -> Durin::DClass* override { return IntentPawnClass(); }
	};

	auto IntentGameModeClass() -> Durin::DClass*
	{
		return GetTestClass<FIntentGameMode, Durin::AGameMode>("Durin::Tests::FIntentGameMode");
	}

	class FInvalidGameStateMode final : public Durin::AGameMode
	{
	public:
		using AGameMode::AGameMode;
		auto GetGameStateClass() const -> Durin::DClass* override { return Durin::AActor::StaticClass(); }
	};

	class FInvalidPlayerStateMode final : public Durin::AGameMode
	{
	public:
		using AGameMode::AGameMode;
		auto GetPlayerStateClass() const -> Durin::DClass* override { return nullptr; }
	};

	class FInterruptedAdmissionMode final : public Durin::AGameMode
	{
	public:
		using AGameMode::AGameMode;
		auto HandleStartingNewPlayer(Durin::APlayerController* Player) -> std::expected<void, std::string> override
		{
			EXPECT_TRUE(GetLevel()->GetWorld()->DestroyActor(Player->GetPlayerState()));
			return {};
		}
	};

	class FRejectingGameMode final : public Durin::AGameMode
	{
	public:
		using AGameMode::AGameMode;
		auto Login() -> std::expected<Durin::APlayerController*, std::string> override
		{
			EXPECT_NE(GetLevel()->GetWorld()->GetGameState(), nullptr);
			return std::unexpected("Login refused by game mode");
		}
	};

	class FDeferredGameMode final : public Durin::AGameMode
	{
	public:
		using AGameMode::AGameMode;
		auto GetPlayerControllerClass() const -> Durin::DClass* override { return IntentControllerClass(); }
		auto GetDefaultPawnClass() const -> Durin::DClass* override { return IntentPawnClass(); }
		auto StartPlay() -> void override {}
		void BeginActors() { AGameMode::StartPlay(); }
	};

	auto DeferredGameModeClass() -> Durin::DClass*
	{
		return GetTestClass<FDeferredGameMode, Durin::AGameMode>("Durin::Tests::FDeferredGameMode");
	}

	class FWaitingGameMode final : public Durin::AGameMode
	{
	public:
		using AGameMode::AGameMode;
		auto StartPlay() -> void override
		{
			auto* World = GetLevel()->GetWorld();
			auto* Player = World->GetLocalPlayerController();
			EXPECT_FALSE(Player->HasBegunPlay());
			EXPECT_FALSE(World->HasBegunPlay());
			AGameMode::StartPlay();
			EXPECT_TRUE(Player->HasBegunPlay());
			EXPECT_TRUE(World->HasBegunPlay());
		}
		auto HandleStartingNewPlayer(Durin::APlayerController* Player) -> std::expected<void, std::string> override
		{
			auto* World = GetLevel()->GetWorld();
			EXPECT_EQ(World->GetGameMode(), this);
			EXPECT_EQ(World->GetLocalPlayerController(), Player);
			EXPECT_NE(Player->GetPlayerState(), nullptr);
			EXPECT_FALSE(Player->HasBegunPlay());
			return {};
		}
	};

	class FInvalidPawnGameMode final : public Durin::AGameMode
	{
	public:
		explicit FInvalidPawnGameMode(const Durin::FObjectInitializer& Initializer)
			: Durin::AGameMode(Initializer)
		{
		}

		auto GetDefaultPawnClass() const -> Durin::DClass* override { return Durin::AActor::StaticClass(); }
	};

	auto InvalidPawnGameModeClass() -> Durin::DClass*
	{
		return GetTestClass<FInvalidPawnGameMode, Durin::AGameMode>("Durin::Tests::FInvalidPawnGameMode");
	}

	class FUnplaceablePawn final : public Durin::APawn
	{
	public:
		explicit FUnplaceablePawn(const Durin::FObjectInitializer& Initializer)
			: Durin::APawn(Initializer)
		{
			SetRootComponent(nullptr);
		}
	};

	auto UnplaceablePawnClass() -> Durin::DClass*
	{
		return GetTestClass<FUnplaceablePawn, Durin::APawn>("Durin::Tests::FUnplaceablePawn");
	}

	class FUnplaceablePawnGameMode final : public Durin::AGameMode
	{
	public:
		explicit FUnplaceablePawnGameMode(const Durin::FObjectInitializer& Initializer)
			: Durin::AGameMode(Initializer)
		{
		}

		auto GetDefaultPawnClass() const -> Durin::DClass* override { return UnplaceablePawnClass(); }
	};

	auto UnplaceablePawnGameModeClass() -> Durin::DClass*
	{
		return GetTestClass<FUnplaceablePawnGameMode, Durin::AGameMode>("Durin::Tests::FUnplaceablePawnGameMode");
	}
}

TEST(FGameInputAuthorityTests, ReplacementAndExpiryClearHeldInputAndMouseBaseline)
{
	auto* Engine = Durin::NewObject<Durin::DEditorEngine>();
	auto First = std::make_shared<FFocusedTestWindow>();
	auto Second = std::make_shared<FFocusedTestWindow>();
	Engine->SetGameInputWindow(First);
	Engine->SetGameInputEnabled(true);
	auto& Input = const_cast<Durin::FGameInputState&>(Engine->GetGameInputState());
	Durin::FGameInputStateTestAccess::SetKey(Input, Durin::EKey::W, true);
	Durin::FGameInputStateTestAccess::SetMousePosition(Input, {10.0, 15.0});
	Durin::FGameInputStateTestAccess::SetMousePosition(Input, {14.0, 20.0});
	EXPECT_TRUE(Input.IsKeyDown(Durin::EKey::W));
	EXPECT_EQ(Input.GetMouseDelta(), Durin::FVector2d(4.0, 5.0));

	Engine->SetGameInputWindow(Second);
	EXPECT_FALSE(Input.IsEnabled());
	EXPECT_FALSE(Input.IsKeyDown(Durin::EKey::W));
	EXPECT_EQ(Input.GetMouseDelta(), Durin::FVector2d(0.0));
	EXPECT_FALSE(Durin::FEngineInputTestAccess::IsTarget(*Engine, First));
	EXPECT_TRUE(Durin::FEngineInputTestAccess::IsTarget(*Engine, Second));
	Engine->SetGameInputEnabled(true);
	Durin::FGameInputStateTestAccess::SetMousePosition(Input, {900.0, 700.0});
	EXPECT_EQ(Input.GetMouseDelta(), Durin::FVector2d(0.0));

	Second.reset();
	Engine->Tick(0.0f, false);
	EXPECT_FALSE(Input.IsEnabled());
	Durin::MarkObjectHierarchyAsGarbage(Engine);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FEditorMouseCaptureTests, EscapeAndFocusLossRestoreWithoutAutomaticRecapture)
{
	auto* Engine = Durin::NewObject<Durin::DEditorEngine>();
	auto Window = std::make_shared<FFocusedTestWindow>();
	Durin::FEditorEngineTestAccess::ConfigureMouseCapture(*Engine);
	Engine->SetGameInputWindow(Window);
	ASSERT_TRUE(Engine->RequestPlayMouseCapture(Window));
	EXPECT_EQ(Window->GetCursorMode(), Durin::ECursorMode::Captured);
	EXPECT_TRUE(Engine->GetGameInputState().IsEnabled());
	EXPECT_TRUE(Durin::FEditorEngineTestAccess::KeyDown(*Engine, Window, Durin::EKey::Escape));
	EXPECT_EQ(Window->GetCursorMode(), Durin::ECursorMode::Free);
	EXPECT_EQ(Engine->GetMouseCaptureState(), Durin::EMouseCaptureState::Released);
	EXPECT_FALSE(Engine->GetGameInputState().IsEnabled());
	EXPECT_FALSE(Durin::FEditorEngineTestAccess::KeyDown(*Engine, Window, Durin::EKey::Escape));

	ASSERT_TRUE(Engine->RequestPlayMouseCapture(Window));
	Durin::FEditorEngineTestAccess::Focus(*Engine, Window, false);
	EXPECT_EQ(Window->GetCursorMode(), Durin::ECursorMode::Free);
	EXPECT_EQ(Engine->GetMouseCaptureState(), Durin::EMouseCaptureState::Suspended);
	Durin::FEditorEngineTestAccess::Focus(*Engine, Window, true);
	EXPECT_EQ(Engine->GetMouseCaptureState(), Durin::EMouseCaptureState::Released);
	EXPECT_FALSE(Engine->GetGameInputState().IsEnabled());

	Engine->RequestStopPlaySession();
	Engine->Tick(0.0f, false);
	Durin::MarkObjectHierarchyAsGarbage(Engine);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST_F(FGameStartupTests, ProviderFailureStopsBeforeGameStartup)
{
	using namespace Durin;
	const auto Root = Testing::CreateTestFixtureDirectory("GameStartupMissingModule");
	const auto Project = Root / "Startup.dproject";
	{
		std::ofstream Descriptor(Project);
		Descriptor << R"({"ProjectName":"StartupTest","ModuleDirs":{"MissingGameStartupModule":"Source/MissingGameStartupModule"},"BaseModules":["MissingGameStartupModule"]})";
		ASSERT_TRUE(Descriptor.good());
	}
	ASSERT_TRUE(InitializeCurrentProject({.RequestedProjectFile = Project.generic_string(), .bRecordInteractiveHistory = false}));
	bSelectedProject = true;
	EXPECT_FALSE(IProjectManager::Get().LoadModulesForProject(ELoadingPhase::Providers));
	EXPECT_NE(IProjectManager::Get().GetLastError().find("MissingGameStartupModule"), std::string::npos);
}

TEST_F(FGameStartupTests, InvalidSettingsFailBeforeTheFirstFrame)
{
	using namespace Durin;
	struct FScenario { const char* Name; const char* Settings; const char* Diagnostic; };
	const std::array Scenarios{
		FScenario{"InvalidSettings", "Game: invalid\n", "must be a YAML map"},
		FScenario{"PartialGameplay", "Game:\n  NativeModule: MissingGameStartupModule\n", "requires both"},
		FScenario{"MissingNativeModule", "Game:\n  NativeModule: MissingGameplayProvider\n  GameModeClass: Durin::AGameMode\n", "MissingGameplayProvider"},
		FScenario{"MissingModeWithoutMap", "Game:\n  NativeModule: Engine\n  GameModeClass: Missing::DefaultMode\n", "Missing::DefaultMode"},
		FScenario{"InvalidLevel", "Game:\n  DefaultLevel: invalid-path\n", "Invalid Game.DefaultLevel"}};
	for (const auto& Scenario : Scenarios)
	{
		SCOPED_TRACE(Scenario.Name);
		const auto Root = Testing::CreateTestFixtureDirectory(std::format("GameStartup{}", Scenario.Name));
		std::filesystem::create_directories(Root / "Configs");
		const auto Project = Root / "Startup.dproject";
		{
			std::ofstream Descriptor(Project);
			Descriptor << R"({"ProjectName":"StartupTest","BaseModules":[]})";
			ASSERT_TRUE(Descriptor.good());
			std::ofstream Settings(Root / "Configs" / "Project.yaml");
			Settings << Scenario.Settings;
			ASSERT_TRUE(Settings.good());
		}
		ASSERT_TRUE(InitializeCurrentProject({.bOpenProjectBrowser = true}));
		const auto Admission = InitializeCurrentProject({.RequestedProjectFile = Project.generic_string(), .bRecordInteractiveHistory = false});
		ASSERT_TRUE(Admission) << Admission.error().ToString();
		bSelectedProject = true;
		ASSERT_TRUE(IProjectManager::Get().LoadModulesForProject(ELoadingPhase::Providers));
		std::string Error;
		ASSERT_TRUE(ReloadProjectConfig(Error)) << Error;
		EXPECT_FALSE(Engine->Start());
		EXPECT_EQ(Engine->GetStartupState(), EHostStartupState::Failed);
		EXPECT_NE(Engine->GetStartupError().find(Scenario.Diagnostic), std::string::npos) << Engine->GetStartupError();
		EXPECT_EQ(Engine->GetWorld(), nullptr);
		EXPECT_FALSE(Engine->IsPreparingMapChange());
		EXPECT_FALSE(Engine->RequestGameMouseCapture(Window));
	}
}

TEST_F(FGameStartupTests, WorldGameModeSelectionNeverLoadsModules)
{
	using namespace Durin;
	const auto Root = Testing::CreateTestFixtureDirectory("WorldGameModeSelection");
	std::filesystem::create_directories(Root / "Configs");
	const auto Project = Root / "Selection.dproject";
	std::ofstream(Project) << R"({"ProjectName":"Selection","BaseModules":[]})";
	std::ofstream(Root / "Configs/Project.yaml") << "Game:\n  NativeModule: UnloadedSelectionModule\n  GameModeClass: Missing::Mode\n";
	ASSERT_TRUE(InitializeCurrentProject({.RequestedProjectFile = Project.generic_string(), .bRecordInteractiveHistory = false}));
	bSelectedProject = true;
	std::string Error;
	ASSERT_TRUE(ReloadProjectConfig(Error)) << Error;
	auto& Modules = FModuleManager::Get();
	const auto Module = GetGameSettings().NativeModule;
	ASSERT_FALSE(Modules.FindModule(Module));

	auto* World = NewObject<DWorld>();
	EXPECT_EQ(ResolveWorldGameMode(*World).Result.Error, EProjectGameSettingsError::GameModeClassMissing);
	World->DefaultGameMode = AGameMode::StaticClass()->GetQualifiedName();
	EXPECT_EQ(ResolveWorldGameMode(*World).GameModeClass, AGameMode::StaticClass());
	World->DefaultGameMode = "Missing::MapMode";
	const auto Missing = ResolveWorldGameMode(*World);
	EXPECT_EQ(Missing.Result.Error, EProjectGameSettingsError::GameModeClassMissing);
	EXPECT_NE(Missing.Result.Message.find("Missing::MapMode"), std::string::npos);
	EXPECT_EQ(ResolveWorldGameMode(*World, AGameMode::StaticClass()).GameModeClass, AGameMode::StaticClass());
	const auto LifecycleOnly = ResolveWorldGameMode(*World, nullptr);
	EXPECT_TRUE(LifecycleOnly);
	EXPECT_EQ(LifecycleOnly.GameModeClass, nullptr);
	EXPECT_FALSE(Modules.FindModule(Module));
}

TEST_F(FGameStartupTests, TypedSettingsRefreshOnlyOnReloadOrSave)
{
	using namespace Durin;
	const auto Root = Testing::CreateTestFixtureDirectory("TypedProjectConfig");
	std::filesystem::create_directories(Root / "Configs");
	std::filesystem::create_directories(Root / "Content");
	const auto Project = Root / "Settings.dproject";
	const auto File = Root / "Configs/Project.yaml";
	std::ofstream(Project) << R"({"ProjectName":"Settings","BaseModules":[]})";
	std::ofstream(File) << "Game:\n  NativeModule: Example\n  GameModeClass: Example::Mode\n"
		"  DefaultData: /Game/Pawn.Pawn\n  DefaultLevel: /Game/First\nEditor:\n  StartupMap: /Game/Editor\n"
		"AssetManager:\n  Class: Durin::DAssetManager\n  Types: [{Type: Map, BaseClass: 'Durin::DWorld'}]\n"
		"Collision: {DefaultResponses: {Camera: Ignore}}\n";
	ASSERT_TRUE(InitializeCurrentProject({.RequestedProjectFile = Project.generic_string(), .bRecordInteractiveHistory = false}));
	bSelectedProject = true;
	Testing::FScopedMountRegistryFixture Mounts;
	Testing::RegisterMountPointForTests("/Game/", (Root / "Content").generic_string() + "/", true, false);
	std::string Error;
	ASSERT_TRUE(ReloadProjectConfig(Error)) << Error;
	const auto& Game = GetGameSettings();
	ASSERT_TRUE(Game.Result) << Game.Result.Message;
	EXPECT_EQ(Game.NativeModule, FName("Example"));
	EXPECT_EQ(Game.GameModeClass, FName("Example::Mode"));
	EXPECT_EQ(Game.DefaultData.ToString(), "/Game/Pawn.Pawn");
	ASSERT_TRUE(GetGameMapsSettings().EditorStartupMap);
	EXPECT_EQ(GetGameMapsSettings().EditorStartupMap->GetView(), "/Game/Editor");
	const auto& Assets = GetAssetManagerSettings();
	ASSERT_TRUE(Assets) << Assets.error();
	EXPECT_EQ(Assets->AssetManagerClass, FName("Durin::DAssetManager"));
	ASSERT_EQ(Assets->PrimaryAssetTypesToScan.size(), 1u);
	EXPECT_EQ(Assets->PrimaryAssetTypesToScan.front().AssetBaseClass, FName("Durin::DWorld"));
	EXPECT_EQ(GetCollisionSettings().DefaultResponses.GetResponse(ECollisionChannel::Camera), ECollisionResponse::Ignore);
	std::ofstream(File) << "[broken";
	EXPECT_FALSE(ReloadProjectConfig(Error));
	EXPECT_FALSE(Error.empty());
	ASSERT_TRUE(GetGameMapsSettings().GameDefaultMap);
	EXPECT_EQ(GetGameMapsSettings().GameDefaultMap->GetView(), "/Game/First");
	std::ofstream(File) << "Game: {DefaultLevel: /Game/Other}\n";
	EXPECT_EQ(GetGameMapsSettings().GameDefaultMap->GetView(), "/Game/First");
	ASSERT_TRUE(ReloadProjectConfig(Error)) << Error;
	ASSERT_TRUE(GetGameMapsSettings().GameDefaultMap);
	EXPECT_EQ(GetGameMapsSettings().GameDefaultMap->GetView(), "/Game/Other");
	EXPECT_TRUE(GetGameSettings().NativeModule.IsNone());
	ASSERT_TRUE(GetAssetManagerSettings());
	EXPECT_TRUE(GetAssetManagerSettings()->PrimaryAssetTypesToScan.empty());
	EXPECT_EQ(GetCollisionSettings().DefaultResponses.GetResponse(ECollisionChannel::Camera), ECollisionResponse::Block);
	std::ofstream(File) << "AssetManager: {Types: invalid}\n";
	ASSERT_TRUE(ReloadProjectConfig(Error)) << Error;
	ASSERT_FALSE(GetAssetManagerSettings());
	EXPECT_NE(GetAssetManagerSettings().error().find("AssetManager"), std::string::npos);
	std::ofstream(File) << "Game: {DefaultLevel: /Game/Other}\n";
	ASSERT_TRUE(FProjectGameSettingsStore(File).SaveDefaultLevel("/Game/Saved"));
	ASSERT_TRUE(GetAssetManagerSettings());
	ASSERT_TRUE(GetGameMapsSettings().GameDefaultMap);
	EXPECT_EQ(GetGameMapsSettings().GameDefaultMap->GetView(), "/Game/Saved");
}

TEST_F(FGameStartupTests, DefaultMapCancellationFailsStartupAtTheFrameBoundary)
{
	using namespace Durin;
	const auto Root = Testing::CreateTestFixtureDirectory("DefaultMapPackageStartup");
	std::filesystem::create_directories(Root / "Configs");
	std::filesystem::create_directories(Root / "Content");
	const auto Project = Root / "Startup.dproject";
	{
		std::ofstream Descriptor(Project);
		Descriptor << R"({"ProjectName":"DefaultMapPackageStartup","BaseModules":[]})";
		ASSERT_TRUE(Descriptor.good());
		std::ofstream Settings(Root / "Configs" / "Project.yaml");
		Settings << "Game:\n  DefaultLevel: /Game/Levels/NotYetLoaded\n";
		ASSERT_TRUE(Settings.good());
	}
	const auto Admission = InitializeCurrentProject({.RequestedProjectFile = Project.generic_string(), .bRecordInteractiveHistory = false});
	ASSERT_TRUE(Admission) << Admission.error().ToString();
	bSelectedProject = true;
	Testing::FScopedMountRegistryFixture Mounts;
	Testing::RegisterMountPointForTests("/Engine/", FPaths::EngineContentDir(), true, false);
	Testing::RegisterMountPointForTests("/Game/", (Root / "Content").generic_string() + "/", true, false);

	ASSERT_TRUE(IProjectManager::Get().LoadModulesForProject(ELoadingPhase::Providers));
	std::string Error;
	ASSERT_TRUE(ReloadProjectConfig(Error)) << Error;
	ASSERT_TRUE(Engine->Start()) << Engine->GetStartupError();

	EXPECT_EQ(Engine->GetStartupState(), EHostStartupState::Pending);
	ASSERT_TRUE(Engine->IsPreparingMapChange());
	EXPECT_EQ(Engine->GetMapChangeProgress()->Phase, EMapChangePhase::Preflight);
	EXPECT_FALSE(Engine->RequestGameMouseCapture(Window));
	Engine->CancelPendingMapChange();
	EXPECT_EQ(Engine->GetStartupState(), EHostStartupState::Pending);
	FMapChangeTestAccess::Tick(*Engine);
	EXPECT_EQ(Engine->GetStartupState(), EHostStartupState::Failed);
	EXPECT_EQ(Engine->GetStartupError(), "Map change canceled.");
	EXPECT_FALSE(Engine->IsGameMouseCaptured());
}

#if !DURIN_BUILD_SHIPPING && defined(_WIN32)
TEST_F(FGameStartupTests, PausedTravelReviewRequiresOptInAndRestoresCanceledSource)
{
	using namespace Durin;
	const auto Root = Testing::CreateTestFixtureDirectory("PausedTravelReview");
	std::filesystem::create_directories(Root / "Configs");
	std::filesystem::create_directories(Root / "Content");
	const auto Project = Root / "Review.dproject";
	std::ofstream(Project) << R"({"ProjectName":"Review","BaseModules":[]})";
	std::ofstream(Root / "Configs/Project.yaml") << "Game: {DefaultLevel: /Game/Review}\n";
	ASSERT_TRUE(InitializeCurrentProject({.RequestedProjectFile = Project.generic_string(), .bRecordInteractiveHistory = false}));
	bSelectedProject = true;
	Testing::FScopedMountRegistryFixture Mounts;
	Testing::RegisterMountPointForTests("/Game/", (Root / "Content").generic_string() + "/", true, false);
	std::string Error;
	ASSERT_TRUE(ReloadProjectConfig(Error)) << Error;
	auto* World = CreateWorld();
	ASSERT_TRUE(World->TryStartPlay());
	ASSERT_TRUE(Engine->SetWorld(World));
	struct FRestoreReview
	{
		std::string Old;
		~FRestoreReview() { _putenv_s("DURIN_REVIEW_PAUSED_TRAVEL", Old.c_str()); }
	} Restore;
	if (const auto* Old = std::getenv("DURIN_REVIEW_PAUSED_TRAVEL")) Restore.Old = Old;
	auto Press = [&](bool Repeat = false) { return FGameEngineTestAccess::KeyDown(*Engine, Window, EKey::F9, Repeat); };
	ASSERT_EQ(_putenv_s("DURIN_REVIEW_PAUSED_TRAVEL", ""), 0);
	EXPECT_FALSE(Press());
	ASSERT_EQ(_putenv_s("DURIN_REVIEW_PAUSED_TRAVEL", "1"), 0);
	EXPECT_TRUE(Press(true));
	Window->SetFocused(false);
	EXPECT_TRUE(Press());
	Window->SetFocused(true);
	ASSERT_FALSE(Engine->IsPreparingMapChange());
	ASSERT_FALSE(World->IsPaused());
	ASSERT_TRUE(Press());
	ASSERT_TRUE(World->IsPaused());
	ASSERT_TRUE(Engine->IsPreparingMapChange());
	const auto Id = Engine->GetMapChangeProgress()->Id;
	EXPECT_TRUE(Press());
	EXPECT_EQ(Engine->GetMapChangeProgress()->Id, Id);
	Engine->CancelPendingMapChange();
	FMapChangeTestAccess::Tick(*Engine);
	EXPECT_EQ(Engine->GetWorld(), World);
	EXPECT_FALSE(World->IsPaused());
	World->SetPaused(true);
	EXPECT_TRUE(Press());
	EXPECT_FALSE(Engine->IsPreparingMapChange());
	EXPECT_TRUE(World->IsPaused());
	World->SetPaused(false);
	ASSERT_TRUE(Press());
	FMapChangeTestAccess::Tick(*Engine);
	ASSERT_TRUE(Engine->GetMapChangeProgress());
	EXPECT_EQ(Engine->GetMapChangeProgress()->Phase, EMapChangePhase::Failed);
	EXPECT_EQ(Engine->GetWorld(), World);
	EXPECT_FALSE(World->IsPaused());
}
#endif

TEST_F(FGameStartupTests, ShutdownAndExitPreventGameStartup)
{
	using namespace Durin;
	struct FRestoreExit { bool Previous = GIsRequestingExit; ~FRestoreExit() { GIsRequestingExit = Previous; } } RestoreExit;
	RequestEngineExit();
	EXPECT_FALSE(Engine->Start());
	EXPECT_EQ(Engine->GetWorld(), nullptr);
	GIsRequestingExit = RestoreExit.Previous;
	Engine->PreExit();
	EXPECT_FALSE(Engine->Start());
	EXPECT_EQ(Engine->GetWorld(), nullptr);
	EXPECT_FALSE(Engine->IsGameMouseCaptured());
}

TEST(FGameMouseCaptureTests, StartupEscapeClickFocusAndCloseManageStandaloneCapture)
{
	auto* Engine = Durin::NewObject<Durin::DGameEngine>();
	auto Window = std::make_shared<FFocusedTestWindow>();
	Engine->SetGameInputWindow(Window);

	ASSERT_TRUE(Engine->RequestGameMouseCapture(Window));
	EXPECT_EQ(Window->GetCursorMode(), Durin::ECursorMode::Captured);
	EXPECT_TRUE(Engine->IsGameMouseCaptured());
	EXPECT_TRUE(Engine->GetGameInputState().IsEnabled());

	EXPECT_TRUE(Durin::FGameEngineTestAccess::KeyDown(*Engine, Window, Durin::EKey::Escape));
	EXPECT_EQ(Window->GetCursorMode(), Durin::ECursorMode::Free);
	EXPECT_FALSE(Engine->IsGameMouseCaptured());
	EXPECT_FALSE(Engine->GetGameInputState().IsEnabled());
	EXPECT_FALSE(Durin::FGameEngineTestAccess::KeyDown(*Engine, Window, Durin::EKey::Escape));

	EXPECT_FALSE(Durin::FGameEngineTestAccess::MouseDown(*Engine, Window, Durin::EMouseButton::Right));
	ASSERT_TRUE(Durin::FGameEngineTestAccess::MouseDown(*Engine, Window, Durin::EMouseButton::Left));
	Durin::FGameEngineTestAccess::Focus(*Engine, Window, false);
	EXPECT_EQ(Window->GetCursorMode(), Durin::ECursorMode::Free);
	EXPECT_FALSE(Engine->IsGameMouseCaptured());
	EXPECT_FALSE(Engine->GetGameInputState().IsEnabled());

	Window->SetFocused(false);
	EXPECT_FALSE(Durin::FGameEngineTestAccess::MouseDown(*Engine, Window, Durin::EMouseButton::Left));
	Window->SetFocused(true);
	ASSERT_TRUE(Durin::FGameEngineTestAccess::MouseDown(*Engine, Window, Durin::EMouseButton::Left));
	Durin::FGameEngineTestAccess::Close(*Engine, Window);
	EXPECT_EQ(Window->GetCursorMode(), Durin::ECursorMode::Free);
	EXPECT_FALSE(Engine->IsGameMouseCaptured());
	{
		struct FRestoreExit { bool Previous = Durin::GIsRequestingExit; ~FRestoreExit() { Durin::GIsRequestingExit = Previous; } } RestoreExit;
		Durin::RequestEngineExit();
		EXPECT_FALSE(Engine->RequestGameMouseCapture(Window));
	}

	Durin::MarkObjectHierarchyAsGarbage(Engine);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FEditorMouseCaptureTests, NewWindowClickPauseCloseAndRepeatedReleaseAreIdempotent)
{
	auto* Engine = Durin::NewObject<Durin::DEditorEngine>();
	auto Window = std::make_shared<FFocusedTestWindow>();
	Durin::FEditorEngineTestAccess::ConfigureMouseCapture(*Engine, Durin::EPlayDestination::NewWindow);
	Engine->SetGameInputWindow(Window);
	EXPECT_FALSE(Durin::FEditorEngineTestAccess::MouseDown(*Engine, Window, Durin::EMouseButton::Right));
	ASSERT_TRUE(Durin::FEditorEngineTestAccess::MouseDown(*Engine, Window, Durin::EMouseButton::Left));
	EXPECT_EQ(Window->GetCursorMode(), Durin::ECursorMode::Captured);
	Engine->SetPlaySessionPaused(true);
	EXPECT_EQ(Window->GetCursorMode(), Durin::ECursorMode::Free);
	EXPECT_EQ(Engine->GetMouseCaptureState(), Durin::EMouseCaptureState::Released);

	Durin::FEditorEngineTestAccess::ConfigureMouseCapture(*Engine, Durin::EPlayDestination::NewWindow);
	ASSERT_TRUE(Durin::FEditorEngineTestAccess::MouseDown(*Engine, Window, Durin::EMouseButton::Left));
	Durin::FEditorEngineTestAccess::Close(*Engine, Window);
	EXPECT_EQ(Window->GetCursorMode(), Durin::ECursorMode::Free);
	Engine->ReleasePlayMouseCapture();
	Engine->ReleasePlayMouseCapture();
	EXPECT_EQ(Engine->GetMouseCaptureState(), Durin::EMouseCaptureState::Released);

	Engine->RequestStopPlaySession();
	Engine->Tick(0.0f, false);
	Durin::MarkObjectHierarchyAsGarbage(Engine);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FNativeGameplayReflectionTests, PublishesExactRootIdentitiesAndInheritance)
{
	EXPECT_EQ(Durin::APawn::StaticClass()->GetQualifiedName().ToString(), "Durin::APawn");
	EXPECT_EQ(Durin::AController::StaticClass()->GetQualifiedName().ToString(), "Durin::AController");
	EXPECT_EQ(Durin::APlayerController::StaticClass()->GetQualifiedName().ToString(), "Durin::APlayerController");
	EXPECT_EQ(Durin::AGameMode::StaticClass()->GetQualifiedName().ToString(), "Durin::AGameMode");
	EXPECT_EQ(Durin::APlayerStart::StaticClass()->GetQualifiedName().ToString(), "Durin::APlayerStart");
	EXPECT_EQ(Durin::DPawnMovementComponent::StaticClass()->GetQualifiedName().ToString(), "Durin::DPawnMovementComponent");
	EXPECT_EQ(Durin::FPawnControlIntent::StaticStruct()->GetQualifiedName().ToString(), "Durin::FPawnControlIntent");
	EXPECT_TRUE(Durin::APlayerController::StaticClass()->IsChildOf(Durin::AController::StaticClass()));
	EXPECT_TRUE(Durin::DPawnMovementComponent::StaticClass()->HasAnyClassFlags(Durin::EClassFlags::Abstract));
	EXPECT_FALSE(Durin::CanConstructObjectOfClass(
		Durin::DPawnMovementComponent::StaticClass(), Durin::DActorComponent::StaticClass()));
	ASSERT_NE(Durin::APawn::StaticClass()->FindPropertyByName("Controller"), nullptr);
	EXPECT_TRUE(Durin::APawn::StaticClass()->FindPropertyByName("Controller")
		->HasAnyPropertyFlags(Durin::EPropertyFlags::Transient));
	ASSERT_NE(Durin::AController::StaticClass()->FindPropertyByName("Pawn"), nullptr);
	EXPECT_TRUE(Durin::AController::StaticClass()->FindPropertyByName("Pawn")
		->HasAnyPropertyFlags(Durin::EPropertyFlags::Transient));
}

TEST(FNativeGameplayPossessionTests, PairsTransfersAndUnpossessesSymmetrically)
{
	Durin::DWorld* World = CreateWorld();
	auto* FirstController = World->SpawnActor<Durin::AController>("FirstController");
	auto* SecondController = World->SpawnActor<Durin::AController>("SecondController");
	auto* FirstPawn = World->SpawnActor<Durin::APawn>("FirstPawn");
	auto* SecondPawn = World->SpawnActor<Durin::APawn>("SecondPawn");
	FirstController->Possess(FirstPawn);
	EXPECT_EQ(FirstController->GetPawn(), FirstPawn);
	EXPECT_EQ(FirstPawn->GetController(), FirstController);
	FirstController->Possess(FirstPawn);
	EXPECT_EQ(FirstController->GetPawn(), FirstPawn);
	EXPECT_EQ(FirstPawn->GetController(), FirstController);
	FirstController->Possess(SecondPawn);
	EXPECT_EQ(FirstPawn->GetController(), nullptr);
	EXPECT_EQ(FirstController->GetPawn(), SecondPawn);
	SecondController->Possess(SecondPawn);
	EXPECT_EQ(FirstController->GetPawn(), nullptr);
	EXPECT_EQ(SecondController->GetPawn(), SecondPawn);
	EXPECT_EQ(SecondPawn->GetController(), SecondController);
	SecondController->UnPossess();
	SecondController->UnPossess();
	EXPECT_EQ(SecondController->GetPawn(), nullptr);
	EXPECT_EQ(SecondPawn->GetController(), nullptr);
	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FNativeGameplayPossessionTests, RejectsCrossWorldWithoutMutatingExistingPairs)
{
	Durin::DWorld* FirstWorld = CreateWorld();
	Durin::DWorld* SecondWorld = CreateWorld();
	auto* Controller = FirstWorld->SpawnActor<Durin::AController>("Controller");
	auto* FirstPawn = FirstWorld->SpawnActor<Durin::APawn>("FirstPawn");
	auto* ForeignPawn = SecondWorld->SpawnActor<Durin::APawn>("ForeignPawn");
	Controller->Possess(FirstPawn);
	Controller->Possess(ForeignPawn);
	EXPECT_EQ(Controller->GetPawn(), FirstPawn);
	EXPECT_EQ(FirstPawn->GetController(), Controller);
	EXPECT_EQ(ForeignPawn->GetController(), nullptr);
	auto* DestroyedPawn = FirstWorld->SpawnActor<Durin::APawn>("DestroyedPawn");
	ASSERT_TRUE(FirstWorld->DestroyActor(DestroyedPawn));
	Controller->Possess(DestroyedPawn);
	EXPECT_EQ(Controller->GetPawn(), FirstPawn);
	EXPECT_EQ(FirstPawn->GetController(), Controller);
	Durin::MarkObjectHierarchyAsGarbage(FirstWorld);
	Durin::MarkObjectHierarchyAsGarbage(SecondWorld);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FNativeGameplayPossessionTests, ClearsPairsOnDestructionAndEndPlay)
{
	Durin::DWorld* World = CreateWorld();
	auto* Controller = World->SpawnActor<Durin::AController>("Controller");
	auto* Pawn = World->SpawnActor<Durin::APawn>("Pawn");
	Controller->Possess(Pawn);
	ASSERT_EQ(Controller->GetPawn(), Pawn);
	ASSERT_TRUE(World->DestroyActor(Pawn));
	EXPECT_EQ(Controller->GetPawn(), nullptr);
	Pawn = World->SpawnActor<Durin::APawn>("ReplacementPawn");
	Controller->Possess(Pawn);
	ASSERT_EQ(Controller->GetPawn(), Pawn);
	ASSERT_TRUE(World->TryStartPlay());
	World->EndPlay();
	Controller->Possess(Pawn);
	EXPECT_EQ(Controller->GetPawn(), nullptr);
	EXPECT_EQ(Pawn->GetController(), nullptr);
	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FNativeGameplayBootstrapTests, LifecycleOnlyPlayCreatesNoGameplayActors)
{
	Durin::DWorld* World = CreateWorld();
	World->SpawnActor<Durin::ACameraActor>("AuthoredCamera");
	const size_t ActorCount = World->GetActors().size();
	EXPECT_TRUE(World->TryStartPlay());
	ASSERT_EQ(World->GetPlayState(), Durin::EWorldPlayState::Playing);
	EXPECT_EQ(World->GetActors().size(), ActorCount);
	EXPECT_EQ(World->GetGameMode(), nullptr);
	EXPECT_EQ(World->GetGameState(), nullptr);
	EXPECT_EQ(World->GetLocalPlayerController(), nullptr);
	World->EndPlay();
	EXPECT_EQ(World->GetActors().size(), ActorCount);
	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FNativeGameplayBootstrapTests, UsesFirstStablePlayerStartAndEndsRolesBeforeWorldCleanup)
{
	Durin::DWorld* World = CreateWorld();
	auto* FirstStart = SpawnPlayerStart(*World, "FirstStart", {1.0, 2.0, 3.0});
	auto* SecondStart = SpawnPlayerStart(*World, "SecondStart", {8.0, 9.0, 10.0});
	ASSERT_NE(FirstStart, nullptr);
	ASSERT_NE(SecondStart, nullptr);
	const size_t AuthoredCount = World->GetActors().size();
	EXPECT_TRUE(World->TryStartPlay(Durin::AGameMode::StaticClass()));
	ASSERT_EQ(World->GetPlayState(), Durin::EWorldPlayState::Playing);
	ASSERT_NE(World->GetGameMode(), nullptr);
	ASSERT_NE(World->GetLocalPlayerController(), nullptr);
	auto* Pawn = World->GetLocalPlayerController()->GetPawn();
	ASSERT_NE(Pawn, nullptr);
	EXPECT_EQ(World->GetActors().size(), AuthoredCount + 5);
	auto* GameState = World->GetGameState();
	auto* PlayerState = World->GetLocalPlayerController()->GetPlayerState();
	ASSERT_NE(GameState, nullptr);
	ASSERT_NE(PlayerState, nullptr);
	EXPECT_EQ(GameState->GetClass(), Durin::AGameState::StaticClass());
	EXPECT_EQ(PlayerState->GetClass(), Durin::APlayerState::StaticClass());
	EXPECT_EQ(PlayerState->GetOwner(), World->GetLocalPlayerController());
	ASSERT_EQ(GameState->GetPlayerArray().size(), 1u);
	EXPECT_EQ(GameState->GetPlayerArray().front().Get(), PlayerState);
	ExpectVectorNear(Pawn->GetActorTransform().Translation, {1.0, 2.0, 3.0});
	EXPECT_EQ(Pawn->GetController(), World->GetLocalPlayerController());
	EXPECT_EQ(World->GetLocalPlayerController()->GetViewTarget(), Pawn);
	World->EndPlay();
	EXPECT_FALSE(Pawn->HasBegunPlay());
	EXPECT_EQ(Pawn->GetController(), nullptr);
	EXPECT_TRUE(World->IsShutdownRequested());
	EXPECT_EQ(World->GetGameMode(), nullptr);
	EXPECT_EQ(World->GetGameState(), nullptr);
	EXPECT_EQ(World->GetLocalPlayerController(), nullptr);
	EXPECT_TRUE(World->ContainsActor(FirstStart));
	EXPECT_TRUE(World->ContainsActor(SecondStart));
	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FNativeGameplayBootstrapTests, FailedSetupClosesWorldAndReleasesResourcesOnCleanup)
{
	using namespace Durin;
	auto CheckFailure = [](DClass* Mode, bool WithStart, std::string_view Cause) {
		auto* World = CreateWorld();
		if (WithStart) ASSERT_TRUE(SpawnPlayerStart(*World, "Start", {0., 0., 0.}));
		const auto Result = World->TryStartPlay(Mode);
		ASSERT_FALSE(Result);
		EXPECT_NE(Result.error().find(Cause), std::string::npos) << Result.error();
		EXPECT_TRUE(World->IsShutdownRequested());
		EXPECT_EQ(World->GetGameMode(), nullptr);
		EXPECT_EQ(World->GetLocalPlayerController(), nullptr);
		EXPECT_EQ(World->GetGameState(), nullptr);
		for (const auto& Actor : World->GetActors())
		{
			if (auto* State = Cast<AGameState>(Actor.Get())) EXPECT_TRUE(State->GetPlayerArray().empty());
			if (auto* Player = Cast<APlayerController>(Actor.Get())) EXPECT_EQ(Player->GetPlayerState(), nullptr);
		}
		EXPECT_FALSE(World->TryStartPlay());
		EXPECT_FALSE(World->SpawnActor<AActor>());
		World->CleanupWorld();
		EXPECT_FALSE(World->AreSubsystemsInitialized());
		EXPECT_TRUE(World->GetLevels().empty());
		MarkObjectHierarchyAsGarbage(World);
	};
	CheckFailure(AActor::StaticClass(), false, "game-mode class");
	CheckFailure(GetTestClass<FInvalidGameStateMode, AGameMode>("Durin::Tests::FInvalidGameStateMode"), false, "game-state class");
	CheckFailure(GetTestClass<FInvalidPlayerStateMode, AGameMode>("Durin::Tests::FInvalidPlayerStateMode"), false, "player-state class");
	CheckFailure(GetTestClass<FRejectingGameMode, AGameMode>("Durin::Tests::FRejectingGameMode"), false, "Login refused by game mode");
	CheckFailure(GetTestClass<FInterruptedAdmissionMode, AGameMode>("Durin::Tests::FInterruptedAdmissionMode"), false, "interrupted");
	CheckFailure(AGameMode::StaticClass(), false, "player start");
	CheckFailure(InvalidPawnGameModeClass(), true, "default-pawn class");
	CheckFailure(UnplaceablePawnGameModeClass(), true, "spawn the default pawn");
	CollectGarbage(EObjectFlags::Standalone);
}

TEST(FNativeGameplayBootstrapTests, GameModeCanBeginActorsFromATimerAfterWorldStartup)
{
	using namespace Durin;
	FIntentPawnCallbackScope CallbackScope;
	auto* World = CreateWorld();
	auto* Start = SpawnPlayerStart(*World, "Start", {0., 0., 0.});
	ASSERT_TRUE(Start);
	int Begins = 0;
	FIntentPawn::BeginPlayCallback = [&](FIntentPawn&) { ++Begins; };
	ASSERT_TRUE(World->TryStartPlay(DeferredGameModeClass()));
	auto* Mode = static_cast<FDeferredGameMode*>(World->GetGameMode());
	ASSERT_TRUE(Mode);
	EXPECT_EQ(World->GetPlayState(), EWorldPlayState::WaitingForBeginPlay);
	EXPECT_FALSE(World->HasBegunPlay());
	EXPECT_FALSE(World->IsShutdownRequested());
	EXPECT_FALSE(World->TryStartPlay());
	auto* Late = World->SpawnActor<AActor>();
	ASSERT_TRUE(Late);
	auto* Controller = static_cast<FIntentPlayerController*>(World->GetLocalPlayerController());
	ASSERT_TRUE(Controller && Controller->GetPawn());
	FGameInputState Input;
	World->Tick({.DeltaSeconds = 0.01f, .GameInput = &Input});
	EXPECT_EQ(Controller->GetBuildCount(), 1u);
	EXPECT_FALSE(Controller->GetPawn()->HasPendingControlIntent());
	EXPECT_FALSE(Start->HasBegunPlay());
	EXPECT_FALSE(Late->HasBegunPlay());
	EXPECT_EQ(Begins, 0);
	World->GetTimerManager().SetTimerForNextTick([Mode] { Mode->BeginActors(); });
	World->Tick({.DeltaSeconds = 0.01f});
	EXPECT_TRUE(World->HasBegunPlay());
	EXPECT_TRUE(Start->HasBegunPlay());
	EXPECT_TRUE(Late->HasBegunPlay());
	Mode->BeginActors();
	EXPECT_EQ(Begins, 1);
	World->EndPlay();
	World->CleanupWorld();
	MarkObjectHierarchyAsGarbage(World);
	CollectGarbage(EObjectFlags::Standalone);
}

TEST(FNativeGameplayBootstrapTests, DeferredBeginBetweenFramesHonorsStopDuringActorCallbacks)
{
	using namespace Durin;
	FIntentPawnCallbackScope CallbackScope;
	auto* World = CreateWorld();
	ASSERT_TRUE(SpawnPlayerStart(*World, "Start", {0., 0., 0.}));
	ASSERT_TRUE(World->TryStartPlay(DeferredGameModeClass()));
	auto* Mode = static_cast<FDeferredGameMode*>(World->GetGameMode());
	FIntentPawn::BeginPlayCallback = [&](FIntentPawn& Pawn) {
		World->BeginTearingDown();
		EXPECT_TRUE(Pawn.HasBegunPlay());
	};
	Mode->BeginActors();
	EXPECT_TRUE(World->IsShutdownRequested());
	World->EndPlay();
	EXPECT_EQ(World->GetPlayState(), EWorldPlayState::Stopped);
	EXPECT_FALSE(Mode->HasBegunPlay());
	World->CleanupWorld();
	MarkObjectHierarchyAsGarbage(World);
	CollectGarbage(EObjectFlags::Standalone);
}

TEST(FNativeGameplayBootstrapTests, StopBeforeActorBeginPlayReleasesAdmissionExactlyOnce)
{
	using namespace Durin;
	auto* World = CreateWorld();
	ASSERT_TRUE(SpawnPlayerStart(*World, "Start", {0., 0., 0.}));
	ASSERT_TRUE(World->TryStartPlay(DeferredGameModeClass()));
	auto* State = World->GetGameState();
	auto* Controller = World->GetLocalPlayerController();
	ASSERT_TRUE(State && Controller);
	auto* Player = Controller->GetPlayerState();
	ASSERT_TRUE(Player);
	EXPECT_FALSE(Player->HasBegunPlay());
	EXPECT_EQ(Player->GetGameState(), State);
	World->EndPlay();
	World->EndPlay();
	EXPECT_TRUE(State->GetPlayerArray().empty());
	EXPECT_EQ(Controller->GetPlayerState(), nullptr);
	EXPECT_EQ(Player->GetGameState(), nullptr);
	EXPECT_EQ(World->GetGameState(), nullptr);
	World->CleanupWorld();
	MarkObjectHierarchyAsGarbage(World);
	CollectGarbage(EObjectFlags::Standalone);
}

TEST(FNativeGameplayBootstrapTests, GameModeCanDeferFirstSpawnUntilAfterBeginPlay)
{
	using namespace Durin;
	auto* World = CreateWorld();
	auto* ModeClass = GetTestClass<FWaitingGameMode, AGameMode>("Durin::Tests::FWaitingGameMode");
	const auto Authored = World->GetActors().size();
	ASSERT_TRUE(World->TryStartPlay(ModeClass));
	EXPECT_EQ(World->GetActors().size(), Authored + 4);
	ASSERT_NE(World->GetGameState(), nullptr);
	auto* Controller = World->GetLocalPlayerController();
	ASSERT_TRUE(Controller);
	EXPECT_TRUE(Controller->HasBegunPlay());
	EXPECT_EQ(Controller->GetPawn(), nullptr);
	auto* Player = Controller->GetPlayerState();
	ASSERT_NE(Player, nullptr);
	ASSERT_TRUE(SpawnPlayerStart(*World, "LateStart", {1., 2., 3.}));
	ASSERT_TRUE(World->GetGameMode()->RestartPlayer(Controller));
	ASSERT_TRUE(Controller->GetPawn());
	EXPECT_TRUE(Controller->GetPawn()->HasBegunPlay());
	EXPECT_EQ(Controller->GetPlayerState(), Player);
	World->EndPlay();
	World->CleanupWorld();
	MarkObjectHierarchyAsGarbage(World);
	CollectGarbage(EObjectFlags::Standalone);
}

TEST(FNativeGameplayBootstrapTests, RestartsPawnAndLeavesControllerUnpossessedOnFailure)
{
	Durin::DWorld* World = CreateWorld();
	auto* Start = SpawnPlayerStart(*World, "Start", {3.0, 4.0, 5.0});
	EXPECT_TRUE(World->TryStartPlay(IntentGameModeClass()));
	ASSERT_EQ(World->GetPlayState(), Durin::EWorldPlayState::Playing);
	auto* Controller = World->GetLocalPlayerController();
	ASSERT_NE(Controller, nullptr);
	auto* OldPawn = static_cast<FIntentPawn*>(Controller->GetPawn());
	ASSERT_NE(OldPawn, nullptr);
	EXPECT_TRUE(OldPawn->WasPossessedAtBeginPlay());
	ExpectVectorNear(OldPawn->GetBeginPlayTransform().Translation, {3.0, 4.0, 5.0});
	ASSERT_TRUE(World->DestroyActor(OldPawn));
	auto* Mode = World->GetGameMode();
	ASSERT_TRUE(Mode->RestartPlayer(Controller));
	EXPECT_EQ(World->GetLocalPlayerController(), Controller);
	auto* RestartedPawn = static_cast<FIntentPawn*>(Controller->GetPawn());
	ASSERT_TRUE(RestartedPawn);
	EXPECT_NE(RestartedPawn, OldPawn);
	EXPECT_FALSE(Durin::IsValid(OldPawn));
	EXPECT_EQ(Controller->GetViewTarget(), RestartedPawn);
	ExpectVectorNear(RestartedPawn->GetActorTransform().Translation, {3.0, 4.0, 5.0});
	EXPECT_FALSE(RestartedPawn->WasPossessedAtBeginPlay());
	ExpectVectorNear(RestartedPawn->GetBeginPlayTransform().Translation, {3.0, 4.0, 5.0});
	ASSERT_TRUE(World->DestroyActor(RestartedPawn));
	ASSERT_TRUE(World->DestroyActor(Start));
	const auto FailedRestart = Mode->RestartPlayer(Controller);
	ASSERT_FALSE(FailedRestart);
	EXPECT_NE(FailedRestart.error().find("player start"), std::string::npos);
	EXPECT_EQ(World->GetLocalPlayerController(), Controller);
	EXPECT_EQ(Controller->GetPawn(), nullptr);
	World->EndPlay();
	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FNativeGameplayBootstrapTests, RestartPreservesPossessionAndNeverRetiresAnEarlierPawn)
{
	using namespace Durin;
	auto* World = CreateWorld();
	SpawnPlayerStart(*World, "Start", {0., 0., 0.});
	auto* Authored = World->SpawnActor<APawn>("Authored");
	auto* Other = CreateWorld();
	auto* Foreign = Other->SpawnActor<AController>("Foreign");
	ASSERT_TRUE(Authored && Foreign);
	ASSERT_TRUE(World->TryStartPlay(IntentGameModeClass()));
	auto* Controller = World->GetLocalPlayerController();
	ASSERT_TRUE(Controller);
	auto* Initial = Controller->GetPawn();
	ASSERT_TRUE(Initial);
	Controller->Possess(Authored);
	ASSERT_EQ(Controller->GetPawn(), Authored);
	auto* Mode = World->GetGameMode();
	EXPECT_FALSE(Mode->RestartPlayer(nullptr));
	EXPECT_FALSE(Mode->RestartPlayer(Foreign));
	ASSERT_TRUE(Mode->RestartPlayer(Controller));
	EXPECT_EQ(Controller->GetPawn(), Authored);
	Controller->UnPossess();
	ASSERT_TRUE(Mode->RestartPlayer(Controller));
	EXPECT_NE(Controller->GetPawn(), Initial);
	EXPECT_TRUE(World->ContainsActor(Initial));
	Controller->Possess(Authored);
	World->EndPlay();
	EXPECT_TRUE(World->ContainsActor(Authored));
	EXPECT_EQ(Authored->GetController(), nullptr);
	EXPECT_FALSE(Authored->HasBegunPlay());
	MarkObjectHierarchyAsGarbage(Other);
	MarkObjectHierarchyAsGarbage(World);
	CollectGarbage(EObjectFlags::Standalone);
}

TEST(FNativeGameplayBootstrapTests, TimerRestartsTheSelectedControllerWithoutReplacingTheLocalPawn)
{
	using namespace Durin;
	FIntentPawnCallbackScope CallbackScope;
	auto* World = CreateWorld();
	SpawnPlayerStart(*World, "Start", {0., 0., 0.});
	ASSERT_TRUE(World->TryStartPlay(IntentGameModeClass()));
	auto* Local = World->GetLocalPlayerController();
	auto* Initial = Local->GetPawn();
	auto* Other = World->SpawnActor<AController>();
	ASSERT_TRUE(Other);
	auto* Mode = World->GetGameMode();
	bool bNestedRejected = false;
	FIntentPawn::BeginPlayCallback = [&](FIntentPawn&) {
		bNestedRejected = !Mode->RestartPlayer(Other);
	};
	World->GetTimerManager().SetTimerForNextTick([&] {
		EXPECT_TRUE(Mode->RestartPlayer(Other));
	});
	World->Tick({.DeltaSeconds = 0.01f});
	EXPECT_TRUE(bNestedRejected);
	ASSERT_TRUE(Other->GetPawn());
	EXPECT_EQ(Other->GetPawn()->GetController(), Other);
	EXPECT_EQ(Local->GetPawn(), Initial);
	World->EndPlay();
	EXPECT_FALSE(Mode->RestartPlayer(Other));
	World->CleanupWorld();
	MarkObjectHierarchyAsGarbage(World);
	CollectGarbage(EObjectFlags::Standalone);
}

TEST(FNativeGameplayBootstrapTests, DestroyedRolesAreUnavailableWithoutRetiringThePawn)
{
	using namespace Durin;
	auto* World = CreateWorld();
	SpawnPlayerStart(*World, "Start", {0., 0., 0.});
	ASSERT_TRUE(World->TryStartPlay(IntentGameModeClass()));
	auto* Controller = World->GetLocalPlayerController();
	ASSERT_TRUE(Controller);
	auto* Pawn = Controller->GetPawn();
	ASSERT_TRUE(Pawn);
	auto* State = World->GetGameState();
	auto* Player = Controller->GetPlayerState();
	ASSERT_TRUE(State && Player);
	ASSERT_TRUE(World->DestroyActor(World->GetGameMode()));
	EXPECT_EQ(World->GetGameMode(), nullptr);
	EXPECT_EQ(Controller->GetPawn(), Pawn);
	ASSERT_TRUE(World->DestroyActor(Controller));
	EXPECT_EQ(World->GetLocalPlayerController(), nullptr);
	EXPECT_TRUE(State->GetPlayerArray().empty());
	EXPECT_FALSE(World->ContainsActor(Player));
	EXPECT_TRUE(World->ContainsActor(Pawn));
	EXPECT_EQ(Pawn->GetController(), nullptr);
	World->EndPlay();
	World->CleanupWorld();
	MarkObjectHierarchyAsGarbage(World);
	CollectGarbage(EObjectFlags::Standalone);
}

TEST(FNativeGameplayBootstrapTests, GameModeStartsAfterPossessionAndBeforeActorPlay)
{
	auto* World = CreateWorld();
	SpawnPlayerStart(*World, "Start", {0., 0., 0.});
	int Starts = 0;
	FIntentGameMode::OnStart = [&] {
		++Starts;
		auto* Controller = World->GetLocalPlayerController();
		ASSERT_NE(Controller, nullptr);
		ASSERT_NE(Controller->GetPawn(), nullptr);
		EXPECT_FALSE(Controller->GetPawn()->HasBegunPlay());
		World->BeginTearingDown();
	};
	const auto Interrupted = World->TryStartPlay(IntentGameModeClass());
	FIntentGameMode::OnStart = {};
	EXPECT_EQ(Starts, 1);
	EXPECT_FALSE(Interrupted);
	EXPECT_EQ(World->GetPlayState(), Durin::EWorldPlayState::Stopped);
	EXPECT_TRUE(World->IsShutdownRequested());
	EXPECT_FALSE(World->TryStartPlay());
	World->CleanupWorld();
	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FNativeGameplayBootstrapTests, BeginPlayExceptionReportsCauseAndClosesWorld)
{
	FIntentPawnCallbackScope CallbackScope;
	auto* World = CreateWorld();
	SpawnPlayerStart(*World, "Start", {0., 0., 0.});
	FIntentPawn::BeginPlayCallback = [](FIntentPawn&) { throw std::runtime_error("Pawn startup failed"); };
	const auto Result = World->TryStartPlay(IntentGameModeClass());
	ASSERT_FALSE(Result);
	EXPECT_EQ(Result.error(), "Pawn startup failed");
	EXPECT_FALSE(World->HasBegunPlay());
	EXPECT_TRUE(World->IsShutdownRequested());
	EXPECT_EQ(World->GetGameMode(), nullptr);
	EXPECT_FALSE(World->TryStartPlay());
	World->CleanupWorld();
	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FNativeGameplayBootstrapTests, PawnCanRetireDuringBeginPlayWithoutFailingStartup)
{
	FIntentPawnCallbackScope CallbackScope;
	auto* World = CreateWorld();
	SpawnPlayerStart(*World, "Start", {0., 0., 0.});
	FIntentPawn::BeginPlayCallback = [World](FIntentPawn& Pawn) {
		EXPECT_TRUE(World->DestroyActor(&Pawn));
	};
	ASSERT_TRUE(World->TryStartPlay(IntentGameModeClass()));
	EXPECT_TRUE(World->HasBegunPlay());
	ASSERT_NE(World->GetLocalPlayerController(), nullptr);
	EXPECT_EQ(World->GetLocalPlayerController()->GetPawn(), nullptr);
	FIntentPawn::BeginPlayCallback = {};
	EXPECT_TRUE(World->GetGameMode()->RestartPlayer(World->GetLocalPlayerController()));
	World->EndPlay();
	World->CleanupWorld();
	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FNativeGameplayBootstrapTests, BeginPlayMayUnpossessAndFailedRestartsRetireTheNewPawn)
{
	FIntentPawnCallbackScope CallbackScope;
	auto* World = CreateWorld();
	SpawnPlayerStart(*World, "Start", {0., 0., 0.});
	FIntentPawn::BeginPlayCallback = [](FIntentPawn& Pawn) {
		ASSERT_NE(Pawn.GetController(), nullptr);
		Pawn.GetController()->UnPossess();
	};
	ASSERT_TRUE(World->TryStartPlay(IntentGameModeClass()));
	EXPECT_EQ(World->GetLocalPlayerController()->GetPawn(), nullptr);
	const auto Count = World->GetActors().size();
	auto* Controller = World->GetLocalPlayerController();
	for (bool Throw : {false, true})
	{
		FIntentPawn::BeginPlayCallback = [Throw, World](FIntentPawn& Pawn) {
			if (Throw) throw std::runtime_error("Restart callback failed");
			EXPECT_EQ(Pawn.GetController(), nullptr);
			EXPECT_TRUE(World->DestroyActor(&Pawn));
		};
		const auto Failure = World->GetGameMode()->RestartPlayer(Controller);
		ASSERT_FALSE(Failure);
		EXPECT_NE(Failure.error().find(Throw ? "Restart callback failed" : "spawn the default pawn"), std::string::npos);
		EXPECT_EQ(Controller->GetPawn(), nullptr);
		EXPECT_EQ(World->GetActors().size(), Count);
		FIntentPawn::BeginPlayCallback = {};
		ASSERT_TRUE(World->GetGameMode()->RestartPlayer(Controller));
		ASSERT_TRUE(World->DestroyActor(Controller->GetPawn()));
	}
	World->EndPlay();
	EXPECT_FALSE(World->HasBegunPlay());
	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FNativeGameplayBootstrapTests, RestartAbortsWhenPawnBeginPlayClosesAdmission)
{
	FIntentPawnCallbackScope CallbackScope;
	Durin::DWorld* World = CreateWorld();
	SpawnPlayerStart(*World, "Start", {0.0, 0.0, 0.0});
	EXPECT_TRUE(World->TryStartPlay(IntentGameModeClass()));
	ASSERT_EQ(World->GetPlayState(), Durin::EWorldPlayState::Playing);
	Durin::DLevel* OriginalLevel = World->GetCurrentLevel();
	FIntentPawn::BeginPlayCallback = [World](FIntentPawn&)
	{
		World->BeginTearingDown();
	};

	auto* Controller = World->GetLocalPlayerController();
	ASSERT_TRUE(World->DestroyActor(Controller->GetPawn()));
	const auto Restart = World->GetGameMode()->RestartPlayer(Controller);

	EXPECT_FALSE(Restart);
	EXPECT_EQ(World->GetCurrentLevel(), OriginalLevel);
	FIntentPawn::BeginPlayCallback = {};
	World->Tick({});
	EXPECT_EQ(World->GetCurrentLevel(), OriginalLevel);
	EXPECT_TRUE(World->HasBegunPlay());
	World->EndPlay();
	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FNativeGameplayControlTests, ClampsConsumesAndSuppressesIntentAcrossPause)
{
	Durin::DWorld* World = CreateWorld();
	SpawnPlayerStart(*World, "Start", {0.0, 0.0, 0.0});
	EXPECT_TRUE(World->TryStartPlay(IntentGameModeClass()));
	ASSERT_EQ(World->GetPlayState(), Durin::EWorldPlayState::Playing);
	auto* Controller = static_cast<FIntentPlayerController*>(World->GetLocalPlayerController());
	auto* Pawn = static_cast<FIntentPawn*>(Controller->GetPawn());
	auto* Movement = static_cast<FIntentMovementComponent*>(
		Pawn->AddInstanceComponent(IntentMovementClass(), "IntentMovement"));
	auto* ForeignPawn = static_cast<FIntentPawn*>(
		World->SpawnActor(IntentPawnClass(), "ForeignMovementPawn"));
	auto* ForeignMovement = static_cast<FIntentMovementComponent*>(
		ForeignPawn->AddInstanceComponent(IntentMovementClass(), "ForeignIntentMovement"));
	ASSERT_NE(Controller, nullptr);
	ASSERT_NE(Pawn, nullptr);
	ASSERT_NE(Movement, nullptr);
	ASSERT_NE(ForeignPawn, nullptr);
	ASSERT_NE(ForeignMovement, nullptr);
	EXPECT_FALSE(Pawn->SelectMovement(ForeignMovement));
	ASSERT_TRUE(Pawn->SelectMovement(Movement));
	EXPECT_FALSE(Pawn->SelectMovement(Movement));

	Durin::FGameInputState Input;
	Durin::FPawnControlIntent Intent;
	Intent.Move = {5.0, -2.0};
	Intent.Look = {1.5, -9.0};
	Intent.bJumpHeld = true;
	Intent.bJumpPressed = true;
	Controller->SetNextIntent(Intent);
	World->Tick({.DeltaSeconds = 1.0f / 60.0f, .GameInput = &Input});
	EXPECT_EQ(Movement->GetUpdateCount(), 1u);
	EXPECT_EQ(Movement->GetLastIntent().Move, Durin::FVector2(1.0, -1.0));
	EXPECT_EQ(Movement->GetLastIntent().Look, Durin::FVector2(1.0, -1.0));
	EXPECT_TRUE(Movement->GetLastIntent().bJumpPressed);
	EXPECT_FALSE(Pawn->HasPendingControlIntent());

	World->SetPaused(true);
	World->Tick({.DeltaSeconds = 1.0f / 60.0f, .GameInput = &Input});
	EXPECT_EQ(Movement->GetUpdateCount(), 1u);
	EXPECT_EQ(Controller->GetBuildCount(), 1u);
	World->RequestSingleStep();
	Intent.bJumpPressed = false;
	Controller->SetNextIntent(Intent);
	World->Tick({.DeltaSeconds = 1.0f / 60.0f, .GameInput = &Input});
	EXPECT_EQ(Movement->GetUpdateCount(), 2u);
	EXPECT_EQ(Controller->GetBuildCount(), 2u);
	EXPECT_FALSE(Movement->GetLastIntent().bJumpPressed);

	Durin::FPawnControlIntent Invalid;
	Invalid.Move.x = std::numeric_limits<double>::quiet_NaN();
	Controller->SetNextIntent(Invalid);
	World->RequestSingleStep();
	World->Tick({.DeltaSeconds = 1.0f / 60.0f, .GameInput = &Input});
	EXPECT_EQ(Movement->GetUpdateCount(), 2u);
	World->SetPaused(false);
	Durin::FPawnControlIntent Direct;
	Direct.Move = {0.25, 0.5};
	ASSERT_TRUE(Controller->SubmitDirect(Direct));
	World->Tick({.DeltaSeconds = 1.0f / 60.0f});
	EXPECT_EQ(Movement->GetUpdateCount(), 3u);
	EXPECT_EQ(Movement->GetLastIntent().Move, Direct.Move);
	World->EndPlay();
	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FNativeGameplayControlTests, RawTransitionsBecomeOneUseIntentAndFocusLossResetsState)
{
	Durin::DWorld* World = CreateWorld();
	SpawnPlayerStart(*World, "Start", {0.0, 0.0, 0.0});
	EXPECT_TRUE(World->TryStartPlay(IntentGameModeClass()));
	ASSERT_EQ(World->GetPlayState(), Durin::EWorldPlayState::Playing);
	auto* Controller = static_cast<FIntentPlayerController*>(World->GetLocalPlayerController());
	auto* Pawn = static_cast<FIntentPawn*>(Controller->GetPawn());
	auto* Movement = static_cast<FIntentMovementComponent*>(
		Pawn->AddInstanceComponent(IntentMovementClass(), "RawIntentMovement"));
	ASSERT_NE(Controller, nullptr);
	ASSERT_NE(Pawn, nullptr);
	ASSERT_NE(Movement, nullptr);
	ASSERT_TRUE(Pawn->SelectMovement(Movement));
	Controller->SetUseRawMapping(true);

	Durin::FGameInputState Input;
	Durin::FGameInputStateTestAccess::EnableAndFocus(Input);
	Durin::FGameInputStateTestAccess::SetKey(Input, Durin::EKey::W, true);
	Durin::FGameInputStateTestAccess::SetKey(Input, Durin::EKey::Space, true);
	World->Tick({.DeltaSeconds = 1.0f / 60.0f, .GameInput = &Input});
	EXPECT_EQ(Movement->GetLastIntent().Move.y, 1.0);
	EXPECT_TRUE(Movement->GetLastIntent().bJumpHeld);
	EXPECT_TRUE(Movement->GetLastIntent().bJumpPressed);
	Durin::FGameInputStateTestAccess::FinishTick(Input);
	World->Tick({.DeltaSeconds = 1.0f / 60.0f, .GameInput = &Input});
	EXPECT_TRUE(Movement->GetLastIntent().bJumpHeld);
	EXPECT_FALSE(Movement->GetLastIntent().bJumpPressed);
	Durin::FGameInputStateTestAccess::FinishTick(Input);
	Durin::FGameInputStateTestAccess::SetKey(Input, Durin::EKey::Space, false);
	World->Tick({.DeltaSeconds = 1.0f / 60.0f, .GameInput = &Input});
	EXPECT_FALSE(Movement->GetLastIntent().bJumpHeld);
	EXPECT_TRUE(Movement->GetLastIntent().bJumpReleased);
	Durin::FGameInputStateTestAccess::SetFocused(Input, false);
	EXPECT_FALSE(Input.IsKeyDown(Durin::EKey::W));
	EXPECT_FALSE(Input.WasKeyReleased(Durin::EKey::Space));
	Durin::FGameInputStateTestAccess::SetEnabled(Input, false);
	EXPECT_FALSE(Input.IsEnabled());
	World->EndPlay();
	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FNativeGameplayControlTests, ActionsCancelOnPauseStepRestartAndStop)
{
	using namespace Durin;
	DWorld* World = CreateWorld();
	SpawnPlayerStart(*World, "Start", {0.0, 0.0, 0.0});
	EXPECT_TRUE(World->TryStartPlay(IntentGameModeClass()));
	ASSERT_EQ(World->GetPlayState(), Durin::EWorldPlayState::Playing);
	auto* Controller = static_cast<FIntentPlayerController*>(World->GetLocalPlayerController());
	Controller->SetUseRawMapping(true);
	FGameInputState Input;
	FGameInputStateTestAccess::EnableAndFocus(Input);
	auto Tick = [&] { World->Tick({.DeltaSeconds = 1.0f / 60.0f, .GameInput = &Input}); FGameInputStateTestAccess::FinishTick(Input); };
	FGameInputStateTestAccess::SetKey(Input, EKey::W, true);
	FGameInputStateTestAccess::SetKey(Input, EKey::Space, true);
	Tick();
	EXPECT_TRUE(Controller->GetInputActions().GetSnapshot().Get("Move").bActive);
	World->SetPaused(true);
	EXPECT_TRUE(Controller->GetInputActions().GetSnapshot().Get("Move").bCancelled);
	EXPECT_FALSE(Controller->GetInputActions().GetSnapshot().Get("Move").bActive);
	const auto Builds = Controller->GetBuildCount();
	Tick();
	Tick();
	EXPECT_EQ(Controller->GetBuildCount(), Builds);
	EXPECT_FALSE(Controller->GetInputActions().GetSnapshot().Get("Jump").bCancelled);
	World->RequestSingleStep();
	Tick();
	EXPECT_EQ(Controller->GetBuildCount(), Builds + 1);
	EXPECT_FALSE(Controller->GetInputActions().GetSnapshot().Get("Jump").bStarted);
	FGameInputStateTestAccess::SetKey(Input, EKey::Space, false);
	Tick();
	FGameInputStateTestAccess::SetKey(Input, EKey::Space, true);
	World->RequestSingleStep();
	Tick();
	EXPECT_TRUE(Controller->GetInputActions().GetSnapshot().Get("Jump").bStarted);
	Tick();
	EXPECT_FALSE(Controller->GetInputActions().GetSnapshot().Get("Jump").bActive);
	World->SetPaused(false);
	Tick();
	EXPECT_FALSE(Controller->GetInputActions().GetSnapshot().Get("Move").bActive);
	FGameInputStateTestAccess::SetKey(Input, EKey::W, false);
	Tick();
	FGameInputStateTestAccess::SetKey(Input, EKey::W, true);
	Tick();
	EXPECT_TRUE(Controller->GetInputActions().GetSnapshot().Get("Move").bActive);
	ASSERT_TRUE(World->DestroyActor(Controller->GetPawn()));
	ASSERT_TRUE(World->GetGameMode()->RestartPlayer(Controller));
	EXPECT_EQ(World->GetLocalPlayerController(), Controller);
	EXPECT_TRUE(Controller->GetInputActions().GetSnapshot().Get("Move").bCancelled);
	Tick();
	EXPECT_FALSE(Controller->GetInputActions().GetSnapshot().Get("Move").bActive);
	World->EndPlay();
	EXPECT_FALSE(Controller->GetInputActions().GetSnapshot().Get("Move").bActive);
	MarkObjectHierarchyAsGarbage(World);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FNativeGameplayControlTests, InputRequestsShutdownAndHostEndsPlayAtPreExit)
{
	using namespace Durin;
	TStrongObjectPtr<DGameEngine> Host(NewObject<DGameEngine>());
	auto* World = CreateWorld(Host.Get());
	SpawnPlayerStart(*World, "Start", {0.0, 0.0, 0.0});
	ASSERT_TRUE(World->TryStartPlay(IntentGameModeClass()));
	auto* Observer = World->SpawnActor<FEndPlayTestActor>();
	ASSERT_NE(Observer, nullptr);
	const auto History = Observer->History;
	auto* Controller = static_cast<FIntentPlayerController*>(World->GetLocalPlayerController());
	Controller->SetBuildCallback([&] {
		Host->RequestShutdown();
		EXPECT_TRUE(World->IsShutdownRequested());
		EXPECT_TRUE(World->AreSubsystemsInitialized());
	});
	FGameInputState Input;
	World->Tick({.DeltaSeconds = 1.0f / 60.0f, .GameInput = &Input});
	EXPECT_TRUE(Host->IsShutdownRequested());
	EXPECT_TRUE(World->HasBegunPlay());
	EXPECT_TRUE(History->Actor.empty());
	Host->PreExit();
	EXPECT_EQ(History->Actor, std::vector{EEndPlayReason::Quit});
	EXPECT_EQ(History->Component, History->Actor);
	EXPECT_FALSE(World->AreSubsystemsInitialized());
	EXPECT_EQ(World->GetLocalPlayerController(), nullptr);
}

TEST(FNativeGameplayControlTests, GarbageCollectionRetiresTheSelectedGameWorld)
{
	using namespace Durin;
	auto* Host = NewObject<DGameEngine>();
	auto* World = CreateWorld(Host);
	ASSERT_TRUE(Host->SetWorld(World));
	ASSERT_TRUE(World->TryStartPlay());
	auto* Observer = World->SpawnActor<FEndPlayTestActor>();
	ASSERT_NE(Observer, nullptr);
	const auto History = Observer->History;
	MarkObjectHierarchyAsGarbage(Host);
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_EQ(History->Actor, std::vector{EEndPlayReason::Quit});
	EXPECT_EQ(History->Component, History->Actor);
}

TEST(FNativeGameplayViewTargetTests, RejectsForeignTargetsAndFallsBackToPawnOrController)
{
	Durin::DWorld* World = CreateWorld();
	SpawnPlayerStart(*World, "Start", {0.0, 0.0, 0.0});
	EXPECT_TRUE(World->TryStartPlay(Durin::AGameMode::StaticClass()));
	ASSERT_EQ(World->GetPlayState(), Durin::EWorldPlayState::Playing);
	auto* Controller = World->GetLocalPlayerController();
	auto* Camera = World->SpawnActor<Durin::ACameraActor>("OverrideCamera");
	Controller->SetViewTarget(nullptr);
	EXPECT_EQ(Controller->GetViewTarget(), Controller);
	Controller->SetViewTarget(Camera);
	EXPECT_EQ(Controller->GetViewTarget(), Camera);
	Durin::DWorld* ForeignWorld = CreateWorld();
	auto* ForeignCamera = ForeignWorld->SpawnActor<Durin::ACameraActor>("ForeignCamera");
	Controller->SetViewTarget(ForeignCamera);
	EXPECT_EQ(Controller->GetViewTarget(), Camera);
	auto* Pawn = Controller->GetPawn();
	ASSERT_TRUE(Pawn);
	Controller->UnPossess();
	EXPECT_EQ(Controller->GetViewTarget(), Camera);
	Controller->Possess(Pawn);
	EXPECT_EQ(Controller->GetViewTarget(), Pawn);
	Controller->SetViewTarget(Camera);
	ASSERT_TRUE(World->DestroyActor(Camera));
	EXPECT_EQ(Controller->GetViewTarget(), Pawn);
	ASSERT_TRUE(World->DestroyActor(Pawn));
	EXPECT_EQ(Controller->GetViewTarget(), Controller);
	World->EndPlay();
	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::MarkObjectHierarchyAsGarbage(ForeignWorld);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FEditorPlayViewportTests, SeedsAndIsolatesNewWindowRenderSettingsPerSession)
{
	auto* Engine = Durin::NewObject<Durin::DEditorEngine>();
	Durin::FViewportClient EditorClient;
	EditorClient.SetViewSettings({
		.bVisualizeBuffer = true,
		.CurrentBufferVisualizationMode = "DeviceDepth",
		.Mode = {
			.RenderMode = Durin::ERenderMode::Unlit,
			.RasterMode = Durin::ERasterMode::Wireframe,
		},
		.PostProcess = {.bEnableFXAA = false, .ExposureEV = -1.25f},
		.DirectionalShadow = {.bAllowContactShadows = false},
	});

	Durin::FEditorEngineTestAccess::InitializePlayWindowViewportClient(*Engine, &EditorClient);
	Durin::FViewportClient* PlayClient = Engine->GetPlayViewportRenderSettingsClient();
	ASSERT_NE(PlayClient, nullptr);
	EXPECT_NE(PlayClient, &EditorClient);
	EXPECT_TRUE(EditorClient.GetViewSettings().bVisualizeBuffer);
	EXPECT_FALSE(PlayClient->GetViewSettings().bVisualizeBuffer);
	EXPECT_TRUE(PlayClient->GetViewSettings().CurrentBufferVisualizationMode.IsNone());
	EXPECT_FALSE(PlayClient->GetViewSettings().PostProcess.bEnableFXAA);
	EXPECT_FLOAT_EQ(PlayClient->GetViewSettings().PostProcess.ExposureEV, -1.25f);
	EXPECT_EQ(PlayClient->GetViewSettings().Mode.RenderMode, Durin::ERenderMode::Unlit);
	EXPECT_EQ(PlayClient->GetViewSettings().Mode.RasterMode, Durin::ERasterMode::Wireframe);
	EXPECT_FALSE(PlayClient->GetViewSettings().DirectionalShadow.bAllowContactShadows);

	Durin::FSceneViewSettings PlaySettings = PlayClient->GetViewSettings();
	PlaySettings.Mode.RenderMode = Durin::ERenderMode::Lit;
	PlaySettings.Mode.RasterMode = Durin::ERasterMode::Solid;
	PlaySettings.PostProcess.ExposureEV = 2.0f;
	PlayClient->SetViewSettings(PlaySettings);
	EXPECT_EQ(EditorClient.GetViewSettings().Mode.RenderMode, Durin::ERenderMode::Unlit);
	EXPECT_EQ(EditorClient.GetViewSettings().Mode.RasterMode, Durin::ERasterMode::Wireframe);
	EXPECT_FLOAT_EQ(EditorClient.GetViewSettings().PostProcess.ExposureEV, -1.25f);

	Durin::FEditorEngineTestAccess::InitializePlayWindowViewportClient(*Engine, &EditorClient);
	PlayClient = Engine->GetPlayViewportRenderSettingsClient();
	ASSERT_NE(PlayClient, nullptr);
	EXPECT_EQ(PlayClient->GetViewSettings().Mode.RenderMode, Durin::ERenderMode::Unlit);
	EXPECT_EQ(PlayClient->GetViewSettings().Mode.RasterMode, Durin::ERasterMode::Wireframe);
	EXPECT_FLOAT_EQ(PlayClient->GetViewSettings().PostProcess.ExposureEV, -1.25f);
	Durin::FEditorEngineTestAccess::InitializePlayWindowViewportClient(*Engine, nullptr);
	PlayClient = Engine->GetPlayViewportRenderSettingsClient();
	ASSERT_NE(PlayClient, nullptr);
	EXPECT_TRUE(PlayClient->GetViewSettings().PostProcess.bEnableFXAA);
	EXPECT_EQ(PlayClient->GetViewSettings().Mode.RenderMode, Durin::ERenderMode::Lit);
	EXPECT_EQ(PlayClient->GetViewSettings().Mode.RasterMode, Durin::ERasterMode::Solid);
	EXPECT_FLOAT_EQ(PlayClient->GetViewSettings().PostProcess.ExposureEV, 0.0f);

	Durin::MarkObjectHierarchyAsGarbage(Engine);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FNativeGameplayPIETests, CanStopWhileGameModeIsWaitingToBeginActors)
{
	using namespace Durin;
	TStrongObjectPtr<DEditorEngine> Host(NewObject<DEditorEngine>());
	auto* Editor = CreateWorld(Host.Get(), EWorldType::Editor);
	FEditorEngineTestAccess::SetEditorWorld(*Host, Editor);
	ASSERT_TRUE(SpawnPlayerStart(*Editor, "Start", {0., 0., 0.}));
	ASSERT_TRUE(Host->StartPlaySession({.SourceLevel = Editor->GetPersistentLevel(), .GameMode = DeferredGameModeClass()}));
	ASSERT_TRUE(Host->IsPlaying());
	auto* Play = Host->GetPlayWorld();
	ASSERT_TRUE(Play);
	EXPECT_EQ(Play->GetPlayState(), EWorldPlayState::WaitingForBeginPlay);
	auto* Observer = Play->SpawnActor<FEndPlayTestActor>();
	ASSERT_TRUE(Observer);
	auto History = Observer->History;
	Host->RequestStopPlaySession();
	Host->Tick(0.01f, false);
	EXPECT_TRUE(History->Actor.empty());
	EXPECT_TRUE(History->Component.empty());
	EXPECT_EQ(Host->GetWorld(), Editor);
	EXPECT_EQ(Host->GetPlayWorld(), nullptr);
	EXPECT_EQ(Host->GetPIEWorldContext(), nullptr);
	Host->PreExit();
}

TEST(FNativeGameplayPIETests, TimerStopPreservesTheOwnerBoundary)
{
	using namespace Durin;
	TStrongObjectPtr<DEditorEngine> Host(NewObject<DEditorEngine>());
	auto* Editor = CreateWorld(Host.Get(), EWorldType::Editor);
	FEditorEngineTestAccess::SetEditorWorld(*Host, Editor);
	auto* Root = Editor->GetPersistentLevel();
	ASSERT_TRUE(Host->StartPlaySession({.SourceLevel = Root, .GameMode = nullptr}));
	auto* Play = Host->GetPlayWorld();
	ASSERT_NE(Play, nullptr);
	auto* Observer = Play->SpawnActor<FEndPlayTestActor>();
	ASSERT_NE(Observer, nullptr);
	auto History = Observer->History;
	Observer->AfterEndPlay = [&] {
		EXPECT_EQ(Host->GetWorld(), Play);
		EXPECT_TRUE(Editor->GetCurrentLevel());
		Host->RequestStopPlaySession();
	};
	int Stops = 0;
	Play->GetTimerManager().SetTimerForNextTick([&] {
		++Stops;
		Host->RequestStopPlaySession();
		Host->RequestStopPlaySession();
		EXPECT_TRUE(Host->IsPlaying());
		EXPECT_EQ(Host->GetWorld(), Play);
		EXPECT_EQ(Host->GetPlayWorld(), Play);
		EXPECT_NE(Host->GetPIEWorldContext(), nullptr);
		EXPECT_TRUE(Play->AreSubsystemsInitialized());
		EXPECT_TRUE(Editor->GetCurrentLevel());
	});
	bool bSecondTimerRan = false;
	Play->GetTimerManager().SetTimerForNextTick([&] {
		bSecondTimerRan = true;
		EXPECT_EQ(Host->GetWorld(), Play);
	});
	Host->Tick(0.01f, false);
	EXPECT_TRUE(bSecondTimerRan);
	EXPECT_EQ(Stops, 1);
	EXPECT_EQ(History->Actor, std::vector{EEndPlayReason::EndPlayInEditor});
	EXPECT_EQ(History->Component, History->Actor);
	EXPECT_EQ(Host->GetWorld(), Editor);
	EXPECT_EQ(Host->GetPlayWorld(), nullptr);
	EXPECT_EQ(Host->GetPIEWorldContext(), nullptr);
	EXPECT_EQ(Editor->GetCurrentLevel(), Root);
	Host->PreExit();
}

TEST(FNativeGameplayPIETests, ShutdownConsumesQueuedStopWithoutRestoringEditor)
{
	using namespace Durin;
	TStrongObjectPtr<DEditorEngine> Host(NewObject<DEditorEngine>());
	auto* Editor = CreateWorld(Host.Get(), EWorldType::Editor);
	FEditorEngineTestAccess::SetEditorWorld(*Host, Editor);
	ASSERT_TRUE(Host->StartPlaySession({.SourceLevel = Editor->GetPersistentLevel(), .GameMode = nullptr}));
	auto* Observer = Host->GetPlayWorld()->SpawnActor<FEndPlayTestActor>();
	ASSERT_NE(Observer, nullptr);
	const auto History = Observer->History;
	Host->RequestStopPlaySession();
	EXPECT_TRUE(History->Actor.empty());
	Host->PreExit();
	Host->PreExit();
	EXPECT_EQ(History->Actor, std::vector{EEndPlayReason::EndPlayInEditor});
	EXPECT_EQ(History->Component, History->Actor);
	EXPECT_FALSE(Host->IsPlaying());
	EXPECT_EQ(Host->GetWorld(), nullptr);
	EXPECT_FALSE(Editor->GetCurrentLevel());
}

TEST(FNativeGameplayPIETests, PlayPreservesBothHistoryBranchesUntilAPlayReferenceIsRetained)
{
	using namespace Durin;
	class FPlayHistoryChange final : public FCommandChange
	{
	public:
		explicit FPlayHistoryChange(int& InValue) : Value(InValue) {}
		void Apply(DObject*) override { ++Value; }
		void Revert(DObject*) override { --Value; }
		auto ToString() const -> std::string override { return "PIE history test"; }
	private:
		int& Value;
	};

	int Value = 0;
	TStrongObjectPtr<DEditorEngine> Engine(NewObject<DEditorEngine>());
	auto* World = NewObject<DWorld>();
	World->InitWorld({.Type = EWorldType::Editor});
	auto* Level = World->GetPersistentLevel();
	ASSERT_NE(Level->SpawnActor<APlayerStart>("Start"), nullptr);
	FEditorEngineTestAccess::SetEditorWorld(*Engine, World);
	const FPlayRequest Request{.SourceLevel = Level};
	auto* History = Engine->GetTransactor();
	History->SetUndoBarrier();
	const auto First = Tests::RecordTestEdit(*History, std::make_unique<FPlayHistoryChange>(Value));
	TStrongObjectPtr<DObject> RedoTarget(NewObject<DObject>());
	const auto Second = Tests::RecordTestEdit(*History, *RedoTarget, std::make_unique<FPlayHistoryChange>(Value));
	ASSERT_TRUE(History->Undo());
	ASSERT_EQ(Value, 1);
	FName PreviousPlayPackageName;
	for (bool bValidGameMode : {false, true})
	{
		const bool bStarted = FEditorEngineTestAccess::StartPlaySession(*Engine, Request,
			bValidGameMode ? AGameMode::StaticClass() : AActor::StaticClass());
		ASSERT_EQ(bStarted, bValidGameMode);
		if (bStarted)
		{
			PreviousPlayPackageName = Engine->GetPlayWorld()->GetPackage()->GetFName();
			EXPECT_TRUE(PreviousPlayPackageName.ToString().starts_with("/Temp/PIE/"));
			EXPECT_EQ(History->GetCurrentUndoBarrier(), 1);
			EXPECT_FALSE(History->Undo());
			EXPECT_FALSE(History->Redo());
			Engine->RequestStopPlaySession();
			Engine->Tick(0.0f, false);
		}
		EXPECT_EQ(History->GetCurrentUndoBarrier(), 0);
		ASSERT_EQ(History->GetUndoContext().TransactionId, First);
		ASSERT_EQ(History->GetRedoContext().TransactionId, Second);
		ASSERT_TRUE(History->Redo());
		EXPECT_EQ(Value, 2);
		ASSERT_TRUE(History->Undo());
		EXPECT_EQ(Value, 1);
	}

	ASSERT_TRUE(FEditorEngineTestAccess::StartPlaySession(*Engine, Request, AGameMode::StaticClass()));
	auto* PlayPackage = Engine->GetPlayWorld()->GetPackage();
	EXPECT_NE(PlayPackage->GetFName(), PreviousPlayPackageName);
	const FObjectKey PackageKey(PlayPackage);
	// The teardown check follows record targets into their current package.
	ASSERT_TRUE(RedoTarget->Rename({}, Engine->GetPlayWorld(), ERenameFlags::DoNotDirty));
	ASSERT_TRUE(History->ContainsPieObjects());
	{
		TStrongObjectPtr<DTransBuffer> Foreign(NewObject<DTransBuffer>());
		Tests::FBufferRecording Busy(Foreign.Get(), {.Description = "Unrelated recording"});
		Engine->RequestStopPlaySession();
		Engine->Tick(0.0f, false);
		EXPECT_EQ(Engine->GetPlayState(), EPlayState::Stopped);
		EXPECT_EQ(History->GetQueueLength(), 2u);
		EXPECT_TRUE(IsValid(PlayPackage));
	}
	Engine->Tick(0.0f, false);
	EXPECT_EQ(History->GetQueueLength(), 0u);
	EXPECT_EQ(History->GetCurrentUndoBarrier(), -1);
	RedoTarget.Reset();
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_EQ(PackageKey.ResolveObjectPtr(), nullptr);
}

TEST(FNativeGameplayPIETests, RepeatsNativeLevelStartAndEditorCameraSessionsWithoutStaleRoles)
{
	using namespace Durin::LevelEditor;
	Durin::FWorldSubsystemRegistration CollisionDebug({.Type = Durin::DCollisionDebugSubsystem::StaticClass()});
	auto* Engine = Durin::NewObject<Durin::DEditorEngine>();
	Durin::TStrongObjectPtr<Durin::DEditorEngine> EngineRoot(Engine);
	Durin::Testing::RegisterMountPointForTests("/PlayApply/", std::filesystem::temp_directory_path().generic_string() + "/");
	Durin::FPackagePath Path;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/PlayApply/EditorWorld", Path));
	auto* Package = Durin::CreatePackage(Path);
	auto* EditorWorld = Durin::NewObject<Durin::DWorld>(Package, "EditorWorld");
	EXPECT_TRUE(EditorWorld->InitWorld({.Type = Durin::EWorldType::Editor}));
	auto* EditorLevel = EditorWorld->GetPersistentLevel();
	ASSERT_NE(EditorLevel->SpawnActor<Durin::APlayerStart>("Start"), nullptr);
	auto* AuthoredCamera = EditorLevel->SpawnActor<Durin::ACameraActor>("AuthoredCamera");
	ASSERT_NE(AuthoredCamera, nullptr);
	Durin::FEditorEngineTestAccess::SetEditorWorld(*Engine, EditorWorld);

	auto* OtherCamera = EditorLevel->SpawnActor<Durin::ACameraActor>("OtherCamera");
	ASSERT_NE(OtherCamera, nullptr);
	auto* History = Engine->GetTransactor();
	{
		Durin::FScopedTransaction Previous(*History, "LevelEditor", "Earlier camera edit");
		auto* Root = AuthoredCamera->GetRootComponent();
		Root->SetFlags(Durin::EObjectFlags::Transactional);
		ASSERT_TRUE(Root->Modify());
		ASSERT_TRUE(AuthoredCamera->SetActorLocation({1.0, 2.0, 3.0}));
	}
	ASSERT_EQ(History->GetQueueLength(), 1u);
	Durin::FPlayRequest Request;
	Request.SourceLevel = EditorLevel;
	std::string Error;
	Durin::TStrongObjectPtr<Durin::DTransBuffer> Foreign(Durin::NewObject<Durin::DTransBuffer>());
	{
		Durin::Tests::FBufferRecording Scope(Foreign.Get(), {.Description = "Foreign recording"});
		EXPECT_FALSE(Durin::FEditorEngineTestAccess::StartPlaySession(*Engine, Request, Durin::AGameMode::StaticClass(), &Error));
		EXPECT_FALSE(Error.empty()); EXPECT_EQ(Engine->GetPlayWorld(), nullptr);
		EXPECT_EQ(Engine->GetPlayState(), Durin::EPlayState::Stopped);
	}
	ASSERT_TRUE(Durin::FEditorEngineTestAccess::StartPlaySession(
		*Engine, Request, Durin::AGameMode::StaticClass(), &Error)) << Error;
	ASSERT_EQ(Engine->GetPlayState(), Durin::EPlayState::Playing);
	ASSERT_NE(Engine->GetPlayWorld(), nullptr);
	ASSERT_NE(Engine->GetPlayWorld()->GetPackage(), nullptr);
	EXPECT_TRUE(Engine->GetPlayWorld()->GetPackage()->IsPlayInEditor());
	{
		Durin::Tests::FBufferRecording Scope(Foreign.Get(), {.Description = "Foreign apply recording"});
		EXPECT_FALSE(KeepSimulationChanges(*Engine, EKeepSimulationScope::AllActors));
		EXPECT_TRUE(Scope.IsOutstanding());
	}
	auto* PlayCamera = Engine->GetPlayWorld()->FindActorByName(AuthoredCamera->GetFName());
	ASSERT_NE(PlayCamera, nullptr);
	ASSERT_TRUE(PlayCamera->SetActorLocation({4.0, 5.0, 6.0}));
	auto* OtherPlayCamera = Engine->GetPlayWorld()->FindActorByName(OtherCamera->GetFName());
	ASSERT_NE(OtherPlayCamera, nullptr);
	ASSERT_TRUE(OtherPlayCamera->SetActorLocation({7.0, 8.0, 9.0}));
	Durin::AActor* Selection[] = {PlayCamera};
	EXPECT_EQ(KeepSimulationChanges(*Engine, EKeepSimulationScope::SelectedActors), 0u);
	EXPECT_EQ(History->GetQueueLength(), 1u);
	ASSERT_EQ(KeepSimulationChanges(*Engine, EKeepSimulationScope::SelectedActors, Selection), 1u);
	EXPECT_EQ(OtherCamera->GetActorTransform().Translation.z, 0.0);
	EXPECT_EQ(KeepSimulationChanges(*Engine, EKeepSimulationScope::SelectedActors, Selection), 0u);
	EXPECT_EQ(History->GetQueueLength(), 2u);
	EXPECT_DOUBLE_EQ(AuthoredCamera->GetActorTransform().Translation.z, 6.0);
	EXPECT_NE(Engine->GetPIEWorldContext(), nullptr);
	const Durin::FObjectKey PlayPackageKey(Engine->GetPlayWorld()->GetPackage());
	ASSERT_NE(Engine->GetPlayWorld()->GetLocalPlayerController(), nullptr);
	ASSERT_NE(Engine->GetPlayWorld()->GetLocalPlayerController()->GetPawn(), nullptr);
	EXPECT_EQ(
		Engine->GetPlayWorld()->GetLocalPlayerController()->GetViewTarget(),
		Engine->GetPlayWorld()->GetLocalPlayerController()->GetPawn());
	EXPECT_FALSE(EditorWorld->IsCollisionDebugDrawEnabled());
	EXPECT_FALSE(Engine->GetPlayWorld()->IsCollisionDebugDrawEnabled());
	Engine->GetPlayWorld()->SetCollisionDebugDrawEnabled(true);
	EXPECT_TRUE(Engine->GetPlayWorld()->IsCollisionDebugDrawEnabled());
	EXPECT_FALSE(EditorWorld->IsCollisionDebugDrawEnabled());
	Engine->SetPlaySessionPaused(true);
	EXPECT_TRUE(Engine->GetPlayWorld()->IsPaused());
	Engine->StepPlaySession();
	Engine->Tick(1.0f / 60.0f, false);
	auto* PlayWorld = Engine->GetPlayWorld();
	ASSERT_TRUE(PlayWorld->GetGameMode()->RestartPlayer(PlayWorld->GetLocalPlayerController()));
	ASSERT_TRUE(PlayCamera->SetActorLocation({10.0, 11.0, 12.0}));
	bool bRequestedStop = false;
	const auto DirtyHandle = Durin::OnAssetPackagesChanged().AddLambda([&](const Durin::FPackagePath*) {
		if (std::exchange(bRequestedStop, true)) return;
		EXPECT_FALSE(KeepSimulationChanges(*Engine, EKeepSimulationScope::SelectedActors, Selection));
		Engine->RequestStopPlaySession();
		EXPECT_TRUE(Engine->IsPlaying());
	});
	EXPECT_EQ(KeepSimulationChanges(*Engine, EKeepSimulationScope::AllActors), 2u);
	Durin::OnAssetPackagesChanged().Remove(DirtyHandle);
	EXPECT_TRUE(bRequestedStop);
	EXPECT_TRUE(Engine->IsPlaying());
	Engine->Tick(0.0f, false);
	ASSERT_EQ(History->GetQueueLength(), 3u);
	auto CheckCameras = [&](double First, double Second) {
		EXPECT_DOUBLE_EQ(AuthoredCamera->GetActorTransform().Translation.z, First);
		EXPECT_DOUBLE_EQ(OtherCamera->GetActorTransform().Translation.z, Second);
	};
	CheckCameras(12, 9);
	ASSERT_TRUE(History->Undo());
	CheckCameras(6, 0);
	ASSERT_TRUE(History->Undo());
	CheckCameras(3, 0);
	ASSERT_TRUE(History->Undo());
	CheckCameras(0, 0);
	ASSERT_TRUE(History->Redo());
	CheckCameras(3, 0);
	ASSERT_TRUE(History->Redo());
	CheckCameras(6, 0);
	ASSERT_TRUE(History->Redo());
	CheckCameras(12, 9);
	EXPECT_EQ(Engine->GetPIEWorldContext(), nullptr);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(PlayPackageKey.ResolveObjectPtr(), nullptr);
	EXPECT_EQ(Engine->GetPlayState(), Durin::EPlayState::Stopped);
	EXPECT_EQ(Engine->GetWorld(), EditorWorld);
	EXPECT_EQ(EditorWorld->GetCurrentLevel(), EditorLevel);
	EXPECT_FALSE(EditorWorld->IsCollisionDebugDrawEnabled());

	Request.StartLocation = Durin::EPlayStartLocation::EditorCamera;
	Request.CameraLocation = {11.0, 12.0, 13.0};
	Request.CameraTarget = {12.0, 12.0, 13.0};
	FIntentPawnCallbackScope CallbackScope;
	bool bSawPawnView = false;
	FIntentPawn::BeginPlayCallback = [&](FIntentPawn& Pawn) {
		auto* Player = Engine->GetPlayWorld()->GetLocalPlayerController();
		bSawPawnView = Player && Player->GetViewTarget() == &Pawn;
	};
	ASSERT_TRUE(Durin::FEditorEngineTestAccess::StartPlaySession(
		*Engine, Request, IntentGameModeClass(), &Error)) << Error;
	EXPECT_TRUE(bSawPawnView);
	auto* Controller = Engine->GetPlayWorld()->GetLocalPlayerController();
	ASSERT_NE(Controller, nullptr);
	ASSERT_NE(Controller->GetViewTarget(), nullptr);
	EXPECT_EQ(Controller->GetViewTarget()->GetFName(), Durin::FName("PIE_EditorCamera"));
	EXPECT_NE(Controller->GetViewTarget()->FindComponentByClass<Durin::DCameraComponent>(), nullptr);
	auto* Observer = Engine->GetPlayWorld()->SpawnActor<Durin::FEndPlayTestActor>();
	ASSERT_NE(Observer, nullptr);
	const auto EndHistory = Observer->History;
	Engine->RequestStopPlaySession();
	Engine->Tick(0.0f, false);
	EXPECT_EQ(EndHistory->Actor, std::vector{Durin::EEndPlayReason::EndPlayInEditor});
	EXPECT_EQ(EndHistory->Component, EndHistory->Actor);
	EXPECT_EQ(Engine->GetWorld(), EditorWorld);
	EXPECT_EQ(EditorWorld->GetCurrentLevel(), EditorLevel);
	EXPECT_EQ(EditorLevel->GetActors().size(), 3u);

	ASSERT_FALSE(Durin::FEditorEngineTestAccess::StartPlaySession(
		*Engine, Request, Durin::AActor::StaticClass(), &Error));
	EXPECT_FALSE(Error.empty());
	EXPECT_EQ(Engine->GetPlayState(), Durin::EPlayState::Stopped);
	EXPECT_EQ(Engine->GetPlayWorld(), nullptr);
	EXPECT_EQ(Engine->GetWorld(), EditorWorld);

	Durin::MarkObjectHierarchyAsGarbage(Engine);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}
