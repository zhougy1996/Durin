# Asset Import Architecture

Summary: Define Factory-backed standalone import, immutable source capture, family-owned builds, and private Scene orchestration.

Modules: CoreDObject, AssetTools, AssetForgeBuiltins, DurinEd

Last reviewed: 2026-12-27

Durin creates standalone authored assets through `IAssetTools` and reflected
concrete `DFactory` classes. Texture2D, TextureCube, VolumeTexture, and StaticMesh
factories own accepted formats, typed invocation settings,
immutable capture, decode/build invocation, diagnostics, and import-data
publication. Independently registered `FReimportHandler` implementations and
`FReimportManager` provide the editor-wide authority for standalone reimport.
Scene remains a private multi-output transaction rather than a single-object
factory.

Shared capture, diagnostic, and publication values live in
`AssetForgeBuiltins`. They support the concrete importers and expose no generic
graph, replay schema, or import-job framework.

## Ownership And Layering

The intended dependency direction is:

`Core/CoreDObject -> Engine -> family build modules -> DurinEd -> AssetTools/AssetForgeBuiltins -> editor hosts`

- Runtime `Engine` owns the editor-only `DAssetImportData` base and lightweight
  `FSourceFile` / `FAssetImportInfo` values. Runtime assets do not know import
  dialogs, decoder selection, or source mutation workflows.
