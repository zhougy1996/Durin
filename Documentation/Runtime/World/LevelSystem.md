# Level System

Summary: Define levels, actors, world ownership, lifecycle mutation, and iteration behavior.

Modules: Engine

Last reviewed: 2026-12-30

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

`DWorld::GetLevelPlacements()` lists authored `DLevelPlacement` objects.
Use `AddLevelPlacement` to register one. Each placement serializes its
`InstanceId` and initial target. The host rejects duplicate placement IDs,
foreign Outers, self references and invalid initial targets. Several placements
can reference the same map. `GetLevels()` reports live scene membership.
Loading a map asset alone leaves it empty. Attaching the persistent Level
adds it once.

`DWorldPartitionRuntimeHash::GetRuntimeCells()` lists generated
`DWorldPartitionRuntimeCell` objects. Each cell belongs to its hash and
holds a reflected reference to a `DWorldPartitionLevelStreaming` whose
Outer is the host World. Cell IDs are unique within the hash. A placement
and a cell can have equal ID values. Use `GetCellId()` for cells and
`GetInstanceId()` for placements. Read actual cell state through
`GetLevelStreaming()`. An empty placement list permits partition streaming.
Nested streaming sources with placements or a partition are unsupported.

Both streaming types inherit the source World soft reference, transform
and execution state from `DLevelStreaming`. For direct placements use
`SetWorldAsset` with a top-level World path before loading or after unloading.
An `OnLevelUnloaded` callback can select the next map. A different valid path
also clears a failed request and its diagnostic. Resolution can still fail
during loading. Generated streamers retain their original source binding.

On a `DLevelPlacement`, set the authored default with `SetInitialTarget`
while unloaded. In Game and PIE worlds, `SetShouldBeLoaded` and
`SetShouldBeVisible` set independent
game-thread targets. `GetRequestedTarget()` gives load withdrawal priority
and preserves visibility intent for a later load. The entry chooses its next
action from this target and its current state. It finishes an in-flight
visibility change before reversing direction. Explicit requests override
the corresponding authored defaults until retirement. `DEngine::Tick()` calls
`UpdateLevelStreaming()` on the same World after `DWorld::Tick()` returns.
Requests from gameplay can take effect in that pass. Newly visible Actors
can begin play then and first tick on the next frame. Standalone hosts call
`UpdateLevelStreaming()` explicitly outside World Tick.
The World schedules entries and controls scene membership. Each entry
chooses its next action after progress. Direct placement callbacks can
change their target immediately. Partition cells use the source sample
for the current pass. An entry can cross several boundaries in one update. A pending load,
partial World operation, exhausted budget or denied admission yields to a
later update. Shutdown stops normal progression. Opposing callbacks that
would repeat a start yield control to the World.
Callers can observe completed boundaries through delegates even when polling
skips intermediate states.

Each entry polls only its current request and retains the transient duplicate
of the source World. Canceling an unfinished request cannot publish an instance
or emit a loaded event. `GetLoadedLevel()` reads the retained World's root.
A hidden instance has a `GetLoadedLevel()` but no active host. Showing it attaches
its level, registers components and routes BeginPlay when the host is playing.
The level transform is the parent frame of unattached scene components, including
newly spawned actors. Source and instance-relative transforms stay local to the map.

Hiding retains actor identity and ends that activation interval. It removes the
instance's ticks, physics bodies and render registrations. Showing
it again reuses the same objects. Unloading releases the request and marks
the runtime duplicate and its owned hierarchy as garbage. GC clears incoming
reflected references to those objects. Editor mounts use the original map,
which remains intact. Other placements keep their own instances.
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

`DWorld::PrepareStartupLevels()` advances required entries on a live Game or
PIE World with an active root. It can run during login. Game travel advances
requests across frames.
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
An optional `Transform` sets the native root's world transform before construction
scripts, registration and BeginPlay. Requesting a transform without a native root
fails the spawn. If publication or BeginPlay throws, the spawn path retires the actor
before propagating the exception.
`Actor->GetLevel()` returns its structural Outer. `Actor->GetOwner()` resolves a
weak gameplay relationship. Hiding and showing a level preserves live owners
across level boundaries in both directions. An owner may therefore be outside
the active World. Destroying the owner or unloading its runtime instance
invalidates the weak reference. Reloading creates a separate instance.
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
That snapshot restores actor order. The editor host checks World availability before Undo and Redo. Rename and
Outer changes reserve sibling names even for unpublished Actors held by history. Actor
completion activates restored components through the Level after reconstruction. Level completion
preserves independently published Actors that the historical array omitted.

