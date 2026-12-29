#include "NativeTestSupport.h"
#include "Misc/FileHelper.h"
#include "Actors/GameState.h"
#include "Actors/PlayerState.h"
#include "NativeAssetEnvironment.h"
#include "Client/GameLayerHost.h"
#include "DObject/StrongObjectPtr.h"
#include "Engine/GameEngine.h"
#include "Input/MenuGamepad.h"
#include "Rendering/MonaElementBatcher.h"
#include "Window/GenericWindow.h"
#include "Widgets/MControls.h"
#include "Actors/PlayerStart.h"
#include "Actors/CameraActor.h"
#include "Components/CameraComponent.h"
#include "Components/ShapeComponent.h"
#include "Components/StaticMeshComponent.h"
#include "DefaultGameMode.h"
#include "DefaultPlayerController.h"
#include "DObject/Class.h"
#include "DObject/ObjectLifecycle.h"
#include "Engine/Level.h"
#include "Engine/ProjectGameSettings.h"
#include "Engine/World.h"
#include "Input/GameInputState.h"
#include "Input/InputCoreTypes.h"
#include "NativeDObjectTestSupport.h"
#include "Modules/ModuleManager.h"
#include "PlayerPawn.h"
#include "Physics/PhysicsScene.h"
#include "SandboxGameplayTuning.h"
#include "Components/CharacterMovementComponent.h"

#include <gtest/gtest.h>

namespace Durin
{
	struct FGameInputStateTestAccess
	{
		static auto EnableAndFocus(FGameInputState& Input) -> void
		{
			Input.SetEnabled(true);
			Input.SetFocused(true);
		}

		static auto SetKey(FGameInputState& Input, EKey Key, bool bDown, bool bRepeat = false) -> void
		{
			Input.SetKey(Key, bDown, bRepeat);
		}

		static auto SetMousePosition(FGameInputState& Input, FVector2d Position) -> void
		{
			Input.SetMousePosition(Position);
		}

		static auto BlockKeyboard(FGameInputState& Input, bool Blocked) -> void { Input.bKeyboardBlocked = Blocked; }
		static auto LoseFocus(FGameInputState& Input) -> void { Input.SetFocused(false); }

		static auto FinishTick(FGameInputState& Input) -> void
		{
			Input.FinishGameTick();
		}
	};
}

namespace Durin::Sandbox
{
	struct FDefaultPlayerControllerTestAccess
	{
		static auto Load(ADefaultPlayerController& Controller, const std::filesystem::path& Path) -> FInputBindingResult
		{
			return Controller.LoadControlBindings(Path);
		}

		static auto Build(ADefaultPlayerController& Controller, const FGameInputState& Input) -> FPawnControlIntent
		{
			return Controller.BuildControlIntent(Controller.GetInputActions().Evaluate(Input));
		}
	};
}

namespace
{
	class FSandboxGameplayEnvironment final : public Durin::Testing::FAssetEnvironment
	{
	public:
		auto SetUp() -> void override
		{
			ASSERT_NO_FATAL_FAILURE(FAssetEnvironment::SetUp());
			auto& Modules = Durin::FModuleManager::Get();
			ASSERT_NE(Modules.LoadModule("Engine"), nullptr);
			ASSERT_NE(Modules.LoadModule("Sandbox"), nullptr);
		}

		auto TearDown() -> void override
		{
			FAssetEnvironment::TearDown();
			// Worlds are retired by the cases. Release module-owned registrations
			// while their registries are alive, before process-static destruction.
			Durin::FModuleManager::Get().UnloadModulesAtShutdown();
		}
	};

	[[maybe_unused]] auto* GSandboxGameplayEnvironment =
		testing::AddGlobalTestEnvironment(new FSandboxGameplayEnvironment);

	auto AddCollisionBox(
		Durin::DWorld& World,
		std::string_view Name,
		const Durin::FVector3& Center,
		const Durin::FVector3& HalfExtent,
		const Durin::FQuat& Rotation = Durin::FQuatConstants::Identity) -> Durin::DBoxComponent*
	{
		auto* Owner = World.SpawnActor<Durin::ACameraActor>(Durin::FName(Name));
		auto* Box = Durin::Cast<Durin::DBoxComponent>(
			Owner->AddInstanceComponent(Durin::DBoxComponent::StaticClass(), "Collision"));
		EXPECT_NE(Box, nullptr);
		EXPECT_TRUE(Box->SetBoxHalfExtent(HalfExtent));
		EXPECT_TRUE(Box->SetCollisionProfileName(Durin::CollisionProfile::WorldStatic));
		Durin::FTransform Transform;
		Transform.Translation = Center;
		Transform.Rotation = Rotation;
		Box->SetWorldTransform(Transform);
		return Box;
	}

	auto ResolveSandboxGameMode() -> Durin::DClass*
	{
		Durin::FGameSettings Settings;
		Settings.NativeModule = "Sandbox";
		Settings.GameModeClass = "Durin::Sandbox::ADefaultGameMode";
		const Durin::FNativeGameModeResolution Resolution = Durin::ResolveNativeGameMode(Settings);
		EXPECT_TRUE(Resolution.Result) << Resolution.Result.Message;
		return Resolution.GameModeClass;
	}

	auto CreateGameplayWorld(bool bAddFloor = true) -> Durin::DWorld*
	{
		auto* World = Durin::NewObject<Durin::DWorld>();
		EXPECT_TRUE(World->InitWorld());
		auto* Level = World->GetPersistentLevel();
		auto* Start = Level->SpawnActor<Durin::APlayerStart>("PlayerStart");
		EXPECT_NE(Start, nullptr);
		if (bAddFloor) AddCollisionBox(*World, "Floor", {0.0, 0.0, -0.5}, {100.0, 100.0, 0.5});
		return World;
	}

	auto BeginGameplay(Durin::DWorld& World) -> Durin::Sandbox::APlayerPawn*
	{
		EXPECT_TRUE(World.TryStartPlay(ResolveSandboxGameMode()));
		EXPECT_EQ(World.GetPlayState(), Durin::EWorldPlayState::Playing);
		auto* Controller = World.GetLocalPlayerController();
		return Controller ? Durin::Cast<Durin::Sandbox::APlayerPawn>(Controller->GetPawn()) : nullptr;
	}

	auto DestroyWorld(Durin::DWorld* World) -> void
	{
		if (World && World->HasBegunPlay()) World->EndPlay();
		Durin::MarkObjectHierarchyAsGarbage(World);
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	}

	auto SimulateForward(
		double FrameRate,
		double Seconds,
		Durin::EPhysicsSceneQueryExecutionPolicy Policy = Durin::EPhysicsSceneQueryExecutionPolicy::Production)
		-> Durin::FVector3
	{
		Durin::DWorld* World = CreateGameplayWorld();
		EXPECT_TRUE(World->GetPhysicsScene().SetQueryExecutionPolicy(Policy));
		Durin::Sandbox::APlayerPawn* Pawn = BeginGameplay(*World);
		Durin::FGameInputState Input;
		Durin::FGameInputStateTestAccess::EnableAndFocus(Input);
		Durin::FGameInputStateTestAccess::SetKey(Input, Durin::EKey::W, true);
		const int FrameCount = static_cast<int>(FrameRate * Seconds);
		for (int Frame = 0; Frame < FrameCount; ++Frame)
		{
			World->Tick({.DeltaSeconds = static_cast<float>(1.0 / FrameRate), .GameInput = &Input});
			Durin::FGameInputStateTestAccess::FinishTick(Input);
		}
		const Durin::FVector3 Location = Pawn->GetActorTransform().Translation;
		DestroyWorld(World);
		return Location;
	}

}

TEST(FSandboxGameLayerTests, GamepadEdgesRepeatAndReconnect)
{
	using namespace Durin;
	FMenuNavigation Navigation;
	FMenuGamepad Pad{0};
	EXPECT_EQ(Navigation.Poll(Pad, 0), EMenuAction::None);
	Pad.Start = true;
	EXPECT_EQ(Navigation.Poll(Pad, 0), EMenuAction::Toggle);
	EXPECT_EQ(Navigation.Poll(Pad, 1), EMenuAction::None);
	Pad.Down = true;
	EXPECT_EQ(Navigation.Poll(Pad, 0), EMenuAction::Next);
	EXPECT_EQ(Navigation.Poll(Pad, 0.39f), EMenuAction::None);
	EXPECT_EQ(Navigation.Poll(Pad, 0.02f), EMenuAction::Next);
	EXPECT_EQ(Navigation.Poll(Pad, 0.12f), EMenuAction::Next);
	Pad.Down = false;
	Pad.Confirm = true;
	EXPECT_EQ(Navigation.Poll(Pad, 0), EMenuAction::Confirm);
	EXPECT_EQ(Navigation.Poll({}, 0), EMenuAction::None);
	EXPECT_EQ(Navigation.Poll(Pad, 0), EMenuAction::None);
	Pad.Back = true;
	EXPECT_EQ(Navigation.Poll(Pad, 0), EMenuAction::Back);
}

