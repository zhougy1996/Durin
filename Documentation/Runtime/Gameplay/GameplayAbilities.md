# Native Gameplay Abilities

Summary: Grant and activate local self-targeted abilities with energy costs, timed tags, cooldowns and instant healing.

Modules: GameplayAbilities

Last reviewed: 2026-12-27

## Ownership

Add `GameplayAbilities` to the consuming module's dependencies. Attach a
non-ticking `DAbilitySystemComponent` to an APawn. The Pawn owns both grants
and execution. Initialize once with a finalized [tag dictionary](GameplayTags.md),
a validated attribute schema and optionally the same Pawn's initialized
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
a positive fixed heal, a healing parameter or one timed tag. Omit the requirement for unrestricted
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
synchronous delivery orders health change, attribute changes, OnCommitted,
then OnEnded while
the participants remain live. Shutdown clears work without replaying events.

## Attributes and modifiers

Initialize with a nonempty sequence of `FAttributeSpec` values. Identities
are unique registered descendants of `Attribute`. Bounds, their span and
initial bases must be finite and bases must lie in range. Include the
`Attribute.Energy` resource with zero minimum and positive maximum.
GetEnergy reads this balance. Health remains in GameplayActions.

A resource's current value equals its base. AdjustBase returns requested
and actual bounded deltas, including zero at a limit. A rejected operation
returns an empty optional. An ability cost must be affordable in full and
a positive cost must reduce the balance. A failed heal restores the exact
balance from before reservation.

A parameter's current value combines the base with all live modifiers in
application order, then declaration order. Evaluate nonnegative additions
before multipliers of at least one. Each stack contributes the multiplier's
deviation from one. Clamp once after evaluation. Reject nonfinite intermediate
results. A base of 25, two additions of 5 and a factor of 1.2 yield 42.
Two factors of 1.2 combine to 1.4. Removing modifiers reevaluates the
remaining contributions from base, including after saturation.

ReadAttribute returns base and current, or no value for a missing attribute
or inactive component. Availability and commit separately sample healing
power. Zero or negative power blocks healing. OnAttributeChanged receives
old and new values, the reason and an optional effect handle. Delta reports
the change in current value. Simultaneous expirations are evaluated together.
Unchanged values and refunded reservations produce no value event.
Recursive numeric changes during notification are refused.

## Effect definitions and stacks

RegisterEffect copies a native definition under a unique `Effect.*` identity.
ApplyEffect uses that identity. A duration effect grants tags, parameter
modifiers or both. A periodic effect applies a signed resource delta and
can grant tags. It cannot also supply standing modifiers. A base adjustment
is instant and consumes no active slot.

A zero stack limit creates independent handles. A positive limit groups
applications of one definition per target. An accepted refresh retains the
handle, increments count and renews the deadline while preserving pulse
cadence. Rejection at the cap preserves the deadline. RemoveStack leaves
the schedule intact until the last stack. RemoveEffect and expiry end the
whole group. OnStackChanged reports named effect count changes independently
of numeric changes. Shared tags survive while any contributor remains.

Periodic effects require a finite positive period shorter than duration.
The first pulse occurs after one period. Each due dispatch applies the
current count once. Missed periods coalesce on the original cadence.
A pulse due at or beyond expiry is skipped. Completed resource changes
survive removal. At input admission, expired parameter modifiers are already
absent. A due pulse becomes visible only after World timer dispatch.
See [World scheduling](../World/WorldTimers.md#api-and-scheduling).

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
