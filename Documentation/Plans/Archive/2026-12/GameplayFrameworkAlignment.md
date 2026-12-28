# Gameplay Framework Alignment Plan

Summary: Give each gameplay World a GameState and each admitted local player a PlayerState that survives Pawn replacement, independently of Character movement.

Last reviewed: 2026-12-27

Status: Archived
Completed: 2026-12-27

## Current Status

Stages 0–3 passed, including the combined Character and moving-base run.
The [gameplay role contract](../../../Runtime/World/LevelSystem.md#gameplay-roles-and-player-restart)
describes the implemented startup, state ownership and teardown behavior.

Stage 0 evidence (macOS arm64, `MacOS-arm64-Debug-DurinEditor`, `728720176`):
`./DevTool test WorldTests SandboxGameplayTests --report Build/GameplayBaseline.xml`
passed both targets, including normal, deferred, rejected and lifecycle-only
startup. No baseline failures. Engine test modes override Login, StartPlay
and HandleStartingNewPlayer. Sandbox uses the existing startup sequence.
TryStartPlay funnels failures into EndPlay, which clears roles even before
BeginPlay. Level destruction calls OnActorDestroyed before removing membership.
The two bootstrap tests originally expected three new actors.

Stage 1 evidence (same preset, `6e1802fc4` plus this change):
`./DevTool test WorldTests SandboxGameplayTests --report Build/GameplayStage1Final.xml`
passed 291 World and 18 Sandbox cases. Five new tests cover admission,
ordered removal and reentry, pending destruction, cross-World isolation,
finite scores, collection and shutdown. Admission exposes the PlayerState's
generation-checked `FObjectKey` as its local ID. Removal hides it and
readmission of the same actor restores the same identity. No serialized
links, extra ID allocator or default state creation were added.

The only shared file with Character at `95afe9828` was the WorldTests source
list. A three-way file merge against `dcc508e0e` retained both registrations
without conflict. Stage 3 subsequently verified the integrated sources.

Stage 2 evidence (`7e92d4e95` plus this change, same macOS Debug preset):
WorldTests (291), SandboxGameplayTests (18) and AssetPackageTests (272)
passed in `Build/GameplayStage2Final.xml`. Startup publishes state before
Login, registers the local player before the starting hook and cleans up
interrupted admission. Default, deferred and lifecycle-only starts add five,
four and zero actors respectively. Per user direction, work proceeds on
the current checkout independently of the Character branch.

The full ViewportTests run was stopped in the unrelated play-window case
during GLFW/AppKit initialization. The affected offscreen case
`FViewportSelectionTests.PrefersViewportClientThenPlayerViewAndFallsBackToPawnEyes`
passed independently in `Build/GameplayPlayerView.xml`.

Stage 3 evidence (`7c3350429` plus these tests, same macOS Debug preset):
`./DevTool test WorldTests SandboxGameplayTests --report Build/GameplayStage3.xml`
passed 294 and 18 cases. State, ID, score and roster survive failed restart,
retry and possession transfer. Tests also cover early stop, repeated shutdown,
direct destruction, collection and a fresh World. The full ViewportTests
retry with desktop access passed 273 cases. Five opt-in UI report cases
skipped (`Build/GameplayViewportFinal.xml`). No production inputs changed
after the passing AssetPackageTests run.

Final combined validation at `c799d192f` on `MacOS-arm64-Debug-DurinEditor`:
`./DevTool test WorldTests SandboxGameplayTests --report Build/GameplayRebaseCombined.xml`
passed 347 World and 21 Sandbox cases. The WorldTests source list and build
log include both GameplayStateTests and CharacterMovementTests. Coverage
includes platform carry, detachment, shuttle reversal and turntable input.
The rebase retained shared gameplay test helpers and both state headers.

## Goal

Keep rules in `AGameMode`, expose World-wide player membership through
`AGameState` and keep local identity and score in `APlayerState`. A game can
destroy a Pawn, defer a replacement, fail a restart and retry without losing
player state. A new World starts fresh. No Character, rendering, player input
or asset dependency is required to exercise the framework.

## UE 5.8.4 comparison

Source paths are relative to `Engine/Source/Runtime/Engine/Private/`.

| UE behavior | Durin decision |
| --- | --- |
| `GameModeBase.cpp` selects classes, spawns GameState in `PreInitializeComponents` and calls `InitGameState`. | Extend the existing GameMode with class selection and initialization. Publish the World state before Login. Avoid another GameMode base class. |
| `Controller.cpp` implements `InitPlayerState` and `CleanupPlayerState`. `PlayerController.cpp` initializes state during actor setup. | Admit state only for the controller accepted by World login. Manually spawned controllers and AI candidates receive none automatically. |
| `GameStateBase.cpp` and `PlayerState.cpp` maintain player membership across initialization and destruction. | Use one explicit registration path with idempotent removal and weak references. No World scans or per-frame reconciliation. |
| `GameModeBase.cpp` runs post-login work before starting the player. `GameStateBase.cpp` forwards BeginPlay. | Provide ready state before the existing starting-player hook. Keep Durin's single World BeginPlay gate, including deferred starts. |
| `GameInstance.cpp` distinguishes standalone and PIE initialization, local players and shutdown. | Defer cross-World ownership to a separate session change coordinated with Runtime Startup. Do not keep Actors alive across Worlds. |

## Parallel ownership

Use separate worktrees and build trees. Recheck actual changes before
integration. No implementation stage depends on a movement mode or solver.

| Workstream | Owned surface |
| --- | --- |
| Framework | New GameState and PlayerState actors, GameMode policy, PlayerController state access only, World login and teardown, new `Private/World/GameplayStateTests.cpp`. |
| Character and moving platforms | Pawn, Character, movement components, tick ordering, collision, movement fixtures, Sandbox gameplay and maps. Preserve their test support and movement assertions. |
| Joint integration | Coordinate the WorldTests source list once. Apply the two bootstrap assertion changes with default state creation. Merge World startup hunks without replacing tick changes. Update only the gameplay roles section of the World contract. |

Keep UI, camera, input mappings, import, Cook, rendering and startup host
code untouched. If shared files are still changing, continue isolated state
work and integrate against their committed revision. No changes to the
Character plan or its acceptance criteria are required.

## Implementation Stages

### Stage 0: Pin lifecycle and integration boundaries

- [x] Recheck both tips and working trees. Trace `TryStartPlay`, `SetGameMode`,
  `SpawnPlayActor`, deferred BeginPlay, removal and EndPlay. Search Engine
  and Sandbox sources and tests for role counts, overrides and consumers.
- [x] Establish macOS baselines for `WorldTests` and `SandboxGameplayTests`.
  Record revision, preset and known failures. Identify the owner of the
  shared test registration and reserve separate test files.

Exit with a reproducible comparison for normal, deferred, failed and
lifecycle-only startup. Work can start before Character integration.

### Stage 1: Define state actors and membership independently

Depends on Stage 0. Leave default World startup unchanged in this stage.

- [x] Add reflected, non-ticking runtime actors owned by the persistent
  Level. Keep transient links out of authored data. Use one ordered,
  read-only roster with checked add/remove operations. Reject invalid,
  foreign-World and duplicate membership without partial changes.
- [x] Give PlayerState a stable World-local ID assigned on admission and
  a finite score initialized to zero. Limit mutation to gameplay operations.
  Keep health, movement and inventory out of the framework.
- [x] Exercise the actors in primitive-free native Worlds. Prove membership
  order, removal, destruction, GC safety and isolation between simultaneous
  Worlds. Register the new tests in WorldTests alongside the movement tests.

Exit with passing independent tests and unchanged existing actor counts.

### Stage 2: Integrate admission and teardown atomically

Depends on Stage 1. Update the current checkout’s bootstrap tests with the new defaults.

- [x] Validate GameMode-selected classes. Create and initialize GameState
  before Login. Validate the returned controller, bind the local controller,
  create and register its PlayerState, then invoke
  `HandleStartingNewPlayer`. Expose checked World and PlayerController
  accessors. Keep `TryStartPlay(nullptr)` free of gameplay roles.
- [x] Revalidate World, mode and role membership after overridable calls.
  Route invalid classes, failed Login, failed admission, early stop and
  starting-player failure through existing startup failure cleanup. Remove
  partial registrations even if BeginPlay never ran.
- [x] Detach on controller removal, direct state destruction and World stop.
  Retire the controller's state on logout. Invalidate the roster and links
  on GameState removal. Avoid recursive destruction during shutdown and
  double removal across EndPlay and destruction. No implicit respawn.
- [x] Update `FNativeGameplayBootstrapTests.UsesFirstStablePlayerStartAndEndsRolesBeforeWorldCleanup`
  and `FSandboxGameplayBootstrapTests.SelectsOwnsRestartsAndTearsDownConcreteRoles`
  in this change. Assert exactly five added roles by identity and type for
  default startup, four before deferred Pawn spawn and zero for lifecycle
  only. Preserve authored actors, camera and component checks.

Exit when each state is visible at the promised callback boundary, the
existing BeginPlay order holds and failure leaves no accessible stale roles.

### Stage 3: Verify player continuity and combined gameplay

Depends on Stage 2. Use an ordinary Pawn for framework tests and the
integrated Sandbox Character for the final regression.

- [x] Set score, destroy the Pawn, force a failed restart, retry and
  transfer possession. Check identical PlayerState, ID, score and roster
  cardinality through each step. Restart with an existing Pawn remains a
  no-op. A secondary unregistered controller never inherits local state.
- [x] Test delayed start, stop before BeginPlay, direct actor destruction
  in callbacks, repeated teardown and fresh World creation. Prove old
  references expire and no score or roster leaks into the next session.
- [x] On the combined revision run WorldTests and SandboxGameplayTests,
  including Character movement and moving-base coverage. Check the final
  source list contains both suites. Record revision, preset and results.
- [x] Document role access, ownership, callback ordering, failure and
  respawn in the World contract.
- [x] Validate the completed plan after the combined run.

## Follow-up boundaries

Coordinate GameInstance and LocalPlayer with
[Runtime Startup and Scene Activation](../../RuntimeStartupAndSceneActivation.md)
once travel commit, cancellation and PIE isolation are stable. Define what
passes between Worlds as explicit values. Match phases, AIController,
SaveGame, split-screen, networking and replication each require a concrete
consumer and separate acceptance criteria. None blocks this local slice.