TEST(FSandboxGameLayerTests, RetainsHudAcrossRespawnAndRestoresOnlyOwnedPauseAndCapture)
{
	using namespace Durin;
	struct FWindow final : FGenericWindow
	{
		bool bFocused = true;
		auto IsFocused() const -> bool override { return bFocused; }
	};
	auto Window = std::make_shared<FWindow>();
	TStrongObjectPtr<DGameEngine> Engine(NewObject<DGameEngine>());
	auto* World = CreateGameplayWorld();
	auto* Pawn = BeginGameplay(*World);
	ASSERT_NE(Pawn, nullptr);
	ASSERT_TRUE(Engine->SetWorld(World));
	Engine->SetGameInputWindow(Window);
	ASSERT_TRUE(Engine->RequestGameMouseCapture(Window));
	struct FHost final : FGameLayerHost
	{
		using FGameLayerHost::FGameLayerHost;
		auto Layers() const { return std::dynamic_pointer_cast<MOverlay>(Layer->Content()); }
	};
	FHost Host(*Engine.Get());
	Host.Bind(Window);
	const FVector2f Size{1280, 720};
	const auto Hud = Host.Paint(Size);
	ASSERT_TRUE(Hud && !Hud->empty());
	EXPECT_EQ(Host.Paint(Size), Hud);
#if defined(_WIN32)
	EXPECT_TRUE(std::ranges::any_of(*Hud, [](const auto& Box) { return Box.Text && !Box.Text->Mask->Pixels.empty(); }));
#endif
	FGameInputState Movement;
	FGameInputStateTestAccess::EnableAndFocus(Movement);
	FGameInputStateTestAccess::SetKey(Movement, EKey::W, true);
	for (int Frame = 0; Frame < 20; ++Frame)
	{
		World->Tick({.DeltaSeconds = 1.f / 60.f, .GameInput = &Movement});
		FGameInputStateTestAccess::FinishTick(Movement);
	}
	EXPECT_NE(Host.Paint(Size), Hud);
	ASSERT_TRUE(World->DestroyActor(Pawn));
	auto Missing = Host.Paint(Size);
	EXPECT_NE(Missing, Hud);
	ASSERT_TRUE(World->GetGameMode()->RestartPlayer(World->GetLocalPlayerController()));
	EXPECT_NE(Host.Paint(Size), Missing);

	auto Press = [&](EKey Key) { return Host.Keyboard({EMonaInput::KeyDown, {}, Key}); };
	EXPECT_FALSE(Press(EKey::Escape));
	ASSERT_TRUE(Press(EKey::F10));
	EXPECT_TRUE(Host.Keyboard({EMonaInput::KeyDown, {}, EKey::F10, 0, {}, true}));
	EXPECT_TRUE(World->IsPaused());
	EXPECT_FALSE(Engine->IsGameMouseCaptured());
	EXPECT_FALSE(Engine->GetGameInputState().IsEnabled());
	const auto Menu = Host.Paint(Size);
	ASSERT_TRUE(Menu && Menu->size() > Hud->size());
	for (const auto Extent : {Size, FVector2f{280, 120}})
	{
		const auto Frame = Host.Paint(Extent);
		const float Gap = Extent == Size ? 24.f : 6.f;
		EXPECT_EQ(Frame->front().Bounds.Min, FVector2f(Gap, Gap));
		EXPECT_EQ(Frame->front().Bounds.Max.x, Extent == Size ? 374.f : 274.f);
		const auto Shade = std::ranges::find(*Frame, 0x920e0905u, &FMonaDrawElement::Color);
		ASSERT_NE(Shade, Frame->end());
		EXPECT_EQ(Shade->Bounds.Min, FVector2f(0, 0));
		EXPECT_EQ(Shade->Bounds.Max, Extent);
		const auto Button = std::ranges::find(*Frame, 0xff605320u, &FMonaDrawElement::Color);
		ASSERT_NE(Button, Frame->end());
		EXPECT_EQ(Button->Bounds.Min.x, Extent == Size ? 460.f : Gap);
		EXPECT_EQ(Button->Bounds.Max.x, Extent.x - Button->Bounds.Min.x);
		EXPECT_LE(Button->Clip.Max.y, Extent.y - Gap);
	}
	Host.Paint(Size);
	Mona::FMonaElementBatcher Batcher;
	for (float Scale : {1.f, 1.25f, 1.5f})
	{
		const auto Cold = Batcher.AddCachedElements(Menu, Size, Size * Scale);
		const auto Packet = Batcher.AddCachedElements(Menu, Size, Size * Scale);
		EXPECT_GT(Cold.CompiledInstances, 0u);
		EXPECT_EQ(Packet.CompiledInstances, 0u);
		EXPECT_EQ(Packet.BatchData.Instances, Cold.BatchData.Instances);
		ASSERT_FALSE(Packet.BatchData.GetQuads().empty());
		EXPECT_EQ(Packet.BatchData.GetQuads().front().Position.Min, Hud->front().Bounds.Min / Size * 2.f - 1.f);
		EXPECT_EQ(Packet.BatchData.Batches.front().Scissor[0], std::round(Hud->front().Clip.Min.x * Scale));
	}
	// Interrupt a press on Resume, then switch to keyboard without firing it.
	// First full-width button after the modal shade and heading.
	const auto Resume = std::ranges::find_if(*Menu, [&](const FMonaDrawElement& Box) {
		return !Box.Text && Box.Bounds.Min.x > Size.x * 0.25f && Box.Bounds.Max.x > Size.x * 0.5f
			&& Box.Bounds.Min.y < Size.y * 0.5f;
	});
	ASSERT_NE(Resume, Menu->end());
	EXPECT_EQ(Resume->Color, 0xff605320u);
	const FVector2d Center((Resume->Bounds.Min + Resume->Bounds.Max) * 0.5f);
	Host.Pointer(EMonaInput::Move, Center);
	const auto Hovered = Host.Paint(Size);
	EXPECT_NE(Hovered, Menu);
	EXPECT_EQ(Host.Paint(Size), Hovered);
	Host.Pointer(EMonaInput::PointerLeave, {});
	EXPECT_NE(Host.Paint(Size), Hovered);
	Host.Pointer(EMonaInput::Down, Center);
	Host.Pointer(EMonaInput::CaptureLost, {});
	Host.Pointer(EMonaInput::Up, Center);
	ASSERT_TRUE(Host.IsModal());
	Host.Paint(Size);
	Press(EKey::Down);
	Press(EKey::Enter);
	Press(EKey::Escape);
	EXPECT_FALSE(World->IsPaused());
	EXPECT_TRUE(Engine->IsGameMouseCaptured());
	EXPECT_TRUE(Host.Paint(Size)->empty());

	Host.Navigate(EMenuAction::Toggle);
	Host.Navigate(EMenuAction::Next);
	Host.Navigate(EMenuAction::Confirm);
	Host.Navigate(EMenuAction::Previous);
	Host.Navigate(EMenuAction::Confirm);
	EXPECT_FALSE(Host.IsModal());
	EXPECT_FALSE(Host.Paint(Size)->empty());

	Press(EKey::F10);
	Host.Pointer(EMonaInput::Down, Center);
	Host.Pointer(EMonaInput::Up, Center);
	EXPECT_FALSE(Host.IsModal());
	EXPECT_TRUE(Engine->IsGameMouseCaptured());
	// The single-column policy belongs to the menu. Both axes wrap even
	// when another focus stop exists outside the menu boundary.
	auto Layers = Host.Layers();
	ASSERT_TRUE(Layers);
	std::vector<EMonaTextCommit> Commits;
	auto Field = std::make_shared<MEditableText>("abc", [&](const std::string&, EMonaTextCommit Reason) {
		Commits.push_back(Reason);
		return true;
	});
	ASSERT_TRUE(Layers->AddChild(Field, 3));
	for (auto Arrow : {EKey::Right, EKey::Left, EKey::Down, EKey::Up})
	{
		SCOPED_TRACE(static_cast<int>(Arrow));
		ASSERT_TRUE(Press(EKey::F10));
		ASSERT_TRUE(Host.Keyboard({EMonaInput::KeyDown, {}, EKey::Tab, 0, EKeyModFlags::Shift}));
		EXPECT_FALSE(Field->HasFocus());
		ASSERT_TRUE(Press(Arrow));
		EXPECT_FALSE(Field->HasFocus());
		ASSERT_TRUE(Press(EKey::Space));
		ASSERT_FALSE(Host.IsModal());
	}
	ASSERT_TRUE(Press(EKey::F10));
	Host.Paint(Size);
	Host.Pointer(EMonaInput::Down, {10, 10});
	Host.Pointer(EMonaInput::Up, {10, 10});
	ASSERT_TRUE(Field->HasFocus());
	Press(EKey::End);
	Press(EKey::Left);
	ASSERT_TRUE(Host.Keyboard({.Type = EMonaInput::Character, .Codepoint = 'x'}));
	EXPECT_EQ(Field->GetDraft(), "abxc");
	ASSERT_TRUE(Host.Keyboard({EMonaInput::KeyUp, {}, EKey::Escape}));
	EXPECT_EQ(Field->GetDraft(), "abxc");
	Host.Navigate(EMenuAction::Back);
	EXPECT_TRUE(Host.IsModal());
	EXPECT_FALSE(Field->IsEditingText());
	EXPECT_TRUE(Commits.empty());
	ASSERT_TRUE(Host.Keyboard({.Type = EMonaInput::Character, .Codepoint = 'Z'}));
	Host.Navigate(EMenuAction::Confirm);
	EXPECT_EQ(Commits, (std::vector{EMonaTextCommit::Accept}));
	EXPECT_TRUE(Host.IsModal());
	ASSERT_TRUE(Host.Keyboard({EMonaInput::KeyDown, {}, EKey::Escape, 0, {}, true}));
	EXPECT_TRUE(Host.IsModal());
	ASSERT_TRUE(Layers->RemoveChild(Field));
	int Selections = 0;
	auto Combo = MNew<MComboBox>(MComboBox::FArguments{}.Caption("Mode").Options({"A", "B"}).OnSelect([&](size_t) { ++Selections; }));
	Combo->SetSelection(0);
	ASSERT_TRUE(Layers->AddChild(Combo, 3, {.Vertical = EMonaAlign::Start}));
	Host.Paint(Size);
	Host.Pointer(EMonaInput::Down, {10, 10});
	Host.Pointer(EMonaInput::Up, {10, 10});
	ASSERT_TRUE(Combo->IsOpen());
	Press(EKey::Down);
	Press(EKey::Escape);
	EXPECT_FALSE(Combo->IsOpen());
	EXPECT_TRUE(Host.IsModal());
	EXPECT_EQ(Combo->GetSelection(), 0u);
	EXPECT_EQ(Selections, 0);
	Host.Navigate(EMenuAction::Confirm);
	ASSERT_TRUE(Combo->IsOpen());
	Press(EKey::Down);
	Host.Navigate(EMenuAction::Confirm);
	EXPECT_FALSE(Combo->IsOpen());
	EXPECT_EQ(Selections, 1);
	Host.Navigate(EMenuAction::Back);
	EXPECT_FALSE(Host.IsModal());
	ASSERT_TRUE(Layers->RemoveChild(Combo));
	Layers.reset();
	Engine->ReleaseGameMouseCapture();
	World->SetPaused(true);
	Press(EKey::F10);
	Window->bFocused = false;
	Host.FocusLost();
	EXPECT_FALSE(Press(EKey::Escape));
	EXPECT_TRUE(Host.IsModal());
	Window->bFocused = true;
	Host.Navigate(EMenuAction::Back);
	EXPECT_TRUE(World->IsPaused());
	EXPECT_FALSE(Engine->IsGameMouseCaptured());
	World->SetPaused(false);
	Press(EKey::F10);
	const FVector2f Small{260, 100};
	auto Clipped = Host.Paint(Small);
	Host.Pointer(EMonaInput::Wheel, {130, 50}, -1);
	EXPECT_NE(Host.Paint(Small), Clipped);
	auto* NextWorld = CreateGameplayWorld();
	ASSERT_NE(BeginGameplay(*NextWorld), nullptr);
	ASSERT_TRUE(Engine->SetWorld(NextWorld));
	EXPECT_FALSE(Host.Paint(Size));
	EXPECT_FALSE(Press(EKey::F10));
	EXPECT_FALSE(NextWorld->IsPaused());
	Host.Bind(Window);
	EXPECT_FALSE(World->IsPaused());
	EXPECT_FALSE(Host.IsModal());
	TWeakObjectPtr<DWorld> Departing(World);
	DestroyWorld(World);
	EXPECT_FALSE(Departing.IsValid());
	auto Replacement = Host.Paint(Size);
	ASSERT_TRUE(Replacement);
	EXPECT_EQ(Replacement->size(), Hud->size());
	EXPECT_NE(Replacement, Hud);
	EXPECT_TRUE(Press(EKey::F10));
	EXPECT_TRUE(Host.Keyboard({EMonaInput::KeyDown, {}, EKey::F10, 0, {}, true}));
	EXPECT_TRUE(NextWorld->IsPaused());
	Host.Detach();
	EXPECT_FALSE(Press(EKey::F10));
	EXPECT_FALSE(NextWorld->IsPaused());
	EXPECT_FALSE(Host.Paint(Size));
	Engine->ClearGameInputWindow();
	Engine->SetWorld(nullptr);
	Engine->PreExit();
	MarkObjectHierarchyAsGarbage(Engine.Get());
	Engine.Reset();
	CollectGarbage(EObjectFlags::Standalone);
}

