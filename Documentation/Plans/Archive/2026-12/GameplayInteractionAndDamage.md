# Gameplay Interaction and Damage Plan

Summary: Use the existing Sandbox Interact action to operate nearby targets, apply tagged damage and healing, and respawn a defeated character without losing player state.

Last reviewed: 2026-12-27

Status: Archived
Completed: 2026-12-27

## Current Status

All five stages passed on macOS arm64 Debug. Baseline revision
`054c93af9bc624e40e9a03cd589e746b988b620e` includes the rebased plan.
The implementation and fixtures in this commit were tested on that base.
Subsequent status and evidence edits do not affect build inputs.

- `MacOS-arm64-Debug-DurinEditor` baseline passed GameplayTagsTests,
  WorldTests and SandboxGameplayTests (`Build/ActionsBaseline.xml`).
  Engine and Sandbox had no damage receiver or Interact consumer. World
  blocks paused input and possession changes cancel pending actions.
  The controller now admits a start edge only after successful submission.
- The same preset passed GameplayActionsTests, GameplayTagsTests, WorldTests
  and SandboxGameplayTests together (`Build/ActionsFinal.xml`). Eight new
  component cases and five Sandbox cases cover both action paths, retirement
  during notification, collection and restart. A separate run of
  `FSandboxActionsTests.KeySwitchHazardHealingAndRestart` passed in a new
  World (`Build/ActionsRepeat.xml`). The fixture checks expired World handles
  after collection. Sandbox uses 100 health and 3 units of reach.
- `MacOS-arm64-Debug-DurinGame` built SandboxGameReceipt and EngineGameReceipt
  together (`Build/ActionsGameFinal.log`). The Engine project serves as the
  minimal Game graph without Sandbox. Its 28 modules and 23 products exclude
  both optional modules. Sandbox has 31 modules and 26 products, including
  both declared libraries. All module and product hosts are Runtime.
  Configure-time closure assertions also check Engine and GameplayActions.
  No map, asset, manual deployment step or Editor dependency was added.

