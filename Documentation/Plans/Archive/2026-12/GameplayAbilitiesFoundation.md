# Gameplay Abilities Foundation Plan

Summary: Grant local Pawn abilities, commit energy and cooldowns once, and combine timed tag effects with existing Sandbox health and respawn.

Last reviewed: 2026-12-27

Status: Archived
Completed: 2026-12-27

## Current Status

All six stages passed on macOS arm64 Debug. The tested base was
`8e3fd9eb4fd3c9491b1b10a5ec02ad0cde3b1f4a` plus this commit's implementation
and test fixtures. Only documentation and evidence changed after validation.

- MacOS-arm64-Debug-DurinEditor baseline passed GameplayTagsTests,
  GameplayActionsTests, WorldTests and SandboxGameplayTests
  (`Build/AbilityBaseline.xml`). The existing admitted input callback,
  Pawn health and GameMode restart remain the integration points.
- The final combined run passed GameplayAbilitiesTests, GameplayActionsTests,
  GameplayTagsTests, InputActionTests, WorldTests and SandboxGameplayTests
  (`Build/AbilitiesFinal.xml`). Thirteen ability cases and six new Sandbox
  cases cover grants, overlapping effects, callback retirement, unrepresentable
  timer deadlines, rollback, exact expiry, remaps and respawn. Registration
  failure coverage rejects a deadline that rounds back to current game time
  after the cooldown is installed. No timer pool exhaustion was forced.
- `FSandboxActionsTests.FocusMendAndFreshGrantsAfterRespawn` passed again
  in a fresh World (`Build/AbilitiesRepeat.xml`). The fixture checks World
  collection. A saved Interact on Q and Jump on R kept both mappings and
  selected F and G for the new actions. Explicit conflicts remain errors.
- MacOS-arm64-Debug-DurinGame built SandboxGameReceipt and EngineGameReceipt
  together (`Build/AbilitiesGame.log`). Sandbox has 32 Runtime modules and
  27 products, including the three optional gameplay libraries. Engine has
  28 Runtime modules and 23 products, excluding all three. Receipt inspection
  confirmed Runtime hosts and declared dependency edges. Configure-time
  assertions check the GameplayActions closure excludes GameplayAbilities.