TEST(FSandboxGameLayerTests, RebindingReleasesOldHudAndRequiresFreshMovementAfterPause)
{
	using namespace Durin;
	struct FFocusedWindow final : FGenericWindow
	{
		auto IsFocused() const -> bool override { return true; }
	};
	auto Window = std::make_shared<FFocusedWindow>();
	TStrongObjectPtr<DGameEngine> Engine(NewObject<DGameEngine>());
	Engine->SetGameInputWindow(Window);
	auto& Input = const_cast<FGameInputState&>(Engine->GetGameInputState());
	FGameLayerHost Host(*Engine.Get());
	const FVector2f Size{1280, 720};
	for (int Cycle = 0; Cycle < 3; ++Cycle)
	{
		SCOPED_TRACE(Cycle);
		auto* World = CreateGameplayWorld();
		auto* Pawn = BeginGameplay(*World);
		ASSERT_NE(Pawn, nullptr);
		ASSERT_TRUE(Engine->SetWorld(World));
		ASSERT_TRUE(Engine->RequestGameMouseCapture(Window));
		EXPECT_FALSE(Host.Keyboard({EMonaInput::KeyDown, {}, EKey::F10}));
		EXPECT_FALSE(Host.Paint(Size));
		Host.Bind(Window);
		auto Hud = Host.Paint(Size);
		ASSERT_TRUE(Hud && !Hud->empty());
		EXPECT_EQ(Host.Paint(Size), Hud);
		FGameInputStateTestAccess::SetKey(Input, EKey::W, true);
		ASSERT_TRUE(Input.IsKeyDown(EKey::W));
		ASSERT_TRUE(Host.Keyboard({EMonaInput::KeyDown, {}, EKey::F10}));
		EXPECT_TRUE(Host.Keyboard({EMonaInput::KeyDown, {}, EKey::F10, 0, {}, true}));
		ASSERT_TRUE(World->IsPaused());
		EXPECT_FALSE(Input.IsKeyDown(EKey::W));
		const auto Menu = Host.Paint(Size);
		ASSERT_TRUE(Menu && Menu->size() > Hud->size());
		Host.Navigate(EMenuAction::Confirm);
		ASSERT_FALSE(Host.IsModal());
		ASSERT_FALSE(World->IsPaused());
		ASSERT_TRUE(Engine->IsGameMouseCaptured());
		FGameInputStateTestAccess::SetKey(Input, EKey::W, true, true);
		EXPECT_FALSE(Input.IsKeyDown(EKey::W));
		auto Advance = [&] {
			World->Tick({.DeltaSeconds = 1.f / 60.f, .GameInput = &Input});
			FGameInputStateTestAccess::FinishTick(Input);
		};
		const auto Start = Pawn->GetActorTransform().Translation.x;
		Advance();
		EXPECT_DOUBLE_EQ(Pawn->GetActorTransform().Translation.x, Start);
		FGameInputStateTestAccess::SetKey(Input, EKey::W, true);
		for (int Frame = 0; Frame < 20; ++Frame) Advance();
		EXPECT_GT(Pawn->GetActorTransform().Translation.x, Start);
		auto Moving = Host.Paint(Size);
		ASSERT_TRUE(Moving && Moving->size() == Hud->size());
		std::weak_ptr<const FMonaWindowElementList> Retired = Moving;
		Mona::FMonaElementBatcher Batcher;
		const auto Pending = Batcher.AddCachedElements(Moving, Size, Size);
		Host.Detach();
		Moving.reset();
		EXPECT_TRUE(Retired.expired());
		// Submission owns geometry independently of both the logical list and the surface.
		Batcher = {};
		EXPECT_FALSE(Pending.BatchData.GetQuads().empty());
		EXPECT_FALSE(Host.Paint(Size));
		EXPECT_FALSE(Host.Keyboard({EMonaInput::KeyDown, {}, EKey::F10}));
		const auto DirectStart = Pawn->GetActorTransform().Translation.x;
		Advance();
		EXPECT_GT(Pawn->GetActorTransform().Translation.x, DirectStart);
		Engine->ReleaseGameMouseCapture();
		Engine->SetWorld(nullptr);
		TWeakObjectPtr<DWorld> Departing(World);
		DestroyWorld(World);
		EXPECT_FALSE(Departing.IsValid());
	}
	Engine->ClearGameInputWindow();
	Engine->PreExit();
	MarkObjectHierarchyAsGarbage(Engine.Get());
	Engine.Reset();
	CollectGarbage(EObjectFlags::Standalone);
}

TEST(FSandboxGameplayReflectionTests, ResolvesExactConcreteRolesAcrossTheProjectModule)
{
	Durin::DClass* GameModeClass = ResolveSandboxGameMode();
	ASSERT_NE(GameModeClass, nullptr);
	EXPECT_EQ(GameModeClass->GetQualifiedName().ToString(), "Durin::Sandbox::ADefaultGameMode");
	EXPECT_EQ(Durin::Sandbox::ADefaultPlayerController::StaticClass()->GetQualifiedName().ToString(),
		"Durin::Sandbox::ADefaultPlayerController");
	EXPECT_EQ(Durin::Sandbox::APlayerPawn::StaticClass()->GetQualifiedName().ToString(),
		"Durin::Sandbox::APlayerPawn");
	EXPECT_TRUE(Durin::Sandbox::APlayerPawn::StaticClass()->IsChildOf(Durin::ACharacter::StaticClass()));
	EXPECT_EQ(Durin::DCharacterMovementComponent::StaticClass()->GetQualifiedName().ToString(),
		"Durin::DCharacterMovementComponent");
	EXPECT_TRUE(GameModeClass->IsChildOf(Durin::AGameMode::StaticClass()));
}

TEST(FSandboxGameplayInputTests, MapsDigitalCancellationJumpEdgesAndMouseDelta)
{
	Durin::Sandbox::ADefaultPlayerController Controller(Durin::FObjectInitializer::Get());
	Durin::FGameInputState Input;
	Durin::FGameInputStateTestAccess::EnableAndFocus(Input);
	Durin::FGameInputStateTestAccess::SetKey(Input, Durin::EKey::W, true);
	Durin::FGameInputStateTestAccess::SetKey(Input, Durin::EKey::S, true);
	Durin::FGameInputStateTestAccess::SetKey(Input, Durin::EKey::D, true);
	Durin::FGameInputStateTestAccess::SetKey(Input, Durin::EKey::Space, true);
	Durin::FGameInputStateTestAccess::SetMousePosition(Input, {10.0, 20.0});
	Durin::FGameInputStateTestAccess::SetMousePosition(Input, {13.0, 15.0});
	const Durin::FPawnControlIntent Intent =
		Durin::Sandbox::FDefaultPlayerControllerTestAccess::Build(Controller, Input);
	EXPECT_DOUBLE_EQ(Intent.Move.x, 1.0);
	EXPECT_DOUBLE_EQ(Intent.Move.y, 0.0);
	EXPECT_TRUE(Intent.bJumpHeld);
	EXPECT_TRUE(Intent.bJumpPressed);
	EXPECT_FALSE(Intent.bJumpReleased);
	EXPECT_DOUBLE_EQ(Intent.Look.x, 3.0 * Durin::Sandbox::GameplayTuning::MouseIntentPerPixel);
	EXPECT_DOUBLE_EQ(Intent.Look.y, 5.0 * Durin::Sandbox::GameplayTuning::MouseIntentPerPixel);
}