Actors index transient generated components by stable native-construction keys.
Those components also participate in unified live ownership and World/editor
lifecycles but are excluded from authored package and duplication state. See
[Native Actor Construction](NativeConstruction.md).

`DLevel::AddActor` and `DLevel::RemoveActor` provide reversible editor membership without changing
object identity or terminal destruction state. Removal unregisters Actor Tick and
components, updates Level ordering and leaves owned
component graphs intact. New Actors append to the Level. Its snapshot restores the recorded order during replay.
AddActor inserts an admitted member and captures its absent state during recording before publishing it. Publication selects the camera, announces the hierarchy change, registers tick and components, and marks the package dirty. Runtime spawn shares this completion. Reconnecting a Level to a World only reactivates its members. The Level rejects
play transitions, invalid ownership, duplicate membership and name collisions.
The editor owns attachment snapshots, registration-state restoration, collector
retention and persistence admission; see
[Actor structure commands](../../Editor/Architecture/LevelEditing/ViewportEditing.md#actor-structure-commands).

The editor initializes the authored World. Game travel initializes an independent
runtime copy. `InitializePersistentLevel()` creates the owned level if absent
without joining a scene. This lets loaders and authoring tools work on map data.

`InitWorld()` initializes subsystems, attaches the persistent level and registers
its components synchronously, including in preview Worlds. The root stays
attached until cleanup, after the host retires streamed levels.

`GetPersistentLevel()` reports structural identity even outside scene membership.
`GetCurrentLevel()` defaults to the first scene member, or null before
initialization and after cleanup.
In an editor World, `SetCurrentLevel` selects an existing scene member for
placement and current-level iteration. It returns true only for a change.
Selection preserves scene membership, component registration, and timers.
Removing a selected member restores the root as the default editing target.

In the Level Editor, Edit > Level > Edit Level selects the persistent level or an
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

The World publishes membership and ownership before subsystem callbacks.
The persistent level registers and unregisters synchronously through
`DLevel::UpdateLevelComponents()` and `ClearLevelComponents()`. It never
allocates streaming work or consumes the streaming budget. Editor mounts and
runtime placements use `DWorld::AddToWorld()` and `RemoveFromWorld()`.
Both operations run synchronously by default. Ordinary updates enable time
limits. The streaming entry observes `DLevel::IsVisible()` after addition and
the cleared World binding after removal. It broadcasts shown after registration
and any required BeginPlay. If root registration throws, initialization
cleans up the World and propagates the exception. The host discards that World.

Removal first withdraws membership and restores the default editing target.
The departing Level retains its World binding for cleanup. Actor and component
retirement follows the Level actor array. The timer manager checks
[object bindings](WorldTimers.md#object-bindings) at dispatch. The Level
clears registrations before subsystem detachment. The World then resets the
tick registry and clears the binding.
A previously shown entry broadcasts hidden. Streaming removal reports the first
gameplay callback failure after detachment. Unregistration errors are logged
as they occur so cleanup can continue.

#### Post Process Volumes

A registered root box adds its actor to the owning world's weak list.
Unregistering removes it. Only visible levels still belonging to that
world contribute. Editor, play and preview worlds have independent lists.
The game thread borrows settings synchronously and skips disabled owners
and invalid inputs. Loading an older map creates no implicit volumes.
Older cameras keep a blend weight of one and no exposure override.

Apply lower priorities first. At equal priority process unbound volumes
first, then larger world AABBs by volume, then ascending actor GUID.
The box size used for sorting is cached at insertion. Priority, unbound
and editor bounds changes refresh the entry. Runtime motion changes
distance immediately and preserves the tie order until reinsertion.

For local volumes, rotate the camera offset into the box axes and scale
half extents by the absolute world scale. The length of the excess beyond
the three extents gives exterior distance in world units. Inside and on
the boundary this is zero. No collision queries are needed. Unbound
volumes skip this calculation. Clamp weight to [0, 1] and radius to at
least zero. Beyond the radius the contribution is zero. At radius one
or greater multiply by `1 - distance / radius`. Smaller radii give full
weight through the radius, including a hard edge at zero.

Only authored settings and references persist. See
[material composition](../Rendering/Materials/MaterialSceneInputs.md#volume-and-camera-composition)
for parameter blending and [authoring](../../Editor/Guides/PostProcessVolumes.md)
for a reproducible example.

#### Incremental streaming work

Each ordinary `DWorld::UpdateLevelStreaming()` call resets two elapsed-time
counters shared by direct placements and [partition work](#world-partition-streaming-sources).
`LevelStreamingActorsUpdateTimeLimit` defaults to 5 ms for addition, including
BeginPlay. Zero pauses additions. `LevelStreamingUnregisterComponentsTimeLimit`
defaults to 1 ms for removal. A nonpositive removal limit makes removal
synchronous. Loading, instancing and the per-tick cell admission limit are
independent of these timers.

The World checks the corresponding allowance before starting or resuming
incremental work. It charges elapsed time including callbacks, even when an
operation yields. A batch may exceed the remaining allowance. Observe
completion through the level delegates or the state of the required
components. Batch sizes and the number of updates can vary.

Registration and removal can span updates. In a playing World, BeginPlay
follows component registration for the Level. Departing actors receive EndPlay
after incremental unregistration. Detachment releases any registrations
restored by callbacks.

| Phase | World queries and gameplay | Render and collision |
| --- | --- | --- |
| MakingVisible | All attached actors can be found. Each actor becomes tick eligible after its own BeginPlay. | Components register incrementally. Partition cell primitives stay hidden. |
| LoadedVisible | The shown event follows completed registration and any required play dispatch. | Registered components participate normally. |
| MakingInvisible | Withdrawal excludes the Level from iteration and tick scheduling. Timers can still run on live objects. EndPlay follows incremental unregistration. | Partition cell primitives hide when removal starts. Resources may remain until each component unregisters. |
| LoadedNotVisible | The instance retains identity without participating in the host. | Streaming registrations have been released. |

World Partition cells allow [primitive drawing](../Rendering/Scene/StaticMeshBatchPublication.md#capture-and-update-rules)
when the Level finishes joining the World. At that boundary the Level calls
`FSceneInterface::UpdateLevelVisibility` with its runtime key and `true`.
It sends `false` when withdrawal begins, before incremental unregistration
and the eventual Hidden event. Each runtime instance has its
own key even when two cells share a source map. A proxy waiting for resources
can appear later. Direct placements, lights and collision keep their usual
registration behavior.

Visibility can be withdrawn from a loaded callback or while awaiting admission.
The Level remains detached in both cases. Entering `MakingVisible` starts
World association immediately. Once started, registration and any required
BeginPlay finish before normal demand can reverse the operation. A withdrawn
request can therefore produce a shown event followed by a hidden event in the
same update if budget remains. No rendered frame has to separate those events.
Removal also finishes before renewed demand can reattach the instance.
Forced unload after a fault or during
shutdown drains partial work without announcing visibility for an unfinished
addition. Startup and editor mounts run without the ordinary limit.

Callbacks, relationship repair and whole-actor unregistration can exceed a
time limit. Instance duplication and transform setup run outside these limits.

Each World also owns one synchronous `FPhysicsScene`. Primitive components
publish and retire query bodies on registration and unregistration, even
when there is no render scene. Gameplay
uses the World trace, sweep, and overlap facade rather than enumerating
components or borrowing scene storage. See [Runtime Collision](../Physics/Collision.md).

Hosts explicitly initialize [World subsystems](WorldSubsystems.md) before
Level attachment. Services survive Level changes; attachment notifications
precede component registration and detachment notifications follow unregistration.

An initialized empty World has a persistent level with no actors. An editor
workspace can also have no current World. In that case scene panels remain
available and level-dependent editing actions are disabled.

Scene persistence stores the actor list, component relative transforms, attachment parents, and camera projection settings. Attachment children and world transforms are derived. After package fields are applied, `DLevel::PostLoad` validates ownership and attachment cycles, rebuilds child lists, and recalculates world transforms before the package load is published.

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

## World Partition configuration

Choose **Edit > Level > Enable World Partition** for the root map. Select the actor
itself in Details and edit `bIsSpatiallyLoaded` under **World Partition**.
Clear actor selection to edit the grid or switch to **Streaming budgets**.
Save the map to persist these changes. Maps with no partition keep their
normal persistent actors regardless of the flag.

`AActor::bIsSpatiallyLoaded` defaults to true. Player starts, directional
lights, sky lights and volumetric clouds default to false so they are
available before any cell loads. Clear the flag on other actors that must
remain available, including providers that initiate streaming. The editor
stores the flag on each actor. Use `GetIsSpatiallyLoaded()` and
`SetIsSpatiallyLoaded()` in native code. PIE and Cook read the current level
membership and flags when generating cells. Later changes require regeneration.

`DWorld::CreateWorldPartition` creates a `DWorldPartition` with a
`DWorldPartitionRuntimeHashSet` and a `DRuntimePartitionLHGrid` main layer.
Maps saved with `DRuntimePartitionGrid` retain fixed-size placement at level 0.
The map owns this object graph. The grid holds `CellSize`, `GridOrigin` and
`bIs2D`, and inherits `LoadingRange` from `DRuntimePartition`. Access the
layer through `DWorldPartition::GetRuntimePartition()`. Loading and activation limits
remain per world partition. Maps without a partition need no conversion.

### Preview selected actors

In the editor viewport, enable **Overlays > World Partition Selection**
on a partitioned map. Cyan outlines show selected actors' XYZ streaming
bounds. A point marks an actor with no extent. Dashed orange outlines show
the assigned grid cells after hard references are grouped. A 2D grid draws
each footprint at the midpoint of the cell contents' height range. A 3D
grid draws the full grid box. The viewport badge shows the cell name,
a count for multiple cells, residency status or a generation error.

The preview defaults to off. It refreshes on selection and completed editor
transactions, including undo and redo. Reselect after changes made outside
transactions. PIE's **World Partition Cells** overlay shows actual content
bounds and streaming states separately.

## World Partition actor references

Project Cook and PIE startup follow persistent hard object references from
Level actors and their reachable subobjects. The shared walk skips known
scalar, byte, blob and soft fields. It still visits containers, nested
structures and custom serializers under the applicable editor-only filter.
A reference to an actor-owned component connects its owning actor. A single
directed reference joins both actors into one residency group. Chains and
cycles share the same group. During cell generation, persistent weak fields
join the same group so their targets resolve at cell load. They do not
keep objects alive through GC. Transient fields and soft paths do not
establish residency. A hard edge between a spatial actor and an
always-loaded actor fails Cook or PIE startup with both object paths.

`AActor::GetStreamingBounds()` combines the world-space bounds of eligible
owned primitive components. Other scene components such as splines and local
lights contribute when no primitive supplies bounds. With no valid component
bounds the actor location becomes a point box. Mesh bounds include instance
transforms and spline mesh deformation. Shape components use conservative
bounds. Editor-only, transient and target-excluded objects do not contribute.
A custom scene component or actor may override `GetStreamingBounds` to supply
world-space bounds for its geometry.

Cook and PIE combine the XYZ bounds of linked actors. Each group stays
together in one cell and all actors in that cell share its lifetime.

## Hierarchical grid placement

Level 0 uses `CellSize`. Each coarser level doubles the cell width. LHGrid
selects the finest width at least as large as the longest side of the group.
It then tries one finer level. If the group extends past that cell by less
than one quarter of the **base** width on every active axis, it uses the
finer level. With a 40 m base width, a group from X = 0 to 89 m can use an
80 m cell at the world origin. Extending it to 90 m selects a 160 m cell.

The group center selects the cell relative to `GridOrigin`, rounding down
even for negative coordinates. With `bIs2D` enabled (the default), only XY
affect the level and coordinates. Disable it for XYZ placement. Both modes
retain full XYZ content bounds. Runtime queries use those bounds and the
source radius independently of the placement level.

Cook and PIE identify cells by level and coordinates, for example
`L0_X-1_Y0` or `L2_X0_Y0_Z1`. Rebuild cooked partition maps and their
generated packages together when switching from the old cell names.

Cook and PIE call `WorldPartition::GenerateStreaming` to select persistent
actors in Level order and group spatial actors by hard references.
`DRuntimePartitionGrid::GenerateStreaming` places each group in one cell and
returns descriptors in level and coordinate order. Both paths use the same cell names
and actor GUID order. The generated package path determines cell identity.
Actor GUIDs enter the Cook fingerprint without a second actor list in the
runtime cell. PIE builds cells under the private play hash, attaches a transient
source World snapshot to each streamer and validates the graph before publication.

Cook temporarily populates the source hash, substitutes the persistent actor
list and hides spatial subtrees. It restores the list and flags and releases
the temporary catalog and index on success, failure or cancellation. Authored
placements remain unchanged. The cooked map persists cells and streamers.
Each streamer's soft World reference points to a separate generated package.
Requests, instance Worlds, policy and spatial index stay transient.

Cook and PIE copy all actors in a cell with one object identity map. Each
streamed Level instance resolves hard references to its own actors and components.
Unloading retires the instance together. Reloading creates new objects and
restores their internal references. Runtime code retaining an observation across
eviction can use a weak pointer to detect retirement.

## World Partition streaming sources

World Partition collects one game-thread source snapshot per streaming
update. The local player controller uses the view target's
`GetActorEyesViewPoint` by default. Camera offsets do not move the loading
center unless `bUseCameraAsStreamingSource` is enabled. Gameplay can override
`GetStreamingSourceLocationAndRotation` for another policy, override
`GetStreamingSource` for a custom source or disable `bEnableStreamingSource`.

New partitions start at the world origin with 40 m cells and an independent
80 m `LoadingRange`. Sources without an explicit radius use the current range
on every update. An explicit zero radius tests a point. In PIE, enable
**World Partition Cells** to draw XY footprints at the midpoint of each
cell's height range in 2D, or full content boxes in 3D. The overlay defaults
to off.

Attach a `DWorldPartitionStreamingSourceComponent` to an actor for another
independently movable source. Its position follows the actor. Disable
`bUseGridLoadingRange` to specify `Radius` in world units. Set `TargetState`
to `Loaded` for hidden preloading or `Activated` for visibility. The component
registers with the owning World's `DWorldPartitionSubsystem` and can be
enabled or disabled at runtime. Custom providers implement
`GetStreamingSource` for one source or append multiple
sources in `GetStreamingSources`. Pair `RegisterStreamingSourceProvider` with
`UnregisterStreamingSourceProvider` before destroying a native provider.

PIE duplicates the authored partition settings. The runtime hash indexes
generated cell content bounds independently of placement order. Regenerate
cells to change their membership or bounds.

In 2D, the source disk intersects the cell's XY rectangle. In 3D, the source
sphere intersects its XYZ box. Touching counts in both modes. Set `bForce2D`
on a source or its component to query all heights in a 3D partition.
Nonfinite positions and nonfinite or negative radii are ignored.

`DWorldPartitionRuntimeHash::ForEachStreamingCellsSources` reports each
matching cell, target state and distance once per source.
For each `DWorld::UpdateLevelStreaming()` pass, a private
`FWorldPartitionStreamingPolicy` merges the hits, writes the WP streamer
targets and orders pending work. World samples demand and WP limits before
advancing ordinary placements. Source changes in level callbacks take effect
at the next sample. World advances both kinds of entries through the
`DLevelStreaming` state machine and asks the policy for permission when a
cell is ready to start loading or activation.

World keeps one transient set of participating WP streamers. It includes
unadmitted requests, hidden residents and withdrawals still in progress.
A streamer leaves after demand ends and it reaches Unloaded. Shutdown retires
these participants and ordinary placements. The hash retains the generated
cells and their streamers independently of participation.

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

`DWorldPartition::MaxLoadingStreamingCells` defaults to four. Each streaming
pass subtracts outstanding cell loads from this limit. Activation and preload
requests share the remaining allowance. Each new load consumes one slot for
the entire pass, including a PIE cell duplicated synchronously. Completion
and cancellation free capacity for the next pass. Lowering the limit lets
existing loads finish. Zero allows unlimited loading. Direct placements
use their own requests outside this budget.

`DWorldPartition::MaxCellActivationsPerFrame` limits how many ready cells
can start their hidden-to-visible transition per World tick. The default is
one. Zero prevents new starts. Already admitted cells can continue to
register, hide and unload. Repeated updates within a tick share this limit.
The policy checks admission at the start of association, including when a
load completed in the same update. An exhausted World time budget leaves
the activation allowance untouched. A ready cell waits detached until both
budgets permit the start.

The scheduler favors activation over preload and nearer cells within a
target state. Distance to content bounds uses XY for projected queries and
XYZ otherwise. A cell finishing removal must compete for activation at
its new priority. Loads can finish
in any order. Use streamer visibility events to track readiness.

See [Incremental streaming work](#incremental-streaming-work) for the
separate work allowance.

## Engine World Contexts

One active editor engine owns the editor session and its services.
The engine tracks hosted editor, PIE, preview and game Worlds in weak
contexts. `GetWorldContexts()` and `GetWorldContextFromWorld()` return
borrowed views. Reacquire them after registration or removal. Each host
retains the active World and separate owners retain inactive Worlds.

Game travel selects the destination before `InitWorld()` so scene and subsystem
callbacks see the new World. Editor map preparation and PIE initialize before
selection. In both paths the host context exists before subsystem callbacks.
An independent World can initialize without a host. See [World subsystems](WorldSubsystems.md#initialization-and-shutdown).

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
single shared editor transaction history. The host closes admission for
registered Worlds when shutdown is requested and runs exit at a safe point. After retiring editor
consumers, Engine shuts down any remaining registered Worlds before engine
subsystems, including initialized Worlds that never became the active World.

## World Play State

`DWorld` publishes one authoritative game-thread play state:

```text
Stopped (live) -> Starting -> WaitingForBeginPlay -> DispatchingBeginPlay -> Playing
Any active state -> Stopped (closing)
```

The runtime lifecycle is component registration and initialization, World
BeginPlay, Actor and Component BeginPlay, admitted Tick, Actor and Component
EndPlay, then component uninitialization and unregistration.

`DWorld::HasBegunPlay()` becomes true once the initial Actor pass completes.
`IsActorPlayActive()` includes the pass itself so nested spawns, overlap
tracking can participate before the World reaches Playing. A travel request
inherits play intent even when the current World is waiting for Actors.
Actors spawned before the pass join it. During the pass and normal play, the
spawn path dispatches BeginPlay exactly once before returning. Spawn is
rejected while ending play.
Each initialized World admits one play lifetime. EndPlay permanently closes
startup, spawn and tick admission even when play has not begun. Repeated
EndPlay is idempotent. A stopped World is eligible for initial startup only
while it is live. Check `IsShutdownRequested()` for teardown.

Actor and component `EndPlay(EEndPlayReason)` callbacks receive the cause
of the current play interval ending. Overrides forward the reason to their
base implementation. Explicit destruction sends `Destroyed`. Hiding a
streamed level sends `RemovedFromWorld`. Showing it again starts another
play interval on the same objects. After streamed levels leave, actors
still playing in the persistent level receive the host reason. Map replacement sends
`LevelTransition`, stopping PIE sends `EndPlayInEditor`, and host shutdown
sends `Quit`. A plain `World->EndPlay()` also defaults to `Quit`.

`AController::Possess` and `APlayerController::SetViewTarget` are synchronous
commands. Callers query `GetPawn`, `GetController` and `GetViewTarget`.
`DWorld::TryStartPlay` returns `std::expected<void, std::string>` to pass a
startup failure directly to the host. Success means the World completed its
startup callbacks without a stop request. A game mode may still be waiting
to start Actors. Use `HasBegunPlay()` to check for completed Actor startup.
An invalid or recursive call is rejected without disturbing an active operation.
After startup is admitted, a setup error, exception or stop request closes that
World. The host reports the error and calls `CleanupWorld()`. Any further PIE
session or map request creates a fresh World. Startup does not recreate a
previous World or restore the destination to its pre-play contents.

Process placement of World Tick and the GameThread completion pumps is defined
by [Runtime Lifecycle](../Application/RuntimeLifecycle.md).

## World Operation Boundaries

On the Game Thread, an unpaused World tick advances timers before input
preparation, even before play. Once the World has begun play, the same tick
snapshots the levels whose tick registries it starts.
The frame ends those registries before timer dispatch, including on early exit.
`bInTick` prevents recursive frames and teardown of a running registry.

`bUpdatingLevels` prevents same-World reentry during root registration,
streaming, editor mounts and retirement. An attach callback can spawn Actors,
which register on publication. A different World can update independently.
Only streaming work can span frames. Starting play requires an idle World
because failed startup calls `EndPlay()` synchronously.

The editor blocks transaction replay during its own map operations, including
loading a placement's source and selecting the new current Level. Transaction
replay also has its own recursion guard. Selecting an existing Level requires
a live editor World and valid membership.

GameMode guards recursive player restart. Deferred Actor BeginPlay uses
the World play state. Neither needs a World-wide callback scope.

The owner calls `DEngine::ShutdownWorld` after callbacks and tick registry
work have returned. It runs these synchronous steps in order.

| Call | Effect |
|---|---|
| `BeginTearingDown()` | Close admission. This can happen earlier when the host receives a shutdown request. |
| `FlushLevelStreamingForShutdown()` | Cancel pending loads and retire streaming entries in reverse placement order, including partial visibility changes. |
| `EndPlay(Reason)` | End remaining gameplay and notify World subsystems. Streaming residency stays unchanged. |
| `CleanupWorld()` | Reset World timers, detach the persistent level, release subsystems and the render scene, and remove the World context. |

`ETeardown` tracks admission and resource lifetime. A `Live` World accepts work.
`Closing` blocks new work while the owner finishes shutdown. `Cleaned` prevents
a second release even after a failed initialization. Subsystem initialization
alone cannot distinguish a fresh World from one already cleaned.

`TryStartPlay` enters `Starting` before spawning the game mode. This blocks
recursive startup while creating the player. A failure during this phase
closes the World and clears role references without sending subsystem EndPlay.
The World enters `WaitingForBeginPlay` before subsystem callbacks and may
remain there while idle. Play state becomes `Stopped` before World EndPlay callbacks. Editor
structural commands and history replay check both play state and shutdown intent.

Gameplay callbacks request PIE stop or host shutdown. The host retains the
World until it can run the sequence at idle. Closing admission stops forward
input, Actor and timer dispatch. Admitted subsystem notifications and generic
Tickable batches finish. World callbacks must not drive synchronous exit.

An unpublished World cleans up after initialization unwinds if its host
closes or creation fails. GC calls `BeginDestroy()` while the marked graph
still exists. This also handles unhosted Worlds that still need to end play.
The host schedules GC after callbacks return. Finish-destroy readiness is
checked after `BeginDestroy()` and cannot protect a running callback.

World exit logs Actor callback failures and continues dispatch and subsystem
notification. A fault before the Actor base call still ends remaining
components. EndPlay includes marked actors and components still present in
the graph, preserving the original exit reason during GC. Level cleanup
does not dispatch another EndPlay.

A callback can request host shutdown
and let the host act after the operation unwinds. Map changes replace the
World through the host. A Level from a different World can only join via
the placement lifecycle.

World callbacks request GC without executing it. The host collects only after
complete operations have returned. Leaving an operation never runs collection. Explicit garbage marking still invalidates
objects immediately, so dispatch must continue checking for retired objects. The
[Runtime Lifecycle](../Application/RuntimeLifecycle.md) owns the process GC boundary.

## Player views

On possession, the local controller selects the first persistent Level
`ACameraActor` with `bAutoActivateForPlayer` enabled, or the pawn if none
opts in. A streamed camera can become a target through `SetViewTarget`.
When a target leaves the World, the controller falls back to its pawn or
itself. Showing a streamed Level never selects a camera.

`GetPlayerViewPoint` asks the target to `CalcCamera`. The default actor
uses the first active, live camera component's `GetCameraView`, or its
`GetActorEyesViewPoint` with default projection settings. Actors can override
either hook. The eye transform defaults to the actor's location and rotation.
Worlds without a local controller can preview an explicitly activated camera.

## Gameplay roles and player restart

`DWorld::TryStartPlay(DClass* GameModeClass = nullptr)` checks admission
and reports startup errors to the host. A null class starts the World lifecycle
without creating gameplay actors. When a class is supplied, startup proceeds
in this order.

1. `DWorld::SetGameMode` spawns the authority GameMode and its selected
   `AGameState` in the persistent Level. `GetGameState()` is available to
   `AGameMode::InitGameState` before Login.
2. `DWorld::SpawnPlayActor` calls `AGameMode::Login`. The default spawns a
   local player controller. An override may reject login with an error.
3. The World binds the returned persistent-Level controller, spawns the
   GameMode-selected `APlayerState` with that controller as its gameplay
   owner and registers it in GameState. The Level owns both lifetimes.
4. `AGameMode::HandleStartingNewPlayer` can now read
   `NewPlayer->GetPlayerState()`. By default it calls `RestartPlayer`.
   A mode can defer Pawn creation until after BeginPlay without delaying
   player admission.

`AGameState::GetPlayerArray()` returns a read-only view of weak references
in admission order. Reacquire the view after membership changes. Only live
persistent-Level players in the same game or PIE World may join, once per
player. The player ID is a local object key valid while admitted. Never
persist it. Score starts at zero and rejects non-finite updates. A manually
spawned controller has no PlayerState. Possession transfers only the Pawn.
Pawn destruction, failed restart and retry preserve local identity and score.

Destroying the local controller retires its PlayerState during live play.
Destroying PlayerState removes its roster entry. Destroying GameState clears
membership and makes controller state unavailable. None of these operations
automatically replaces the removed role. Failed startup and World stop clear
role references and membership even if Actor BeginPlay never ran. A new
gameplay World creates fresh state.

Gameplay calls `AGameMode::RestartPlayer(AController*)` with the controller
to restart. The mode passes that controller to `ChoosePlayerStart`, spawns
a pawn if needed and requests possession. The result carries an error message
on failure. Read `Controller->GetPawn()` for the current pawn.
By default the first live `APlayerStart` in World query order supplies the
transform, even in a visible streamed Level. The persistent Level owns the
spawned pawn and controller.

`DWorld::BeginPlay` notifies World subsystems, then calls `AGameMode::StartPlay`.
The default implementation calls `DWorld::NotifyBeginPlay`. An override may
return immediately and call `Super::StartPlay()` later, including from an
unbound World timer. The host can stop the World while it waits. World
subsystems and timers run while waiting. The local player controller processes
input before Actor Tick starts. A Pawn accepts control intent only once it
enters play. Repeated notifications have no effect.

Worlds without a game mode notify Actors directly. The pass uses
`FActorRange` and leaves partially activated Levels to their own streaming
work. The World dispatches initial overlap notifications when the pass ends.
Callbacks may unpossess, replace or destroy the initial pawn. These gameplay
decisions do not fail startup. Closing admission during startup interrupts the pass.

| When | Pawn lifecycle |
|---|---|
| Default initial startup | Spawn at the start transform and possess before the World dispatches BeginPlay. |
| Restart with a pawn | Keep the current pawn, its transform and the current view target. |
| Restart without a pawn | Spawn at the selected start. The new pawn receives BeginPlay before possession. |

Pawn BeginPlay must tolerate a missing controller. Possession-dependent logic
belongs in the possession path. To replace a pawn, gameplay explicitly destroys
it or releases possession before restart. Unpossessed pawns stay in their Level.
A failed restart retires only a newly spawned candidate. The Level owns all
published actors, including those created during partial startup. EndPlay drops
the World's role references at the end of the operation. World cleanup detaches
Levels and unregisters components. The host releases the World and its actors together.

`AController::Possess()` and `UnPossess()` maintain both transient references.
Both actors must belong to the same active World. Possession can precede
BeginPlay, including across Levels and while a Level is becoming visible.
Changing controllers releases the previous controller through `UnPossess()`.
Hiding a Level before either actor enters play preserves the pair. Unloading
the runtime instance allows GC to clear the remaining actor's reference.

A departing pawn calls `DetachFromControllerPendingDestroy()` during EndPlay
or from `OnActorDestroyed()` for explicit destruction. `DLevel::DestroyActor()`
invokes that hook once before EndPlay and component teardown, even when
the actor never began play. A departing controller releases its pawn through
the same controller API. Streaming removal routes EndPlay after incremental
unregistration. Actors that never entered play receive no synthetic EndPlay.

Possession uses the [player view policy](#player-views). Unpossessing switches
back to the controller only when the view followed that pawn. An independent
camera remains selected. `SetViewTarget(nullptr)` selects the controller.
`GetViewTarget()` checks the weak target against active World membership.
If the target has left or been destroyed, the controller selects its active
pawn or itself. Resolving the fallback replaces the old selection.

`APawn` owns a root scene component and accepts at most one finite, clamped
`FPawnControlIntent` per advancing tick. It consumes that value exactly once
before delegating to its single pawn-owned `DPawnMovementComponent` authority.
The abstract base movement component exposes velocity and semantic movement
dispatch. Ordinary Pawns require pending intent. [Character movement](../Gameplay/CharacterMovement.md)
opts into neutral updates on advancing ticks so gravity and braking continue
without a controller. The Character component owns grounding, jump and collision
policy. Games supply tuning and convert input to world-space requests.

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

World and Actor lifecycle dispatch follow the order of the actor and component
arrays. Callbacks can destroy later entries before their turn. World Actor
Tick also visits its snapshot in forward order.

World Tick receives an `FWorldTickContext`. On a tick admitted by pause or
single-step state, the local player controller translates the optional raw
`FGameInputState` snapshot into one source-neutral intent before the Actor tick
snapshot. A paused tick that does not advance produces no intent, and pending
semantic state is cleared at pause and possession boundaries.

During World EndPlay, Spawn is rejected before object allocation. An EndPlay
request during BeginPlay stops further admission and pairs entered callbacks
on unwind. Streaming visibility changes can still restart individual Actors.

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
destruction states. Both use a forward component snapshot. Owner, membership,
registration, retirement and play state are revalidated before publication.
Components added while an Actor is beginning or playing begin exactly once
through the add path.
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
Level of its World. Gameplay decides whether to possess another pawn after
removal. See [Gameplay roles and player restart](#gameplay-roles-and-player-restart)
for possession and [player views](#player-views) for camera selection. Hidden Levels contribute neither query results nor cameras, even while
their packages are resident.
