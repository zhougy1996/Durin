# Modular Features and Module Shutdown

Summary: Define named feature discovery, scoped provider access, and explicit native library release.

Modules: Core

Last reviewed: 2026-12-17

## Feature Contract

A modular feature derives from `IModularFeature`. The UE-style
`IModularFeatures` API registers providers by name and pointer, supports one
or more providers under each name, and exposes availability, indexed lookup,
and enumeration. `GetModularFeature<T>` selects the first implementation and
requires an available provider. A scoped list lock protects compound queries and
bounded use of borrowed pointers. Providers own their implementations.

Each feature name denotes one C++ interface contract. Use distinct names for
incompatible interfaces that can coexist. Modules can register directly through
`IModularFeatures` or use the free `RegisterModularFeature(Provider)` helper
with a declared `FeatureName`. The helper returns a move-only, single-owner
registration. Reset or destroy it before releasing the provider. Use the same
owner for registration and removal of a name and pointer pair.
`FModuleStartup` only reports the current startup module name for other systems;
it is not part of feature registration. Tests register features directly;
`FModuleTestHarness` remains separate test support for concrete module lifecycle.

Consumers can use `ForEachModularFeature<T>` for synchronous visitation or
`FScopedModularFeatureAccess` for a custom lookup and borrow. Keep provider
references within the scope. The caller owns exception handling.

`OnModularFeatureRegistered()` and `OnModularFeatureUnregistered()` expose
multicast delegates with the feature name and provider pointer. Subscribe with
`AddRaw`, `AddSP`, or `AddLambda` and disconnect with `Remove` or `RemoveAll`.
Notifications run synchronously on the mutation thread after the list update.
Like UE, raw registration deduplicates name and pointer, and raw operations
still notify on repeated registration or removal of an absent provider. The
single-owner helper acquires a token only for a new registration. Listeners should
return without throwing. Nested notifications are synchronous. Toolset providers
use these APIs as described in [toolset contracts](Tools.md).

Multicast removal and clearing skip callbacks that are still pending in the
current broadcast. A broadcast sees additions made before it began, including
when it is nested inside another broadcast. Removing a binding does not join a
call that already started. Use a shared-pointer binding or synchronize lifetime
externally when raw listeners can be destroyed on a different thread.

## Main-Thread and Safe-Point Contract

The registration helper, token reset and scoped access require the module-control
thread during startup and GameThread once its identity is installed. Bootstrap
establishes the registry on the control thread. Raw queries and mutations use
the recursive list lock. Callers using a provider over several operations hold
that lock until they have finished borrowing it.

Nested synchronous invocation is allowed. A stack scope tracks dispatch depth
and unwinds when a visitor throws. Any registry
mutation during scoped access is a contract violation, even for another provider, so
an enumerated set cannot be invalidated by reentrant registration or destruction.
The list lock serializes mutation with scoped access and notification.
Visitors and listeners must return without joining work that needs the list
lock.

`UnloadModule` called during feature dispatch returns false before entering
Shutdown or changing module state. `ShutdownModule` during dispatch is a contract
violation. Schedule these operations at a later safe point after the entire
feature call stack returns. A scope never waits for a worker or pins module code.
Modules supporting unload must independently stop producers, synchronize
workers and retained callbacks, unregister features, and destroy their resources
while code is mapped. Unregistration alone does not make unload safe.

## Module Lifecycle

The manager schedules lifecycle callbacks and owns native-library handles.
Modules own their services, feature registrations, tasks, and external callbacks.
There is no manager-wide retirement timeout, cancellation policy, resource drain,
or final owner audit.

```text
Registered -> Loading -> Active -> ShuttingDown -> StoppedMapped
Unloaded   -> Loading
StoppedMapped -> ShuttingDown -> Unloaded
```

`Registered` records have never attempted a load. Only those records may be
replaced during process-module admission. A failed load ends in `Unloaded` if
the manager holds neither an instance nor a library handle. A retained instance
or handle leaves the record `StoppedMapped` and blocks another load. This
includes resident libraries with a missing export and failed library releases.
Cleanup exceptions leave the record in `ShuttingDown`.

Load and shutdown execute on the module-control thread (the Game Thread once its
identity is installed). During `StartupModule`, `FModuleStartup::GetModuleName()`
returns the current module's `FName`. Nested startup restores the outer name
on return or exception. Each module owns its resources.

