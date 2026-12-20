# World Subsystems

Summary: Define native per-World service registration, ownership, lifecycle, Tick, and asynchronous retirement.

Modules: Engine, Core, DurinEd

Last reviewed: 2026-12-20

## Registration And Ownership

A `DWorldSubsystem` is a transient native service owned by one `DWorld`.
Implement a concrete reflected subclass and hold an `FWorldSubsystemRegistration`
in the providing module. Register during module startup, before affected Worlds
initialize, and release the registration during module shutdown. The descriptor
is an `FSubsystemDescriptor` naming the concrete `DClass` and providing module.
Dependencies are requested inside `Initialize(Collection)` using
`InitializeDependency<T>()`. An empty provider is reserved for statically linked native fixtures;
production providers name their actual module using `FModuleStartup::GetModuleName()`.

World types are `Game`, `Editor`, `PIE` and `EditorPreview`; the last two replace
the former PlayInEditor and Preview names while preserving their numeric values.
Play state remains independent of World type. Additional UE World types are not
introduced without matching host behavior.

`DWorldSubsystem::ShouldCreateSubsystem` checks the prospective World and calls
`DoesSupportWorldType(EWorldType) const` on the concrete class's CDO. The default
supports Game, Editor and PIE, excluding EditorPreview. Override this method to
admit a tool-preview service or restrict it to particular World types. Further
host conditions can override ShouldCreateSubsystem and must preserve the base
World eligibility check. Registration has no WorldTypes list or opaque policy.
Collision debug and material parameter collection services explicitly support
EditorPreview to retain their tool behavior. Tick capability is selected by deriving
from `DTickableWorldSubsystem`, independently of creation eligibility.

`FWorldSubsystemRegistration` publishes into the shared catalog under the World scope, and
`FWorldSubsystemCollection` snapshots descriptors once. Registration removal or
addition affects subsequent Worlds, without replacing existing objects or
changing live callback membership. Native `DClass` construction is the factory;
there is no reflected-class scan and no global subsystem instance.

The World reports collection objects through `AddReferencedObjects`. Each
object also has the World as Outer, but Outer alone does not retain it. Native
collection fields are absent from serialization, and `Transient` objects are
excluded from child duplication. PIE clones the Level and creates fresh
services. `GetSubsystem<T>()` performs exact concrete lookup, returns null for
absent or incompletely initialized types, and never constructs an object.
Registration, lookup, mutation, and lifecycle callbacks are game-thread-only.

Shared dependency initialization, failure cleanup and GC retention are owned by
[the common subsystem contract](../Engine/Subsystems.md). `DWorldSubsystem` derives
from `DSubsystem`; there is no World-specific subsystem state enum.
World eligibility, play and Level notifications stay in this adapter; Tick
policy belongs to Tickable. The collection uses its inherited Host reference
and does not keep a second World reference.
Typed World lookup rejects Engine and Editor subsystem classes.

## Initialization And Shutdown

Call `DWorld::InitWorld()` once before Level activation. Its
`FWorldInitializationValues` supplies the role (Game by default), optional
host, renderer and optional feature level. Without a renderer the World stays
scene-free. With one, initialization creates a scene and sets both
`DWorld::GetRenderScene()` and the game-thread `FSceneInterface::GetWorld()`
before initializing subsystems. The binding lasts through deinitialization.
Standalone renderer scenes have no World.

Package-owned Worlds pass the host explicitly. Otherwise initialization uses
the existing association or the direct Engine Outer. Hostless Worlds are valid.
The engine binds a weak context before service callbacks. The role is fixed
at binding or independent initialization. Context visibility does not imply
selection or service readiness.

A false result signals rejected binding, scene creation failure or retirement. Never activate a Level
after failure. Exceptions clean the World and propagate. Duplicate initialization
and reentrant entry violate the one-shot contract. `AreSubsystemsInitialized()`
reports collection state. World operation and shutdown gates still apply.

The collection checks creation eligibility per class before construction.
Dependencies initialize recursively when requested by Initialize; recursive
cycles assert, while unavailable dependencies return null for the consumer to check. Repeated
registration of an existing class reuses its instance.
Initialization dependencies do not create arbitrary Actor Tick prerequisites.