TEST(FSandboxGameplayInputTests, ReboundMovementAndInteractUseActions)
{
	using namespace Durin;
	Sandbox::ADefaultPlayerController Controller(FObjectInitializer::Get());
	FGameInputState Input;
	FGameInputStateTestAccess::EnableAndFocus(Input);
	ASSERT_TRUE(Controller.GetInputActions().Rebind("Sandbox.Gameplay", "MoveForward", FInputSource::Key(EKey::Up)));
	FGameInputStateTestAccess::SetKey(Input, EKey::W, true);
	EXPECT_EQ(Sandbox::FDefaultPlayerControllerTestAccess::Build(Controller, Input).Move, FVector2d(0.0));
	FGameInputStateTestAccess::FinishTick(Input);
	FGameInputStateTestAccess::SetKey(Input, EKey::Up, true);
	FGameInputStateTestAccess::SetKey(Input, EKey::E, true);
	EXPECT_EQ(Sandbox::FDefaultPlayerControllerTestAccess::Build(Controller, Input).Move, FVector2d(0.0, 1.0));
	EXPECT_TRUE(Controller.GetInputActions().GetSnapshot().Get("Interact").bStarted);
	const auto Reserved = Controller.RebindControl("Jump", FInputSource::Key(EKey::Escape));
	EXPECT_FALSE(Reserved);
	EXPECT_EQ(Reserved.Error, EInputBindingError::ReservedSource);
	EXPECT_EQ(Reserved.Context, "Sandbox.Gameplay");
	EXPECT_EQ(Reserved.Slot, "Jump");
	const auto Conflict = Controller.RebindControl("MoveForward", FInputSource::Key(EKey::S));
	EXPECT_EQ(Conflict.Error, EInputBindingError::BindingConflict);
	EXPECT_EQ(Conflict.Slot, "MoveForward");
	EXPECT_EQ(Conflict.ConflictingSlot, "MoveBackward");
	EXPECT_EQ(Controller.RebindControl("Missing", FInputSource::Key(EKey::J)).Error, EInputBindingError::UnknownSlot);
	EXPECT_EQ(Controller.GetInputActions().GetBindingSource("Sandbox.Gameplay", "MoveForward"), FInputSource::Key(EKey::Up));
}

TEST(FSandboxGameplayInputTests, SuppressesOnlyMinorAxisMouseCrosstalk)
{
	auto BuildLook = [](const Durin::FVector2d& Delta) {
		Durin::Sandbox::ADefaultPlayerController Controller(Durin::FObjectInitializer::Get());
		Durin::FGameInputState Input;
		Durin::FGameInputStateTestAccess::EnableAndFocus(Input);
		Durin::FGameInputStateTestAccess::SetMousePosition(Input, {0.0, 0.0});
		Durin::FGameInputStateTestAccess::SetMousePosition(Input, Delta);
		return Durin::Sandbox::FDefaultPlayerControllerTestAccess::Build(Controller, Input).Look;
	};

	const double Scale = Durin::Sandbox::GameplayTuning::MouseIntentPerPixel;
	EXPECT_EQ(BuildLook({12.0, 1.0}), Durin::FVector2(12.0 * Scale, 0.0));
	EXPECT_EQ(BuildLook({1.0, 12.0}), Durin::FVector2(0.0, -12.0 * Scale));
	EXPECT_EQ(BuildLook({12.0, 2.0}), Durin::FVector2(12.0 * Scale, -2.0 * Scale));
	EXPECT_EQ(BuildLook({0.0, 1.0}), Durin::FVector2(0.0, -Scale));
}

TEST(FSandboxGameplayInputTests, HorizontalLookKeepsPitchAndCameraHeightStable)
{
	Durin::DWorld* World = CreateGameplayWorld();
	Durin::Sandbox::APlayerPawn* Pawn = BeginGameplay(*World);
	ASSERT_NE(Pawn, nullptr);
	Durin::FGameInputState Input;
	Durin::FGameInputStateTestAccess::EnableAndFocus(Input);

	World->Tick({.DeltaSeconds = 1.0f / 60.0f, .GameInput = &Input});
	Durin::FGameInputStateTestAccess::FinishTick(Input);
	const double InitialPitch = Pawn->GetPitchDegrees();
	const double InitialPawnHeight = Pawn->GetActorTransform().Translation.z;
	const double InitialCameraHeight = Pawn->GetCameraComponent()->GetWorldLocation().z;

	Durin::FGameInputStateTestAccess::SetMousePosition(Input, {0.0, 0.0});
	Durin::FGameInputStateTestAccess::SetMousePosition(Input, {12.0, 1.0});
	World->Tick({.DeltaSeconds = 1.0f / 60.0f, .GameInput = &Input});

	EXPECT_DOUBLE_EQ(Pawn->GetPitchDegrees(), InitialPitch);
	EXPECT_NEAR(Pawn->GetActorTransform().Translation.z, InitialPawnHeight, 1.0e-7);
	EXPECT_NEAR(Pawn->GetCameraComponent()->GetWorldLocation().z, InitialCameraHeight, 1.0e-7);
	DestroyWorld(World);
}

TEST(FSandboxGameplayBootstrapTests, SelectsOwnsRestartsAndTearsDownConcreteRoles)
{
	Durin::DWorld* World = CreateGameplayWorld();
	const size_t AuthoredActorCount = World->GetActors().size();
	Durin::Sandbox::APlayerPawn* Pawn = BeginGameplay(*World);
	ASSERT_NE(Pawn, nullptr);
	ASSERT_NE(World->GetLocalPlayerController(), nullptr);
	EXPECT_EQ(World->GetActors().size(), AuthoredActorCount + 5);
	auto* GameState = World->GetGameState();
	auto* PlayerState = World->GetLocalPlayerController()->GetPlayerState();
	ASSERT_NE(GameState, nullptr);
	ASSERT_NE(PlayerState, nullptr);
	EXPECT_EQ(GameState->GetClass(), Durin::AGameState::StaticClass());
	EXPECT_EQ(PlayerState->GetClass(), Durin::APlayerState::StaticClass());
	EXPECT_EQ(PlayerState->GetOwner(), World->GetLocalPlayerController());
	ASSERT_EQ(GameState->GetPlayerArray().size(), 1u);
	EXPECT_EQ(GameState->GetPlayerArray().front().Get(), PlayerState);
	EXPECT_EQ(World->GetLocalPlayerController()->GetClass(),
		Durin::Sandbox::ADefaultPlayerController::StaticClass());
	EXPECT_EQ(World->GetLocalPlayerController()->GetPawn(), Pawn);
	EXPECT_EQ(World->GetLocalPlayerController()->GetViewTarget(), Pawn);
	EXPECT_EQ(Pawn->GetMovementComponent(), Pawn->GetCharacterMovement());
	EXPECT_NE(Pawn->GetVisualComponent(), nullptr);
	EXPECT_NE(Pawn->GetCapsuleComponent(), nullptr);
	EXPECT_EQ(Pawn->GetVisualComponent()->GetCollisionEnabled(), Durin::ECollisionEnabled::NoCollision);
	ASSERT_NE(Pawn->GetCameraComponent(), nullptr);
	EXPECT_EQ(Pawn->GetRootComponent(), Pawn->GetCapsuleComponent());
	EXPECT_EQ(Pawn->GetVisualComponent()->GetAttachParent(), Pawn->GetRootComponent());
	EXPECT_EQ(Pawn->GetCameraComponent()->GetAttachParent(), Pawn->GetRootComponent());
	EXPECT_EQ(Pawn->GetRootComponent()->GetAttachChildren().size(), 2u);
	EXPECT_EQ(Pawn->FindComponentsByClass<Durin::DPawnMovementComponent>().size(), 1u);
	ASSERT_TRUE(PlayerState->SetScore(12.5));
	const auto PlayerId = PlayerState->GetPlayerId();
	ASSERT_TRUE(World->DestroyActor(Pawn));
	auto* Controller = World->GetLocalPlayerController();
	const auto Restart = World->GetGameMode()->RestartPlayer(Controller);
	ASSERT_TRUE(Restart) << Restart.error();
	auto* Replacement = Controller->GetPawn();
	ASSERT_TRUE(Replacement);
	EXPECT_NE(Replacement, Pawn);
	EXPECT_EQ(Controller->GetPlayerState(), PlayerState);
	EXPECT_EQ(PlayerState->GetPlayerId(), PlayerId);
	EXPECT_DOUBLE_EQ(PlayerState->GetScore(), 12.5);
	EXPECT_EQ(GameState->GetPlayerArray().size(), 1u);
	World->EndPlay();
	EXPECT_FALSE(Replacement->HasBegunPlay());
	EXPECT_FALSE(Replacement->GetController());
	EXPECT_FALSE(World->TryStartPlay());
	DestroyWorld(World);
}

TEST(FSandboxGameplayMovementTests, AcceleratesJumpsLandsAndAppliesBoundedLook)
{
	Durin::DWorld* World = CreateGameplayWorld();
	Durin::Sandbox::APlayerPawn* Pawn = BeginGameplay(*World);
	ASSERT_NE(Pawn, nullptr);
	Durin::FGameInputState Input;
	Durin::FGameInputStateTestAccess::EnableAndFocus(Input);
	Durin::FGameInputStateTestAccess::SetKey(Input, Durin::EKey::W, true);
	Durin::FGameInputStateTestAccess::SetKey(Input, Durin::EKey::Space, true);
	Durin::FGameInputStateTestAccess::SetMousePosition(Input, {0.0, 0.0});
	Durin::FGameInputStateTestAccess::SetMousePosition(Input, {1000.0, -1000.0});
	World->Tick({.DeltaSeconds = 1.0f / 60.0f, .GameInput = &Input});
	EXPECT_GT(Pawn->GetActorTransform().Translation.x, 0.0);
	EXPECT_GT(Pawn->GetActorTransform().Translation.z, 0.0);
	EXPECT_GT(Pawn->GetCharacterMovement()->GetVelocity().z, 0.0);
	EXPECT_DOUBLE_EQ(Pawn->GetYawDegrees(), Durin::Sandbox::GameplayTuning::LookDegreesPerIntent);
	EXPECT_DOUBLE_EQ(Pawn->GetPitchDegrees(), Durin::Sandbox::GameplayTuning::LookDegreesPerIntent);
	EXPECT_TRUE(Durin::Math::AreRotationsEquivalent(
		Pawn->GetActorTransform().Rotation,
		Durin::Math::MakeQuaternionFromAxisAngleDegrees(
			Pawn->GetYawDegrees(), Durin::FVectorConstants::Up),
		1.e-8));
	EXPECT_TRUE(Durin::Math::AreRotationsEquivalent(
		Pawn->GetCameraComponent()->GetRelativeRotation(),
		Durin::Math::MakeQuaternionFromAxisAngleDegrees(
			-Pawn->GetPitchDegrees(), Durin::FVectorConstants::Right),
		1.e-8));
	Durin::FGameInputStateTestAccess::FinishTick(Input);
	for (int Frame = 0; Frame < 120; ++Frame)
	{
		World->Tick({.DeltaSeconds = 1.0f / 60.0f, .GameInput = &Input});
		if (Frame == 22) EXPECT_NEAR(Pawn->GetActorTransform().Translation.z, 1.6, 1.e-5);
		if (Frame == 45) EXPECT_FALSE(Pawn->GetCharacterMovement()->IsGrounded());
		if (Frame == 46) EXPECT_TRUE(Pawn->GetCharacterMovement()->IsGrounded());
		Durin::FGameInputStateTestAccess::FinishTick(Input);
	}
	EXPECT_NEAR(Pawn->GetActorTransform().Translation.z, 0.0, 0.01);
	EXPECT_TRUE(Pawn->GetCharacterMovement()->IsGrounded());
	EXPECT_LE(Durin::Math::Length(Durin::FVector2(
		Pawn->GetCharacterMovement()->GetVelocity().x,
		Pawn->GetCharacterMovement()->GetVelocity().y)),
		Durin::Sandbox::GameplayTuning::MaximumHorizontalSpeed + 1.0e-9);
	DestroyWorld(World);
}

