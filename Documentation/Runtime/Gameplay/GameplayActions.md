# Gameplay Actions

Summary: Resolve immediate interactions and apply tagged damage or healing to live Actors.

Modules: GameplayActions

Last reviewed: 2026-12-27

## Ownership

Opt in through a module dependency on `GameplayActions`. Engine owns input,
collision and World lifetime. The game supplies a finalized
[gameplay tag dictionary](GameplayTags.md), tuning, effects and restart policy.
Use the same dictionary for user facts and compiled queries. Configure components
before gameplay requests. These operations run synchronously on the game thread
in a playing World. The components do not tick.

## Damage and healing

Initialize one `DHealthComponent` per receiver with a finite positive maximum
and a dictionary containing the Damage hierarchy. Health starts full.
`ApplyDamage` accepts a finite positive amount and a registered descendant
of `Damage`. A controller instigator and Actor causer are independently
optional. Supplied identities must resolve in the target World. Construct
`FPointDamage` from a blocking hit on the target and a finite nonzero direction.
It copies impact geometry and retains weak participant identities.

`ApplyDamage` returns health lost. `Heal` returns health restored. Both return
zero on rejection or no change. A point hit uses the same single mutation as
a generic hit. Read the requested amount, before and after values and signed
delta in `OnChanged`. Zero health is already terminal during that callback.
A still-live receiver then issues `OnDeath` once. Recursive changes are refused.
Copy any event data needed after delivery. Recheck weak identities before use.

## Immediate interaction

Initialize a Pawn's `DInteractionUserComponent` with reach and eye height.
`Discover` traces Visibility along Pawn rotation and aim pitch, ignoring the
Pawn and its root primitive. The first blocker decides. Its primitive owner
must have exactly one enabled, live `DInteractionComponent`. A separate
physics source object cannot redirect the hit. `Commit` repeats discovery
and checks the Pawn, controller, primitive and endpoint identities.
`Interact` performs both operations synchronously.

Set `Requirement` to a compiled query or explicitly reset it for unrestricted
use. A default empty query denies access. Dead users cannot interact.
`GetFacts` returns a snapshot with `State.Dead` derived from health when
defined. Use `Grant` for ordinary Pawn-local facts.

An effect returns true after applying its change. Check preconditions before
mutating game state because the endpoint cannot roll back arbitrary callbacks.
False leaves the endpoint available. A successful one-shot endpoint records
consumption before `OnApplied`. Recursive activation is blocked. Retirement
or lost possession can suppress notification after an effect succeeds.
The result distinguishes no target, denial, prior use, interruption and success.
See [Sandbox gameplay](SandboxGameplay.md#interaction-and-respawn) for the
native example.
