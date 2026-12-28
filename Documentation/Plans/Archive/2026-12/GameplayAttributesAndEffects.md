# Gameplay Attributes and Effects Plan

Summary: Generalize Pawn energy and timed effects, scale Mend through a temporary attribute modifier, and verify periodic recovery and bounded stacking.

Last reviewed: 2026-12-27

Status: Archived
Completed: 2026-12-27

## Current Status

All six stages passed on macOS arm64 Debug. Tested revision
`3a378433c2881a526430b6ba4b63abc8b50a2873` plus the runtime and fixtures
in this commit. Only documentation and validation evidence changed afterwards.

- MacOS-arm64-Debug-DurinEditor baseline passed GameplayAbilitiesTests,
  GameplayActionsTests, GameplayTagsTests and SandboxGameplayTests
  (`Build/AttributesBaseline.xml`). The workspace search located the native
  component, its tests and the Sandbox Pawn as schema consumers. No other
  project or alternate gameplay balance needed migration.
- The final combined run passed GameplayAbilitiesTests, GameplayActionsTests,
  GameplayTagsTests, InputActionTests, WorldTests and SandboxGameplayTests
  (`Build/AttributesValidated.xml`). Eleven new attribute and ability cases
  cover arithmetic, rollback, overlapping expiry, periodic scheduling,
  reapplication, exception safety and retirement. A narrow test accessor
  passed a rejected World timer registration to the same stack refresh
  operation and verified the previous count and expiry survived.
- The two new Sandbox cases, `FSandboxActionsTests.StackedMendAndPeriodicRecovery`
  and `FSandboxActionsTests.ReplacementRejectsRetiredModifiersAndPulses`,
  passed again with case isolation (`Build/AttributesRepeat.xml`). The
  first measured 35 healing, 60 energy at the two-second input boundary,
  70 after dispatch and 80 after three pulses. The replacement retained its
  own 80 energy after spending and crossing every old deadline.
- MacOS-arm64-Debug-DurinGame built SandboxGameReceipt and EngineGameReceipt
  together (`Build/AttributesReceipts.log`). Receipt inspection confirmed
  Runtime-only hosts, 32 Sandbox modules and 27 products, 28 Engine modules
  and 23 products. Only Sandbox includes the three optional gameplay
  libraries. No new module, asset or manual deployment step was required.