TEST(FSandboxGameplayMovementTests, FallingPawnCrossesThinTriggerInOneGameplayTick)
{
	using namespace Durin;
	auto* World = CreateGameplayWorld(false);
	auto* Trigger = AddCollisionBox(*World, "ThinTrigger", {0, 0, 3.3}, {2, 2, 0.01});
	Trigger->SetCollisionProfileName(CollisionProfile::Trigger);
	auto* Pawn = BeginGameplay(*World);
	ASSERT_TRUE(Pawn->SetActorLocation({0, 0, 4}));
	auto* Capsule = Pawn->GetCapsuleComponent();
	ASSERT_EQ(Pawn->GetRootComponent(), Capsule);
	std::string Events;
	Capsule->OnComponentBeginOverlap.AddLambda([&](auto&, auto Peer) { EXPECT_EQ(Peer.ResolveObjectPtr(), Trigger); Events += '+'; });
	Pawn->OnActorBeginOverlap.AddLambda([&](auto&, auto Peer) { EXPECT_EQ(Peer.ResolveObjectPtr(), Trigger->GetOwner()); Events += 'A'; });
	Capsule->OnComponentEndOverlap.AddLambda([&](auto&, auto Peer) { EXPECT_EQ(Peer.ResolveObjectPtr(), Trigger); Events += '-'; });
	Pawn->OnActorEndOverlap.AddLambda([&](auto&, auto Peer) { EXPECT_EQ(Peer.ResolveObjectPtr(), Trigger->GetOwner()); Events += 'a'; });
	Pawn->GetCharacterMovement()->SetVelocity({0, 0, -64});
	FGameInputState Input;
	FGameInputStateTestAccess::EnableAndFocus(Input);
	World->Tick({.DeltaSeconds = 0.05f, .GameInput = &Input});
	EXPECT_LT(Pawn->GetActorTransform().Translation.z + 2.0 * Capsule->GetCapsuleHalfHeight(), 3.29);
	EXPECT_FALSE(Pawn->IsOverlappingActor(Trigger->GetOwner()));
	EXPECT_EQ(Events, "+A-a");
	DestroyWorld(World);
}

TEST(FSandboxGameplayCollisionTests, OnlyAcceptedStepUpSegmentsCrossOverheadTrigger)
{
	using namespace Durin;
	for (const double Height : {0.4, 2.0})
	{
		SCOPED_TRACE(Height);
		auto* World = CreateGameplayWorld();
		AddCollisionBox(*World, "Ledge", {2, 0, Height * 0.5}, {0.5, 2, Height * 0.5});
		auto* Trigger = AddCollisionBox(*World, "OverheadTrigger", {2, 0, 2.435}, {2, 1, 0.002});
		Trigger->SetCollisionProfileName(CollisionProfile::Trigger);
		auto* Pawn = BeginGameplay(*World);
		std::string Events;
		Pawn->OnActorBeginOverlap.AddLambda([&](auto&, auto Peer) {
			if (Peer.ResolveObjectPtr() == Trigger->GetOwner()) Events += '+';
		});
		Pawn->OnActorEndOverlap.AddLambda([&](auto&, auto Peer) {
			if (Peer.ResolveObjectPtr() == Trigger->GetOwner()) Events += '-';
		});
		FGameInputState Input;
		FGameInputStateTestAccess::EnableAndFocus(Input);
		FGameInputStateTestAccess::SetKey(Input, EKey::W, true);
		for (int Frame = 0; Frame < 90; ++Frame)
		{
			World->Tick({.DeltaSeconds = 1.0f / 60.0f, .GameInput = &Input});
			FGameInputStateTestAccess::FinishTick(Input);
		}
		if (Height < Sandbox::GameplayTuning::MaximumStepHeight)
		{
			EXPECT_GT(Pawn->GetActorTransform().Translation.x, 3.0);
			EXPECT_EQ(Events, "+-");
		}
		else
		{
			EXPECT_LT(Pawn->GetActorTransform().Translation.x, 1.5);
			EXPECT_TRUE(Events.empty());
		}
		DestroyWorld(World);
	}
}

TEST(FSandboxGameplayMovementTests, MatchesTheFocusedFrameRateMatrix)
{
	const Durin::FVector3 ThirtyHz = SimulateForward(30.0, 2.0);
	const Durin::FVector3 SixtyHz = SimulateForward(60.0, 2.0);
	const Durin::FVector3 OneTwentyHz = SimulateForward(120.0, 2.0);
	EXPECT_NEAR(ThirtyHz.x, SixtyHz.x, 1.e-4);
	EXPECT_NEAR(SixtyHz.x, OneTwentyHz.x, 1.e-4);
	EXPECT_DOUBLE_EQ(ThirtyHz.y, 0.0);
	EXPECT_NEAR(ThirtyHz.z, 0.0, 0.01);
}

TEST(FSandboxGameplayMovementTests, ReferenceProductionAndComparePreserveTheMovementOutcome)
{
	const Durin::FVector3 Reference = SimulateForward(
		60.0, 2.0, Durin::EPhysicsSceneQueryExecutionPolicy::Reference);
	const Durin::FVector3 Production = SimulateForward(
		60.0, 2.0, Durin::EPhysicsSceneQueryExecutionPolicy::Production);
	const Durin::FVector3 Compare = SimulateForward(
		60.0, 2.0, Durin::EPhysicsSceneQueryExecutionPolicy::Compare);
	EXPECT_NEAR(Reference.x, Production.x, 1.0e-8);
	EXPECT_NEAR(Reference.y, Production.y, 1.0e-8);
	EXPECT_NEAR(Reference.z, Production.z, 1.0e-8);
	EXPECT_NEAR(Reference.x, Compare.x, 1.0e-8);
	EXPECT_NEAR(Reference.y, Compare.y, 1.0e-8);
	EXPECT_NEAR(Reference.z, Compare.z, 1.0e-8);
}

TEST(FSandboxGameplayCollisionTests, FallsWithoutCollisionAndRejectsAirborneJump)
{
	Durin::DWorld* World = CreateGameplayWorld(false);
	Durin::Sandbox::APlayerPawn* Pawn = BeginGameplay(*World);
	ASSERT_NE(Pawn, nullptr);
	Durin::FGameInputState Input;
	Durin::FGameInputStateTestAccess::EnableAndFocus(Input);
	Durin::FGameInputStateTestAccess::SetKey(Input, Durin::EKey::Space, true);
	for (int Frame = 0; Frame < 30; ++Frame)
	{
		World->Tick({.DeltaSeconds = 1.0f / 60.0f, .GameInput = &Input});
		Durin::FGameInputStateTestAccess::FinishTick(Input);
	}
	EXPECT_LT(Pawn->GetActorTransform().Translation.z, -1.0);
	EXPECT_FALSE(Pawn->GetCharacterMovement()->IsGrounded());
	EXPECT_LT(Pawn->GetCharacterMovement()->GetVelocity().z, 0.0);
	DestroyWorld(World);
}

TEST(FSandboxGameplayCollisionTests, StopsAtWallsAndLandsOnRaisedPlatforms)
{
	Durin::DWorld* World = CreateGameplayWorld();
	AddCollisionBox(*World, "Wall", {3.0, 0.0, 1.5}, {0.25, 4.0, 1.5});
	Durin::Sandbox::APlayerPawn* Pawn = BeginGameplay(*World);
	Durin::FGameInputState Input;
	Durin::FGameInputStateTestAccess::EnableAndFocus(Input);
	Durin::FGameInputStateTestAccess::SetKey(Input, Durin::EKey::W, true);
	for (int Frame = 0; Frame < 120; ++Frame)
	{
		World->Tick({.DeltaSeconds = 1.0f / 60.0f, .GameInput = &Input});
		Durin::FGameInputStateTestAccess::FinishTick(Input);
	}
	EXPECT_LT(Pawn->GetActorTransform().Translation.x, 2.37);
	DestroyWorld(World);

	World = CreateGameplayWorld(false);
	AddCollisionBox(*World, "Platform", {0.0, 0.0, 1.0}, {3.0, 3.0, 0.5});
	Pawn = BeginGameplay(*World);
	Durin::FTransform Start = Pawn->GetActorTransform();
	Start.Translation.z = 4.0;
	ASSERT_TRUE(Pawn->SetActorTransform(Start));
	Durin::FGameInputState EmptyInput;
	Durin::FGameInputStateTestAccess::EnableAndFocus(EmptyInput);
	for (int Frame = 0; Frame < 120; ++Frame)
	{
		World->Tick({.DeltaSeconds = 1.0f / 60.0f, .GameInput = &EmptyInput});
		Durin::FGameInputStateTestAccess::FinishTick(EmptyInput);
	}
	EXPECT_NEAR(Pawn->GetActorTransform().Translation.z, 1.5, 0.02);
	EXPECT_TRUE(Pawn->GetCharacterMovement()->IsGrounded());
	DestroyWorld(World);
}

