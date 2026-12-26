# Native Gameplay Abilities

Summary: Grant and activate local self-targeted abilities with energy costs, timed tags, cooldowns and instant healing.

Modules: GameplayAbilities

Last reviewed: 2026-12-27

## Ownership

Add `GameplayAbilities` to the consuming module's dependencies. Attach a
non-ticking `DAbilitySystemComponent` to an APawn. The Pawn owns both grants
and execution. Initialize once with a finalized [tag dictionary](GameplayTags.md),
a finite positive energy maximum and optionally the same Pawn's initialized
interaction user. Use one dictionary for all queries and base facts. Without
a user, the base snapshot is empty. Only use GetFacts after initialization.

Run on the game thread. The possessing controller must still own the Pawn at
commit. On possession loss, the host calls CancelAll to end pending executions.
The living Pawn retains its energy and effects. Call Shutdown on death to
invalidate all handles and cancel timers. EndPlay also shuts down. A replacement
Pawn starts a separate session. Handles cannot cross components or Worlds.

## Definition and execution

Grant copies a native definition with a unique descendant of `Ability`,
finite nonnegative energy cost, a timed `Cooldown` descendant, and either
a positive instant heal or one timed tag. Omit the requirement for unrestricted
use. Empty or foreign compiled queries fail at grant. Registered tag values
use [canonical identity](GameplayTags.md#identity-and-membership).

Check is read-only. Begin returns an execution handle for an eligible grant.
Only one outstanding execution is allowed per grant. Commit repeats the
context, health, cooldown, energy, requirement and effect checks. A failed
eligibility check at commit cancels that execution. End releases it. Use
End with cancellation before commit to spend nothing. Revoke immediately
invalidates the grant and closes its execution. Activate performs the entire
sequence synchronously and returns the outcome. Check for `Committed` on
success. Cancellation after commit leaves energy spent and cooldown active.

All required timers must register before spending. Healing uses
[DHealthComponent](GameplayActions.md#damage-and-healing). A health observer
sees the reserved cost and cooldown and cannot recursively activate another
ability during delivery. A zero result releases both reservations. A positive
heal remains committed even if its callback destroys the receiver. Successful
synchronous delivery orders health change, OnCommitted, then OnEnded while
the participants remain live. Shutdown clears work without replaying events.

## Timed facts

Each active effect retains an independent contribution, weakly scheduled
through an [object-bound World timer](../World/WorldTimers.md#object-bindings).
ApplyTimedTag returns a handle for explicit removal or remaining-time queries.
Removing a contribution preserves overlapping effects and permanent facts.
GetFacts merges live contributions into a fresh snapshot. Inherited matches
use GameplayTags. Temporary grants never enter the interaction inventory.
Death remains derived from health.

A tag expires at or after its deadline even if input runs before timer dispatch.
The delayed callback removes only its own contribution. Pause, single-step
and time scaling follow World game time. Cooldowns are ordinary contributions
and can block multiple abilities through a shared tag. Energy has no passive
refill. See [Sandbox abilities](SandboxGameplay.md#abilities) for tuning.
