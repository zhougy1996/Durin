# Level System

Summary: Define levels, actors, world ownership, lifecycle mutation, and iteration behavior.

Modules: Engine

Last reviewed: 2026-12-21

A package can contain at most one top-level `DWorld`. Authored maps use
`.dmap` and can share a package with auxiliary assets. `ResolveLevelPackage`
uses the serialized World name even when it differs from the package leaf.
Map selection and travel reject `CookGenerated`
packages, including generated partition cells. World Partition still controls
cell identity and streaming. PIE instances stay transient.

The World's serialized
`PersistentLevel` points to a `DLevel` named PersistentLevel whose Outer is
that World. Use the World for map references and the Level for actor operations. Levels retain actors through reflected `TObjectPtr` arrays.
Each Actor's transient reflected `OwnedComponents` array is the ordered runtime
authority for every live component. Native inner objects persist through the
shared object graph; `InstanceComponents` records persistent instance membership.
`ResetOwnedComponents` derives live ownership from that graph and membership.
The Outer hierarchy provides structural containment and object paths.

A World owns its serialized `DLevelStreaming` objects. Each entry in
`GetStreamingLevels()` stores a stable instance ID, a typed soft reference to a
source World, a level transform and an initial load/visibility target. Multiple
entries can reference the same map. `GetLevels()` reads live scene membership.
Attaching the persistent level adds it once. Loading the map asset alone leaves
membership empty. Maps with no authored entries have an empty streaming list.

Use `GetInstanceId()` for identity. A host rejects duplicate IDs, foreign
Outers, self references and invalid initial targets. Use `SetWorldAsset` with
a top-level World path before loading or after unloading. A different valid
path also clears a failed request and its diagnostic. A path can still fail
to resolve during loading. Generated partition cells keep their original
source because it determines their ID and PIE content. Set the authored
default with `SetInitialTarget` while unloaded.

In Game and PIE worlds, `SetShouldBeLoaded` and `SetShouldBeVisible` set independent
game-thread targets. `DetermineTargetState()` gives load withdrawal priority
and preserves visibility intent for a later load. Explicit requests override
the corresponding authored defaults until retirement. World Tick advances
the entries at its next structural boundary.
`UpdateLevelStreaming()` can advance pending work explicitly while the host is idle.
The World schedules entries and controls scene membership. Each entry advances
its own state, polls only its current request and retains the transient duplicate
of the source World. Canceling an unfinished request cannot publish an instance
or emit a loaded event. `GetLoadedLevel()` reads the retained World's root.
A hidden instance has a `GetLoadedLevel()` but no active host. Showing it attaches
its level, registers components and routes BeginPlay when the host is playing.
The level transform is the parent frame of unattached scene components, including
newly spawned actors. Source and instance-relative transforms stay local to the map.

Hiding retains actor identity and ends that activation interval. It removes the
instance's ticks, bound timers, physics bodies and render registrations. Showing
it again reuses the same objects. Unloading releases that entry's request and
duplicate. Another entry pointing at the same source keeps its own residency.
`GetCurrentState()`, `IsLevelLoaded()`, `IsLevelVisible()` and the loaded, shown,
hidden and unloaded delegates expose completion. A failed request reports the map
path and cause through `GetLastError()`. Set the load target again to retry.
Direct child maps are supported. A source map containing streaming entries is
rejected before activation.

## Startup Levels

Set `ELevelPlacementTarget::VisibleAtStartup` on direct placements that supply
content needed during startup, such as the only PlayerStart. The serialized
value follows the original three targets. Ordinary `Visible` and `LoadedHidden`
placements and generated partition cells stay on the regular update path.
After startup, a required placement responds to normal hide and unload requests.

`DWorld::PrepareStartupLevels()` advances the same streaming entries on a
stopped World with an active root. Game travel advances requests across frames.
A successful false result means more work remains. PIE uses synchronous loads
and drains those entries before selecting the play World. Missing sources,
withdrawn visibility and activation failures reject preparation. Successful
readiness includes scene membership and component registration.