The [ability contract](../../../Runtime/Gameplay/GameplayAbilities.md) and
[Sandbox controls](../../../Runtime/Gameplay/SandboxGameplay.md#abilities) describe
the implemented local slice. No interactive application smoke, authored
scenario, network or UI qualification was part of these native gates.

## Goal

In a scene-free native Sandbox World, take 40 hazard damage, activate Focus,
then cast Mend. Observe 60 → 85 health and 100 → 80 → 50 energy. An immediate
repeat cannot spend again. After Focus expires, Mend loses eligibility.
Die and respawn with a new grant set, full health and energy, no carried
effects, and the original controller, player ID, roster and score.

## UE 5.8.4 source comparison

Verified 5.8.4 in `Engine/Build/Build.version`. Paths below are relative to
`Engine/Plugins/Runtime/GameplayAbilities/Source/GameplayAbilities/`.
The right column specifies Durin policy, including deliberate reductions.

| UE source and observed behavior | Durin decision |
| --- | --- |
| `Private/AbilitySystemComponent_Abilities.cpp`, `InitAbilityActorInfo` and `ClearActorInfo` separate owner and avatar lifetime. | Keep explicit actor context. Initially the same Pawn owns and performs the ability. Resolve its current controller for each admitted use. PlayerState retains identity and score only. |
| `Public/GameplayAbilitySpec.h`, `FGameplayAbilitySpec` holds a handle, definition and per-grant state. `GiveAbility`, `ClearAbility` and `InternalTryActivateAbility` in the component implementation protect the list during mutation. | Copy immutable native definitions into component-owned grants. Address grants and individual executions separately. Invalidate a revoked grant immediately and defer unsafe storage changes. |
| `Private/Abilities/GameplayAbility.cpp`, `CanActivateAbility` checks cooldown, cost and tag requirements. `CommitAbility` runs `CommitCheck`, `CommitExecute` and commit notification. The default execution applies cooldown then cost. | Expose a read-only check and a single guarded commit. Repeat all relevant checks at commit. Publish the cost and cooldown together before observers can reenter. This stronger local guarantee is a Durin choice. |
| The same file's `CancelAbility` and `EndAbility`, plus `NotifyAbilityEnded` in the component, separate cancellation from cleanup. | One terminal transition per execution, including revocation and shutdown. An execution can end while its committed cooldown remains. |
| `Public/AttributeSet.h`, `FGameplayAttributeData` distinguishes base and current values. `CheckCost` and `ApplyCost` use gameplay effects in UE. | Start with one bounded energy pool and fixed costs. Keep health exclusively in DHealthComponent. Defer generic attribute sets, aggregators and modifier ordering. |
| `Private/AbilitySystemComponent.cpp`, `ApplyGameplayEffectSpecToSelf`, and `Private/GameplayEffect.cpp`, `ApplyGameplayEffectSpec`, `CheckDuration` and removal distinguish instant execution from active effects and expiry. | Route instant healing through Heal. Retain finite-duration tag grants by handle, with explicit removal and World-time expiry. |
| `Private/GameplayEffectComponents/TargetTagsGameplayEffectComponent.cpp` grants target tags. `Private/GameplayEffectTypes.cpp`, `FGameplayTagCountContainer::GatherTagChangeDelegates` updates counts for tags and parents. `CheckCooldown` tests matching tags. | Represent cooldown as a timed tag effect. Track independent contributors per explicit tag and let GameplayTags resolve inherited matches. Removing one source must preserve other grants. |

## Ownership and limits

- Add an opt-in `GameplayAbilities` module above Engine, GameplayTags and
  GameplayActions, with ordinary `GameplayAbilitiesTests`. Sandbox depends
  on it. Keep all three dependencies free of ability-specific entry points.
  A game using only GameplayActions must still build without abilities.
- Sandbox owns native definitions, dictionary declarations, input policy,
  tuning and death wiring. Use copies of the GameMode's finalized
  [dictionary](../../../Runtime/Gameplay/GameplayTags.md#ownership). Do not add a
  global registry or construct tag identities from unchecked input.
- Keep execution game-thread-only, local and self-targeted. Initial effects
  are instant health restoration or finite tag grants. Exclude networking,
  prediction, targeting data, animation tasks, GameplayCues, periodic damage,
  indefinite effects, stacking policies, passive regeneration and persistence.
  Do not claim full GAS compatibility.
- Leave CharacterMovement, World tick order, physics, E interaction policy,
  UI, rendering, import, Cook formats, authored maps and assets unchanged.
  Use the existing input callback and timers. Keep module registration,
  Sandbox integration and test registration under one writer per checkout.

## Runtime contract

### Grants and execution

Use separate opaque grant, execution and active-effect handles. Bind each
to the issuing component and a non-reused identity. Reject foreign, stale,
recycled and pre-respawn handles. Never retain vector element references
across callbacks. Store weak participant identities, with no global map.

Validate definitions before granting. Require a registered descendant of
`Ability`, unique per component, finite nonnegative cost, valid effect
parameters and a compatible query vocabulary. Use explicit unrestricted
eligibility or a nonempty compiled query. Empty or foreign queries cannot
grant access. No implicit tag registration. Return distinct results for
invalid grant, interrupted context, dead user, blocked tags, busy execution,
cooldown, insufficient energy, ineffective heal and successful commit.

A read-only availability check neither reserves resources nor emits events.
Begin creates one cancellable execution per grant. Commit re-resolves owner,
avatar, World, original possession pair, grant and execution, then checks
current facts, cost, cooldown and effect feasibility. A synchronous helper
runs begin, commit and end for Sandbox. The split path supports native
cancellation tests without a task scheduler.

Reject reentrant mutation during commit. Stage fallible timer registration
before publishing state. A failed registration or rejected heal leaves no
cost, tag, active handle or success event. For Mend, reserve the cost and
cooldown before calling Heal so a health observer sees consistent state.
Undo only those reservations if Heal returns zero. A positive heal is the
commit point even if a callback retires the Pawn. Never undo health or
write back into a retired component. Revalidate before subsequent delivery.
Pre-commit cancellation spends nothing. Post-commit cancellation or removal
does not refund energy or clear an independent cooldown. End exactly once.
EndPlay invalidates outstanding work without dispatching into retired actors.

### Facts, effects and time

Build a temporary eligibility snapshot from Pawn facts and currently active
effect contributions in the same dictionary. Reuse the
[interaction user facts](../../../Runtime/Gameplay/GameplayActions.md#immediate-interaction)
for Sandbox keys and derived death. A fixture may provide an empty base
snapshot. Always check health directly for a dead receiver. Never write a
temporary tag through permanent Grant, overwrite the key set or synthesize
a second death flag. Keep ability-only effects out of interaction queries.

Each active effect owns its exact tag contributions and one expiry deadline.
Two sources may grant the same tag or siblings. Remove by effect handle once,
preserving base facts and remaining contributors. Cooldowns use this same
store and hierarchical tag matching. Shared cooldown groups block other
grants even after the original ability ends. Derive remaining time from the
deadline. No parallel cooldown boolean, Actor tick or wall clock.

Use [object-bound timers](../../../Runtime/World/WorldTimers.md#object-bindings).
World advances game time before input and dispatches timers later. Treat
`now >= deadline` as expired for reads and commit even when the removal
callback is pending. Queries stay pure. A late timer removes only its own
effect and cannot clear a newer grant. Validate finite deadline arithmetic.
Cancel timers on explicit removal, death and EndPlay. Pause, scaled time,
zero scale and single step follow World semantics.

### Sandbox acceptance values

| Action | Proposed default | Cost | Cooldown | Effect |
| --- | --- | ---: | --- | --- |
| `Ability.Focus` | Q | 20 | `Cooldown.Focus`, 5 s | Grant `State.Focused` for 3 s |
| `Ability.Mend` | R | 30 | `Cooldown.Mend`, 1 s | Require Focus and missing health, restore up to 25 via DHealthComponent |

Start each Pawn at 100 of 100 energy. No automatic refill during its life.
These values are Sandbox tuning. Q and R are defaults for new profiles.
The evaluator rejects duplicate sources and has no unbound source kind.
Preserve valid existing overrides, including Interact on a proposed default.
When an old profile conflicts, try free keyboard defaults in a deterministic
Sandbox-owned order on a detached candidate. Keep existing slots fixed.
Verify the chosen bindings survive save, reset and reload according to the
[override contract](../../../Runtime/Gameplay/InputActions.md#binding-overrides).
If no candidate works, retain the previous valid mappings, report the
conflict and leave the file intact. Do not weaken evaluator validation.

Consume fresh, uncancelled starts in `OnControlIntentSubmitted` using the
[logical input contract](../../../Runtime/Gameplay/InputActions.md#cancellation-and-resumption).
Process Interact, Focus and Mend in that order, rechecking the possession
pair after each action. A lethal hazard prevents later casts in that sample.
Keep BuildControlIntent pure. Cancel unfinished executions on loss of
possession. Existing effects on a living Pawn retain their deadlines.
Compose death cleanup with the existing respawn handler in APlayerPawn.
The current OnDeath field is single-cast. Do not replace GameMode scheduling
with a competing subscription.

## Implementation Stages

### Stage 0: Establish module boundaries and native fixtures

- [x] Record revision and macOS arm64 Debug baseline for GameplayTagsTests,
  GameplayActionsTests, WorldTests and SandboxGameplayTests. Trace current
  input admission, saved overrides, health callbacks, timer order and restart.
- [x] Register the module and ordinary test target. Prove reflected component
  construction in a playing World, without Sandbox, a renderer or new assets.
  Assert the dependency direction in the target graph.
- [x] Freeze native definitions, typed handles, results, clock boundary and
  the two ability examples. Confirm a safe binding conflict path with real
  override files. Record any required scope change before taking it.

Exit with a passing fixture, concrete contracts for Stages 1 and 2 and no
change to default game behavior.

### Stage 1: Implement grants and execution lifetime

Depends on Stage 0. Own the grant and execution implementation and tests.

- [x] Initialize weak actor context and validated grants. Implement lookup,
  availability, begin, cancel, end, revoke and teardown.
- [x] Test duplicate definitions, stale and foreign handles, slot reuse,
  invalid owners, possession transfer, callbacks revoking a grant and
  teardown during delivery. Exercise begin then cancel without commit.
- [x] Verify one end per execution and no leaked active state after GC.

Exit when a replacement Pawn cannot use the prior Pawn's handles and no
cancelled execution can subsequently commit.

### Stage 2: Implement energy and timed tag contributions

Depends on Stage 0. Own resource and effect storage and separate tests.
Keep shared module files with Stage 0 until integration.

- [x] Implement bounded energy, checked spend and exact reservation release.
  Reject invalid maxima, negative or nonfinite costs and arithmetic overflow.
  Test zero cost, exact depletion and insufficient balance.
- [x] Add finite effect handles, shared cooldown tags, snapshot composition,
  remaining time, explicit removal and object-bound expiry.
- [x] Cover overlapping tags, inherited matches, preservation of base facts,
  mismatched dictionaries, timer registration failure, exact-deadline input,
  delayed dispatch, pause, step, scaling, shutdown and stale removal.

Exit when independent sources expire in either order without losing another
source's facts or changing the user's permanent inventory.

### Stage 3: Commit costs, cooldowns and health effects

Depends on Stages 1 and 2.

- [x] Join the availability and commit rules. Exercise changes to possession,
  eligibility, energy, health and shared cooldown between begin and commit.
- [x] Implement Focus and Mend semantics through native definitions. Test
  full health, overheal, death, duplicate receivers, recursive activation
  from a health callback, cancelled commits and failed effect installation.
- [x] Assert exact energy, health, live effects, event order and terminal
  result after every rejection. Destroy the receiver or end the World during
  successful delivery. Verify no duplicate spend, refund or stale access.

Exit with both abilities working without project input and no second health
or cooldown authority.

### Stage 4: Connect Sandbox actions and Pawn replacement

Depends on Stage 3. Sandbox is the first production consumer.

- [x] Extend the session vocabulary, initialize the component and grant the
  two abilities on the existing player Pawn. Wire logical inputs and verify
  saved remaps, conflicting legacy overrides, held keys, taps, missing input,
  capture, focus loss, single step and simultaneous starts.
- [x] Run the hazard → Focus → Mend scenario. Reject a second immediate cast.
  At 1 s Mend is ready while Focus remains active. At 3 s Focus is absent.
  At 5 s Focus can activate again. Verify key and switch behavior throughout.
- [x] Integrate death cleanup and existing deferred restart. Test controller
  transfer, missing start, explicit retry and shutdown. Verify fresh grants,
  energy and facts, preserved PlayerState and no replay or old timer effects.

Exit with the complete loop passing in two fresh Worlds, including collection
of references after the first World ends.

### Stage 5: Qualify runtime and delivery

Depends on Stage 4.

- [x] Run GameplayAbilitiesTests, GameplayActionsTests, GameplayTagsTests,
  InputActionTests, WorldTests and SandboxGameplayTests together on
  MacOS-arm64-Debug-DurinEditor. Retain movement, camera, collision,
  interaction and respawn regressions. Follow the [test workflow](../../../Agents/Testing.md).
- [x] Build SandboxGameReceipt and EngineGameReceipt on MacOS-arm64-Debug-DurinGame.
  Verify Sandbox declares the new dependency, all hosts are Runtime and
  Engine excludes the optional gameplay modules. Check a minimal consumer
  linking GameplayActions alone excludes GameplayAbilities. No manual staging.
- [x] Document the component contract and controls in Runtime/Gameplay.
  Record revisions, presets, selections, results and limitations here. Keep
  raw reports under ignored Build. Validate changed docs and all plans
  including archives before marking completion.

Exit when all gates have evidence and the existing Sandbox scenario still
passes without an authored level change.