TEST(FSandboxGameplayCollisionTests, TraversesWalkableRotatedBoxRamp)
{
	Durin::DWorld* World = CreateGameplayWorld();
	AddCollisionBox(*World, "Ramp", {3.0, 0.0, 0.75}, {3.0, 2.0, 0.25},
		Durin::Math::MakeQuaternionFromAxisAngleDegrees(-12.0, Durin::FVectorConstants::Right));
	Durin::Sandbox::APlayerPawn* Pawn = BeginGameplay(*World);
	Durin::FGameInputState Input;
	Durin::FGameInputStateTestAccess::EnableAndFocus(Input);
	Durin::FGameInputStateTestAccess::SetKey(Input, Durin::EKey::W, true);
	for (int Frame = 0; Frame < 90; ++Frame)
	{
		World->Tick({.DeltaSeconds = 1.0f / 60.0f, .GameInput = &Input});
		Durin::FGameInputStateTestAccess::FinishTick(Input);
	}
	EXPECT_GT(Pawn->GetActorTransform().Translation.z, 0.2);
	DestroyWorld(World);
}

TEST(FSandboxGameplayCollisionTests, RejectsCeilingsAndStepsAcrossSupportedHeight)
{
	Durin::DWorld* World = CreateGameplayWorld();
	AddCollisionBox(*World, "Ceiling", {0.0, 0.0, 3.0}, {2.0, 2.0, 0.5});
	Durin::Sandbox::APlayerPawn* Pawn = BeginGameplay(*World);
	Durin::FGameInputState Input;
	Durin::FGameInputStateTestAccess::EnableAndFocus(Input);
	Durin::FGameInputStateTestAccess::SetKey(Input, Durin::EKey::Space, true);
	double HighestZ = Pawn->GetActorTransform().Translation.z;
	for (int Frame = 0; Frame < 120; ++Frame)
	{
		World->Tick({.DeltaSeconds = 1.0f / 60.0f, .GameInput = &Input});
		Durin::FGameInputStateTestAccess::FinishTick(Input);
		HighestZ = std::max(HighestZ, Pawn->GetActorTransform().Translation.z);
	}
	EXPECT_LT(HighestZ, 0.51);
	EXPECT_TRUE(Pawn->GetCharacterMovement()->IsGrounded());
	DestroyWorld(World);

	World = CreateGameplayWorld();
	AddCollisionBox(*World, "Step", {2.0, 0.0, 0.2}, {0.5, 2.0, 0.2});
	Pawn = BeginGameplay(*World);
	Input = {};
	Durin::FGameInputStateTestAccess::EnableAndFocus(Input);
	Durin::FGameInputStateTestAccess::SetKey(Input, Durin::EKey::W, true);
	HighestZ = 0.0;
	for (int Frame = 0; Frame < 90; ++Frame)
	{
		World->Tick({.DeltaSeconds = 1.0f / 60.0f, .GameInput = &Input});
		Durin::FGameInputStateTestAccess::FinishTick(Input);
		HighestZ = std::max(HighestZ, Pawn->GetActorTransform().Translation.z);
	}
	EXPECT_GT(HighestZ, 0.25);
	EXPECT_GT(Pawn->GetActorTransform().Translation.x, 3.0);
	DestroyWorld(World);
}

TEST(FSandboxGameplayMovementTests, RejectsInvalidDeltaAndLeavesFiniteFloor)
{
	using namespace Durin;
	auto* World = CreateGameplayWorld(false);
	AddCollisionBox(*World, "Shelf", {0, 0, -0.5}, {1, 2, 0.5});
	auto* Pawn = BeginGameplay(*World);
	auto* Movement = Pawn->GetCharacterMovement();
	Movement->SetVelocity({1, 0, 0});
	const auto Start = Pawn->GetActorTransform().Translation;
	for (float Delta : {0.f, -1.f, std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN()})
	{
		Pawn->Tick(Delta);
		EXPECT_EQ(Pawn->GetActorTransform().Translation, Start);
		EXPECT_EQ(Movement->GetVelocity(), FVector3(1, 0, 0));
	}
	FGameInputState Input;
	FGameInputStateTestAccess::EnableAndFocus(Input);
	FGameInputStateTestAccess::SetKey(Input, EKey::W, true);
	for (int Frame = 0; Frame < 45; ++Frame)
	{
		World->Tick({.DeltaSeconds = 1.f / 60.f, .GameInput = &Input});
		FGameInputStateTestAccess::FinishTick(Input);
	}
	EXPECT_GT(Pawn->GetActorTransform().Translation.x, 1.5);
	EXPECT_LT(Pawn->GetActorTransform().Translation.z, 0.0);
	EXPECT_LT(Movement->GetVelocity().z, 0.0);
	DestroyWorld(World);
}

TEST(FSandboxGameplayCollisionTests, SteepTopCannotSustainGroundedMovement)
{
	using namespace Durin;
	auto* World = CreateGameplayWorld();
	AddCollisionBox(*World, "Steep", {2, 0, 0.35}, {1, 2, 0.1},
		Math::MakeQuaternionFromAxisAngleDegrees(-60.0, FVectorConstants::Right));
	auto* Pawn = BeginGameplay(*World);
	FGameInputState Input;
	FGameInputStateTestAccess::EnableAndFocus(Input);
	FGameInputStateTestAccess::SetKey(Input, EKey::W, true);
	for (int Frame = 0; Frame < 60; ++Frame)
	{
		World->Tick({.DeltaSeconds = 1.f / 60.f, .GameInput = &Input});
		FGameInputStateTestAccess::FinishTick(Input);
	}
	EXPECT_LT(Pawn->GetActorTransform().Translation.x, 2.0);
	DestroyWorld(World);
}

TEST(FSandboxGameplayMovementTests, TurntableRotatesCameraAndSubsequentYawRelativeInput)
{
	using namespace Durin;
	auto* World = CreateGameplayWorld(false);
	auto* Deck = AddCollisionBox(*World, "Turntable", {0, 0, -0.5}, {8, 8, 0.5});
	auto* Pawn = BeginGameplay(*World);
	FGameInputState Input;
	FGameInputStateTestAccess::EnableAndFocus(Input);
	FGameInputStateTestAccess::SetMousePosition(Input, {0, 0});
	World->Tick({.DeltaSeconds = 1.f / 60.f, .GameInput = &Input});
	FGameInputStateTestAccess::FinishTick(Input);
	ASSERT_EQ(Pawn->GetMovementBase(), Deck);
	Deck->SetWorldRotation(Math::MakeQuaternionFromAxisAngleDegrees(90, FVectorConstants::Up));
	FGameInputStateTestAccess::SetKey(Input, EKey::W, true);
	World->Tick({.DeltaSeconds = 1.f / 60.f, .GameInput = &Input});
	FGameInputStateTestAccess::FinishTick(Input);
	EXPECT_NEAR(Pawn->GetYawDegrees(), 90, 1.e-7);
	EXPECT_NEAR(Pawn->GetActorTransform().Translation.x, 0, 1.e-7);
	EXPECT_GT(Pawn->GetActorTransform().Translation.y, 0);
	EXPECT_LT(Pawn->GetCameraComponent()->GetWorldLocation().y, -5);
	FGameInputStateTestAccess::SetMousePosition(Input, {100, 0});
	World->Tick({.DeltaSeconds = 1.f / 60.f, .GameInput = &Input});
	EXPECT_NEAR(Pawn->GetYawDegrees(), 90 + Sandbox::GameplayTuning::LookDegreesPerIntent, 1.e-7);
	EXPECT_EQ(Pawn->GetPitchDegrees(), 0);
	DestroyWorld(World);
}

namespace
{
	using namespace Durin;
	using namespace Durin::Sandbox;

	class FSandboxActionsTests : public testing::Test
	{
	protected:
		DWorld* World = nullptr;
		ADefaultGameMode* Mode = nullptr;
		APlayerController* Controller = nullptr;
		APlayerPawn* Pawn = nullptr;
		FGameInputState Input;

		auto SetUp() -> void override
		{
			World = CreateGameplayWorld();
			Pawn = BeginGameplay(*World);
			ASSERT_TRUE(Pawn);
			Mode = Cast<ADefaultGameMode>(World->GetGameMode());
			Controller = World->GetLocalPlayerController();
			FGameInputStateTestAccess::EnableAndFocus(Input);
		}

		auto TearDown() -> void override
		{
			TWeakObjectPtr<DWorld> Weak = World;
			DestroyWorld(World);
			EXPECT_FALSE(Weak.IsValid());
		}

		auto Place(std::string_view Name, EInteractionKind Kind, double X = 2) -> DInteractionComponent*
		{
			auto* Box = AddCollisionBox(*World, Name, {X, 0, GameplayTuning::EyeHeight}, {.15,.15,.15});
			auto* Target = Cast<DInteractionComponent>(
				Box->GetOwner()->AddInstanceComponent(DInteractionComponent::StaticClass(), "Interaction"));
			Mode->ConfigureInteraction(*Target, Kind);
			return Target;
		}

		auto Frame() -> void
		{
			World->Tick({.DeltaSeconds = 1.f / 60.f, .GameInput = &Input});
			FGameInputStateTestAccess::FinishTick(Input);
		}

		auto Tap(EKey Key = EKey::E, float Delta = 1.f / 60.f) -> void
		{
			FGameInputStateTestAccess::SetKey(Input, Key, true);
			FGameInputStateTestAccess::SetKey(Input, Key, false);
			World->Tick({.DeltaSeconds = Delta, .GameInput = &Input});
			FGameInputStateTestAccess::FinishTick(Input);
		}

		auto Defeat() -> void
		{
			EXPECT_EQ(DHealthComponent::ApplyDamage(*Pawn, {100, Mode->GetTags().Find("Damage.Impact")}), 100);
		}

		auto Advance() -> void
		{
			for (int Index = 0; Index < 20; ++Index) World->Tick({.DeltaSeconds = 1.f / 60.f});
		}
	};