- Family build modules own detached recipes and producer identity. Engine owns
  derived-data keys, cache policy, typed application, and compilation; see
  [Asset Data Lifecycle](../../../Runtime/Assets/Packages/AssetDataLifecycle.md#serialization-and-production-ownership)
  and [Asset Compilation](../../../Runtime/Assets/Build/AssetCompilation.md).
- `DurinEd` owns the generic `DFactory` descriptor/discovery contract and the
  self-registering `FReimportHandler` / `FReimportManager` capability, routing,
  priority, result, and optional persistence policy.
- `AssetTools` depends on DurinEd and owns IAssetTools creation/import, factory
  invocation, product validation, and operation policy. Package save/reload and
  batch duplication are separate [editor tool facades](AssetTools.md). Failed
  construction retires its private graph; it does not expose a discard job.
- `AssetForgeBuiltins` owns reflected concrete factories, concrete editor
  import data, family capture/decode/build helpers, and reimport implementations
  that publish complete detached build products in place through
  `FReimportHandler`.
- Editor hosts and feature modules own file selection, destinations, and
  presentation diagnostics; they query and invoke reimport through the manager.
- Engine owns package identities, resident publication state, dirty state,
  persistence, per-package batch saves, and cooked data.

Third-party import providers, hot-unloadable importer registration, runtime
import, and user-composed translation/planning stacks are not supported.

## Optional Source Hint Contract

Every standalone output may retain a schema-2 `HintBase + Hint` pair solely for
an explicit Reimport action. `HintBase` is never inferred from the text:

- `AssetRelative` resolves from the physical parent of the owning `.dasset`;
- `ProjectRelative` resolves from the active project directory and may not
  escape it;
- `Absolute` is a normalized physical path, normally used outside the project.

Default classification uses `AssetRelative` for a project-local source and
project-local owner, `ProjectRelative` for a project-local source whose owner is
outside the project, and `Absolute` otherwise. Resolution does not consult
package mounts. Move and duplication copy the base and hint bytes unchanged;
therefore an asset-relative hint intentionally rebinds at the destination.
Display, load, inspection, thumbnail, build, DDC recovery, and Cook paths never
resolve or probe a hint. Import and reimport never copy, move, rename, replace,
or delete the source.

Standalone texture and static mesh importers use one owned buffer for hashing
and decoding each encoded input. Scene imports use the format decoder to resolve
references while reading the original scene file.
The shared encoded-source capture returns a typed result with owned logical and
physical file identity, size/limit context and file-system causes. Size inspection,
limit rejection, timestamp inspection, read failure and capture-time mutation are
distinct cases. Capture returns an expected owned snapshot; failure has no value,
while success owns one byte buffer and its matching hash. Pending family string contracts explicitly format
this result until their surrounding rebuild contracts migrate.

Relative scene dependencies resolve inside the root source directory. The decoder
records the path, hash and size of the root and each external dependency. It
limits the list to 8,192 entries and 4 GiB of referenced file data in total.
Embedded images belong to the decoded document. The build reads external
texture files for selected outputs and checks their hashes against the document.
A missing or changed external texture fails the build before publication.

See [Source File Workflows](../../Guides/SourceFileWorkflows.md) for the editor
interaction and portability rules.

`MakeSourceHint` returns expected `FSourceHint` containing the inseparable base
and hint; `ResolveSourceHint` returns expected `FFilePath`. Both retain
`FSourceHintError`, including owned diagnostic paths. Import-data validators
return expected void with `FAssetImportDataError`. The source reference
index reads the saved `AssetImportData` tag for each top-level asset in the
Registry snapshot. It groups exact, nonempty hints by full asset path and
counts an asset only once when roles share a hint. It reports incomplete
coverage for malformed tags. Optional source hints remain
optional inputs. Expected success never inspects a sentinel error code, and
callers access `error()` only after failure. Buffers and prepared values move
into their owners; expected itself adds no ownership or rollback policy.

## Standalone Factory Import

A standalone first import follows this boundary:

1. the feature editor selects an asset class and a default or typed configured
   concrete factory;
2. `IAssetTools` validates the destination, creates a Public/Standalone package,
   adopts it into Engine residency, and invokes the factory;
3. the factory creates the formal object directly under that package, captures
   required bytes once, decodes them, builds into the object, and publishes
   concrete import data;
4. `IAssetTools` validates the returned main asset and discards the complete
   unsaved package on failure by marking its hierarchy as garbage and requesting GC;
5. the feature editor requests save through the same AssetTools service and
   supplies the host publication callback; AssetTools publishes one structured
   completion only after Engine persistence succeeds.

Automatic file import calls the discovered class default object's const
`FactoryCreateFile` directly. For non-default settings a dialog configures
a transient factory and supplies it on the task. The factory keeps operation
state local. `SupportedClass` is authoritative. Extension lookup narrows
candidates. Extension-only PNG lookup is intentionally ambiguous, while a
requested Texture2D, TextureCube, VolumeTexture, or StaticMesh class
selects its concrete factory deterministically.

The [static mesh import window](../../../../Engine/Source/Editor/StaticMeshEditor/Private/Import/StaticMeshImportDialog.cpp)
is a single non-modal Mona window owned by the invoking Content Browser host.
File pickers use that window as their parent. The host processes queued actions,
checks mutation permission again before import and save, and retires the window
when the host closes. The form stays locked until mesh and collision compilation
finish. A successful save triggers the host's asset-created callback.

First-import failure before authored commit discards the disposable package,
including a formal object created before candidate validation. Texture2D DDC
failure after commit is a compiler failure and retains the imported asset. Reimport has a different safety
boundary: failure before live-state commit leaves an existing live and
persisted asset unchanged. Live-state commit and package save are separate
facts in both flows.

`FReimportHandler` registers itself with `FReimportManager` for its lifetime.
The manager evaluates handlers in descending priority order; reflected Factory
CDOs are preferred over transient instances at equal priority. Capability
queries distinguish retained-source Reimport from Reimport From File, including
the one-file panorama and six-file face layouts of TextureCube. `EReimportResult`
has only succeeded, failed and canceled outcomes. Owned diagnostics and factory
or save causes retain unsupported-class, missing-source, source/build and
persistence failure context. Factory handlers publish
only a complete successful candidate and leave the package Dirty; the manager
then saves only when requested, so a save failure does not erase or misreport
the valid live replacement.

Texture and mesh compilation may remain asynchronous under their family build
systems. The built-in import boundary does not provide a second operation state machine,
cancellation history, mailbox, activity projection, or shutdown pump for these
workflows. Missing or corrupt disposable data uses the owning family build or
PostLoad policy rather than import `Recover` semantics.

## Import Tasks

DurinEd owns `DAssetImportTask` and its reflected `FAssetImportInputs` value.
Callers populate `Task.Inputs` with the filename, destination, optional factory
and options, and flags for replacement, settings replacement, saving and
asynchronous execution. These flags default to false. Factory execution
never prompts. The task owns output objects and paths separately.

Before callbacks, the task copies `Inputs` into `ActiveInputs` once. Factories
and adapters receive a const reference to this value. The task retains
the captured factory and options through garbage collection and clears
the active value at completion, including rejection and cancellation.
Editing `Inputs` affects the next submission. The snapshot preserves object
references without cloning the objects they point to.

`IAssetTools::ImportAssetTasks` retains the
selected tasks through callbacks, skips null tasks and rejects submission of a
task already executing. Completed resubmission clears that run's old outputs.

The import manager checks registered adapters first and rejects a second
live match. Selection skips adapters retired by earlier callbacks and
ignores new registrations until the next submission. `ImportAssetAsync`
requires an adapter and rejects an unsupported source without invoking a
factory. Ordinary task and file-list submissions can call the factory
directly, even when `bAsync` is true. Scene submissions without an adapter
require an explicit factory. Synchronous factory completion describes
authored object publication. Initial DDC compilation may still be pending.
Registered scene adapters may defer capture, build, publication and optional
saving. `IsAsyncImportComplete` only reads completion; it neither waits
nor advances work. Editor ticks advance accepted tasks. A pending `GetObjects` calls
`FImportResult::WaitUntilDone` to advance only that submission on the owner thread.
Reading results from the same task's execution callback is a reentrant wait error.
A completed task retains successful live objects and their exact object paths,
including outputs surviving partial save failure. `bSave` selects ordinary saving
after publication, using the editor facade for factories and dependency-ordered
native package tasks for scenes. Saving failure never clears imported outputs.

`DFactory::FactoryCreateFile` receives the read-only task input snapshot and
the same-class asset being replaced, or null for a new destination. AssetTools
rejects non-null options unless the factory accepts their type through
`SupportsImportOptions`. File factories read typed options directly from the
snapshot. They select settings locally without modifying the caller's factory.
Built-in texture and mesh factories retain authored settings on replacement
unless `bReplaceExistingSettings` is true. Cube and volume retention require
matching source layouts. Texture2D waits for a successful replacement build
whenever an existing asset is present, including when settings are replaced.
Occupied destinations
require `bReplaceExisting`; headless execution never prompts. Package graph
replacement preserves siblings and revalidates the destination after callbacks.
AssetTools owns adapter registration and supplies editor ticks. Its private
`FAssetImportTaskAccess` instance in DurinEd retains active tasks and drives
both frame updates and blocking waits. A tick or cancellation pass visits only
submissions still active from the start of the pass, even if callbacks reuse a task.
Provider retirement stops admission and drains its tasks. Module shutdown waits
for follow-up work accepted during cancellation.

DurinEd publishes synchronous factory outputs and deferred adapter outputs.
An adapter transfers an `IAssetImportOperation` to the driver. The driver creates
a fresh `FImportResult` per accepted submission and owns the operation until
completion. Each game-thread `Advance` receives writable progress, a read-only
cancellation flag and the current wait mode. Workers can read the flag between
steps and must finish before the operation ends.

`FSceneImportPreview` and `FImportResult` share `FAssetImportStatus` so the
dialog can observe and cancel either phase. Each instance owns one atomic flag.
Feedback reads `IsCanceled()` directly. Replacing progress during cleanup
preserves the cancellation request. Scene capture and construction borrow the
flag by reference. Synchronous decoder calls read it through a thread-local
pointer that the worker restores on scope exit.

`Advance` returns `std::nullopt` while work remains. Success, failure and
cancellation all return an `FCompletion` with the report and strong references
to any published objects. DurinEd stores both on the run, releases the operation
and detaches the driver before notifying observers. Scene callers use
`GetImportResult()` for progress, cancellation, objects and the final report.

Internal file-list and UI owners retire their completed temporary task objects
through the ordinary object lifecycle after handing outputs to their next owner.
Those tasks no longer act as live referencers while awaiting GC, so they do not
block later unload or deletion. A user-held task retains its results until reuse or retirement. An external run handle independently retains its imported objects until released. A departing scene host releases its observation. There is no public
result-release method or separate scoped task type.
Task completion storage and managed references belong to
DurinEd, which has no dependency on AssetTools or AssetForgeBuiltins.

## Factory Admission And Reimport

Standalone creation returns a live `DObject*` or `nullptr`; task imports publish
only successful managed outputs. Creation and import use lexical
`FScopedFeedbackContext`. Invalid products report requested and actual identity/class before
package cleanup. Mutable factories format their local `FFactoryDiagnostics` through feedback
and do not retain it in a high-level result or nested cause chain.
The collection preserves report order and shares one entry-count limit across
transitional text, typed `FFactoryError` entries and module-owned
`IFactoryErrorDetail` payloads. The latter retain concrete typed causes behind an
owning pointer and format only when the collection is presented; DurinEd does not
depend on factory implementation modules. The four built-in file
factories report exact-class, asset-package-parent and object-creation failures
with owned expected/requested class and source context. Source admission also
classifies missing files, unsupported formats/layouts, missing cube-face roles,
and prepared-source mismatches; filename, role, layout and prepared filename
remain available without parsing presentation text. `ToString` formats these
entries for presentation. StaticMesh settings rejection and Texture2D source-hint
or compilation rejection retain their Engine-owned operation causes, including
settings, import and save context. Texture recipe diagnostics remain in Engine;
ordinary build failure exposes a status and user-correctable input exposes a concise reason. Remaining internal string producers still require
migration; the text entry is an explicit transitional contract.
Texture2D source translation and preparation return expected owned values with
an owned diagnostic string on failure. They expose no partial output and do not
log. Capture and decode failures are formatted at their boundary; factories retain
that message directly without nested preparation/submission variants.
On initial standalone import, `DTexture2D::SetImportedSource` installs the validated
source, settings and metadata. The factory starts independent DDC compilation
through `PostEditChange`. Scene imports reuse the same source preparation and
metadata construction, including the captured hash and size of external images.
They install the detached build on a private candidate before graph publication.

Texture2D reimports and factory overwrites use `DTexture2D::ReplaceImportedSource`
for all supported file formats. They wait for successful compilation before
publishing the candidate. Failure or cancellation leaves the previous asset
intact. Source-file reimport returns `FReimportResult` with status `Succeeded`,
`Failed` or `Canceled`. Its message and factory cause can include build failures.
Factories do not save. The result's boolean conversion checks reimport success
independently of persistence. `FReimportManager`
performs saving only after successful reimport when `FReimportOptions::bSave` is
set. `SaveResult` is an optional owned `FSavePackageResult`: absent when saving was
not attempted, and present for both successful and failed saves. Failed or canceled
reimports never attempt saving. A save error does not rewrite the reimport status,
message or factory cause. It retains the ordinary save error and observed effects,
including committed content when catalog publication fails. Backup cleanup warnings preserve save success.

Editor completion handlers refresh source-dependent presentation after successful
reimport even when saving fails, and display the save error separately. Discovery
uses the shared asset lifecycle stream; completion does not trigger a filesystem
rescan. Ordinary save retries operate on the committed object without recapturing
or decoding its source.
TextureEditor batches wait for current compilation retirement before save and
unload, irrespective of its outcome; save failures retain assets for retry.
Batch cancellation before authored commit discards captured input and skips
remaining files. After commit it does not roll back the import. Importer teardown
joins capture/write work, drains current compilation and retains committed assets.
Texture2D property-setting helpers return `std::expected<void, FTextureBuildOperationError>`.
Invalid usage, quality, alpha mode or threshold returns actionable input text;
unchanged values remain successful no-ops. Rebuild rejection carries only a stable
operation disposition, and asynchronous completion uses texture-domain status.
Compiler causes, source-identity differences and provider diagnostics stay in Engine
private state and logs rather than Factory or property-edit error objects.

Volume import settings expose expected-void `Validate()` with an
AssetForgeBuiltins-owned error code and a copy of the rejected settings. Import format, dimensions, tile-cell
capacity and atlas/volume budgets are distinct cases. The VolumeTexture factory
formats settings or rebuild failures into one owned `FVolumeTextureFactoryError`
diagnostic that survives package cleanup, without a variant or nested causes.
`TranslateVolumeTextureAtlasSource` takes an encoded byte view, settings and
an optional diagnostic filename. It returns an owned `FTextureSource` or an
error with settings and Core image-decode causes, owned filename, and
expected and actual dimensions. Signature, decode, dimensions, image layout
and source publication failures remain distinct. The factory shares the
[VolumeTexture](../../../Runtime/Assets/Families/VolumeTextures.md) build
and publication sequence across atlas and DDS inputs. Reimport reports
`FReimportResult` and the manager records any subsequent save separately.
StaticMesh reimport returns `FReimportResult` with `EReimportResult` after the
authored Source, material slots and owned import metadata commit. Factories never
save or wait for render success. `PostEditChange` starts the independent derived
build; failures and cancellation remain compilation diagnostics and do not undo
import. Public build admission and transient creation use owned diagnostic strings,
with `FStaticMeshFactoryError` carrying that text through the generic factory
boundary. Detailed request/cause observations remain with the compiling manager.
Upper-layer persistence sets `SaveResult`, leaves the reimport outcome and
`FactoryCause` intact, and retains the authored object for ordinary save retry.
Dirty state and file effects follow the ordinary save contract. Decoding/validation failure leaves resident
values and provenance unchanged. Transient creation returns the authored mesh
before derived data is ready; render consumers explicitly call `FinishCompilation`
when needed. Failed private objects are marked as garbage before returning.
Atlas inspection returns expected `FVolumeTextureAtlasInspection` or a Core
image-decode error retaining the file/system cause. A valid atlas with no
confident layout remains a successful inspection. Dimensions, channel suggestions
and layout confidence remain independent inspection facts; `FormatVolumeTextureAtlasInspection` renders
failure or advisory text without storing prose or a separate success flag.

`IAssetTools::ImportAssets` accepts source files, a destination directory, an
optional chosen factory, optional filename-to-directory mappings, browser sync,
async permission and scene selection. It creates tasks and uses the same dispatch
as `ImportAssetTasks`. Files and mappings are snapshotted before callbacks.
Outputs follow input order and adapter output order, with no positional null slots;
a failed input does not suppress successful peers. Earlier successful collisions
remain committed, and later inputs revalidate the current destination. Empty work
returns an empty vector. This concrete result API waits for async-capable adapters;
use tasks for polling. A chosen factory is honored, including with scene selection,
rather than silently replaced by automatic scene dispatch. Extension-only ambiguity
rejects with feedback. Browser sync calls an optional host binding after successful
outputs are available; headless hosts have no presentation work.

`ImportDocumentFromFile` translates a scene into one `FImportedDocument`.
The document owns local mesh resources, transform nodes, scenes, materials,
images, dependencies and diagnostics. Translation failure returns only diagnostics.
Mesh resources store local primitives as `FMeshDescriptionSection` values.
`SelectImportedMeshResource` copies the selected sections into an independent
`FMeshDescription`. `ExpandImportedDocument` writes one section per instanced
primitive and applies the node transform in place. Both return an expected
mesh description with polygon groups ordered by used slot number, or an error.
A mesh's index in the decoded document identifies the resource throughout
planning and placement. The name only suggests an output path. Node and
material indices likewise refer directly to their document tables.
The build moves the result into static mesh source storage.

Standalone static mesh import decodes the supplied bytes in memory and uses the
same resource conversion and instance expansion. Its private decoder reads only
geometry and material names. The factory owns source provenance and LOD handling.

## Shared Asset Output Planning

`AssetImport.h` exposes `FSceneImportPreview` and feature-owned planning data.
`DSceneImportOptions` supplies typed mesh, selection and material inputs to tasks.
Both interactive and headless execution use `IAssetTools` task dispatch. New imports default to one output per
selected source mesh; primitives remain sections/material slots and node instances
reuse that output. Combined mode expands the selected source scenes explicitly.
Empty mesh selection resolves resources reachable from those scenes. Explicit
mesh selection can include uninstanced resources. Include-unused adds otherwise
unused meshes, materials and images; combined geometry still expands instances
and reports that uninstanced geometry requires split mode.

Each output in the private `FAssetImportPlan` owns its summary, source index and
build settings. Resolution, build errors and publication update that same output.
Preview plans keep both product handles empty. Execution allocates only the
mesh or texture product needed by a row and releases it during materialization.
The row holds a strong reference to its created asset or mapped material.
Only newly published assets transfer to the task result.
Preview and execution each move their summaries out in plan order when returning
the configured preview or completed report. Stable identities link material
overrides, texture samples, diagnostics and import records across those boundaries.
Mesh slots bind directly by source material index. Texture reuse includes source image identity, usage and
color/data interpretation, channel derivation and factor scaling. Sampler/UV
semantics remain on each binding.

Output categories can be disabled explicitly. Disabled materials leave mesh slots
unassigned and report that fallback. Disabled textures retain untextured source
factors and warn for affected materials. `UseExisting` maps a material slot to a
selected packaged material/interface without modifying, compiling or saving it;
its source texture products are omitted unless another output needs them or unused
resources were explicitly requested.

`FSceneImportPreview::PreviewOutputs` is the single preview boundary for glTF,
GLB and FBX. It resolves all selected output paths, create/preserve/conflict
dispositions, material mappings and destination occupancy from the retained
scene document without decoding again or publishing assets. It returns
`FAssetImportPreview` with `Outputs`, `Materials`, `Diagnostics` and `Message`;
material-only views read `Materials` from that same result. `ConfigureTask` captures
the mesh settings and selection with the decoded document. For combined output,
preview checks reachability and material references. Instance expansion and
vertex transform validation run during the build before publication.
The direct-file mesh settings and selection on
`DSceneImportOptions` apply only to tasks without a prepared input. Later preview
edits and preview destruction leave configured tasks independent.
Each submission builds its own output plan for the requested destination and
applies the submitted material options. Preview reports and mutable output
descriptors stay with the preview.
Refresh the preview to pick up source edits. Publication rechecks destination occupancy.
`UseExisting` accepts edits to the selected material while its mapped path still resolves to the same object. Existing standalone ownership,
compilation and ordinary package save boundaries remain in force.

Preview rows start `Unexecuted`. A finished run distinguishes `Imported`,
`Preserved`, `Failed`, `Blocked` by a failed prerequisite and `Skipped` work.
Preview and final rows keep plan order. A failed run can have usable imported
packages. Save outcomes are separate from import states.

Both preview configuration and task scene dispatch default to split outputs.
Combined imports explicitly pass `FAssetImportOptions` with
`MeshMode = EAssetImportMeshMode::Combined` and use the `scene:mesh:combined`
output identity. Scene configuration lives in `AssetImport.h`. DurinEd owns the shared output types and per-submission results in `Import/AssetImportTypes.h` and `Import/AssetImportResults.h`.

## Scene Import

Sources with skins or animation channels fail before staging outputs.
The scene importer follows these steps.

- Decode FBX or glTF/GLB directly from the source location and resolve dependencies.
- Preflight every destination and resolve texture bindings and mesh slots to
  plan rows after unused textures are removed.
- Claim new paths among active DurinEd imports and enqueue ready builds
  under the shared asset execution budget.
- Register each validated output when its own dependencies are usable.
- After successful production, optionally submit dirty packages through
  `FAssetSaveBatch`. The batch saves current package contents.
  Save failures leave live objects available for ordinary retry.

**Partial scene results.** Failure or cancellation leaves published assets
available through `FImportResult::GetImportedObjects` and their paths in
`ImportedPackages`. A failed dependency blocks its consumers. Independent
branches can finish unless canceled. Production failure skips the automatic
save batch and level placement. Users can save published packages normally.

Preparing again starts a fresh import. The importer checks every new output
path for collisions, including paths occupied by earlier successes. Explicit
existing-material mappings remain available. No result authorizes continuing
a previous import or replacing its assets.

Scene material policy is explicit. `FSceneMaterialImportOptions` defaults to
CreateMaterials: the importer publishes editable `DMaterial` graphs under the
selected destination's `Materials/M_<source name>`. CreateInstances publishes
`Materials/MI_<source name>` against an explicitly selected existing `DMaterial`.
CreateSharedInstances builds one parent per required sampling layout.
`Materials/M_ScenePBR` samples packed metallic and roughness from B and G.
`Materials/M_ScenePBR_Red` uses the separate MetallicRedTexture and
RoughnessRedTexture inputs. Each parent is an ordinary output. Each instance
waits for its planned parent and its own textures. UseExisting binds an
existing material or instance by object path
and discards its unused texture dependencies. Both dialogs support the same
modes and overrides keyed by stable source-material identity.

`FAssetImportPreview.Materials` lists resolved material paths, modes and parents,
and reports compatibility per material. Both import forms consume `PreviewOutputs`;
there is no independent material preview capture or execution path.

The scene driver creates private candidates and coordinates compilation and
publication. `SceneMaterialImport.cpp` builds the surface, applies its properties
and parameters, and attaches the source record. `FImportedSurface` uses
`EMaterialProperty` for both material values and optional texture samples.
Missing values use engine material defaults. Surface properties specify
the naming, sampling and display conventions shared by the two graphs.

CreateMaterials builds an authored graph with `MakeImportedSurfaceRecipe`.
It writes factors, textures and UV transforms directly into the expressions
it needs and assigns fresh parameter IDs. Properties using the same texture
object, usage and UV transform share one fetch and select their own output
channels. The standard PBR template builds its full graph separately and
looks up persistent parameter IDs by name.

Both paths assign fresh node GUIDs when creating expressions. Applying a
recipe and saving or reloading its material preserve those GUIDs. Building
another graph from the same inputs creates distinct nodes.

CreateInstances writes factor, texture and UV overrides by name when the
selected parent exposes a reachable parameter with the matching type and
texture dimension. Preview identifies missing active inputs by parameter
name. Partial mapping retains the selected parent. An explicit parent with
zero matching surface inputs fails preflight. Application uses the same
matching rules against the current graph. A matching inherited value counts
as a match and needs no override. UV inputs apply only to a matched texture
and cannot qualify a parent alone. Selected parents remain unmodified.

Both graph recipes share the base-color sample and its UVs with opacity and
mask. They multiply alpha by the active opacity factor and multiply emissive
RGB by the emission factor. A white fallback preserves untextured emission.
These inputs require no image conversion. Old graphs retain their authored
connections. For affected inputs, preflight rejects separate opacity parameters
or an additive emissive root. Custom graph authors own their channel wiring.
Instances override blend mode, cutoff and two-sided properties and inherit
shading and depth policy.
Prepared material candidates must finish compilation before publication.

The glTF/GLB and FBX workflows are one-time import tools. They require unoccupied
output destinations and reject occupied paths before building or publishing, even when
legacy receipts claim the same source/output identity. Explicit `UseExisting`
material mapping remains supported. Repeat imports use another destination;
after a successful import, retry failed persistence with ordinary save; another
import still requires a new destination or explicit removal of existing outputs. There is no import-group record, source relocation, source-element
matching across revisions, whole-source refresh or automatic legacy migration.

New and legacy glTF/GLB/FBX assets cannot be reimported through the manager, standalone
factory methods or public family reimport helpers. Detection uses the retained
scene-root provenance (including embedded/external image products) or standalone
family source hint. StaticMesh replacement-file reimport also rejects glTF/GLB/FBX
sources for otherwise supported assets. Other source formats retain their existing
reimport behavior. Class-only menu queries are candidates; loaded-object capability
checks determine availability. Imported materials and material instances own a
`DSceneAssetImportData` through the editor-only `DMaterialInterface::AssetImportData`
field. The subobject stores the source and output identities. Saved assets remain
editable without the original source files.

Package reload uses `MakeMaterialReferenceReplacementParticipant` for native
texture references and refreshes affected render bindings before retirement.
Scene creation uses private CoreDObject candidates and `PublishNewPackages`
with no replacement participant. Texture and mesh builds reuse family adapters.

The completed `FAssetImportReport` exposes diagnostics and output summaries.
`ImportedPackages` follows publication and save submission order. Independent writes may finish out of order. Output summaries alone
do not prove saving. Task `GetObjects` and
`ImportedObjectPaths` contain actual published outputs, excluding existing material
mappings that were used without modification. `bSave` is false by default: ordinary
imports create Dirty, NewlyCreated assets. When saving is selected, `SaveResult`
retains the path and native persistence result for each selected package. Fault
and save context are captured at submission, not at a later UI tick. Save failure
or cancellation preserves imported live objects for ordinary save retry.
Scene submission order does not enforce commit order. If a newly imported
dependency fails, its consumers may already be on disk. Retry the unsaved
outputs before reopening the graph. Cancellation alone emits no persistence
error. A real write failure remains visible even when later work is canceled.

Scene model outputs retain their one-time import policy, including with
`bReplaceExisting=true`: occupied scene outputs reject rather than overwrite an
unsupported graph. Same-class replacement/settings combinations belong to the
standalone family factories. A nonempty scene `DestinationName` names the sole
mesh output; ambiguous multiple-mesh naming rejects. Other scene outputs retain
their planned identities. Reimport continues to preserve its existing family
settings policy and does not gain a scene update feature.

Every generated output is an ordinary independent asset. There is no aggregate
Scene asset, primary output, generated-output ownership record, reconciliation
tombstone, or repair action. Model outputs reject destination reuse. Unrelated
collisions fail, including outputs carrying matching legacy source receipts.

FBX uses the private ufbx translator for static geometry. It keeps the authored
default transforms and warns when skipping animation curves. Skin and blend
deformers still fail static import. The translator reads the mesh
table once. Each nonempty material part becomes a section with its authored
slot number. A slot maps to a scene material independently of file declaration
order. All mesh attributes of a node reference the corresponding resources,
including multiple geometries with identical names. Geometry transforms use
helper nodes so they cannot affect the children of an instance. Split output
keeps the local slots. Combined expansion maps sections into the scene material
table using each occurrence's assignments. Split import binds resource defaults
to the mesh and retains differing node assignments by compact component slot
and source material identity. Both paths use the sorted unique nonempty
source slots, including sparse authoring indices. A material used only by a node is an independent
output. Its failure leaves the mesh available.

FBX translates base color, opacity, emission, normals and available PBR
metalness, roughness and occlusion inputs. Named UV sets use the common
channel on bound meshes. Missing or conflicting channels warn and use UV0.
Unsupported texture inputs are reported by property. Ordinary Phong specular
maps have no implicit packing. The explicit Bistro 5.2 preset reads roughness from
Specular G and metallic from B. Its empty red channel leaves material AO
at the unoccluded default. The preset keeps DirectX normals and enables masking when the built base texture reports transparency or its
alpha factor is below one. Explicit glTF alpha modes remain authoritative.
Disabled FBX maps do not create texture dependencies. Only scaled normal
and occlusion inputs still require derived images.
External images must resolve inside the source directory and pass the per-image budget before reading. Compressed
embedded images use their encoded bytes. Both accept single 2D DDS files
through the [Texture2D source contract](../../../Runtime/Assets/Families/TextureSystem.md#source-capability-matrix).
Scene roles select usage. DDS color honors typed transfer, and data is linear.
Repeated bindings share an output only when source, usage, sampler and derivation
agree. Unsupported DDS derivations fail during planning. Scene imports keep
decoded source and remain one-time operations.

The selected glTF 2.0 subset supports contained
external buffers, data URIs, GLB BIN data, static geometry, materials and
textures, skins, and STEP/LINEAR transform animation. Unsupported sparse
accessors, morphs, cubic interpolation, second influence sets, ambiguous skin
ownership, and animated intervening non-joints fail the complete transaction.

glTF values use the deterministic basis conversion `(x, y, z) -> (-z, x, y)`
for geometry, transforms, inverse binds, and animation. The handedness change
reverses triangle winding. Skeleton bones are parent-before-child; multiple
roots receive a stable `$DurinRoot`.

## Editor Dispatch

Content-directory validation derives success from `EContentDirectoryError` and
retains the requested virtual/physical path, typed path cause or mount error.
Resolution and writability facts remain available independently. The result stores
no message; scene import formats failures through `FormatContentDirectoryValidation`
at its presentation boundary. Asset destination validation likewise derives success
from `EAssetDestinationError`, retaining request/path/mount context and separating
registry assets, redirectors, unsaved packages and other resident packages.
Occupancy facts and redirect targets remain independently inspectable.
`FormatAssetDestinationValidation` is used by creation/import presentation adapters.

Content Browser Import workflows are feature-owned scoped extensions.
TextureEditor registers From File, AssetForgeBuiltins registers glTF / GLB
Assets independently of a workspace, LevelEditor registers FBX Scene Source, and
StaticMeshEditor registers standalone Static Mesh for the other supported formats. Stable IDs and
explicit order values preserve the visible menu independently of module load
order. ContentBrowser invokes applicable entries directly. Owners unregister extensions
and finish dispatch before unloading their code; MainFrame has no import-family
enum, descriptor table, or feature switch.

The glTF and FBX forms declare one-time import and direct later imports to a new
destination. The shared Mona window starts FBX in Durin coordinates with a combined mesh. With **Import Into Level** enabled,
LevelEditor captures the editable level and the split mesh layout before submission.
AssetForge reports each reachable mesh occurrence by stable output identity and
world transform with sparse slot overrides. LevelEditor resolves referenced
materials from published or preserved outputs before submitting the batch.
Unrepresentable transforms block placement during preview.
After publication, LevelEditor checks the target again and submits one placement
batch. Actors share mesh assets and retain world transforms without parent links.
Undo affects placement only. Save the level and imported packages separately.
This mode keeps the dialog open until completion.

### Scene units and mesh pivots

The decoded document keeps source lengths in the requested axis basis. The FBX
adapter reads the current `UnitScaleFactor` in centimeters per unit. glTF uses
meters. Scene imports convert lengths to meters by default and then apply a
positive uniform import scale. A missing unit uses a factor of one. Disabling
unit conversion preserves numeric lengths before the manual scale. Combined
mode applies the resulting scale once after expanding instances.

The FBX level dialog defaults to Bounds Bottom Center and baking a shared
uniform scale. Source keeps the authored origin. Bounds Center uses the local
bounds of all sections. Bounds Bottom Center measures the base in the first
reachable instance's orientation so a parent axis correction also affects up.
All instances of the same mesh use that single pivot. The bake removes only
a positive uniform magnitude common to the selected occurrences. Reflection,
different instance sizes and nonuniform scale remain in the placements.

AssetForge computes one adjustment per mesh output. For pivot `p`, scene
scale `s`, baked magnitude `b` and original node transform `[A,t]`, the mesh
stores `s*b*(v-p)` and the Actor uses `[A/b,s*(A*p+t)]`. The resulting world
position is `s*(A*v+t)`. LevelEditor consumes the compensated transform directly.
Changing these options replans the retained document. Existing packages keep
their saved geometry and placements.

### Other import forms

The glTF form defaults to Y-up/-Z-forward and split mesh assets. It exposes source
scene and mesh-resource selection, split/combine, output categories, include-unused,
material creation/instances/existing mappings, per-material overrides, complete
resolved destinations/dispositions and source warnings. Selection changes use
`FSceneImportPreview::SetOptions` to replan the retained document on a worker;
source geometry is not decoded again. Coordinate changes create another session.
The host presentation polls progress, keeps cancellation ticking to completion,
reports every imported/preserved/failed/unexecuted output, and offers Show asset after
publication. `FSceneImportPreview::ConfigureTask` prepares a task for
`IAssetTools::ImportAssetAsync`. New packages remain unsaved for Save All. Ordinary file pickers do not offer
glTF as a second user workflow.

FBX and glTF dialogs share the pure `MakeAssetImportFeedback` projection from
session progress to `FSlowTaskSnapshot`, and embed the shared progress widget in
the existing form. After acceptance, forms release the preview and observe the execution status. Cancel requests task cancellation. Continue in background closes the form and leaves execution with AssetTools. Provider shutdown cancels and drains accepted tasks before code retirement. Partial
publication diagnostics and completion/close presentation remain feature-owned. See [slow task feedback](../../../Runtime/Core/SlowTasks.md).

Reimport has no extension entry, family enum, or host switch: Content Browser asks
`FReimportManager` for loaded-object capabilities and sends Reimport or the
complete selected replacement file set back to the same manager. **Reimport**
resolves a retained complete hint set, while **Reimport From File...** remains
available for a loaded supported asset even when no hint exists. Selecting a
new file can change hints only through a successful complete candidate commit.

Import is an editor presentation category rather than factory discovery:
extensions select a user-facing workflow for a virtual destination directory,
while `DFactory` remains authoritative for the object class and source formats
inside that workflow. Reimport continues to query loaded-object capabilities.
Create and Import invocation share Content Browser's asset-mutation admission
policy.

TextureEditor uses a native multi-select file picker parented to the focused window
for Texture2D. MainFrame and the Texture Editor share DurinEd's `SelectReimportFiles`.
It presents the ordered requests from `FReimportManager::GetSourceFileDialogs`
and returns only a complete selection. Callers recheck the target after picking.
TextureEditor's private
`FTextureFileImport` service owns a bounded batch queue, factory
invocation and initial persistence independently from UI. One detached source
is captured, decoded, and classified on a worker at a time. A prepared-source
factory opt-in submits asynchronous texture compilation; the accepted object is
pinned until completion, and saving waits for successful build and provenance
publication. A first-import factory call can return while compilation is pending.
Reimport preserves the configured settings and waits for the replacement build.

Texture destination names use `IAssetTools::CreateUniqueAssetName` with the source
filename stem and an empty suffix, following the shared
[naming policy](AssetTools.md#creation-and-duplication). Import uses both returned
package and asset names; naming proposes a destination without reserving it, and
task admission still checks occupancy before publishing the asset.

The import queue directly consumes Engine's `SavePackageAsync` Task for disk
saving. The Task owns final persistence and Registry publication; the queue owns
batch presentation after observing completion. Importer
teardown drops observation without leaving UI callbacks in admitted Engine work.
On `FCoreDelegates::OnPreExit`, TextureEditor removes the batch import action and releases its importer. This joins any outstanding decode,
discards unpublished input, and finishes compilation of the current committed
texture while its compiler is still available. Launch drains already submitted saves.
CoreDObject package-only saves do not publish catalog metadata or editor notifications.
After compilation: preparation and
final publication run on the GameThread, while package/bulk staging and byte
verification run on the shared file I/O pool. The presenter reports
`Saving` and polls without waiting. Mutation pauses defer new submissions.
Engine retains responsibility for saves already submitted.
Failed writes leave dirty assets available to the
[editor save commands](AssetTools.md#saving-and-feedback). The importer
releases each asset after its initial save attempt.
See [asynchronous save staging](../../../Runtime/Assets/Packages/AssetCatalogAndMutation.md#asynchronous-save-staging)
for ownership and transaction boundaries.

Each texture compresses independent block rows through the CPU task scheduler,
with at most eight chunks per mip and a 4096-block batching threshold. Small
mips and nested parallel loops run serially. Encoder settings and output bytes
are unchanged. Cancellation predicates are serialized and all chunks drain
before the result or its storage is released.

Build requests and the uncompressed mip chain retain shared immutable image
buffers, including source mip slices. Building does not duplicate source pixels.
Only generated mips allocate writable pixels; after filtering and optional alpha
coverage adjustment, ownership moves into immutable images without copying.
Compression borrows read-only views until its tasks drain. Intermediate-memory
metrics count generated mip storage, excluding shared decoded input and output.

Completed compilation attempts include preparation, compilation elapsed time,
mip generation, compression, cache write, cache origin, and save timing in the
notification history details. Compilation elapsed time includes admission,
queueing, host ticks and pauses; it is not a pure CPU measurement. Preparation
includes source capture, decoding and classification. Save elapsed time includes
staging, host polling and mutation pauses. These diagnostics do not
set timing acceptance thresholds.

The host presenter advances the queue even when the browser is hidden, subject
to mutation admission. Cancellation skips queued files after the current item;
failures continue to the next item. Batch completion coalesces browser presentation
and reports counts and diagnostics through notifications. Teardown drops queued files, joins decoding and finishes compilation
of committed textures without starting new saves. Ordinary package lifetime rules apply after a failed save.

StaticMeshEditor owns one non-modal native import window. The
[browser tick phase](ContentBrowser.md#panel-and-presenter-lifetime) processes
picker requests, cancellation and completion.
The scrollable form keeps the actions outside the scroll area. The window owns system pickers.
Escape bubbles from nested controls to cancel an idle form. Closing a focused child returns focus through Mona's parent window policy. Compilation blocks dismissal and duplicate submissions. Copy message retains the full diagnostic. A failed save keeps the imported package, shows the error and allows Close. Recovery uses package saving to avoid importing again. Recheck the project and live mutation permission
after picker return and before saving. Permission loss pauses publication while
host retirement drains the operation without submitting a new save. FBX requires a live Level Editor
toolkit. glTF can run independently. Both use the same
[Mona form](../../../../Engine/Source/Editor/AssetForgeBuiltins/Private/SceneImportWindow.cpp)
in AssetForgeBuiltins. The browser ticks the windows so preview, cancellation
and publication advance on the editor tick. The host owns
terminal diagnostics and browser refresh and reveal actions.

`DurinEd` supplies shared path text state and input-row presentation through
`FImportDialogPathModel`. Asset and directory models retain their separate
validation and file/folder browsing policies. Mesh coordinate controls used by
StaticMesh and Scene imports live in `Import/MeshCoordinateImportModel.h`, so
generic import-dialog helpers do not include static-mesh settings.

## Persistence, Cooking, And Runtime Closure

Concrete editor-only import data stores optional common source hints plus only
the family interpretation settings needed for reimport. Runtime assets own the
bounded, decoder-free canonical imported data required by their builds, using
`FEditorBulkData` when the payload crosses the authored bulk threshold. Import
data carries no generic provider, translator, builder, graph, planning-pass,
or replay provenance.

Cook strips source hints, editor-only import data, diagnostics, and derived-data
identities selected as editor-only. Cooked packages contain validated runtime
payloads and ordinary asset references. Runtime-only loading requires neither
AssetForgeBuiltins, Assimp, offline image/model decoders, authored source files,
nor DDC fallback.

## Compatibility Boundary

Standalone family import data uses concrete schema 2 with no legacy reader or
dual-write route. Package baseline and future migration policy are defined by
[Versioning](../../../Runtime/ObjectSystem/Versioning.md#authored-package-policy).

## Related Documentation

- [Source File Workflows](../../Guides/SourceFileWorkflows.md)
- [Asset Data Lifecycle And Storage](../../../Runtime/Assets/Packages/AssetDataLifecycle.md)
- [Asset Compilation](../../../Runtime/Assets/Build/AssetCompilation.md)
- [Async Asset Operations](AsyncAssetOperations.md)

## Related Code

- [`ContentBrowserContracts.h`](../../../../Engine/Source/Editor/ContentBrowser/Public/ContentBrowser/ContentBrowserContracts.h)
- [`IAssetTools.h`](../../../../Engine/Source/Editor/AssetTools/Public/AssetTools/IAssetTools.h)
- [`EditorReimportHandler.h`](../../../../Engine/Source/Editor/DurinEd/Public/Import/EditorReimportHandler.h)
- [`Factory.h`](../../../../Engine/Source/Editor/DurinEd/Public/Factories/Factory.h)
- [`SceneDirectImport.cpp`](../../../../Engine/Source/Editor/AssetForgeBuiltins/Private/SceneDirectImport.cpp)
- [`Texture2DImport.cpp`](../../../../Engine/Source/Editor/AssetForgeBuiltins/Private/Texture2DImport.cpp)
- [`StaticMeshImport.cpp`](../../../../Engine/Source/Editor/AssetForgeBuiltins/Private/StaticMeshImport.cpp)
- [`SourceHint.h`](../../../../Engine/Source/Runtime/Engine/Public/Asset/SourceHint.h)