PIE publishes the play World before gameplay. The editor processes ordinary
[stop requests](../../Editor/Architecture/LevelEditing/PlayInEditorArchitecture.md#session-state)
after World updates, including requests made during startup.
A failed start tears down the play duplicate. The editor root, mounted
placements and current editing level stay registered throughout. Game travel retires
the previous World before requesting the map. The destination is current
while its required levels prepare. Failure after retirement leaves no Game World. See
[Runtime Lifecycle](../Application/RuntimeLifecycle.md) for cancellation and
post-publication failures.

## Actor Spawning

Gameplay code can call `World->SpawnActor<T>(Params)` with
`FActorSpawnParameters`. `OverrideLevel` selects the destination first, followed
by `Owner->GetLevel()`, then the current level. Game, PIE and preview hosts use their attached root.
An editor World defaults to its root and may select another attached Level. An owner must be a live member of the
same host even when an override is supplied. A rejected request returns null
before adding an actor. `Name` and `NameMode` apply in the chosen level.
`Actor->GetLevel()` returns its structural Outer. `Actor->GetOwner()` resolves a
weak gameplay relationship. Removing a Level cuts ownership across the Level
boundary in both directions before streaming EndPlay. Actors in the same
instance retain their live owners through hide and reactivation. Destroying
an owner invalidates the weak reference. Reloading creates a separate instance.
An authored level can still create actors offline. To destroy all actors in a
particular Level, call `DLevel::DestroyAllActors()` on that Level.

Actor object `Name` and serialized `ActorLabel` have different contracts. Object
names identify paths and are unique across live objects directly under the Level,
including unpublished preparations and objects retained for Undo. Runtime and
editor spawn/rename paths share `DLevel::ResolveActorName`: `Requested` permits
suffixes, `RequiredReturnNull` rejects a collision, and
`RequiredErrorAndReturnNull` also logs the rejection. None of these modes replaces
an existing object. With no requested Name, spawn generates a unique class-based
name regardless of NameMode. `FindActorByName` queries published membership only.

`GetActorLabel` supplies the human-readable display value. Old assets without
`ActorLabel` fall back to their object Name and materialize it on load; internal
renaming preserves that label. Labels are serialized, duplicated and restored
independently of object names. `MakeUniqueActorLabel` considers published Actors
and optional batch reservations, so Undo-retained objects do not occupy display
labels. Duplicate labels are allowed when explicitly requested; labels are not
identity keys. Persistent reflected `Tags` support script/application membership
markers independently of mutable names and labels.

`ActorLabel` is transactional string storage (`std::string`, corresponding to
UE's `FString`); object Name remains `FName`. `SetActorLabel` calls `Modify`,
assigns the value and emits its property notification. Label-only notifications
refresh the hierarchy without rerunning construction. `SetInitialActorLabel`
prepares an unpublished Actor without recording or notifications and rejects
published Level members. Editor admission and optional label uniqueness belong
to `DEditorActorSubsystem`; ordinary label and object-name history use the shared
whole-object record rather than dedicated rename commands.

Editor publication and removal capture the Level before changing its Actors array.
That snapshot restores order and the primary camera. The editor host checks World availability before Undo and Redo. Rename and
Outer changes reserve sibling names even for unpublished Actors held by history. Actor
completion activates restored components through the Level after reconstruction. Level completion
preserves independently published Actors that the historical array omitted.

Actors index transient generated components by stable native-construction keys.
Those components also participate in unified live ownership and World/editor
lifecycles but are excluded from authored package and duplication state. See
[Native Actor Construction](NativeConstruction.md).

`DLevel::AddActor` and `DLevel::RemoveActor` provide reversible editor membership without changing
object identity or terminal destruction state. Removal unregisters Actor Tick and
components, updates Level ordering and primary-camera fallback, and leaves owned
component graphs intact. New Actors append to the Level. Its snapshot restores the recorded order during replay.
AddActor inserts an admitted member and captures its absent state during recording before publishing it. Publication selects the camera, announces the hierarchy change, registers tick and components, and marks the package dirty. Runtime spawn shares this completion. Reconnecting a Level to a World only reactivates its members. The Level rejects
play transitions, invalid ownership, duplicate membership and name collisions.
The editor owns attachment snapshots, registration-state restoration, collector
retention and persistence admission; see
[Actor structure commands](../../Editor/Architecture/LevelEditing/ViewportEditing.md#actor-structure-commands).

The editor activates the authored World. Game travel selects an independent
runtime copy before activating its root. Each World has at most one persistent level.
`InitializePersistentLevel()` creates that owned object if absent. Loading
assets and creating the object leave scene membership unchanged.
`ActivatePersistentLevel()` initializes it if necessary and attaches it after
World subsystems are ready. Preview Worlds follow the same path.
`DeactivatePersistentLevel()` withdraws streamed levels first, then the
persistent level. The World retains the persistent object, subsystems and
adopted map residency during suspension. Cleanup retires the host.

`GetPersistentLevel()` reports structural identity, including during suspension.
`IsPersistentLevelActive()` checks the first scene member. `GetCurrentLevel()`
returns null without active membership.
In an editor World, `SetCurrentLevel` selects an existing scene member for
placement and current-level iteration. It returns true only for a change.
Selection preserves scene membership, component registration, and timers.
Removing a selected member restores the root as the default editing target.

In the Level Editor, File > Edit Level selects the persistent level or an
authored direct placement. Selecting a placement mounts its source map's
persistent level in the editor World. One source can be edited through one
placement at a time. Actor placement and component edits therefore dirty the
source package. The placement transform belongs to the parent map and supplies
a transient parent frame for the child. `SetLevelTransform` supports unmounted
placements and visible editor mounts. Runtime instances reject changes while
loading or resident. Editor undo and redo reapply the transform to mounted
content. Restoring a different source detaches the previous mount before the
next selection. Saving preserves child-local transforms.
Save writes dirty source maps even after switching the edit target back to the
root. Closing or switching maps lists dirty packages for Save, Discard or Cancel.
Game and PIE streaming continue to create independent instances.
Inspect the level's Outer for structural ownership before activation.
`DLevel::GetWorld()` reports the active world and clears on detachment.
The persistent level survives detachment while the World owns it. Each active
level owns its actor/component tick registry and clears it before detachment.
See [Tick Scheduling](TickScheduling.md) for ordering and lifetime rules.

### Scene membership

Root attachment, editor source mounts and runtime placements share
`DWorld::AddToWorld` and `RemoveFromWorld`. Attachment publishes the final
membership order and World binding before subsystem callbacks. Registration
precedes play dispatch for the surviving actors. The streaming entry broadcasts
shown only after activation succeeds. A root registration exception unwinds
the failed attachment, leaves the root empty and propagates to the caller.
The same persistent level can be activated again after registration fails.

Removal first withdraws membership and restores the default editing target.
Surviving controllers can release departing pawns before streaming EndPlay.
The departing Level retains its World binding for cleanup. Actor and component
retirement runs in reverse actor order, clearing bound timers, ticks and
registrations. After subsystem detachment the World resets the tick registry
and clears the binding. A previously shown entry then broadcasts hidden.
Cleanup continues after callback exceptions. The first error is reported
after detachment. Root teardown logs it so shutdown can continue.

#### Incremental streaming work

`DWorld::MaxLevelStreamingWorkPerUpdate` defaults to 256 slots shared across
one ordinary `UpdateLevelStreaming()` call. Direct placements run in placement
order before [partition work](#world-partition-streaming-sources). Zero
pauses registration, gameplay admission and reverse work. Loading and
instancing can continue. A fresh call gets a fresh work allowance. Partition
cell admission has a separate per-tick limit.

Registration visits one actor slot for its tick registration, then one slot
per captured component. Once registration finishes, a playing World visits
one more slot per actor for BeginPlay. Removal visits actors in reverse order
and charges one slot per actor and one per component for cleanup. The Level
stores process-local object keys between calls. Removed entries still consume
a slot. Actor membership checks verify an index against the ordered array and
fall back to searching it after edits. Teardown can still resolve matching
pending-kill objects to release their registrations.

| Phase | World queries and gameplay | Render and collision |
| --- | --- | --- |
| MakingVisible | All attached actors can be found. Each actor becomes tick eligible after its own BeginPlay. | Components publish as they register. |
| LoadedVisible | The shown event follows completed registration and any required play dispatch. | Registered components participate normally. |
| MakingInvisible | Withdrawal immediately excludes the Level from iteration, tick scheduling and bound timer dispatch. EndPlay can span updates. | Resources may remain until each component unregisters. |
| LoadedNotVisible | The instance retains identity without participating in the host. | Streaming registrations have been released. |

Demand reversal during registration or gameplay routing starts cleanup
without publishing shown or hidden. Renewed demand during removal finishes
the reverse pass before a new attachment. EndPlay drains removals and unwinds
partial additions. Required startup,
root and editor operations, fault cleanup and mandatory teardown can drain
work without the ordinary limit.

The slot count bounds framework visits. Snapshot construction, relationship
repair, instance duplication, transform setup and individual callbacks remain
atomic. Actor callbacks can dispatch component gameplay and trigger further
mutations. The allowance does not guarantee a wall-clock frame time.

Each World also owns one synchronous `FPhysicsScene`. Primitive components
publish and retire query bodies on registration and unregistration, even
when there is no render scene. Gameplay
uses the World trace, sweep, and overlap facade rather than enumerating
components or borrowing scene storage. See [Runtime Collision](../Physics/Collision.md).

Hosts explicitly initialize [World subsystems](WorldSubsystems.md) before
Level attachment. Services survive Level changes; attachment notifications
precede component registration and detachment notifications follow unregistration.

A world starts without an active level. Actor operations safely return empty or fail until a level is activated. The editor supports this empty state: scene panels remain available, while level-dependent editing actions are disabled.

Scene persistence stores the actor list, primary camera, component relative transforms, attachment parents, and camera projection settings. Attachment children and world transforms are derived. After package fields are applied, `DLevel::PostLoad` validates ownership and attachment cycles, rebuilds child lists, and recalculates world transforms before the package load is published.

During [runtime duplication](../ObjectSystem/Serialization.md#duplication-and-graph-validation),
component PostLoad finishes before Actor construction. A spline mutation
during this interval defers rebuilding to the Actor. Normal and instancing
copies run construction once. PIE may reuse static construction. The
duplicated Level restores attachment children and world transforms without
running Actor construction a second time.
[Editor Actor commands](../../Editor/Architecture/LevelEditing/ViewportEditing.md#actor-structure-commands)
instead reconstruct authored state through the editor import path.

The Level Editor exposes New, Open, and Save using virtual asset paths and the
Asset Registry. Dirty package switches require Save, Discard, or Cancel.
Static-mesh components persist cross-package references to `DStaticMesh`
assets. A static-mesh asset serializes canonical imported geometry, an optional
schema-2 reimport hint, exact imported-data identity, and build settings;
CPU/GPU render data is restored from DDC or rebuilt from canonical authored
geometry. Game and PIE support streamed sublevels. PIE and Save As duplicate the map World.

The editor opens the optional `Editor.StartupMap`, and standalone play opens
`Game.DefaultLevel`. `DGameMapsSettings` exposes both selections while
`Configs/Project.yaml` stores their package paths. Resolving an editor startup
map follows package redirects and requires exactly one top-level `DWorld` in
the resolved package. The editor keeps the exact object identity for selection
and saves the package path without loading the level. An absent editor startup
map leaves the editor empty. A failed editor startup load leaves the workspace
available and reports the error.

Cook includes the game default map as a root. Relocation leaves its authored
YAML path in place until an explicit settings update or redirector Fix Up.

## World Partition actor references

Project Cook and PIE startup follow persistent hard object references from
Level actors and their reachable subobjects. The shared walk skips known
scalar, byte, blob, soft and weak fields. It still visits containers, nested
structures and custom serializers under the applicable editor-only filter.
A reference to an actor-owned component connects its owning actor. A single
directed reference joins both actors into one residency group. Chains and
cycles share the same group. Transient fields, weak pointers and soft paths
do not establish residency. A hard edge between a spatial actor and an
always-loaded actor fails Cook or PIE startup with both object paths.

Durin selects a cell in its flat XY grid using the center of the group's combined
world bounds. The streaming descriptor covers the full bounds, so either end
can request the group. A connected actor that normally supplies fragments is
kept whole to preserve its object identity. Other actors assigned to the same
cell share that cell's lifetime. Widely separated references can therefore
increase the resident working set.

Cook and PIE select persistent actors in Level order and build a temporary
descriptor for each occupied cell. Both use the same cell names and actor
GUID order. Fragments contribute to cell bounds and identity. Only whole
actors become roots for group duplication. Cook temporarily substitutes the
persistent list and hides spatial subtrees during source package capture.
It restores the original list and flags on success, failure or cancellation.

Cook and PIE copy all whole actors in a cell with one object identity map. Each
streamed Level instance resolves hard references to its own actors and components.
Unloading retires the instance together. Reloading creates new objects and
restores their internal references. Runtime code retaining an observation across
eviction can use a weak pointer to detect retirement.

## World Partition streaming sources

World Partition collects one game-thread source snapshot per streaming
update. The local player controller supplies the possessed pawn's position,
falling back to its view target. Gameplay code can override
`IsStreamingSourceEnabled` or turn off `bEnableStreamingSource`.

Attach a `DWorldPartitionStreamingSourceComponent` to an actor for another
independently movable source. Its position follows the actor. Set `Radius` in
world units (5 m by default) and `TargetState` to `Loaded` for hidden preloading
or `Activated` for visibility. The component registers with the owning World's
`DWorldPartitionSubsystem` and can be enabled or disabled at runtime. Custom
providers implement `GetStreamingSource` for one source or append multiple
sources in `GetStreamingSources`. Pair `RegisterStreamingSourceProvider` with
`UnregisterStreamingSourceProvider` before destroying a native provider.

PIE and cooked Worlds build a transient index from the generated cells'
content bounds using `GridOrigin` and `CellSize`. Each entry covers all
buckets touched by its bounds, including the far edge of a cross-cell actor
group. Runtime placement additions and grid changes rebuild the index on
the next update. Generated bounds stay fixed during play. No change to the
cooked format is required.

A source covers a cell when its XY disk touches the cell's content bounds.
The index deduplicates candidates per source before exact distance checks.
Nonfinite XY coordinates, nonfinite radii and negative radii are ignored.
An entry spanning more than 256 buckets is tested separately. A source
spanning more than 256 buckets scans the cells. Unrepresentable grid ranges
use the same fallbacks. These limits bound grid traversal, without clipping
the source radius or excluding large groups.

One activated source makes the cell visible. If only preload sources remain,
the same Level stays resident and becomes hidden. With no sources in range,
the World withdraws the load request and retires the instance through normal
level streaming. Explicit Level Instance placements retain their own targets.

A Cell that loses its last source while loading cancels its own streamable
handle. Other consumers keep their requests. An already dispatched worker read
can finish, and the loader checks cancellation before applying its result.
Returning demand creates a fresh handle. If the package completed between
World ticks, withdrawal releases its residency and requests collection even
when the World had not yet created a Level instance.

`DWorldPartition::MaxCellActivationsPerFrame` limits how many ready cells
can start their hidden-to-visible transition per World tick. The default is
one. Zero prevents new starts. Already admitted cells can continue to
register, hide and unload. Repeated updates within a tick share this limit.

After direct placements, the scheduler handles removals, ongoing activation,
new visibility demand and hidden preload in that order. Within a group,
the shortest XY distance from a source requesting the winning target to
the content bounds wins. Placement order breaks ties. A nearby preload
cannot raise the priority of a more distant activation. This order controls
request submission and ready work. Asynchronous loads can finish in any
order. The World still enumerates active levels in placement order.

The scheduler tracks demanded cells and unfinished withdrawal. Stable
targets skip state advancement. A withdrawn cell continues through the
same incremental removal path until unloaded. Unrelated unloaded cells
stay outside the work set. Level membership insertion and the PIE bounds
overlay can still inspect the placement list.

See [Incremental streaming work](#incremental-streaming-work) for the
separate work allowance.

## Engine World Contexts

One active editor engine owns the editor session and its services.
The engine tracks hosted editor, PIE, preview and game Worlds in weak
contexts. `GetWorldContexts()` and `GetWorldContextFromWorld()` return
borrowed views. Reacquire them after registration or removal. Each host
retains the active World and separate owners retain inactive Worlds.

`InitWorld()` binds the role and host before subsystem callbacks. A callback
can find the context while another World is still current. `SetWorld()`
selects the current World and binds it first if necessary. Game travel, editor map preparation and PIE initialize the
destination before selection. An independent World can
initialize without a host. See [World subsystems](WorldSubsystems.md#initialization-and-shutdown).

A foreign engine Outer, another live host, a closing World or a closing
host prevents selection. Rejection leaves the current World and scene
unchanged. Selecting null clears the current selection even at shutdown.
Switching away preserves the context until World cleanup, including while
the play World is active. Cleanup removes the context after
service deinitialization. A failed initialization unwinds before propagating
an exception. The World releases its scene during cleanup.

Each rendered World owns one scene. The editor and PIE Worlds have
distinct scenes and keep their own registered levels. Selection changes
the result of `DEngine::GetMainScene()` without moving components between
scenes. A viewport with an explicit scene keeps that target across selection
changes. Map publication also advances the viewport generation.

`DEditorEngine::GetEditorWorldContext()` requires an initialized editor World;
`GetPIEWorldContext()` returns null outside PIE. Context roles do not change the
single shared editor transaction history. World operation boundaries and render
fences still govern destruction. The context list also closes World admission
and checks operation quiescence during engine shutdown. After retiring editor
consumers, Engine shuts down any remaining registered Worlds before engine
subsystems, including initialized Worlds that never became the active World.

## World Play State

`DWorld` publishes one authoritative game-thread play state:

```text
Stopped -> BeginningPlay -> Playing -> EndingPlay -> Stopped
```

The runtime lifecycle is component registration and initialization, World
BeginPlay, Actor and Component BeginPlay, admitted Tick, Actor and Component
EndPlay, then component uninitialization and unregistration.

`HasBegunPlay()` is a compatibility query. It is true while beginning or
playing (after subsystem BeginPlay dispatch) and false while ending, so EndPlay callbacks cannot create a newly
playing Actor. Spawn is accepted while stopped, beginning, or playing. A Spawn
while beginning or playing dispatches Actor BeginPlay exactly once through the
Spawn path. Spawn is rejected before allocation while the World is ending.
Repeated or recursive BeginPlay is rejected without dispatching gameplay twice. Repeated EndPlay is idempotent.

Actor and component `EndPlay(EEndPlayReason)` callbacks receive the cause
of the current play interval ending. Overrides forward the reason to their
base implementation. Explicit destruction sends `Destroyed`. Hiding a
streamed level sends `RemovedFromWorld`. Showing it again starts another
play interval on the same objects. Map replacement sends
`LevelTransition`, stopping PIE sends `EndPlayInEditor`, and host shutdown
sends `Quit`. A plain `World->EndPlay()` also defaults to `Quit`. Deferred
EndPlay requests preserve the first requested reason through callback unwind.

`AController::Possess` and `APlayerController::SetViewTarget` are synchronous
commands. Callers query `GetPawn`, `GetController` and `GetViewTarget`.
`DWorld::BeginPlay` returns `std::expected<void, std::string>` to pass a
startup failure directly to the host. Success means the World reached Playing
after deferred requests settled. No command history is stored.
Invalid possession or view-target membership preserves the existing association;
failed gameplay bootstrap retires its newly created actors and leaves the World
stopped. Durin retains an explicit `FWorldPlayRequest` for lifecycle-only Worlds
and optional native gameplay bootstrap; UE configures these through its broader
game-mode and World initialization lifecycle.

Process placement of World Tick and the GameThread completion pumps is defined
by [Runtime Lifecycle](../Application/RuntimeLifecycle.md).

## World Operation Boundaries

World initialization, BeginPlay, Tick, EndPlay, Level changes, player restart
and shutdown execute on the Game Thread in explicit
non-reentrant phases. Public entry points reject incompatible synchronous
operations. Private implementations compose the steps of suspension and
shutdown without reopening public admission. Play state describes gameplay;
the operation phase describes the active execution stack.

`GetPlayState()` exposes the full play phase, including subsystem BeginPlay while
`HasBegunPlay()` is still false. `IsShutdownRequested()` exposes the closing
intent before deferred teardown. Editor structural commands and history replay
use both queries to reject work throughout those lifecycle boundaries.

The owner chooses the exit path.

| Call | Effect |
|---|---|
| `EndPlay(Reason)` | End the current gameplay interval. A live World can start again. |
| `BeginTearingDown()` | Close admission immediately. Gameplay and resources stay available for the owner's explicit exit sequence. |
| `CleanupWorld()` | Close admission, finish any remaining play and release the World once. At idle this is synchronous. During an operation the outer boundary completes it. |

Ordinary travel closes admission, ends play with `LevelTransition`, cleans
up and deselects the old World. EndPlay alone never upgrades a closed
World to pending cleanup. A callback that needs cleanup at the boundary
calls `CleanupWorld()`. The host retains the World through that boundary. Engine shutdown closes admission and retires registered
Worlds in the host exit sequence. An unpublished World whose host closes
during initialization cleans up at the end of initialization.

A pending stop keeps its first reason even when cleanup is also requested.
The operation finishes admitted subsystem notifications and generic Tickable
batches. Input, Actor and timer dispatch recheck admission between callbacks.
Every started tick registry frame ends before deferred stop and cleanup.
The World stays busy throughout reverse dispatch, including cleanup requested
from EndPlay. Recursive Tick and BeginPlay remain rejected.

World exit logs Actor callback failures and continues reverse dispatch,
session Actor destruction and subsystem notification. A fault before the
Actor base call still ends remaining components. Individual streaming
removal retains its failure diagnostic. During final cleanup, pending-kill
objects skipped by live dispatch receive `Quit` as they detach.

Persistent activation and deactivation require an idle, stopped World with
initialized subsystems. Repeating the same command succeeds without replaying
notifications. Reentrant calls fail. A callback can request EndPlay or teardown
and let the host act after the operation unwinds. Map changes replace the
World through the host. A Level from a different World can only join via
the placement lifecycle.

World callbacks request GC without executing it. The host collects only after
complete operations and their lifecycle-request flush have returned; leaving an
operation never runs collection. Explicit garbage marking still invalidates
objects immediately, so dispatch must continue checking for retired objects. The
[Runtime Lifecycle](../Application/RuntimeLifecycle.md) owns the process GC boundary.

## Native Gameplay Session

`DWorld::BeginPlay(const FWorldPlayRequest&)` is the only World play entry.
A request without a game-mode class starts the ordinary lifecycle only and
creates no gameplay Actors. A request with a constructible `AGameMode` class
transactionally creates one game mode, one local `APlayerController`, and one
default `APawn` in the attached root. The first live `APlayerStart` in World
query order supplies the pawn transform, including a start in a visible streamed Level. The World places and possesses the pawn,
publishes its private gameplay-session roles, and only then dispatches the
subsystem callbacks followed by the normal forward Actor BeginPlay pass.

Until publication, a scope owns the newly spawned gameplay Actors.
Rejected setup and throwing gameplay callbacks roll them back in reverse
creation order. A secondary detach fault is logged while the original
diagnostic reaches the caller. Authored membership survives for retry. EndPlay first
routes the normal reverse Actor pass and then destroys only the session-created
Actors. `RestartPlayer` preserves the controller, removes the old pawn, and
uses the same select/place/possess ordering; a failed restart leaves the
controller alive and unpossessed.

`AController` exclusively owns `Possess` and `UnPossess`. Controller and pawn
hold reciprocal transient pointers, validate live membership in the same World before
mutation, detach prior pairs before attaching a transfer, and clear the pair on
EndPlay, destruction, World stop, and Level removal. `DLevel::DestroyActor`
invokes protected `AActor::OnActorDestroyed()` exactly once after accepting
destruction and before EndPlay, component teardown, or membership removal, so
never-begun Actors use the same cleanup path.

`APawn` owns a root scene component and accepts at most one finite, clamped
`FPawnControlIntent` per advancing tick. It consumes that value exactly once
before delegating to its single pawn-owned `DPawnMovementComponent` authority.
The abstract base movement component exposes velocity and semantic movement
dispatch only; gravity, collision, grounding, and jump policy belong to a
concrete game module.

## Lifecycle Mutation

World and Actor lifecycle passes never retain an iterator or element reference
into a mutable Actor or Component container across a virtual callback. Each
pass copies generation-checked `TObjectPtr` handles at entry and revalidates a
candidate immediately before publication. The snapshot is a finite entry set:
Spawn during traversal is not appended, and an object destroyed before its turn
is skipped.

Pure component reads use the Actor's allocation-free `GetComponents()` view.
Only mutation-capable lifecycle and notification boundaries create an explicit
`GetComponentsSnapshot()`; callers must not retain live-view iterators across
virtual or externally supplied callbacks.

Ordering is stable:

- World and Component BeginPlay are forward ordered.
- World and Component EndPlay are reverse ordered.
- the existing World Actor Tick snapshot is forward ordered.

World Tick receives an `FWorldTickContext`. On a tick admitted by pause or
single-step state, the local player controller translates the optional raw
`FGameInputState` snapshot into one source-neutral intent before the Actor tick
snapshot. A paused tick that does not advance produces no intent, and pending
semantic state is cleared at pause and possession boundaries.

During World EndPlay, Spawn is rejected before object allocation. An EndPlay
request during BeginPlay stops further admission and pairs entered callbacks
on unwind. A stopped World can start another play interval on the same map.

### Actor And Component Dispatch

Engine-owned code enters Actor lifecycle through non-virtual
`DispatchBeginPlay()` and `RouteEndPlay()`. The virtual `BeginPlay()` and
`EndPlay()` functions remain user extension points; derived implementations
call their base implementation when they want base Component routing. Actor
state is published before virtual code runs and distinguishes not begun,
beginning, playing, and ending.

Destroy requested during Actor BeginPlay or EndPlay is recorded and completed
after the active callback unwinds. Actor membership remains visible throughout
its EndPlay callback; owner-controlled removal and garbage marking follow it.
Destroying an Actor already being destroyed succeeds without repeating
EndPlay, Component teardown, or Level removal. An Actor destroyed before it has
begun play receives no synthetic EndPlay.

Component BeginPlay and EndPlay use equivalent engine-owned dispatch and
destruction states. Actor Component BeginPlay uses a forward snapshot and
EndPlay uses a reverse snapshot. Owner, membership, registration, retirement,
and play state are revalidated before publication. Components added while an
Actor is beginning or playing begin exactly once through the add path.
Components added while the Actor is ending remain registered and owned but do
not begin in that ending lifetime. Self-destruction during Component BeginPlay
or EndPlay completes after the active callback returns and removes owned and
instance membership exactly once.

## Actor Iteration

`DWorld::GetActors()` returns a snapshot of live actors in participating Levels.
The root comes first, followed by attached streaming Levels in placement
order, including those still making visible. Check `IsLevelVisible()` on
the entry when the caller requires completed activation.
Each Level retains its actor order. `DWorld::FindActorByName` returns the first
live match in that order. For names repeated across instances,
`DLevel::FindActorByName` resolves the name within a particular Level.
Loaded-hidden instances remain accessible through their streaming entry.

`FActorRange` captures the same World membership. Iterator copies share the
candidate snapshot and revalidate each actor against live World membership.
Actors spawned later are excluded. Destroying an actor, hiding its Level or
replacing the root prevents a stale candidate from being returned.
`FActorIteratorFilter::ActorClass` selects a reflected class and its subclasses.
Set `bRequireCurrentLevel` to restrict the range to the current root.

A controller can possess a pawn or select a camera target in any participating
Level of its World. On streaming hide or eviction, surviving controllers release
departing pawns. The local controller can repossess its original live, unclaimed
default pawn. A departing view target falls back to the possessed pawn. When
the view target supplies no camera component, the engine checks the primary
camera of each participating Level in World order. Hidden Levels contribute
neither query results nor cameras, even while their packages are resident.