	TEST_F(FSandboxActionsTests, KeySwitchHazardHealingAndRestart)
	{
		auto* State = Controller->GetPlayerState();
		auto Id = State->GetPlayerId();
		ASSERT_TRUE(State->SetScore(19));
		auto* Switch = Place("Switch", EInteractionKind::Switch);
		Tap();
		EXPECT_FALSE(Switch->IsConsumed());
		auto* Key = Place("Key", EInteractionKind::BrassKey, 1);
		Tap();
		ASSERT_TRUE(Key->IsConsumed());
		ASSERT_TRUE(World->DestroyActor(Key->GetOwner()));
		Tap();
		EXPECT_TRUE(Switch->IsConsumed());
		ASSERT_TRUE(World->DestroyActor(Switch->GetOwner()));
		auto* Pickup = Place("Health", EInteractionKind::HealthPickup);
		Tap();
		EXPECT_FALSE(Pickup->IsConsumed());
		auto* Hazard = Place("Hazard", EInteractionKind::Hazard, 1);
		Tap();
		EXPECT_EQ(Pawn->GetHealthComponent()->GetHealth(), 60);
		ASSERT_TRUE(World->DestroyActor(Hazard->GetOwner()));
		Tap();
		EXPECT_TRUE(Pickup->IsConsumed());
		EXPECT_EQ(Pawn->GetHealthComponent()->GetHealth(), 85);
		ASSERT_TRUE(World->DestroyActor(Pickup->GetOwner()));
		Place("Lava", EInteractionKind::Hazard);
		Tap();
		Tap();
		FGameInputStateTestAccess::SetKey(Input, EKey::E, true);
		Frame();
		ASSERT_TRUE(Pawn->GetHealthComponent()->IsDead());
		EXPECT_TRUE(Pawn->GetInteractionUser()->GetFacts().HasTag(Mode->GetTags().Find("State.Dead")));
		EXPECT_EQ(Pawn->GetInteractionUser()->Interact(), EInteractionResult::Denied);
		TWeakObjectPtr<APlayerPawn> Old = Pawn;
		Advance();
		auto* Replacement = Cast<APlayerPawn>(Controller->GetPawn());
		ASSERT_TRUE(Replacement);
		EXPECT_NE(Replacement, Pawn);
		EXPECT_FALSE(Old.IsValid());
		Frame();
		EXPECT_EQ(Replacement->GetHealthComponent()->GetHealth(), 100);
		EXPECT_TRUE(Replacement->GetInteractionUser()->GetFacts().GetExplicitTags().empty());
		EXPECT_EQ(Controller->GetPlayerState(), State);
		EXPECT_EQ(State->GetPlayerId(), Id);
		EXPECT_EQ(State->GetScore(), 19);
		ASSERT_EQ(World->GetGameState()->GetPlayerArray().size(), 1u);
		EXPECT_EQ(World->GetGameState()->GetPlayerArray().front().Get(), State);
	}

	TEST_F(FSandboxActionsTests, OnlyFreshAdmittedStartsExecute)
	{
		auto* Hazard = Place("Hazard", EInteractionKind::Hazard);
		int Count = 0;
		Hazard->Effect = [&](auto&) { ++Count; return true; };
		FGameInputStateTestAccess::SetKey(Input, EKey::E, true);
		Frame();
		World->Tick({.DeltaSeconds = 0.01f});
		Frame();
		EXPECT_EQ(Count, 1);
		FGameInputStateTestAccess::SetKey(Input, EKey::E, false);
		Frame();
		ASSERT_TRUE(Controller->GetInputActions().Rebind("Sandbox.Gameplay", "Interact", FInputSource::Key(EKey::F)));
		Tap();
		EXPECT_EQ(Count, 1);
		Tap(EKey::F);
		EXPECT_EQ(Count, 2);
		World->SetPaused(true);
		Tap(EKey::F);
		EXPECT_EQ(Count, 2);
		World->RequestSingleStep();
		Tap(EKey::F);
		EXPECT_EQ(Count, 3);
		World->SetPaused(false);
		FGameInputStateTestAccess::BlockKeyboard(Input, true);
		Tap(EKey::F);
		FGameInputStateTestAccess::BlockKeyboard(Input, false);
		FGameInputStateTestAccess::SetKey(Input, EKey::F, true);
		FGameInputStateTestAccess::LoseFocus(Input);
		Frame();
		FGameInputStateTestAccess::EnableAndFocus(Input);
		Frame();
		EXPECT_EQ(Count, 3);
		Tap(EKey::F);
		EXPECT_EQ(Count, 4);
	}

	TEST_F(FSandboxActionsTests, MissingStartRequiresExplicitRetry)
	{
		ASSERT_TRUE(World->DestroyActor(Mode->ChoosePlayerStart(Controller)));
		Defeat();
		Advance();
		EXPECT_FALSE(Controller->GetPawn());
		ASSERT_TRUE(World->SpawnActor<APlayerStart>("Restored"));
		Advance();
		EXPECT_FALSE(Controller->GetPawn());
		ASSERT_TRUE(Mode->RestartPlayer(Controller));
		EXPECT_TRUE(Controller->GetPawn());
	}

	TEST_F(FSandboxActionsTests, TransferBeforeTimerPreservesNewPawn)
	{
		Defeat();
		auto* Other = World->SpawnActor<APlayerPawn>("Other");
		Controller->Possess(Other);
		Advance();
		EXPECT_EQ(Controller->GetPawn(), Other);
		EXPECT_TRUE(World->ContainsActor(Pawn));
	}

	TEST_F(FSandboxActionsTests, EndPlayCancelsPendingRestart)
	{
		Defeat();
		World->EndPlay();
		EXPECT_FALSE(Pawn->HasBegunPlay());
		EXPECT_FALSE(Pawn->GetController());
	}

	TEST_F(FSandboxActionsTests, FocusMendAndFreshGrantsAfterRespawn)
	{
		auto* System = Pawn->GetAbilities();
		const auto OldFocus = Pawn->GetFocusGrant();
		const auto OldMend = Pawn->GetMendGrant();
		auto* State = Controller->GetPlayerState();
		ASSERT_TRUE(State->SetScore(17));
		const auto Id = State->GetPlayerId();
		auto* Key = Place("Key", EInteractionKind::BrassKey);
		Tap();
		ASSERT_TRUE(World->DestroyActor(Key->GetOwner()));
		auto* Hazard = Place("Hazard", EInteractionKind::Hazard);
		Tap();
		EXPECT_EQ(Pawn->GetHealthComponent()->GetHealth(), 60);
		Tap(EKey::R);
		EXPECT_EQ(System->GetEnergy(), 100);
		Tap(EKey::Q);
		EXPECT_EQ(System->GetEnergy(), 80);
		EXPECT_TRUE(System->GetFacts().HasTag(Mode->GetTags().Find("Item.Key")));
		Tap(EKey::R);
		EXPECT_EQ(System->GetEnergy(), 50);
		EXPECT_EQ(Pawn->GetHealthComponent()->GetHealth(), 85);
		Tap(EKey::R);
		EXPECT_EQ(System->GetEnergy(), 50);
		ASSERT_TRUE(World->DestroyActor(Hazard->GetOwner()));
		auto* Switch = Place("Switch", EInteractionKind::Switch);
		Tap();
		EXPECT_TRUE(Switch->IsConsumed());
		auto OldEffect = System->ApplyTimedTag({Mode->GetTags().Find("State.Focused"), 10}).value();
		TWeakObjectPtr<DAbilitySystemComponent> Old = System;
		EXPECT_EQ(DHealthComponent::ApplyDamage(*Pawn, {100, Mode->GetTags().Find("Damage.Impact")}), 85);
		EXPECT_EQ(System->Remaining(OldEffect), 0);
		Advance();
		auto* NewPawn = Cast<APlayerPawn>(Controller->GetPawn());
		ASSERT_TRUE(NewPawn);
		EXPECT_FALSE(Old.IsValid());
		System = NewPawn->GetAbilities();
		EXPECT_EQ(System->Check(OldFocus), EAbilityResult::InvalidGrant);
		EXPECT_EQ(System->Check(OldMend), EAbilityResult::InvalidGrant);
		EXPECT_FALSE(System->RemoveEffect(OldEffect));
		EXPECT_EQ(System->Check(NewPawn->GetFocusGrant()), EAbilityResult::Ready);
		EXPECT_EQ(System->GetEnergy(), 100);
		EXPECT_EQ(NewPawn->GetHealthComponent()->GetHealth(), 100);
		EXPECT_TRUE(System->GetFacts().GetExplicitTags().empty());
		EXPECT_EQ(Controller->GetPlayerState(), State);
		EXPECT_EQ(State->GetPlayerId(), Id);
		EXPECT_EQ(State->GetScore(), 17);
		ASSERT_EQ(World->GetGameState()->GetPlayerArray().size(), 1u);
		EXPECT_EQ(World->GetGameState()->GetPlayerArray().front().Get(), State);
	}

	TEST_F(FSandboxActionsTests, SameSampleOrderingAndDeathSuppressLaterStarts)
	{
		Place("Hazard", EInteractionKind::Hazard);
		auto Together = [&] {
			for (auto Key : {EKey::E, EKey::Q, EKey::R})
			{
				FGameInputStateTestAccess::SetKey(Input, Key, true);
				FGameInputStateTestAccess::SetKey(Input, Key, false);
			}
			Frame();
		};
		Together();
		EXPECT_EQ(Pawn->GetHealthComponent()->GetHealth(), 85);
		EXPECT_EQ(Pawn->GetAbilities()->GetEnergy(), 50);
		World->Tick({.DeltaSeconds = 5});
		EXPECT_EQ(DHealthComponent::ApplyDamage(*Pawn, {50, Mode->GetTags().Find("Damage.Impact")}), 50);
		Together();
		EXPECT_TRUE(Pawn->GetHealthComponent()->IsDead());
		EXPECT_EQ(Pawn->GetAbilities()->GetEnergy(), 50);
	}