- `IModuleInterface::ShutdownModule() -> void` closes entry points, waits for work,
  and releases module-owned registrations and resources before returning.
- `IModuleInterface::CanShutdownModule() const -> bool` is a read-only module-owned
  safe-point check, defaulting to true. False postpones cleanup without changing
  state. Editor providers use it to require idle hosts before removing services;
  it does not perform cleanup or coordinate consumers in ModuleManager.
- `FModuleManager::ShutdownModule(Name) -> void` invokes that hook once, then marks
  the module `StoppedMapped`. It retains the module instance and DLL for staged
  process exit. An absent or already stopped module is a no-op. Shutdown requires
  CanShutdownModule to succeed and does not consult `SupportsDynamicReloading()`.
- `UnloadModule(Name) -> bool` is explicit runtime DLL release. It rejects wrong
  threads, feature dispatch, missing instances, invalid states, modules that have
  not opted into dynamic reloading, and active modules whose CanShutdownModule
  returns false. Those rejections leave the active module unchanged. Otherwise it
  calls the module's shutdown hook, destroys the instance while code is mapped,
  and releases the library. An already stopped instance is not checked for
  shutdown readiness or shut down twice. The manager
  has no consumer-retirement callbacks, code-lease counter or resource drain;
  provider registrations and cleanup belong to the module.
- `ShutdownModulesAtExit(DeferredModules) -> void` calls active modules in reverse
  order of **Startup completion**, skipping explicitly deferred and already stopped
  modules. It leaves libraries mapped for operating-system reclamation.

`SupportsDynamicReloading()` defaults to `false`. Shutdown during process exit is
independent of this capability. MeshBuilder, TextureCompressor and ShaderBuild
remain process-resident and use their ordinary shutdown contracts. VulkanRHI opts
in because RHI teardown destroys its backend and joins its threads before releasing
the DLL. A reflected
module without a complete native-type/object teardown protocol must not opt in.

Shutdown failure is a lifecycle contract error, not a recoverable retirement
result. Module assertions remain fatal, and thrown cleanup errors propagate out
of the manager with the instance and library still mapped in `ShuttingDown`.
The manager does not retry or resume the failed cleanup, nor release the DLL.
Callers must not catch an error and continue process teardown as if it succeeded.
Failed Startup invokes the module's Shutdown to clean partially initialized state;
Only successful cleanup of a module that supports dynamic reloading permits
destroying the instance and releasing the library. Other failed startups remain
`StoppedMapped`, since process-resident code may already have registered types.
Shutdown implementations must therefore tolerate partial startup.

Stopped and shutting-down instances are never returned by `GetModule` or
`LoadModule`. Only a physically unloaded instance can start a new load generation.

## Locking

The module-map mutex protects map membership and lookup snapshots. Feature
registration and dispatch are main-thread-only and have no registry mutex.
Module-map locks are released before logging or calling feature, startup, or
shutdown code. Modules synchronize their own worker-facing services separately.

## Asynchronous Operation Boundary

Returning from a feature visitor does not prove that asynchronous work has
finished. Each module stops its own producers during ShutdownModule, cancels or
waits the tasks it owns, and releases callbacks, results and resources. Core
does not register module task scopes, collect descendants, or pump selected
module queues. There is no shared operation-group replacement. Modules without
asynchronous work require no task-specific shutdown boundary.

Standalone futures and result-free events describe delivery/ordering, not producer
retirement. Detaching a readiness subscription or releasing a result does not
cancel or join provider work. Owners retain the accepted producer task/command
or explicit domain join through callback and capture destruction, independently
of an early result or observer-cancellation signal. Retained result views may
outlive service closure only with safe ownership of their data and deleter code.

## Specialized Registries and Explicit Unload

Domain registries retain their own class, identity, ranking, route, and generation
rules. Registration takes the provider or callback and returns an exact removal
handle; no module callback gate or module resource lease is propagated through
business interfaces. The module manager does not discover or drain stored callbacks, virtual objects,
custom deleters, copied function wrappers, feature entries, or tasks.

Explicit module shutdown and physical unload require a caller-established safe
point on the module-control thread (Game Thread after its identity is installed).
The caller stops dependent consumers and external dispatch before shutdown;
specialized callbacks must have returned and cannot race the unload. A callback
must not unload its own module, including through a reentrant UI or event path.
Request the unload and perform it at a later safe point instead. Feature tokens remove registration immediately and provide no wait operation.

Each owner is responsible for these boundaries, in dependency order:

- stop request producers, UI/event dispatch, timers, and external entry points;
- unregister exact handles to remove future lookup;
- cancel or finish accepted work and wait for callbacks and queued continuations;
- detach consumers and destroy retained plans, sessions, previews, providers,
  callable copies, and custom deleters while their code is mapped;
- release services only after their consumers have finished using them.

Registration removal does not invalidate an already copied callable or shared
pointer. A registry mutex serializes registry access, not execution after a
callback has been copied outside the lock. Consumers must release those copies
before DLL release. Metadata-only enumeration remains preferable when callers
do not need executable state. Specialized generation checks and thumbnail
session invalidation continue to govern their local resources.

`ShutdownModule()` completes the module-owned portion of this cleanup before
returning. Cleanup failure must throw so the manager leaves the library mapped;
logging an error and returning success is insufficient. Failed startup must
roll back any external registrations it published before propagating failure.
Modules whose consumers cannot establish this boundary must remain mapped.
Normal process exit stops modules in reverse load order and leaves libraries
mapped for operating-system reclamation.

Workspace registration stores the original workspace directly. The host closes
documents, releases integrations, and destroys external workspace references
before unloading the concrete editor module. Asset compiler handle reset removes
routes, stops admission, finishes accepted compilation, and calls provider
shutdown directly after external entry points have been stopped.

## External and Deferred Execution

A callback that launches work must leave it under the producing owner's control.
The owner stops submission and completes its actual cleanup before shutdown
returns. Task/event combinations are optional dependency tools, not a mandatory
module retirement protocol. General task completion does not release user-held
results or callbacks; their owner releases them explicitly.

Render commands are bounded submissions rather than registry entries, but
their callable storage still contains producer code. Every unloadable producer
must stop admission and call `FlushRenderingCommands` while its DLL and the RHI
backend remain mapped. If an object owns worker-produced GPU uploads, its
shutdown first cancels and waits the worker handles, then flushes accepted
render commands, then destroys publication state.

Process shutdown preserves this ordering mechanically. The general reverse-load
pass shuts down render-command producers while the task executors, rendering
thread, and RHI thread are alive. Launch stops the task system after this pass. `VulkanRHI` is explicitly deferred from that pass. After all
producer shutdown callbacks have flushed, Launch stops the rendering thread and
calls `RHIExit`; RHI exit flushes recorded commands, joins the RHI thread, drains
deferred resources and shuts down the backend on the game thread, deletes `GDynamicRHI`, and only then asks
the module manager to unload `VulkanRHI`. Failure leaves the backend module
mapped.

## Physical DLL Qualification

The unload contract is qualified with a test-only Windows DLL loaded through
the production `FModuleManager::LoadModule` path. Host-side observation uses
process-resident feature interfaces, POD lifecycle events, host-assigned fixture
instance serials, and `GetModuleHandleW`.
The host never retains a function pointer into the fixture after unload.

Successful qualification also registers a fixture-owned console callback and
checks that explicit shutdown removes it and destroys its capture before the
module instance is destroyed and its DLL unmapped.

Successful qualification proves a synchronous main-thread call returns before
safe-point unload, a module-owned Worker chain and destructor-sensitive capture
drain before module destruction, and the native image is absent after unload.
Worker observations use explicitly obtained process-resident callbacks, not
worker-thread registry access. Each reload must produce a fixture instance with
a higher serial. Thirty-two additional serialized cycles verify that
earlier instances publish no later events and images are physically unmapped.

Failure qualification runs irreversible cleanup failures in a separate process.
Active workers and retained typed results leave
images mapped in ShuttingDown. Wrong-thread and reentrant feature-call unload
are rejected before shutdown and leave the module Active; safe-point unload can
then succeed. Unit death tests enforce wrong-thread registry access and mutation
during dispatch. Feature callbacks never overlap module unload.

The dedicated native targets are `DynamicDllUnloadQualificationTests` and
`DynamicDllUnloadFailureQualificationTests`; both require an exact
target name and are excluded from ordinary aggregates.

## Scope of the Guarantees

Synchronous stack-local visitors need no specialized registration lifetime
machinery. Process-resident code also needs no DLL ownership token, but must
still obey object and service lifetimes. Neither an `IsModuleLoaded` query nor
a generation number proves that escaped executable storage has been destroyed.
Explicit unload correctness is the responsibility of the caller and owners;
the registry enforces main-thread dispatch and safe-point mutation only.
