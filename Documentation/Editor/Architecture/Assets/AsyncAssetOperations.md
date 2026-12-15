# Async Asset Operations

Summary: Define completion, persistence, and UI ownership for nonblocking editor asset mutations.

Modules: TextureCompressor, AssetForgeBuiltins, AssetTools, DurinEd, TextureEditor, StaticMeshEditor, Engine

Last reviewed: 2026-12-02

## Ownership Layers

Asynchronous asset work crosses three independent concerns:

1. Asset-family compilation domains schedule typed work and return typed products.
2. AssetTools advances registered import operations; DurinEd owns task data,
   completion storage and managed results.
3. A family editor sequences typed completion, package save and diagnostics.

Typed compilation domains retain their own workers, priorities, cancellation,
and metrics. Direct standalone-family import performs synchronous detached
preparation and explicit setter application or delegates only build work to its typed family
domain. Shared asset import uses `DAssetImportTask` with an async result supplied by the scene importer.

Texture2D imports commit authored Source/settings/import metadata on the
GameThread and then start independent DDC work. Compiler completion follows
[Asset Compilation](../../../Runtime/Assets/Build/AssetCompilation.md#texture2d-completion).
Request identity and cancellation remain compilation concerns. Texture requests
are serialized per object: a mutation cancels and finishes its predecessor before
changing source/settings. That mutation boundary may block; detached preparation
and the newly submitted build remain asynchronous.

CPU task construction follows the direct-return
[task contract](../../../Runtime/Core/TaskSystem.md): valid ordinary work queues
under scheduler saturation. Family managers retain request-count, compute and
payload budgets before submitting work. These owner limits remain legitimate
domain rejection or pending states.

Every owner must reap completed tasks, including tasks that return a business error or cancellation, even if the optional publication observer never runs. Loading flags, request reservations
and serial records are settled once on the owner thread. Shutdown stops new
requests, cancels or drains accepted tasks, then releases captures and module
code. Thumbnail decoding retains the unique result until this owner-side reap;
current serials alone may publish an upload.

## Asset Import Sessions

AssetForgeBuiltins owns the glTF form; LevelEditor owns the FBX form. Both use
`FSceneImportPreview` to configure `DAssetImportTask` and submit through
`IAssetTools::ImportAssetAsync`, which returns the accepted run's `FImportResult` or the admission error. This entry point requires an asynchronous adapter. Batch callers use `ImportAssetTasks`, which also supports synchronous factories. AssetTools advances accepted imports each frame. Each submission owns its active background task. The owner thread polls for completion on each tick, resolves output destinations after source preparation, and consumes the build result before creating candidates. A submission with a prepared snapshot starts at output planning. The FBX form explicitly selects
`MeshMode = EAssetImportMeshMode::Combined`; the shared session defaults to split outputs. Selecting a
source starts detached capture, dependency discovery and scene decoding. The Ready
phase exposes `PreviewOutputs` for all selected outputs, material configuration
and collision diagnostics using the retained source snapshot and parsed scene.
Both forms use this result; destination and material changes do not decode
geometry again. Coordinate changes create a new session. The worker builds from the captured bytes even if a source file changes after preparation. Preparation retains one bounded
source closure per session and builds products serially to avoid unbounded parallel
texture memory growth.

Workers construct only detached mesh and texture products. Material policy, asset
lookup, candidate creation, dependency binding and graph publication remain on
GameThread. The session yields between candidate operations and observes material
completion with `HasPendingMaterialCompilation`, including canceled requests awaiting
owner-side reap. It does not finish pending compilation from normal UI ticks.

Candidate preparation advances one output per tick. The first pass creates or reuses each candidate. The second pass follows the same order to bind dependencies and validate the private outputs. Both passes report the current output path and its zero-based index. Subsequent owner-thread stages wait for material compilation, acquire and retire the publication transaction, await each requested package save, and release candidates before delivering the report and objects.

Independent scene tasks may prepare private candidates concurrently. After compilation,
the game thread rechecks target occupancy and mapped material identity,
then admits and commits the complete graph without yielding. If another graph
transaction is active, an editor-driven task waits for retirement or cancellation
and rechecks destinations and mapped materials before retrying. An explicit blocking
task wait reports a busy publication if its owner still needs the game thread.
Committed packages are marked Dirty. Optional persistence
then uses ordinary `DPackage::SaveAsync` tasks; graph preparation never spans disk
I/O. Save failure or cancellation preserves all imported live assets. The import
report separates `ImportedPackages` from optional `SaveResult`; ordinary package
saving provides retry. Reference refresh and render fences settle before retirement.

Progress reports the active phase, activity and available work counts. Cancellation
keeps ticking through worker completion and unpublished candidate cleanup. The explicit cancel action targets the observed operation. Closing the progress
view detaches observation and lets an accepted task finish in the background. Worker captures never
refer to widgets. Headless callers use the same task entrypoint; `GetObjects`
delegates a blocking wait to the import manager. The manager advances only the requested submission. Polling never advances work.
The file-list entrypoint waits for concrete successful outputs even when async
preparation is permitted. Provider retirement stops admission, cancels/drains its
accepted tasks and clears callbacks before module code retires. Task data and
completion storage belong to DurinEd; the adapter registry/tick lane belongs to
AssetTools, with no reverse dependency on concrete format modules.

Configuration attaches an immutable preparation to task options. Selection changes
create a new plan from the shared decoded document. Preview destruction joins only
its own pending preparation. Each accepted adapter submission exposes progress, cancellation, completion notification and its final report through `DAssetImportTask::GetImportResult()`. The `FImportResult` handle identifies one run. Its `WaitUntilDone()` delegates to the manager while pending and returns immediately once complete, including after task reuse. `GetReport()` exposes the `FAssetImportReport` for that run. DurinEd publishes the final report and imported objects before invoking the completion callback. `GetImportedObjects()` is nonblocking and returns an empty list until publication. Retaining the handle keeps these objects alive across task reuse and retirement. Shared options retain the captured inputs for each submission. Only the
AssetTools editor tick or an explicit `GetObjects` wait advances execution.
`FImportResult::OnDone` accepts one owner-thread observer per run, including failed
and canceled runs. A new registration replaces the pending observer, and an empty
callback detaches it. Registering after completion invokes the callback immediately
with the finalized result. Callers may read its imported objects inside the callback
and resubmit the same task after notification returns. Dialogs detach on close and
perform popup rendering on their next draw.

Source decoding, product construction and staged writes are nonblocking in the
interactive path. Texture mutation may wait for a canceled predecessor to retire. Material policy checks, individual package
capture and atomic graph commit remain owner-thread operations; the session does
not claim a hard frame-time bound for a single large package.

Duplication returns the new live object and performs no saving. The caller saves
its package separately. Saving failures retain it for ordinary retry, without
another duplication or graph discard.

## Typed Adapters and UI

Editor async consumers call `SavePackageAsync(Package, Args)`
and retain `Tasks::TTask<FSavePackageResult>` directly. Immediate rejection is a
completed task containing the original failure, with no separate admission output.
The Task represents final persistence and Registry disposition. Texture import
polls `IsCompleted`, reads the result and releases observation after processing it.
Consumers read the native write result without an editor result adapter. The
batch owner presents its successful assets once. There is no editor save-operation
object, result cache, separate completion protocol or synchronous batch-test bypass.
Normal host ticks advance the GameThread continuation. Headless hosts explicitly drain saves as
specified by [Package persistence](../../../Runtime/ObjectSystem/PackagePersistence.md#operation-lifetime-and-completion).
Only a completed save Task can confirm persistence; submission
admission and disk-only waits do not confirm publication.

`PrepareTexture2DImport` and texture source translation return `std::expected`
with owned detached values and diagnostic strings. Failure exposes no prepared
value; decoding and validation remain silent. Texture2D reimport returns
`FReimportResult` with `EReimportResult` after committing its authored candidate.
`PostEditChange` triggers the independent derived-data build. DDC failure
or cancellation does not undo the import. Factories do not save; the manager
records optional persistence in `FReimportResult::SaveResult` without changing the
reimport status, message or factory cause. Both save success and failure retain
an owned result; skipped saving has no value. Save failures retain authored data
for ordinary retry, with Dirty state and committed effects determined by saving.
VolumeTexture rebuild returns an owned diagnostic on failure; structured settings
and translation errors remain at validation boundaries. StaticMesh import and
build boundaries use owned diagnostic strings. Completion is queried on the mesh
and observed through the compiling manager; no separate ordinary result or
per-request build callback is retained. Save
failures belong to the upper-layer persistence result. Transient mesh creation
returns the authored object before compilation finishes and preserves the existing
object/garbage-collection ownership.

For direct Texture2D source selection:

- AssetForgeBuiltins captures the selected file without mutating it.
- Engine validates Source, settings and import metadata, drains prior compilation,
  then installs the authored candidate together and marks the package Dirty.
- The adapter calls `PostEditChange`; independent TextureCompressor work builds
  platform data. GameThread application
  installs successful products and calls `DTexture::UpdateResource()`.
- TextureEditor or the reimport manager owns optional save sequencing.
- Failure before authored commit preserves the live asset. Later DDC failure keeps
  new authored data; save failure retains that data for ordinary save retry.
- The Widget owns only the active asset identity, phase label, conflicting
  control state, close rejection, and final diagnostic presentation.
  Texture Editor shows the phase in its toolbar, disables Save while a build is
  pending, and offers cancellation. Normal editor ticks apply completion; the
  interactive UI does not block to wait for the build.

Each family captures and validates detached state before its narrow setter/update
seam, then reports synchronous rejection or typed build completion through its
owning module.

Package discard is a separate saved-content recovery operation. Editable asset
documents finish active property input, submit package reload, keep close
confirmation unresolved on failure, rebind every open same-package document to the
new top-level objects during the publication window, then retire the old graph. Texture2D, VolumeTexture, Material, and
MaterialInstance editors share this boundary. The former Material window-open
discard snapshot was removed; unsaved packages receive an explicit rejection.

## Standalone StaticMesh Operations

StaticMesh import/reimport captures and decodes physical input synchronously,
validates canonical Source and provenance, then retires prior work for the selected
mesh. Reconciliation reads the current material bindings after cancellation callbacks
have drained. `SetImportedSource` commits Source, slots and the private import-data
inner together while clearing old render/collision projections in one consumer
refresh. `PostEditChange` starts independent render compilation.

Factories report authored import success with `EReimportResult`; compilation failure,
cancellation or stale work cannot undo it. `FReimportManager` and the dialog own
persistence. The dialog releases its operation after the first save attempt
and notifies the host on success. Use [Save All Packages](AssetTools.md#saving-and-feedback)
to recover a failed write.

The dialog queries `DStaticMesh::IsCompiling`, explicitly finishes selected work
before persistence and saves even when DDC failed. It owns no compile callback or
result cell. Destruction drains selected work and retains the authored import.
Conflicting controls remain disabled while its object is compiling. Scene's
multi-output transaction retains its separate prepared publication contract.

## Related Documentation

- [Asset Data Lifecycle and Storage](../../../Runtime/Assets/Packages/AssetDataLifecycle.md)
- [CPU Task System](../../../Runtime/Core/TaskSystem.md)
- [Source File Workflows](../../Guides/SourceFileWorkflows.md)