	TEST_F(FSandboxActionsTests, AbilityInputRespectsBlockingAndHeldSources)
	{
		auto* System = Pawn->GetAbilities();
		ASSERT_TRUE(Controller->GetInputActions().Rebind("Sandbox.Gameplay", "Focus", FInputSource::Key(EKey::J)));
		Tap(EKey::Q);
		FGameInputStateTestAccess::BlockKeyboard(Input, true);
		Tap(EKey::J);
		FGameInputStateTestAccess::BlockKeyboard(Input, false);
		FGameInputStateTestAccess::SetKey(Input, EKey::J, true);
		FGameInputStateTestAccess::LoseFocus(Input);
		Frame();
		FGameInputStateTestAccess::EnableAndFocus(Input);
		Frame();
		World->SetPaused(true);
		Tap(EKey::J);
		EXPECT_EQ(System->GetEnergy(), 100);
		World->RequestSingleStep();
		FGameInputStateTestAccess::SetKey(Input, EKey::J, true);
		Frame();
		EXPECT_EQ(System->GetEnergy(), 80);
		World->SetPaused(false);
		World->Tick({.DeltaSeconds = 5});
		Frame();
		EXPECT_EQ(System->GetEnergy(), 80);
		FGameInputStateTestAccess::SetKey(Input, EKey::J, false);
		Frame();
		Tap(EKey::J);
		EXPECT_EQ(System->GetEnergy(), 60);
	}

	TEST_F(FSandboxActionsTests, TransferCancelsCastButKeepsLivingPawnEffects)
	{
		auto* System = Pawn->GetAbilities();
		auto Pending = System->Begin(Pawn->GetFocusGrant()).value();
		auto Effect = System->ApplyTimedTag({Mode->GetTags().Find("State.Focused"), 2}).value();
		int Ends = 0;
		System->OnEnded = [&](auto, bool Cancelled) { EXPECT_TRUE(Cancelled); ++Ends; };
		Controller->Possess(World->SpawnActor<APlayerPawn>("Other"));
		Controller->Possess(Pawn);
		EXPECT_EQ(Ends, 1);
		EXPECT_EQ(System->Commit(Pending), EAbilityResult::Interrupted);
		EXPECT_EQ(System->GetEnergy(), 100);
		EXPECT_EQ(System->Remaining(Effect), 2);
	}

	TEST_F(FSandboxActionsTests, LegacyProfileKeepsExplicitKeysAndPersistsFallbacks)
	{
		auto* Player = Cast<ADefaultPlayerController>(Controller);
		auto& Actions = Player->GetInputActions();
		const auto Path = Testing::CreateTestFixtureDirectory("AbilityBindings") / "Player.bindings";
		const std::string Legacy = "DurinInputBindings 1\n\"Sandbox.Gameplay\" \"Interact\" 0 "
			+ std::to_string(static_cast<unsigned>(EKey::Q)) + "\n\"Sandbox.Gameplay\" \"Jump\" 0 "
			+ std::to_string(static_cast<unsigned>(EKey::R)) + "\n";
		auto Save = [&](const std::string& Text) {
			return FFileHelper::SaveArrayToFileAtomically(std::as_bytes(std::span(Text.data(), Text.size())), Path);
		};
		ASSERT_TRUE(Save(Legacy));
		EXPECT_FALSE(Actions.LoadOverrides(Path));
		ASSERT_TRUE(FDefaultPlayerControllerTestAccess::Load(*Player, Path));
		auto Key = [&](std::string_view Slot) { return Actions.GetBindingSource("Sandbox.Gameplay", Slot); };
		EXPECT_EQ(Key("Interact"), FInputSource::Key(EKey::Q));
		EXPECT_EQ(Key("Jump"), FInputSource::Key(EKey::R));
		EXPECT_EQ(Key("Focus"), FInputSource::Key(EKey::F));
		EXPECT_EQ(Key("Mend"), FInputSource::Key(EKey::G));
		EXPECT_EQ(FFileHelper::LoadFileToString(Path).value(), Legacy);
		ASSERT_TRUE(Actions.SaveOverrides(Path));
		Actions.ResetBindings();
		EXPECT_EQ(Key("Focus"), FInputSource::Key(EKey::Q));
		EXPECT_EQ(Key("Mend"), FInputSource::Key(EKey::R));
		ASSERT_TRUE(Actions.LoadOverrides(Path));
		EXPECT_EQ(Key("Focus"), FInputSource::Key(EKey::F));
		ASSERT_TRUE(Save(Legacy + "\"Sandbox.Gameplay\" \"Focus\" 0 " + std::to_string(static_cast<unsigned>(EKey::Q)) + "\n"));
		EXPECT_FALSE(FDefaultPlayerControllerTestAccess::Load(*Player, Path));
		EXPECT_EQ(Key("Focus"), FInputSource::Key(EKey::F));
	}

	TEST_F(FSandboxActionsTests, StartsAtExactDeadlinesUseCurrentGameTimeBeforeTimerDispatch)
	{
		auto* System = Pawn->GetAbilities();

		EXPECT_EQ(DHealthComponent::ApplyDamage(*Pawn, {80, Mode->GetTags().Find("Damage.Impact")}), 80);
		Tap(EKey::Q, 0);
		Tap(EKey::R, 0);
		Tap(EKey::R, 1);
		EXPECT_EQ(Pawn->GetHealthComponent()->GetHealth(), 70);
		EXPECT_EQ(System->GetEnergy(), 20);
		Tap(EKey::Q, 4);
		EXPECT_EQ(System->GetEnergy(), 0);
		EXPECT_TRUE(System->GetFacts().HasTag(Mode->GetTags().Find("State.Focused")));
	}

	TEST_F(FSandboxActionsTests, StackedMendAndPeriodicRecovery)
	{
		auto* System = Pawn->GetAbilities();
		const auto& Tags = Mode->GetTags();
		const auto Power = Tags.Find("Attribute.MendPower");
		const auto Bonus = Tags.Find("Effect.MendBonus");
		auto* Hazard = Place("Hazard", EInteractionKind::Hazard);
		Tap(EKey::E, 0);
		ASSERT_EQ(Pawn->GetHealthComponent()->GetHealth(), 60);
		auto Group = System->ApplyEffect(Bonus).value();
		EXPECT_EQ(System->ApplyEffect(Bonus), Group);
		ASSERT_TRUE(System->ApplyEffect(Tags.Find("Effect.EnergyRecovery")));
		EXPECT_EQ(System->ReadAttribute(Power)->Current, 35);
		EXPECT_EQ(System->GetEnergy(), 100);
		Tap(EKey::Q, 0);
		Tap(EKey::R, 0);
		Tap(EKey::R, 0);
		EXPECT_EQ(Pawn->GetHealthComponent()->GetHealth(), 95);
		EXPECT_EQ(System->GetEnergy(), 50);
		World->Tick({.DeltaSeconds = .5f});
		EXPECT_FALSE(System->ApplyEffect(Bonus));
		EXPECT_EQ(System->Remaining(Group), 1.5);
		ASSERT_TRUE(System->RemoveStack(Group));
		EXPECT_EQ(System->ReadAttribute(Power)->Current, 30);
		EXPECT_EQ(Pawn->GetHealthComponent()->GetHealth(), 95);
		World->Tick({.DeltaSeconds = .5f});
		EXPECT_EQ(System->GetEnergy(), 60);
		EXPECT_EQ(System->Check(Pawn->GetMendGrant()), EAbilityResult::Ready);
		bool Observed = false;
		Hazard->Effect = [&](auto&) {
			Observed = true;
			EXPECT_EQ(System->ReadAttribute(Power)->Current, 25);
			EXPECT_EQ(System->GetEnergy(), 60);
			return true;
		};
		Tap(EKey::E, 1);
		EXPECT_TRUE(Observed);
		EXPECT_EQ(System->GetEnergy(), 70);
		World->Tick({.DeltaSeconds = 1});
		World->Tick({.DeltaSeconds = .5f});
		EXPECT_FALSE(System->GetFacts().HasTag(Tags.Find("State.Focused")));
		EXPECT_EQ(System->GetEnergy(), 80);
		World->Tick({.DeltaSeconds = 2});
		EXPECT_EQ(System->GetEnergy(), 80);
	}

	TEST_F(FSandboxActionsTests, ReplacementRejectsRetiredModifiersAndPulses)
	{
		auto* State = Controller->GetPlayerState();
		const auto Id = State->GetPlayerId();
		ASSERT_TRUE(State->SetScore(9));
		auto* System = Pawn->GetAbilities();
		const auto& Tags = Mode->GetTags();
		const auto Power = Tags.Find("Attribute.MendPower");
		auto OldBonus = System->ApplyEffect(Tags.Find("Effect.MendBonus")).value();
		auto OldPulse = System->ApplyEffect(Tags.Find("Effect.EnergyRecovery")).value();
		TWeakObjectPtr<DAbilitySystemComponent> Old = System;
		Defeat();
		Advance();
		auto* Replacement = Cast<APlayerPawn>(Controller->GetPawn());
		ASSERT_TRUE(Replacement);
		ASSERT_NE(Replacement, Pawn);
		EXPECT_FALSE(Old.IsValid());
		System = Replacement->GetAbilities();
		EXPECT_FALSE(System->RemoveEffect(OldBonus));
		EXPECT_FALSE(System->RemoveEffect(OldPulse));
		EXPECT_EQ(Replacement->GetHealthComponent()->GetHealth(), 100);
		EXPECT_EQ(System->GetEnergy(), 100);
		EXPECT_EQ(System->ReadAttribute(Power)->Current, 25);
		Tap(EKey::Q, 0);
		for (int I = 0; I < 8; ++I) World->Tick({.DeltaSeconds = .5f});
		EXPECT_EQ(System->GetEnergy(), 80);
		EXPECT_EQ(System->ReadAttribute(Power)->Current, 25);
		EXPECT_EQ(Controller->GetPlayerState(), State);
		EXPECT_EQ(State->GetPlayerId(), Id);
		EXPECT_EQ(State->GetScore(), 9);
		ASSERT_EQ(World->GetGameState()->GetPlayerArray().size(), 1u);
		EXPECT_EQ(World->GetGameState()->GetPlayerArray().front().Get(), State);
	}
}