Only fully initialized services become visible to subsystem lookup. Initialization exceptions
propagate after cleanup. On failure, the failed object receives `Deinitialize` too,
then predecessors unwind in reverse order. Collection references
are released for ordinary GC, and `AreSubsystemsInitialized()` becomes false. A travel host
releases any selected failed destination. Cleanup and other lifecycle callbacks are `noexcept`.

`BeginTearingDown()` closes admission. Only an explicit `CleanupWorld()`
requests resource release. It executes immediately at idle or at the end
of an active World operation. Cleanup ends play,
unregisters Level components, detaches the Level, deinitializes services in
reverse order, and clears the render endpoint. Services remain lookup-visible
for Actor EndPlay and component unregistration. Completed shutdown is idempotent,
and shutdown after partial failure is safe. World cleanup completion is tracked
by the World itself: a collection already cleaned after an initialization
exception does not skip World resource and context teardown. Reinitialization is not supported.
The request does not cancel collection initialization. An already-started batch
finishes normally unless a callback throws, with external admission closed.
Host shutdown retires registered Worlds during host exit. An unpublished
World cleans up at the initialization boundary if its host closes. External
consumers validate World retirement and clear their own endpoints.
Hosts call `CleanupWorld()` explicitly. Component unregistration cancels
[pending instance changes](../Rendering/Scene/SceneRepresentation.md#deferred-instance-publication).
After subsystem deinitialization the World checks that the set is empty,
clears the reverse link, calls `Release()` once and drops its scene handle.
The renderer queues physical destruction behind pending commands.
`DWorld::BeginDestroy` provides fallback cleanup. Selecting another World
during PIE preserves the editor World's binding.

World subsystem destruction does not shut down its World or wait for World
finish-destroy readiness; the World owns service cleanup.

## Play And Level Boundaries

For roots and streamed placements, `OnLevelAttached` sees the Level in
`GetLevels()` before the registration pass. `OnLevelDetached` runs after
unregistration with membership already withdrawn and `Level.GetWorld()`
still bound. This pairing also applies to a registration failure after the
attach batch. See [scene membership](LevelSystem.md#scene-membership).

Native gameplay bootstrap first validates and creates/possesses its gameplay
roles. Failure at this point produces no subsystem play callbacks. Then services
receive `OnWorldBeginPlay` in initialization order. Actors spawned by those
callbacks remain stopped until all service callbacks finish; the World then
snapshots the complete Actor list and dispatches Actor BeginPlay. Each service
receives one reverse `OnWorldEndPlay`, after Actor EndPlay and removal
of native session Actors. The same service can observe multiple play lifetimes.

Begin/End and Attach/Detach notifications are complete batches over fixed
membership. A callback may request EndPlay or retirement,
but cannot interrupt the current batch or destroy its resources. The World
checks admission after the batch, before starting Actor BeginPlay or component
registration. An interrupted BeginPlay returns an error and pairs the entire
Begin batch through reverse End notification. Bootstrap failure before entering
the Begin batch produces no End notification. World play state and the attached
Level guarantee pairing; the collection keeps no per-service playing/attached flags.
An admitted generic Tickable batch also completes
before owner cleanup; explicitly disabling or unregistering a later Tickable still prevents its callback.

World operations define the non-reentrant execution boundary. Persistent level activation and suspension
reject operation reentry. EndPlay and cleanup requests stop forward work immediately.
The World drains those requests after the current operation's work and
Tick registry cleanup, before returning to idle. Input, Actor, Component, and Subsystem extensions
inside that operation obey the same rules. Nested synchronous BeginPlay and
World Tick cannot start a new play lifetime or frame. See
[World Operation Boundaries](LevelSystem.md#world-operation-boundaries).

Attachment sets the Level's World endpoint and notifies services before
registering existing components. Detachment unregisters components first,
notifies all services in reverse order while the old Level is
still identifiable, then removes its World endpoint. Services release
Level-derived references on detach and survive World suspension. The World
retains its persistent level through GC. Callbacks request collection
for a later safe point; synchronous collection inside the complete World operation
is diagnosed and Try refuses. This also applies to standalone Worlds without
EngineLoop: their owner may collect after initialization, Tick or cleanup unwinds.

## Tick And Work Retirement

Ordinary `DWorldSubsystem` has no Tick API or enabled state. Derive from
`DTickableWorldSubsystem` and implement `Tick(float DeltaSeconds)` for per-frame
work. This follows UE's [UTickableWorldSubsystem](https://dev.epicgames.com/documentation/en-us/unreal-engine/API/Runtime/Engine/UTickableWorldSubsystem)
lifecycle: overrides of `Initialize(Collection)` and `Deinitialize()` must call
Super. Initialization enables ticking; deinitialization disables it.
BeginDestroy diagnoses missing deinitialization instead of performing it. `IsInitialized()` reports this state. `IsAllowedToTick()` checks
initialization before other tick queries. This compatibility hook is final;
override IsTickable for dynamic conditions. Tickable subclasses call
Super::Initialize before fallible work; failure after that call still receives
paired Deinitialize. Initialization state is private and pairing is checked.
The World owns safe dispatch and cleanup boundaries; this state does not replace
owner admission or allow callbacks to destroy their host.

DTickableWorldSubsystem also inherits FTickableGameObject. It starts unregistered
with Never, registers during Initialize, and unregisters during Deinitialize.
The default GetTickableTickType is Conditional for initialized instances and
Never for CDOs or uninitialized instances. The subsystem collection owns retention and lifecycle, but has
no Tick dispatch responsibility.

Services participate in the [generic Tickable dispatcher](../Engine/TickableObjects.md),
once per admitted World Tick after Actor/Component groups and timers.
Initialization dependencies do not guarantee Tick order. There is no descriptor
TickGroup, Actor prerequisite, or per-frame enabled snapshot. Conditional objects
query IsTickable immediately before dispatch, so an earlier callback can change
a later object's eligibility in the same frame. GetTickableGameObjectWorld
returns the owning World.

Initialized Game and PIE Worlds tick services even without a Level or BeginPlay,
and continue after EndPlay. Editor and EditorPreview require
`IsTickableInEditor()` (default false), independently of
`DoesSupportWorldType()`. Paused gameplay requires `IsTickableWhenPaused()`
(default false), unless editor-process opt-in independently admits the object; a gameplay single step admits one normal tick. DeltaSeconds is
the validated World delta multiplied by TimeScale. Ticking while paused uses
that delta only for opted-in services. During PIE the host ticks the editor World only
for an explicitly displayed editor view. It resumes regular service ticks on
return to the editor. See [Tickable objects](../Engine/TickableObjects.md).

Pending EndPlay, World teardown, or host retirement prevents
entry into a new Tickable phase. A request inside an admitted Tickable batch
does not interrupt its remaining eligible objects. The World operation retains
resources through the batch and applies cleanup on exit. Subsequent admitted frames can tick retained
services after EndPlay. Complete lifecycle notification batches retain
their existing pairing contract. Actor/Component scheduling remains governed by
[Tick Scheduling](TickScheduling.md).

Each service owns cancellation for its asynchronous work, using the existing task
or tool cancellation APIs. Capture detached CPU inputs and consumer-owned tokens;
never capture a subsystem, World, Level, or host endpoint for Worker access.
Game-thread completion checks cancellation and the original World's shutdown state
before publishing. `Deinitialize` cancels work, unregisters external callbacks and
releases owned resources. Module-provided task callables additionally use the
module-owned async operation scope so code and retained results remain audited.
See [work and code lifetime](../Engine/Subsystems.md#work-and-code-lifetime) for
shared cancellation and draining requirements. This framework owns no scheduler
or worker threads.

## Collision Debug Service

Engine registers `DCollisionDebugSubsystem`, whose applicability includes every supported World type. It owns debug
enablement (default false) and the last recorded hit. World query and debug
facades retain their signatures and snapshot limits. Disabling debug, Level
detachment, and shutdown clear the last hit; detach preserves enablement for
the next Level. Physics scene ownership and component/body registration stay
in their existing owners. See [Runtime Collision](../Physics/Collision.md).