See the [attribute contract](../../../Runtime/Gameplay/GameplayAbilities.md#attributes-and-modifiers)
and [Sandbox tuning](../../../Runtime/Gameplay/SandboxGameplay.md#abilities).
The scenario uses explicit native effect application. No map, HUD, interactive
application or multiplayer qualification was part of these gates.

## Goal

Keep normal Focus and Mend behavior intact. In a separate native Sandbox
fixture, apply two stacks of a temporary healing bonus and one periodic
energy recovery effect. Confirm that removing a bonus restores the original
healing amount without undoing health already restored. Defeat and replace
the Pawn while effects are pending. No old handle, pulse or modifier may
reach the replacement.

## UE 5.8.4 source comparison

Verified 5.8.4 in `Engine/Build/Build.version`. Paths below are relative to
`Engine/Plugins/Runtime/GameplayAbilities/Source/GameplayAbilities/`.
The right column defines the selected Durin subset.

| UE source and observed behavior | Durin decision |
| --- | --- |
| `Public/AttributeSet.h` defines FGameplayAttributeData base and current values. UAttributeSet separates base/current change hooks from gameplay effect execution hooks. | Declare bounded native attributes once per component. Use pure validation before mutation and value notifications after publication. Keep health under its existing owner. |
| `Private/GameplayEffect.cpp`, SetAttributeBaseValue, OnAttributeAggregatorDirty and InternalExecuteMod distinguish base writes, reevaluation and executed modifications. | Instant and periodic resource changes write base. A duration modifier contributes only to current value. Recompute from base and live contributions after removal. |
| `Private/GameplayEffectAggregator.cpp`, FAggregatorModChannel::EvaluateWithBase and SumMods evaluate qualifying overrides first, then additive, biased multiplication and division, compound multiplication and final addition. | Start with one channel, additive and bias-one multiplicative modifiers. Specify their order and rejection rules. Defer override priority, division, compound multiplication and final addition. |
| `Private/GameplayEffectTypes.cpp`, ComputeStackedModifierMagnitude, and `Private/GameplayEffect.cpp`, FGameplayEffectSpec::GetModifierMagnitude, account for operation bias when scaling stacks. | Scale an additive magnitude by count and a factor's deviation from one by count. Keep one contribution per stack group. |
| `Public/GameplayEffect.h` separates definition, application spec and active state. `Private/AbilitySystemComponent.cpp`, ApplyGameplayEffectSpecToSelf, distinguishes instant execution and retained effects. | Validate immutable definitions, copy application values, and allocate a component-bound active handle only for retained state. Keep existing grant and execution identities separate. |
| `Private/GameplayEffect.cpp`, FindStackableActiveGameplayEffect and ApplyGameplayEffectSpec, distinguish aggregation by target or source, limits, overflow, duration refresh and period reset. | Support independent instances and one finite target-local stack group per registered definition. Refresh accepted stacks, preserve pulse cadence and reject overflow without refreshing. |
| The same file's InternalExecutePeriodicGameplayEffect executes the spec again. CheckDuration can execute a due final period and recheck removal afterwards. | Use Durin World timers. Effects are live on a half-open interval. A pulse at the exact expiry boundary is suppressed. Re-resolve after every callback. |

## Ownership and migration

- Extend `GameplayAbilities`. Keep numeric evaluation independent of World,
  timers and project rules. The existing component owns the attribute values,
  active records, handles and notification boundary. Keep the
  [ability lifecycle](../../../Runtime/Gameplay/GameplayAbilities.md) intact.
- Sandbox declares the session vocabulary, attribute ranges, effect definitions
  and tuning. Reuse the finalized [tag dictionary](../../../Runtime/Gameplay/GameplayTags.md).
  No global effect registry, second tag manager or string-based dispatch.
- GameplayActions alone owns health, maximum health, damage attribution,
  healing and terminal death. Route Mend through
  [DHealthComponent::Heal](../../../Runtime/Gameplay/GameplayActions.md#damage-and-healing).
  Do not mirror health into an attribute or change the damage path.
- Preserve GetEnergy as a read of the resource attribute. Keep ApplyTimedTag,
  RemoveEffect, Remaining and GetFacts on the same active store. Migrate
  FAbilityDefinition and its native callers together. Retire the old energy
  field and tag-only storage when the replacement owns their behavior.
- Keep the change local, self-targeted and game-thread-only. Leave Engine
  scheduling, GameplayTags internals, input, CharacterMovement, UI, rendering,
  import, Cook and authored maps alone. No networking, persistence, effect
  assets, arbitrary execution code, source-based stacks, aura targets,
  dependency graphs, inhibition or permanent passive regeneration.

## Selected behavior

### Attributes and arithmetic

Use canonical registered descendants of `Attribute` for identity. An attribute
declares a kind, finite bounds and initial base. Validate the complete schema
before publication. Reject duplicate or unknown identities, inverted ranges,
nonfinite values and out-of-range initial state. Read-only lookups distinguish
missing attributes from zero. Keep explicit registration per session.

| Sandbox attribute | Initial base and bounds | Permitted operations |
| --- | --- | --- |
| `Attribute.Energy` | 100 in [0, 100] | Exact spend, bounded instant or periodic additive changes. Current equals base. |
| `Attribute.MendPower` | 25 in [0, 100] | Persistent base changes and temporary numeric modifiers. Mend samples current at commit. |

Only parameter attributes accept duration modifiers. For each parameter,
evaluate in stable application and modifier declaration order, using doubles.
Sum all additive contributions first, then apply the combined factor and
clamp once to the declared range.

```text
added  = sum(stackCount * additiveMagnitude)
factor = 1 + sum(stackCount * (multiplier - 1))
current = clamp((base + added) * factor, min, max)
```

Two factors of 1.2 produce 1.4. A base of 25 with two +5 stacks and one
1.2 factor evaluates to 42. Reject nonfinite intermediates before clamping.
For this first subset accept nonnegative temporary additions and factors
at least one. Removing any subset must leave a representable value. Validate
base changes against live contributions. Keep resource drains distinct from
costs. A drain clamps at the lower bound, while an unaffordable cost fails
without spending. Reject a positive spend that rounds to no change.

Read current values from the base and live effects. A cache, if justified,
must observe expiry before input and invalidate on base and stack changes.
Never subtract the old effective bonus from a clamped value to undo it.

### Application and commit

Use a validated native effect definition with a registered `Effect.*`
identity for stackable definitions. Reject conflicting redeclarations.
Keep definition identity independent of granted tags. Capture immutable
operation, target attribute, magnitude, duration, period, limit and tag data
in the application. Validate all referenced attributes and tags up front.

| Effect kind | Mutation and lifetime |
| --- | --- |
| Instant | One bounded base delta or a call to the health receiver. Return requested and actual change. No active handle or timer. |
| Duration | Optional timed facts and a list of parameter modifiers. At least one contribution is required. Remove all contributions together. |
| Periodic | One additive resource delta per eligible pulse. Retain its schedule and optional facts. Past pulses survive removal. |

Keep cooldowns and Focus as independent duration effects. Preserve existing
shared cooldown checks and the separation between temporary and permanent
facts. Reject attempts to grant derived death state. No effect may contribute
both a standing modifier and a periodic execution of that same magnitude.

Availability is pure. Re-resolve the original possession pair, live receiver,
grant, requirements, effective magnitude, energy and cooldown at commit.
A zero Mend magnitude or full health cannot consume energy. Stage fallible
timer registrations and numeric changes before exposing them. A failed
second timer must release the first. Preserve the existing reservation visible
to health observers. If Heal returns zero restore the exact prior energy and
remove only this execution's cooldown. A positive heal is final even if its
observer retires the Pawn. No refund on later cancellation.

Publish value events with attribute identity, old and new base/current values,
actual delta, reason and optional effect identity. Suppress unchanged values
and provisional events on rollback. Publish health, committed attribute
changes, ability commit and end in that order for successful Mend while live.
Separate stack-count changes from tag presence changes. Reads during delivery
see fully published state. Reject recursive numeric mutation, allow lifecycle
teardown, and copy event values before callbacks. Recheck weak identities
before continuing. No borrowed storage or raw Actor pointers across delivery.

### Stacks and scheduling

- Independent applications get distinct handles. A target aggregate uses
  the definition identity within one component. An accepted reapplication
  increments by one, preserves its handle, refreshes expiry from now and
  keeps the original pulse cadence. At cap reject with no changes to time,
  count, events or tags. Partial removal keeps both deadlines. Final removal
  and natural expiry remove the whole remaining group exactly once.
- Preserve an old group on failed refresh. Register replacement timers before
  retiring old ones. Guard callbacks by active identity and schedule revision.
  A reapplication at or after expiry starts a new group. A stale timer cannot
  clear the new state. Multiple contributors to one tag and its parents must
  survive independent removal.
- Use [World game time](../../../Runtime/World/WorldTimers.md#api-and-scheduling).
  Require finite positive duration and a representable future deadline.
  Periodic effects require a finite positive period shorter than duration.
  First pulse occurs after one period. Apply the current count once per due
  dispatch. Coalesce missed periods on the original cadence. Skip overdue
  work once expired. No pulse at application or at the expiry boundary.
- World advances time before input and dispatches timers after gameplay.
  Reads and commits exclude expired modifiers and facts immediately. Energy
  from a due pulse becomes spendable only after the pulse actually executes.
  Coalesce simultaneous expirations into a single effective change per
  attribute. Keep a last-published snapshot for notification comparison if
  needed. Pure reads never dispatch or mutate state.
- Pause, single step, zero scale and time scaling follow World rules.
  Possession transfer cancels pending casts and leaves effects on a living
  Pawn. Death, Shutdown and EndPlay invalidate handles and cancel all pending
  schedules. The existing GameMode remains responsible for deferred restart.

## Native acceptance scenario

Keep the default map, bindings and unmodified ability tuning. Supply optional
effects through a native fixture using Sandbox's dictionary. Use exact
game-time samples and explicit input edges.

| Game time | Action | Expected observation |
| --- | --- | --- |
| 0 s | Take 40 damage. Apply two +5 MendPower stacks with a 2 s duration and cap two. Start +10 Energy every 1 s for 3.5 s. | Health 60, power 35, energy 100. No immediate pulse. |
| 0 s | Activate Focus then Mend. Try Mend again. | Health 95, energy 50. Repeat rejected. |
| 0.5 s | Try a third stack, then remove one stack. | Cap rejection keeps the 2 s deadline. Power becomes 30 after removal. Health remains 95. |
| 1 s | Observe after timer dispatch. | Energy 60. Mend cooldown has ended. |
| 2 s | Read before and after timer dispatch. | Power already 25 before dispatch. Energy changes from 60 to 70 at dispatch. |
| 3.5 s | After admitting the 3 s pulse, expire recovery. | Energy 80, no further recovery. Focus has ended. |
| Fresh run | Defeat the Pawn with both effects active and advance past all old deadlines. | New Pawn has 100 health, 100 energy and 25 power. Spend on it to prove old pulses cannot refill it. Preserve controller, ID, roster and score. |

## Implementation Stages

### Stage 0: Freeze ownership and baseline behavior

- [x] Record revision and MacOS-arm64-Debug-DurinEditor baseline for
  GameplayAbilitiesTests, GameplayActionsTests, GameplayTagsTests and
  SandboxGameplayTests. Inspect all ability definitions and energy, health
  and effect consumers across both workspace projects.
- [x] Fix value types, schema validation, effect identity, failure results,
  clock boundaries and golden examples. Assign shared component declarations
  and test registration to a single writer. Keep fixtures in the existing
  ordinary test target.

Exit with reproducible baseline results and shared contracts for Stages 1
and 2. Keep concurrent work in separate worktrees.

### Stage 1: Implement bounded attributes and aggregation

Depends on Stage 0. Own pure numeric evaluation and its tests.

- [x] Implement resource and parameter schemas, validated reads, exact spends,
  bounded base deltas and stable evaluation of the supported modifier kinds.
- [x] Cover invalid identity, duplicate registration, zero, negative and
  nonfinite inputs, precision loss, overflow, clamping and no-op changes.
- [x] Verify the 42-point example, multiple biased factors, base changes
  under a modifier and removal in both orders after saturation.

Exit with deterministic tests independent of a World or timer service.

### Stage 2: Generalize active effects and stack lifetime

Depends on Stage 0. Own active storage, scheduling and lifetime tests.

- [x] Generalize the existing active tag store. Keep legacy timed tag and
  cooldown calls on that path. Validate duration, periodic and stack policies.
- [x] Exercise cap rejection, accepted refresh, unchanged pulse phase,
  partial removal, stale generations, independent contributors, expired
  reapplication and failure while replacing a timer.
- [x] Test exact deadlines, coalesced long frames, pause, step, scaling,
  teardown during dispatch and collection. Prove no periodic delta also
  appears as a standing modifier.

Exit when effect lifetime is independently testable with recorded pulse
values and no second scheduler or parallel cooldown collection.

### Stage 3: Integrate resource spending and effect delivery

Depends on Stages 1 and 2.

- [x] Migrate energy, eligibility, reservations and refunds to the resource
  owner. Replace fixed Mend magnitude with a checked parameter read at commit.
  Preserve fixed native healing where still used by other callers.
- [x] Deliver actual value changes once. Cover failed heal rollback, throwing
  observers, recursive activation, revocation, unpossession, receiver
  destruction, death and World shutdown. Validate no duplicate notifications.
- [x] Test a modifier or pulse arriving between begin and commit, simultaneous
  expiry, an expired modifier before timer dispatch and a due resource pulse
  after input. Keep existing ability and health regression cases passing.

Exit with a single energy balance, one active store and unchanged behavior
for abilities without modifiers.

### Stage 4: Qualify Sandbox and Pawn replacement

Depends on Stage 3.

- [x] Register the native Sandbox schema and effect identities. Run the
  acceptance table with and without modifiers, including a second World.
- [x] Preserve E, Q, R, legacy remaps and key/switch behavior. Verify no
  background energy refill without a recovery effect. Test lethal damage,
  missing start, explicit restart, transfer and expired weak handles after GC.
- [x] Check that replacement energy stays spent after old deadlines and that
  no effect timer touches the new Pawn or changes PlayerState.

Exit with the native scenario passing without new assets, map changes or UI.

### Stage 5: Verify dependencies and publish the contract

Depends on Stage 4.

- [x] Follow the [native test workflow](../../../Agents/Testing.md). Run
  GameplayAbilitiesTests, GameplayActionsTests, GameplayTagsTests,
  InputActionTests, WorldTests and SandboxGameplayTests together on
  MacOS-arm64-Debug-DurinEditor. Repeat the acceptance scenario in isolation.
- [x] Build SandboxGameReceipt and EngineGameReceipt on
  MacOS-arm64-Debug-DurinGame. Verify Runtime-only hosts, unchanged optional
  dependency direction, no new module, manual staging or asset requirement.
- [x] Update Runtime/Gameplay ability and Sandbox contracts. Record tested
  revisions, presets, selections, outcomes and limitations. Keep reports
  under ignored Build. Validate changed documents and all plans including
  archives before marking completion.

Exit when all required gates have evidence and no duplicate resource or
effect implementation remains.
