# Editor Asset Tools

Summary: Define editor creation, duplication, rename/reference handling, package save/reload policy, feedback routing, and the native persistence boundary.

Modules: AssetTools, DurinEd, AssetMaintenance, MainFrame, Core, CoreDObject, ApplicationCore

Last reviewed: 2026-12-30

## Ownership

`IAssetTools` owns creation, explicit-target duplication, unique naming and the
object rename, referencer fix-up and standalone import entrypoints. `ObjectTools`
owns batch duplicate naming, deletion and presentation policy. Package saving belongs to
`DEditorLoadingAndSavingUtils` and `FEditorFileUtils` in DurinEd's `FileHelpers.h`;
these utilities also own synchronous editor map-loading results and recovery.
`DPackageTools` remains in AssetTools and owns general package unload/reload policy.
AssetTools depends on DurinEd; editor-engine loading does not depend on AssetTools.

AssetMaintenance's PlanAssetCanonicalResaves/ApplyAssetCanonicalResaves own explicit canonical resave batches.
Canonical compatibility inspection and resave are not a mode of ordinary saving.
The native package writer, graph replacement and reload mechanisms retain their
typed errors, write effects and retirement ownership.

Asset editor Save/Discard continues through each session's document model over
these persistence services. The shared `FTextureEditorToolkit` implementation
handles both 2D and volume texture sessions, retaining separate family factories,
toolkit IDs and per-document preview selections. Volume axis/slice controls and
2D Source/Built controls remain family-specific; close, save, reload, resource
remapping and command ownership belong to the shared controller. Controller
consolidation changes no package format or persistence-service ownership. See
[editor ownership](../Framework/AssetEditors.md#editor-instance-and-toolkit-ownership).

Texture toolkit logical close cancels only unobserved compilation while its
owner is still available, releases previews and clears retained texture state.
An externally retained closed toolkit performs no asset compilation cancellation
when eventually destroyed; a reopened editor's work belongs to that new session.

## Creation And Duplication

`CreateAsset(AssetName, PackagePath, AssetClass, Factory, CallingContext,
bOverwriteExisting)` takes an asset name and logical destination directory.
New assets and standalone file imports share the import manager's
`CreateWithFactory` path. It checks the destination, constructs Public,
Standalone, Transactional assets in a prepared package, validates the factory
product and returns a Dirty asset. With no existing package, it rechecks the
mount and package files and calls `PublishNewPackages` even if overwrite is allowed. An explicit
factory can supply the asset class. `FactoryCreateNew` receives the caller's
`FName` calling context.

Creation rejects occupied destinations unless overwrite is explicitly requested.
Same-class replacement prepares a separate graph, preserves sibling assets and
rechecks the original package identity and dirty state before replacing it. Failed factories,
stale identities, incompatible classes and unclaimed native strong owners leave
the original graph intact. Replacement does not force destruction of an active
document or discard the old graph to make space. Creation performs no saving.

AssetTools calls `FactoryCreateNew` and `FactoryCreateFile` through a const
factory reference on the game thread. Discovery returns a class default
object that executes directly. Callers can supply a configured instance.
AssetTools pins the selected factory during execution and rejects recursive
use of the same configured instance. Independent tasks can share a class
default. Both entry points keep diagnostics and working state local.

`FactoryCreateNew` receives feedback and a calling context. `FactoryCreateFile`
receives the read-only `FAssetImportInputs` value, an optional existing asset,
feedback and a cancellation output. The existing asset belongs to the old package. The
factory creates its replacement in the prepared package.

`DuplicateAsset(AssetName, PackagePath, OriginalObject)` duplicates a live exact
top-level asset into an explicit new identity. It does not choose another target
when that identity is occupied. Object-graph duplication remaps inner references
and preserves cross-package references. Redirectors and unpublished/incomplete
sources reject. Success returns a live Dirty, NewlyCreated object.

`CreateUniqueAssetName` sanitizes the name and uses UE-style integer suffixes,
including zero-padded suffixes and all-numeric names. It checks catalog, residency
and physical occupancy without reserving the result. `ObjectTools::DuplicateObjects`
uses that policy, retains source lifetimes and returns successful objects through
OutNewObjects. A dialog request requires a registered destination-prompt host.
MainFrame uses a native folder chooser; the chosen directory still passes normal
mount and collision validation. A missing host never implies consent.

Durin has no source-control provider, so duplication follows UE's disabled-provider
branch and leaves copies unsaved. Browser duplicate/copy does not force a save.
An explicit save failure retains the copy for ordinary retry, without another
duplication or graph discard.

## Rename And Referencer Fix-Up

`RenameAssets(span<const FAssetRenameData>)` is the synchronous editor rename
and move entrypoint. Data owns a weak Asset, NewPackagePath directory, NewName,
OldObjectPath, NewObjectPath and bOnlyFixSoftReferences. Constructors accept a
live object plus directory/name, or explicit soft object paths; the manager fills
missing identity fields. Normal form produces Directory/NewName.NewName.
Explicit paths can retain a non-leaf object name. Physical rename requires a
top-level object; soft-only repair also accepts subobject paths and retains
matching descendant suffixes. Deferred/dialog and localized rename are not exposed.

The private manager retains input objects and package graphs, checks complete
reference discovery and writable mounts, then prepares each item independently.
Dirty/new objects keep their live authored values and hard-pointer identity.
Moving one export into another package uses checked reparenting and export-index
maintenance; its siblings stay in their original package. A sole unsaved object
without referencers or project settings references can carry its package to the new identity.
Case-only changes update display spelling without creating a redirector.
Occupied targets reject before identity mutation. Preparation callbacks cannot
silently replace an edited source; the source revision, mounted destinations and saved source fingerprint are
revalidated before identity mutation.

A physical rename skips direct loads of nonresident map packages identified by
the registry. Their saved paths resolve through the old redirector until Fix Up.
Resident maps and other referencers still participate, and loading their hard
dependencies may bring a map into memory indirectly. Case-only changes,
soft-only repairs and explicit Fix Up still load matching maps.

Rename collects candidates across prepared items and loads each package once
while all old identities still resolve. If any matching request requires a map,
all matching items use the loaded map. Load failures affect only the requests
that selected that package. Hard pointers remain
valid across the move, soft references update exact object identities and suffixes,
and affected writable referencers save with their current authored values.
Soft-only repair loads indexed soft referencers. Filter before deduplicating
sources so a hard edge cannot hide a soft edge from the same package.
Rename collects fully loaded dirty maps and content packages once after loading.
Newly repaired packages and moved owners with potential soft references also
participate in later repairs without another global dirty package scan.
Visit each candidate once per repair pass. Unindexed clean packages are skipped. Saved sources retain aliases so unavailable/read-only
referencers remain resolvable. The Content Browser submits selected moves together.
Rename commits live identities and repairs references per item, then saves each
distinct destination, old redirector package and remaining referencer once per
batch, in that order. A shared old package waits for all its new destinations.
An uncommitted destination defers remaining referencer saves. Once destinations
commit, ordinary referencers can save their direct paths even if an old redirector
write or post-commit cleanup fails. Live identities and authored values remain
available for retry. Eligible project references update together after successful saves.
An already applied identity does not produce another rename event on retry.
Rename retains the requested objects until the post-rename notification.
It appends committed changes to the notification list as they happen.
Fix Up processes resolved paths directly and checks persistence before
retiring aliases. Both operations share package loading, writable-file checks,
soft path edits and ordinary referencer saves.
Check writability and the loaded file digest on the first matching reference
per package. Dirty candidates with no match skip file checks unless the index
requires a resave, for example after resolving a hard import on load.
An unmatched clean referencer skips the file check and save when its relevant
dependencies are exclusively soft links to multi-asset packages and no
canonical resave is recommended. Compare the replacement path spelling to
the stored text so identical paths stay untouched and case changes persist.
Known unwritable referencers keep their authored soft paths and Dirty state. Feedback identifies
both the referencer and the old object path. A failed write after a live repair remains retryable.
Rename and Fix Up query the current registry snapshot with `FindReferencers`.
Filter redirect edges for upstream aliases. Selections touching the same owner
share a save pass. A registry revision change refreshes the snapshot. A package
edge suffices for a single export. Read current occurrences to distinguish
siblings. The same archive updates reflected soft fields and native paths
during serialization, preserving descendant suffixes. Read-only candidates
are searched without writing. Recheck project file identity before changes.
Retry saves dirty aliases. Refresh the catalog to reconcile clean fenced packages.
Uncertain/partial persistence still requires native diagnostics and inspection.

The return value reports whether every requested identity change or soft-reference
repair succeeded. Subsequent persistence failures remain
visible in diagnostics and native persistence results. Repeating an already applied request may
retry persistence without emitting another identity event. Callers must not use
the rename bool as a saved-state checkpoint; Level Editor checks the package's
Dirty/new state and Registry publication fence independently.

Engine publishes `OnAssetRenamed(const FAssetData&, const FSoftObjectPath& Old)`
after committing live identity, outside Registry locks. The new record includes
primary ID and bundle metadata; disk reconciliation does not repeat this event.
Document/recent-asset/material-profile consumers match the exact old asset and
preserve descendant suffixes. Package-only workspace keys move only when that
package actually moved; Level Editor separately tracks its moved Level asset.
Primary Asset catalog observers update their selected exact asset record.
AssetTools' `OnAssetPostRename` reports committed identity changes through a
synchronous span of owned normalized request values. Save diagnostics remain
separate from identity events.

`FixupReferencers` accepts live redirector objects and returns void;
`IsFixupReferencersInProgress` reports the synchronous operation. Delete and Leave
FixedUpRedirectors are supported; checkout prompts have no provider work in this
branch. Missing discovery, nested identity work and failed reference saves reject
with feedback. Loaded Dirty referencers repair and save their current values.
Connected selections share a load and save pass per owning package. Resolve
chains before editing. Ordinary loads resolve hard imports, and an object
archive visits remaining loaded hard fields alongside soft paths. Ordinary
saves publish dependencies synchronously. A callback that fences a saved
referencer blocks removal. Leave mode reports load and save failures without
rereading saved references. Delete mode checks incoming references against
the current registry before retiring each package or selected export.
Only mixed packages require exact object checks to distinguish siblings.
For whole alias packages, retain recovery copies and use
`ReleasePackagesForRemoval` and `PublishPackageRemoval`. For mixed packages,
`FindObjectReferencers` excludes the selection's own strong reference.
Other native owners and live references can veto deletion. A retry also
checks whether the active project still needs to reload a committed data
path before removing the alias. Independent groups continue after failure.
Browser selections
carry exact object paths through the provider. Required aliases survive failures.

Object-based `RenameAssets` is the editor rename/move path, including test scenario
construction. There is no parallel package-file relocation executor or relocation
failure-injection API. Cook handles its own output remap. Only redirector
preimages are kept separately for editor recovery. Editor tests exercise
`IAssetTools::FixupReferencers` directly.
Map settings identify packages. Keep an alias in a mixed package if a map
setting cannot distinguish the selected export. DefaultData identifies one
exact top-level export.

## Deletion

`ObjectTools::DeleteAssets` loads exact selected exports, including redirectors,
without resolving them to their destinations. `DeleteObjects` and `DeleteItems`
use `FAssetDeleteModel`; object counts describe retired selected objects, while
folder counts describe removed selected folders, matching UE's parameter/result
roles; recursive descendant effects remain private facts. `DoDelete` reports acceptance
of an action, independently of persistence success and the deleted-object count.
The public `FDeleteItemsResult` contains both counts. The model deletes each
package file followed by its companions. If deletion fails after any removal
or a confirmed file is missing, the model fences the selected packages.
A catalog publication failure also fences the selection. When all files are
confirmed absent and inspection succeeded, the diagnostic calls for Registry
reconciliation. Retrying a completed attempt cannot repeat the deletion.

`DeleteObjects` delegates to `DeleteItems`, matching UE's entrypoint roles.
ObjectTools shares model scanning, confirmation and object execution with
`DeleteAssets` and the Asset Browser adapter. The adapter only resolves its
selection and supplies a private admission check that runs again after the
prompt. Nested object deletion rejects while this orchestration is active.
AssetTools owns the private folder/mixed-file deletion planner and executor.
`DeleteItems` calls that implementation directly, including in headless callers
with no Browser data-source modules loaded. Browser File adapts provider selection,
admission and notifications over the same core; it registers no ObjectTools
handler. `ConfirmDelete` is a private host bridge, not another public deletion
entrypoint.

Deletion follows the model-centered `Tick / CanDelete / DoDelete` roles.
`FPendingDelete` retains selected objects. Partial selections refer to those
same entries. A single record per package path checks weak residency, dirty
state and export identities. Private execution code owns file confirmation,
package release, physical removal and sibling saves. Each attempt consumes
its preparation once and reports acceptance separately from I/O errors.
The browser asset provider keeps its model on the stack. The private
synchronous `DeleteObjects` call holds the nested deletion guard through
scanning, confirmation and execution. Browser File keeps its own captured
paths and byte identities.

Analysis and final native/file validation remain separate phases: analysis does
not authorize later I/O without fresh scope, ownership and byte checks. Changed
scope consumes the current model without destructive I/O; interactive retry
constructs and confirms a fresh model. The model reports failures through
feedback and preserves the deleted-object count. Feedback may create another
model, but never restart the completed one or repeat its effects.

Before release, an unrelated catalog update can leave confirmation valid
for whole packages, individual exports or a mixed selection. Changes to
the selected identities, incoming edges or exclusive companion ownership
require a fresh analysis. Release callbacks can publish unrelated changes.
If revalidation then fails, the model retains files and reports any objects
already retired, even when `DoDelete` returns false. Folder cleanup stops.
The model verifies each remaining package again before retiring its selected
exports. Prior effects are never replayed or rolled back.

Project warnings cover `Editor.StartupMap`, `Game.DefaultData` and
`Game.DefaultLevel` for the selected packages or exact exports. Changing
a relevant key or target requires fresh confirmation even when the number
of warnings stays the same. Unrelated edits to valid settings survive
deletion. See [deletion checks](../../../Runtime/Assets/Packages/AssetCatalogAndMutation.md#deletion-and-fix-up).

All synchronous deletion paths share one model scan loop with scoped slow-task
progress and the requested `AllowCancelDuringDelete` policy. Cancellation stops
before destructive execution. MainFrame installs the ObjectTools prompt and
presents a [Mona modal window](../../../Runtime/Application/MonaWidgets.md#synchronous-modal-windows)
after scanning. Cancel has initial focus. Only explicit acceptance can
authorize deletion. An unavailable host, failed window admission, Escape,
window close or editor shutdown leaves the selection untouched. The scan explicitly
refreshes the DurinEd progress window between model ticks and releases
it before confirmation. It never advances a nested editor frame. See [slow-task execution](../../../Runtime/Core/SlowTasks.md#editor-presentation-and-execution).

The model advances through Waiting, StartScanning, Scanning, UpdateActions and
Finished on the owner thread. Pending assets retain their exact objects. Native
read-only traversal supplies weak referencers, reference counts and property
descriptors; strong/function owners remain separate blockers. Only the model's
exact strong registrations are excluded. Open documents, open levels, roots,
loading packages, external references and unsafe files still block deletion.

Selected Dirty assets may be deleted with explicit loss of their edits. Selecting
one export preserves unselected siblings and their live identities; the surviving
package is persisted and its prior Dirty state is retained. An unused redirector
may be deleted alone; deleting a target still checks incoming aliases and other
references. No deletion path forces garbage collection. Retired package identities
are withdrawn before deferred collection so a failed physical removal can be
reloaded safely.

MainFrame uses the same synchronous Mona confirmation for browser and
direct ObjectTools calls. A missing required host rejects. Passing `bShowConfirmation=false` skips
presentation while retaining admission and final-validation checks. File owns
ordinary-file and mixed-folder scope, byte identities and partial I/O facts.
AssetTools exposes package companion ownership through
`AssetTools/AssetCompanionOwnership.h`. Whole-package deletion, partial
export saves and folder enumeration reject ambiguous or unreadable possible
owners. A missing candidate main file makes no claim. Engine provides checked
removal primitives.

## Saving And Feedback

`SavePackages(Packages, bOnlyDirty)` filters null, non-asset and unpublished
packages, deduplicates identities and optionally filters clean packages. Empty
filtered work succeeds. It retains packages and exports through writer and
feedback callbacks, continues after independent failures and reports false if
any selected save fails.

`DEditorLoadingAndSavingUtils::SavePackage` returns the individual write
result. Callers that need commit evidence use `FSavePackageResult::IsCommitted()`.
Backup cleanup warnings do not fail a save. Single and batch saves preserve
embedded thumbnails. The [editor pool](AssetThumbnails.md#persistence-corruption-and-shutdown)
generates optional previews outside saving. Before capture the editor asks
the loader to finish partial loads and rejects a failed load or a
different package instance.

`FEditorFileUtils::PromptForCheckoutAndSave` and noninteractive saves share
one filter and the Engine batch owner. The host can decline a batch when
allowed or cancel it. A missing requested confirmation or nested interactive
prompt cancels the request. For a write that returned `NotCommitted`, the host can retry,
skip the package, or cancel the remaining work. Other failures are reported
without offering another write. Failed packages populate `OutFailedPackages`.
Noninteractive callers continue after
independent failures. Successful retries leave no failed entry.

MainFrame uses Mona `ShowEditorDecision` for save confirmation and Retry,
Skip or Cancel. Cancel has initial focus. **File > Save All Packages**
calls `DEditorEngine::SaveAllPackages()`. DurinEd pins the dirty maps and
content before confirmation. An accepted batch registers an editor tickable
until all outcomes are known. It checks edit access before each admission
and updates the progress notification when the completed count changes.
Each update has a soft 3 ms budget. Individual preparation, capture and separately pumped
GameThread commits can exceed that budget. Progress cancellation stops
admission and drains submitted writes. DurinEd rejects duplicate requests.
MainFrame checks `IsSaveAllInProgress()` before proceeding with exit. Forced
shutdown stops admission and leaves submitted writes under Engine ownership.
Unsubmitted packages keep their edits for retry.
Blocking callers drive the same batch to completion. They wait on required
tasks under pressure. Tools without a running GameThread executor use the
same capture and commit synchronously.

`FScopedFeedbackContext` in Core overrides `FFeedbackContext::Get()` on the
current thread and restores the previous context on lexical exit. It neither
propagates to workers nor changes mutation permission. Feedback adapters capture
their fallback before installing the scope so a missing sink cannot recurse into
itself. Typed errors format at the owning presentation boundary.

## Package Reload And Cleanup

PackageTools unload keeps its dirty and transaction-buffer policies. Reload
filters invalid/unsaved inputs, checks the retained identity after any prompt,
resets the editor transaction buffer once after batch publication and waits for native reload retirement before
returning. Interactive Dirty reload requires a positive host decision.
MainFrame lists the dirty packages in a synchronous Mona modal with Cancel
focused. The material toolkit and direct PackageTools callers share the
presenter with Delete. Each decision belongs to its own call. A missing
presenter or a window that cannot open leaves the packages intact.
AssumePositive and AssumeNegative are explicit caller policies. The material
toolkit uses AssumePositive for a clean package or after rechecking its
Mona approval against the captured editing session. Protected native
owners can still reject replacement. Editor document Save/Discard continues to
use native Engine mechanisms and document participants from DurinEd.

Failed newly created packages can be explicitly unloaded with dirty loss allowed
after their caller releases ownership. That cleanup is separate from restoring
saved content through reload. IAssetTools exposes no DiscardPackage,
RecoverPackages or save request API.

See [asset mutation](../../../Runtime/Assets/Packages/AssetCatalogAndMutation.md)
for relocation/deletion and native recovery facts, and
[asset residency](../../../Runtime/Assets/Packages/AssetResidency.md) for checked
unloading and GC ownership.