The [component contract](../../../Runtime/Gameplay/GameplayActions.md) and
[Sandbox controls](../../../Runtime/Gameplay/SandboxGameplay.md#interaction-and-respawn)
describe shipped behavior. Validation used native fixtures and build receipts.
Interactive Play, multiplayer and authored scenario content remain outside scope.

## Goal

In a native Sandbox scenario, press Interact to take a key, use a locked
switch, take damage from a hazard and use a health pickup. Lethal damage
retires the Pawn once. The replacement starts at full health with the same
controller, player ID and score. Exercise the loop without UI, new assets,
an authored map change or a running renderer.

## UE 5.8.4 source comparison

Verified the release in `Engine/Build/Build.version`. Paths below are relative
to the UE `Engine/` directory. The first three rows refer to
`Source/Runtime/Engine/`. The interaction references are optional UE plugins.

| Source and behavior | Durin decision |
| --- | --- |
| `Classes/Engine/DamageEvents.h` distinguishes generic and point events. `FPointDamageEvent` carries hit and direction. | Keep one amount, a damage tag, instigating controller, causing actor and optional point context. Keep target, instigator and causer distinct. |
| `Private/GameplayStatics.cpp` — `ApplyDamage`, `ApplyPointDamage` forward to the target and return the result. `Private/Actor.cpp` — `TakeDamage` dispatches specific and general notifications. | Route through one opt-in receiver. Return actual health lost. A point hit changes health once. Health, healing and death policy are Durin choices. |
| `Private/GameModeBase.cpp` — `HandleStartingNewPlayer_Implementation`, `RestartPlayer` | Reuse Durin's existing GameMode and possession lifecycle. Never create a new player admission for a replacement Pawn. |
| `Plugins/Runtime/SmartObjects/Source/SmartObjectsModule/Private/SmartObjectSubsystem.cpp` — `FindSmartObjects`, `EvaluateSelectionConditions`, `MarkSlotAsClaimed`, `MarkSlotAsFree` | Separate discovery, eligibility and execution. For instant local use, a target-local guard and a consumed flag suffice. |
| `Plugins/Runtime/GameplayInteractions/Source/GameplayInteractionsModule/Private/GameplayInteractionContext.cpp` — `Activate`, `Tick`, `Deactivate` | Validate the participants and end use on every exit. No multi-frame task, StateTree or reservation subsystem in this slice. |

## Ownership and scope

- Add an opt-in `GameplayActions` runtime module depending on Engine and
  GameplayTags. It owns reusable interaction and health components, damage
  values and their tests. Keep dependencies one-way. Engine and GameplayTags
  remain independent of project rules. Avoid new fields or virtual damage
  entry points on every Actor.
- Sandbox owns the dictionary, action policy, range, health tuning, pickup
  effects and respawn timing. Finalize one vocabulary per gameplay session
  before use. Share copies with queries and facts. A native fixture can
  supply its own dictionary. Do not create a second tag registry.
- Engine owns input sampling, collision, timers and role lifetimes. Limit
  any input extension to a protected callback on PlayerController. Keep
  interaction out of movement requests, solver substeps and World tick code.
- Leave Mona, HUD, rendering, import, asset formats, Cook, authored maps and
  platform movement unchanged. No radial damage, weapons, armor, replicated
  authority, persistent inventory, ability system or save migration.

## Selected behavior

### Interaction

Use [logical input edges](../../../Runtime/Gameplay/InputActions.md#cancellation-and-resumption).
Handle a fresh `bStarted` once after successful intent submission, even when
a tap also completes in that sample. Cancellation wins. Do not poll a stale
snapshot on ticks without input. Keep `BuildControlIntent` side-effect free.
Use the controlled Pawn's pose at admission, before that tick's movement.

Trace from a Pawn-relative eye point along its gameplay aim, independent of
camera offset and editor view overrides. Use a bounded
`DWorld::LineTraceSingleByChannel` on Visibility and ignore the owning Pawn
and its capsule. The first blocking hit decides. A wall, disabled target or
locked switch prevents selecting anything behind it. Resolve the actual hit
component and actor according to [collision ownership](../../../Runtime/Physics/Collision.md).
Only one enabled interaction endpoint may own the hit. Reject ambiguity.

Eligibility is read-only. Use an explicit unrestricted policy or a compiled
[tag query](../../../Runtime/Gameplay/GameplayTags.md#query-execution). An empty or
foreign query must never grant access. Recheck World, current possession,
live components, range, line of sight and conditions at commit. Return a
specific result for no target, denied, already used, interrupted or applied.
Prevent recursive use during callbacks. A failed effect leaves the pickup
available. Mark a successful one-shot use before notifying observers.

### Damage, healing and death

| Operation | Observable result |
| --- | --- |
| Generic or point damage | Accept a finite positive amount and a registered descendant of `Damage`. Reject missing or ambiguous receivers. Preserve the source context. |
| Point hit | Require a finite nonzero direction and a blocking hit whose primitive belongs to the damaged actor. Copy needed geometry and use weak object identities across callbacks. |
| Environmental damage | Allow an absent instigator. Reject supplied stale or foreign-World participants. |
| Health change | A single non-ticking health component owns finite positive maximum health and current health in `[0, Max]`. Report requested amount, actual delta, before and after. Clamp overkill and overheal. |
| Heal | A separate operation restores only missing health. At full health it consumes no pickup. Healing cannot revive a dead Pawn. |
| Lethal transition | Publish zero health and the dead state before callbacks. Notify health change, then death once while the receiver remains live. Reject further changes and interaction. |

Commit on the game thread. Reject reentrant health mutation during delivery.
Revalidate participants after callbacks, including destruction, unpossession
and World shutdown. The damage result remains a value after target retirement.
Derive the `State.Dead` fact from health. Keep one source of truth. Pawn-local
key and status facts reset on respawn. Score stays on PlayerState.

## Implementation Stages

### Stage 0: Establish the opt-in module and test baseline

- [x] Recheck Engine and Sandbox in `Durin.dworkspace` for existing handlers,
  action consumers, module dependencies and overrides. Trace the input sample
  through `PreparePlayerInput`, possession and pause. Record baseline revision,
  preset and results for GameplayTagsTests, WorldTests and SandboxGameplayTests.
- [x] Register GameplayActions and its ordinary native tests. Prove dependency
  direction, reflected component construction and a scene-free game World
  with primitive collision. Keep unused Game targets free of the module.
- [x] Define the Sandbox vocabulary and scenario expectations. Include
  `Item.Key.Brass`, `State.Dead`, `Damage.Environment` and
  `Damage.Impact`. Verify the locked switch requires a key and a live user.

Exit with reproducible fixture setup, an explicit initial health and reach
in Durin units, and no change to default Sandbox behavior.

### Stage 1: Implement tagged damage and health

Depends on Stage 0. Exercise the receiver without a player or input.

- [x] Add one checked path for generic and point requests plus a separate
  heal operation. Resolve an opted-in receiver and reject invalid source,
  hit, category, amount and duplicate components before mutation.
- [x] Cover zero, negative, non-finite and oversized amounts, exact lethal
  damage, overkill, repeated hits, full health and attempted revival. Verify
  event sequence, actual delta and instigator versus causer attribution.
- [x] Exercise callbacks that damage again, destroy the target or stop the
  World. Prove no double application, duplicate death or stale object use.

Exit with a point hit and generic hit each producing one health transition
and every rejected request preserving health and notification counts.

### Stage 2: Resolve and execute immediate interactions

Depends on Stage 0. The target tests can run independently of health.

- [x] Build the trace, eligibility check and guarded execution path. Use
  existing collision channels and the actual hit owner. Avoid per-frame
  actor scans, cached raw hit pointers and new target indexes.
- [x] Test exact range boundaries, self exclusion, obstruction, a locked
  foreground target, different physics source ownership and changed possession.
  Reject targets removed, disabled or moved out of reach after discovery.
- [x] Cover absent keys, inherited key matches, disabled users, dictionary
  mismatch, two users competing for a one-shot pickup, nested activation and
  a failed effect followed by a successful retry.

Exit when an interaction commits at most once and every rejection leaves
the existing gameplay facts and target availability intact.

### Stage 3: Connect Sandbox input and respawn

Depends on Stages 1 and 2. Sandbox is the first production consumer.

- [x] Wire the existing Interact binding to the admitted action sample.
  Test E, rebinding, held input, same-frame taps, pause, single-step,
  capture, focus loss, possession transfer and missing input frames.
- [x] Attach health to the existing Sandbox Character. Initialize its facts
  and query context before use. Supply native key, switch, hazard and health
  pickup behavior exercised by runtime-spawned fixtures.
- [x] Have Sandbox GameMode schedule one deferred retirement and restart
  through [object-bound World timers](../../../Runtime/World/WorldTimers.md#object-bindings).
  Cancel on EndPlay. Check World, mode, controller and defeated Pawn identity
  before retiring anything. Never replace a newly possessed Pawn.
- [x] Reuse [RestartPlayer](../../../Runtime/World/LevelSystem.md#gameplay-roles-and-player-restart).
  With no start, remain unpossessed and report failure without a retry loop.
  Restore a start and retry explicitly. Verify unchanged PlayerState, ID,
  score and roster, fresh health, cleared key and no replayed input.

Exit with the complete native scenario passing, including cancellation during
shutdown and no dependency on camera rendering or an authored test map.

### Stage 4: Qualify the gameplay loop and deployment

Depends on Stage 3.

- [x] Run GameplayActionsTests, GameplayTagsTests, WorldTests and
  SandboxGameplayTests together on macOS arm64 Debug. Retain existing
  Character movement, moving-base, controller, timer and camera assertions.
  Repeat the scenario in a fresh World and check expired references after GC.
- [x] Build the Debug Game receipt for Sandbox. Verify that GameplayActions
  and GameplayTags now appear through declared dependencies, with no Editor
  modules, new asset requirements or manually staged libraries. Use a
  minimal module-graph fixture to check that a project without this
  dependency keeps both modules out of its Game closure.
- [x] Record exact revisions, presets, selections, outcomes and remaining
  gaps. Keep raw reports under ignored `Build/`. Update Runtime/Gameplay
  and Sandbox controls, validate the plan and close only after all gates pass.
