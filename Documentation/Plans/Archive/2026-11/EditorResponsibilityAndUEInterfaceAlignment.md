# Editor Responsibility And UE Interface Alignment Plan

Summary: Align editor services, Content Browser interfaces, shared previews, package tools, and consolidated asset toolkits with UE responsibilities.

Last reviewed: 2026-11-16

Status: Archived
Completed: 2026-11-16

## Current Status

Stage 6 UE document simplification completed on 2026-11-16 from `d5abd0a50`.
Discard drops only the draft, Apply leaves source-package save state separate,
and successful Undo/Redo republishes affected functions. The separate function
Session class/map, deep Applied snapshots and cached source paths are removed.
One toolkit-owned document retains the draft and preview; local publication leases
and one scoped busy guard prevent reentrant reset/close/reload failures. Existing
transaction checkpoints own draft dirty state. All 732 selected cases, the final
incremental Editor all build and bounded normal Sandbox startup/shutdown smoke
passed. Lasting contracts and final-input receipts are recorded below; no required
acceptance gate remains open.

Historical Stage 6 review follow-up completed on 2026-11-16 from `bac47219d`.
Material functions now own isolated working copies, validated Apply publication
and Apply-before-Save, superseding the earlier direct-function-editing adaptation.
Logical texture close retires retained state; delayed destruction cannot cancel
reopened-editor compilation. All 590 selected follow-up cases, the incremental
Editor all build and bounded normal Sandbox startup/shutdown smoke passed.
That increment closed its acceptance gates. Its function Session/Discard/Undo
decisions are superseded by the UE document simplification below; texture
retirement behavior remains unchanged. Earlier receipts are historical.

Execution started on 2026-11-12 from clean revision `3563d2bbd`.
The intervening startup consolidation already moved session maintenance into
DEditorEngine, made it private, removed MainFrame pumping and added headless
close/shutdown coverage. Stage 1 must reuse that behavior, align the callback
name and update ordering, and validate it rather than recreate it.
Stage 0 is complete: consumer inventory, frozen decisions and focused baseline
receipts are recorded below. Stage 1 is implemented and its focused regression
validation passed (39 session cases and 39 host cases).
Stage 2 is complete: provider/subsystem/payload/operation routing, incremental
updates and all save-flag combinations are implemented and validated.
The first checkpoint's shared item interface remains the presentation boundary;
Stage 3 is complete from `6dcb2ff4b`: every panel uses the data subsystem for
queries and owner-routed commands, retaining per-view capture and confirmation.
Provider source interface version 2 and all Stage 3 consumer gates are validated.
A Stage 3 follow-up separates native item policy from command execution lifetime;
its focused workflow/provider regression gates passed (185 passes, two existing
Windows symlink-permission skips).
Stage 4 is complete: shared texture preview and shader/resource ownership moved
to DurinEd, MaterialEditor no longer depends on TextureEditor, and all 91
selected regression cases passed. Stage 5 is complete: DPackageTools owns editor
unload policy over an explicit Engine collection bridge; all 287 final selected
cases passed. Stage 6 completed on 2026-11-16 from `c9d49eae8`: shared material/
function and 2D/volume controller implementations, all four concrete controllers
in module Private/ roots, migrated consumers and lasting contracts are validated.
Final evidence records 792 passes, two existing Windows symlink-privilege skips,
the incremental Editor all build and normal Sandbox startup/shutdown smoke.
The original Stage 6 gates and the follow-up below are complete. The Stage 6 scope was
revised on 2026-11-16 against local UE 5.8 source: consolidate material/function
controllers into FMaterialEditor and 2D/volume texture controllers into
FTextureEditorToolkit, rather than rename four separate controllers. Concrete
controllers belong in each module's Private/ root; no Toolkits/ folder is added.
The follow-up [Content Browser UE architecture convergence plan](ContentBrowserUEArchitectureConvergence.md)
completed deeper provider discovery, item/payload, execution, lifecycle and module
alignment on 2026-11-14. That completion does not close this plan's remaining
toolkit consolidation or final integrated gates. Earlier stage evidence below
remains historical evidence; reuse requires unchanged relevant inputs.
The review baseline is `656742742dc515e159f1caa2a6e67d66c4324a0d`.
Test target names were queried from the configured native registry for
`Win64-Debug-DurinEditor`; execution evidence is recorded below.

The UE source reference is the locally installed UE 5.8.0 release, changelist
53629095, branch `++UE5+Release-5.8`. Source locations below are relative to
UE's `Engine/` directory and do not require that machine's installation path.
Stage 0 must verify this baseline against the implementation checkout and
record any subsequent source changes before beginning migration.

## Goal

Make the principal public interfaces recognizable to a UE developer, including
their ownership, dispatch, lifetime and result semantics. Use UE names where
they identify the same abstraction; map `U` object types to Durin's `D` prefix
and retain `F`, `I` and `E` vocabulary. Use Durin containers, reflection, GC,
module registration, Mona presentation and existing mutation mechanisms.

Keep `DEditorEngine` as the editor/PIE coordinator. Keep asset toolkits as
application controllers that coordinate documents, commands, Apply and Save.
UE's `UEditorEngine::LoadDefaultEditorModules`, `PlayLevel.cpp` and
`FMaterialEditor::SaveAsset_Execute` support these responsibilities. This plan
does not move all editor bootstrap into Launch, split PIE into a new subsystem,
or replace working controllers solely because their files are large.

## UE Reference And Interface Decisions

The following source observations, rather than inferred ideal layering, own
the reference comparison:

| Responsibility | UE 5.8 source reference | Selected Durin interface and adaptation |
| --- | --- | --- |
| Asset editor service updates | `Source/Editor/UnrealEd/Private/Subsystems/AssetEditorSubsystem.cpp`: `Initialize`, `HandleTicker`, `Deinitialize` | Retain `DAssetEditorSubsystem`; move frame maintenance behind a private `HandleTicker(float)` callback driven by its editor host, independent of MainFrame. |
| Browser data service | `Source/Editor/ContentBrowserData/Public/ContentBrowserDataSubsystem.h`: `UContentBrowserDataSubsystem` | `DContentBrowserDataSubsystem : DEditorSubsystem, IContentBrowserItemDataSink` owns source discovery, activation, path/filter queries and update distribution per editor. |
| Browser providers | `Source/Editor/ContentBrowserData/Public/ContentBrowserDataSource.h`: `UContentBrowserDataSource` | Abstract `DContentBrowserDataSource : DObject, IModularFeature`, with concrete `DContentBrowserAssetDataSource` and `DContentBrowserFileDataSource`. |
| Item ownership | `Source/Editor/ContentBrowserData/Public/ContentBrowserItemData.h` (including its payload, update and sink interfaces) | `FContentBrowserItemData`, `IContentBrowserItemDataPayload`, `FContentBrowserItemDataUpdate`, `IContentBrowserItemDataSink` and an aggregate `FContentBrowserItem`; operations route through the owning source. |
| Shared texture preview | `Source/Editor/UnrealEd/Public/Texture2DPreview.h`, used by TextureEditor viewport code | Shared preview interpretation/rendering belongs in DurinEd `Preview/`, outside the concrete TextureEditor feature. Preserve Mona/RHI ownership rather than copying UE's canvas rendering implementation. |
| Package editing policy | `Source/Editor/UnrealEd/Public/PackageTools.h`: `UPackageTools`, `FUnloadPackageParams`; `Source/Runtime/CoreUObject/Public/UObject/PackageReload.h` | Editor-side `DPackageTools` exposes UE-shaped static unload overloads and options. Engine exposes only the narrow collection mechanism required by that policy. |
| Toolkit identity and consolidation | `Source/Editor/MaterialEditor/Private/MaterialEditor.h`, `MaterialEditor/Private/MaterialEditorModule.cpp`, `TextureEditor/Private/TextureEditorToolkit.h`, `TextureEditor/Private/TextureEditorToolkit.cpp`, `StaticMeshEditor/Private/StaticMeshEditor.h` | Use one `FMaterialEditor` implementation for materials/functions and one `FTextureEditorToolkit` implementation for 2D/volume textures, plus `FStaticMeshEditor`. Put concrete controllers in each module's `Private/` root; keep actual Mona widgets under `Widgets/`. |

The 2026-11-16 local source review verified that MaterialEditorModule's material
and material-function creation overloads both instantiate FMaterialEditor, and
FTextureEditorToolkit handles UVolumeTexture within the same texture controller.
Separate FMaterialFunctionEditor and FVolumeTextureEditorToolkit controllers are
therefore not selected. Consolidation shares controller implementation, not
unrelated document state or asset-specific editing policy. UE's concrete
controller headers above live directly under Private/, not a required Toolkits/
subdirectory. Durin's FLevelEditorToolkit remains an explicit adaptation of its
existing controller role; UE's SLevelEditor is a Slate surface/host.

Public API cross-checks:
[asset editor subsystem](https://dev.epicgames.com/documentation/en-us/unreal-engine/API/Editor/UnrealEd/UAssetEditorSubsystem),
[browser data source](https://dev.epicgames.com/documentation/unreal-engine/API/Editor/ContentBrowserData/UContentBrowserDataSource),
[package unloading](https://dev.epicgames.com/documentation/en-us/unreal-engine/API/Editor/UnrealEd/UPackageTools/UnloadPackages).

### Browser Interface Surface

Align names and argument roles with UE, adapting `TArrayView`/`TFunctionRef` to
the existing Durin span/callback conventions:

- Data service: `ActivateDataSource`, `DeactivateDataSource`,
  `EnumerateItemsUnderPath`, `EnumerateItemsAtPath`,
  `EnumerateItemsMatchingFilter`, and `Tick`.
- Source: `Initialize`, `Shutdown`, `RegisterDataSource`,
  `UnregisterDataSource`, `SetDataSink`, `CompileFilter`,
  `EnumerateItemsAtPath` and `EnumerateItemsMatchingFilter`.
- Operations: `CanSaveItem`/`BulkSaveItems`, `CanRenameItem`/`RenameItem`,
  `CanCopyItem`/`BulkCopyItems`, `CanMoveItem`/`BulkMoveItems`, and
  `CanDeleteItem`/`BulkDeleteItems`. Retain distinct creation and duplicate
  operations; do not reinterpret copying as package duplication.
- Item data: `GetOwnerDataSource` plus provider-owned payload; selection-facing
  `FContentBrowserItem` dispatches to its constituent item data rather than
  inferring execution policy from a central item-kind switch.
- Use logical/virtual destination paths at the public operation boundary.
  Providers resolve physical paths and package identities. Define
  `EContentBrowserItemSaveFlags` with an explicit mapping from current save modes.

Source registration uses the existing modular-feature mechanism and scoped
module registrations, not a second custom provider registry. The subsystem
retains active reflected source instances and enumerates their GC references;
item handles identify both a source instance and its registration generation.
Expired handles cannot silently dispatch to a replacement source with the same
name. Provider payloads remain opaque outside their source.

Merge logical folders for presentation while preserving all contributing source
items. Batch operations partition by source and preserve per-item outcomes;
cross-source operations require an explicitly supported transfer contract and
otherwise reject before mutation. Never convert a partial batch failure into
unqualified success. Existing structured recovery results remain available even
where UE's outer operation returns `bool`.

Deletion is an intentional signature adaptation: retain the current prepared,
confirmed deletion operation and require its validated request context at the
provider `BulkDeleteItems` boundary. Do not add an unconfirmed destructive
shortcut to imitate UE's signature. Freeze the exact context type and mapping
to existing deletion plans in Stage 0, retaining stale-confirmation checks,
companion-file policy, cancellation and recovery.

## Scope And Existing Plan Boundaries

- [UE Asset Editor Architecture](UEAssetEditorArchitecture.md) completed its
  selected definition-dispatch, reflected-session, toolkit/host and presentation
  scope on 2026-11-13. Its native interaction exclusions and direct-toolkit
  limitations remain unqualified. This plan owns the service-update migration
  and toolkit consolidation described here. Shared applicable evidence may be
  reused without claiming acceptance of those excluded interactions.
- [Runtime Startup And Scene Activation](../../RuntimeStartupAndSceneActivation.md)
  retains project/scene readiness and the one-frame-loop contract. Service
  updates integrate with its current safe points; no second startup loop or
  readiness owner is introduced.
- [Restart-Based Plugin System](../2026-12/RestartBasedPluginSystem.md) owns plugin
  enablement and loading. This plan adds no Python/MCP enablement policy or
  hot-reload guarantee.
- [DurinEditor SDK Packaging](../2026-12/DurinEditorSdkPackaging.md) owns SDK distribution.
  Export/include changes must be communicated there without claiming SDK
  packaging acceptance here.
- The current [Content Browser contract](../../../Editor/Architecture/Assets/ContentBrowser.md#operations)
  deliberately specifies a private concrete source with no provider registry.
  Stages 2-3 explicitly replace that selected design with UE-style modular
  sources; this is a new decision, not a claim about existing behavior.
- Start within existing modules: shared browser contracts and service in
  ContentBrowser; concrete providers in separate responsibility folders in that
  module; shared preview in DurinEd; package policy in AssetTools; collection
  mechanism in Engine. Additional UE-equivalent DLLs are not required for API
  alignment and are outside this plan.

Search and migrate shared symbols across production and test roots of every
project declared in [Durin.dworkspace](../../../../Durin.dworkspace): Engine, Sandbox
and RoadWeaver. Include RoadWeaverEditor registrations and project-defined
editors. Complete each interface migration without permanent aliases, forwarding
headers or a second legacy dispatch path. Temporary migration helpers must be
removed before the owning stage closes.

## Implementation Stages

### Stage 0 Evidence (2026-11-12)

Baseline revision `3563d2bbd`, Windows `windows-msvc-x64`,
`Win64-Debug-DurinEditor`, with only this plan edited. Native build/test ran
outside the sandbox after the first sandboxed build reproduced MSVC C1902.
The outside-sandbox build passed; no compiler/PDB configuration was changed.
Receipts below are under `Build/.agent-state/logs/`:

| Selection | Result | Receipt |
| --- | --- | --- |
| EditorOperationTests / FAssetEditorSessionTests.* | 38 passed | `20261112-102557-044445-31700-EditorOperationTests.log` |
| ContentBrowserWorkflowTests | 158 passed, 2 skipped | `20261112-102648-395744-27368-ContentBrowserWorkflowTests.log` |
| TextureThumbnailTests | 14 passed | `20261112-102732-539338-7868-TextureThumbnailTests.log` |
| MaterialThumbnailTests | 8 passed | `20261112-102800-949556-23972-MaterialThumbnailTests.log` |
| AssetPackageTests / FAsyncAssetLoadTests.Editor*Unload* | 2 passed | `20261112-102827-608613-2692-AssetPackageTests.log` |

The two browser skips require Windows directory/file symlink privileges and
remain unqualified; they are not failures or passes. All 220 executed baseline
cases passed. The baseline does not qualify later source changes.

Stage 1 affected-selection analysis expands to 20 targets through the shared
DurinEd module label. Focused session and host targets are selected because the
changed private method has no external source consumers and only service/shell
ordering changes; preview/browser/package baselines are not claimed as refreshed
behavior validation. The final combined all-build gate remains in Stage 6.

### Frozen Stage 0 Contracts

The workspace inventory is stored at
`Build/EditorResponsibilityAndUEInterfaceAlignment/stage0-consumers.txt`:
861 matching source/test lines in Engine; no current matching consumers in
Sandbox or RoadWeaver. The search covers all six production/test roots and
module manifests/CMake inputs. Engine owners are DurinEd/MainFrame (session
pump), ContentBrowser (data model/discovery/operations), TextureEditor and
MaterialEditor (shared preview), AssetTools/Engine (package collection), and
the four feature-editor modules (toolkits). Test consumers include both
EngineTests and AssetTests; future migrations must search those roots again.
Public LevelEditor toolkit headers and reflected subsystem declarations are
part of the compile closure even when project consumers currently have no hits.

- Source instances are initialized and registered directly as modular features,
  following UE `UContentBrowserDataSource::Initialize(bool)` and
  `RegisterDataSource()`. There is no second class/factory registration registry.
  The editor subsystem distinguishes available instances from active instances;
  activation attaches its sink and deactivation detaches it. Deactivation first
  closes operation admission and invalidates that activation's item handles.
  Reactivating the same instance gives it a new activation generation, so retained
  items cannot silently become callable again. Shutdown unregisters the instance.
  This replaces the initial class-factory decision after checking UE's concrete
  implementation on 2026-11-12; the extra factory layer served no required behavior.
- Each folder item retains all source contributors under the normalized virtual
  path. The public aggregate forwards capability/operation calls to owned item
  data. Unsupported cross-source moves/copies are rejected for the whole batch
  before any provider writes; independently executable same-source batches
  retain their per-item structured outcomes.
- Discovery workers capture immutable value snapshots, cancellation and the
  editor/project/source generation tuple. Only owner-thread publication resolves
  live providers. Cancellation or provider/project retirement rejects publication
  and releases captured payloads without invoking retired code.
- UE save flags now support all combinations through existing package policy.
  Dirty predicates select `LoadedDirtyPackage`; absent a dirty predicate selects
  `CanonicalResave`. Loaded-only requests require residency and retain exports
  through execution. Unknown bits reject; no redundant AssetTools enum was added.
- `FContentBrowserDeleteContext` is a move-only operation-scoped capability
  binding source activation identity, immutable confirmation and the existing
  retained deletion execution session. `BulkDeleteItems(items, context)` checks
  owner, exact scope, fingerprints and admission again. Panel owns user
  confirmation; provider owns execution. A context cannot be reused after
  completion/cancellation or moved to another source. Existing companion policy,
  stale-plan diagnostics and compensation remain authoritative.
- The private asset service `HandleTicker(float)` runs once after tool/script/
  world work and before MainFrame's frame callback. It retains the existing
  `DispatchEditorCallback` transaction/host scope and rechecks `CanCall` after
  callbacks. Shutdown finishes the current borrowed operation, skips subsequent
  sessions and leaves physical teardown to the outer owner boundary. No ticker
  callback outlives its editor; no second loop is introduced.
- Selected baseline cases: `EditorOperationTests/FAssetEditorSessionTests.*`,
  `ContentBrowserWorkflowTests`, `TextureThumbnailTests`, `MaterialThumbnailTests`,
  and `AssetPackageTests/FAsyncAssetLoadTests.Editor*Unload*`. Query current target
  membership before execution. Stage 4's bounded Vulkan cases are
  `FThumbnailVulkanTests.TexturePreviewPreservesRawChannelsSrgbAndAspectRatio`
  and `FThumbnailVulkanTests.Texture2DThumbnailUsesBuiltNormalAndRejectsReplacedAllocation`;
  backend teardown coverage still requires inspection before that stage closes.

### Stage 0: Freeze interface parity and baseline evidence

Dependencies: none. Outcome: an implementation-ready API inventory, adaptation
list and bounded test baseline, without treating design review as test evidence.

- [x] Recheck UE source signatures and record header/method references for the
  interfaces above. Explicitly distinguish UE behavior from Durin adaptations.
- [x] Inventory changed symbols and consumers in all three workspace projects,
  including tests, reflection inputs, module manifests and exported headers.
- [x] Freeze the source initialization/activation and registration-generation
  contract, folder aggregation, async discovery ownership, save-flag mapping,
  cross-source rejection rules and confirmed-delete context.
- [x] Freeze the host service-update ordering and shutdown/reentrancy behavior.
  UE's asset subsystem ticker currently handles deferred restore; Durin's
  document-close maintenance is a deliberate extension and must run each frame,
  not inherit UE's one-second ticker interval.
- [x] Query current registry cases and capture focused baseline receipts for
  sessions, browser operations, preview consumers and package unloading. Record
  existing failures/skips separately with a reproducing baseline.

Acceptance: every principal interface has an owner, UE counterpart or documented
adaptation, consumer inventory, and behavior-based validation selection. Keep
unresolved signature decisions in this stage until resolved; do not begin the
affected migration with an implicit competing contract.

### Stage 1: Advance asset editor sessions independently of MainFrame

Dependencies: Stage 0. Outcome: service-only and windowed hosts advance the same
asset editor semantics through their editor frame.

Scope: DurinEd `Subsystems/AssetEditorSubsystem`, `AssetEditorSessions`,
`Editor/EditorEngine`; MainFrame frame/close pumping; session/host test fixtures.

- [x] Move the public `TickAssetEditors` maintenance implementation behind the
  private `HandleTicker(float)` entrypoint. Let DEditorEngine invoke it through
  narrow host access at the existing owner-controlled update boundary.
- [x] Invoke it once per admitted editor frame, after tool/script/world updates
  and before shell presentation. Preserve subsystem callback/transaction scopes
  and stop subsequent work immediately on shutdown or retirement requests.
- [x] Remove semantic maintenance from normal MainFrame ticking. Route any
  special close pump through the same host boundary, never two independent pumps.
- [x] Migrate tests to exercise the editor frame rather than manually compensating
  with `TickAssetEditors`. Remove the obsolete public entrypoint and consumers.

Validation: focused session cases in `EditorOperationTests`, plus affected host
cases in `EditorHostToolTests`. Verify pending Save/Cancel, grouped close,
deferred restore, no-shell operation, no double advancement, shutdown during a
callback and successive editor lifetimes. Build owning modules and consumers
selected by changed headers. No new global ticker framework is needed.

Acceptance: an editor frame without a MainFrame completes deferred semantic work;
adding a shell does not change its outcome or advance it twice. No public caller
or test requires `TickAssetEditors`.

Stage 1 evidence, 2026-11-12: final source/test inputs based on `3563d2bbd`,
Windows `windows-msvc-x64`, `Win64-Debug-DurinEditor`, outside-sandbox MSVC.
`EditorOperationTests/FAssetEditorSessionTests.*` passed 39 cases, including the
new shell-observes-refreshed-state/one-update regression; `EditorHostToolTests`
passed 39 cases. Receipts under `Build/.agent-state/logs/` are
`20261112-102936-325273-29048-EditorOperationTests.log` and
`20261112-103024-629747-13424-EditorHostToolTests.log`.
The host target build also compiled the concrete feature/editor consumer closure.
No production/test inputs changed after these runs; subsequent edits only record
this evidence. All workspace source/test roots have no `TickAssetEditors` hits.
Changed-document and all-plan validation passed. No GPU or application-hosted
validation was required for this service-ordering stage.

### Stage 2: Introduce UE-shaped browser data contracts and providers

Dependencies: Stages 0-1. Outcome: source ownership and item dispatch exist as
real contracts, with built-in providers using the existing operation substrate.

Scope: ContentBrowser public data headers; data subsystem/source registration;
asset/file provider implementations; private discovery and operation code;
reflection/module manifests and provider fixtures.

- [x] Add the data subsystem, abstract source, item data, payload, filter and
  save-flag contracts from the interface map. Keep class names aligned with UE.
- [x] Register initialized asset/file source instances through modular features;
  retain per-editor instances, separate available and active sources,
  and shut down sources before releasing their service/payload dependencies.
- [x] Move asset capabilities into the asset provider and filesystem capabilities
  into the file provider. Call AssetTools and existing filesystem mechanisms;
  preserve staging, rollback, compensation and mutation notifications.
- [x] Implement logical path routing and folder aggregation. Partition batch work
  by source and reject unsupported transfers before any physical writes.
- [x] Keep worker captures immutable and owned. Resolve live reflected sources
  only at the owner-thread boundary; reject stale generation/project results.
- [x] Preserve the existing confirmed deletion flow through the explicit context
  adaptation. A provider capability query does not authorize later I/O.

Validation: public provider cases in `ContentBrowserDataTests`, plus existing
mechanism cases in `ContentBrowserWorkflowTests`: ownership
dispatch, same-name source replacement, deactivate/reactivate, opaque payload
release, merged folders, mixed-source selection, cross-source rejection,
capability/execution revalidation, save-mode parity and stale confirmed deletion.
Use a small test provider to demonstrate extension without editing built-in
item-kind switches; do not create a new production backend for the test.

Acceptance: built-in operations use their provider contracts. Provider withdrawal
cannot leave callable stale payloads or publish retired async results. No parallel
legacy source continues to execute migrated operations.

The implemented [provider contract](../../../Editor/Architecture/Assets/ContentBrowserData.md)
owns the lasting API/lifetime rules. The old private source is now
`FContentBrowserRequestContext`; existing panel adapters and native providers use
that one operation implementation. Stage 3 still owns replacing the panel's direct
request-context binding with the data service, not a second rewrite of mutations.
UE's payload/update/sink declarations are all in `ContentBrowserItemData.h`;
the earlier separate payload-header reference was incorrect and is corrected here.
New APIs and reflected classes are exported by the existing ContentBrowser module;
no new DLL or DurinGame dependency was introduced.

Stage 2 final-input evidence, 2026-11-12, working inputs based on `f5093a4f3`,
Windows `windows-msvc-x64` / `Win64-Debug-DurinEditor`, outside-sandbox MSVC:

| Selection | Result | Receipt under `Build/.agent-state/logs/` |
| --- | --- | --- |
| ContentBrowserDataTests | 20 passed | `20261112-120148-569758-3068-ContentBrowserDataTests.log` |
| ContentBrowserWorkflowTests | 158 passed, 2 existing symlink-privilege skips | `20261112-112933-874134-22784-ContentBrowserWorkflowTests.log` |
| EditorHostToolTests | 39 passed | `20261112-115220-587763-30912-EditorHostToolTests.log` |
| EditorAssetWorkflowTests | 44 passed | `20261112-113008-154379-35100-EditorAssetWorkflowTests.log` |
| PythonScriptPanelTests | 8 passed | `20261112-113017-076547-35912-PythonScriptPanelTests.log` |
| Editor all, Engine/Sandbox/RoadWeaver closure | passed | `20261112-113229-460750-31816-cmake.log`; final interface incremental `20261112-120149-896789-21740-cmake.log` |

These are 269 executed passes and two unqualified permission skips. The final
source changes tightened batch-save activation checks, registered-instance
GC retention, and invalidation of handles created before activation, with
regressions for each; the provider suite was refreshed afterward. Host lifecycle
coverage was refreshed after the GC change. The unchanged legacy consumer
workflows do not enter this new routing branch; their receipts remain applicable.
The final incremental build covers the updated implementation, with the earlier
all build covering its unchanged header/reflection and cross-project closure.
`Build/EditorResponsibilityAndUEInterfaceAlignment/stage2-inputs.json` records
final production/test hashes; `stage2-consumers.txt` records the consumer search.

Affected selection expands to the whole Engine test project for a new test source.
Focused owning/consumer targets are used instead: only ContentBrowser and its
white-box workflow fixtures changed, with no runtime/rendering algorithm changes.
One broad incremental build was required for public Item layout and reflected
class/module-graph integration across all workspace projects. This does not close
the later Stage 6 final-input build or application-startup gates. No GPU or native
window qualification is claimed for Stage 2.

The first Stage 2 checkpoint exposes `ContentBrowserItem.h` and one
`FContentBrowserItem` snapshot used by discovery, operations and extension
contexts. It deletes `FExtensionItem`, `EExtensionItemKind` and their translation
function, including the separately stored extension stable ID. Consumers call
the shared item's identity operation instead. This is an incremental interface
migration; it does not yet claim UE's ItemData/payload/provider dispatch or close
any of the full-stage checkboxes above.

Checkpoint validation on 2026-11-12, inputs based on `e2be387ed`, Windows
`windows-msvc-x64` / `Win64-Debug-DurinEditor`, outside-sandbox MSVC:

| Selection | Result | Receipt under `Build/.agent-state/logs/` |
| --- | --- | --- |
| ContentBrowserWorkflowTests | 158 passed, 2 symlink-privilege skips | `20261112-103827-232648-33588-ContentBrowserWorkflowTests.log` |
| EditorHostToolTests | 39 passed | `20261112-103853-171413-30760-EditorHostToolTests.log` |
| PythonScriptPanelTests | 8 passed | `20261112-103901-602051-32944-PythonScriptPanelTests.log` |
| EditorAssetWorkflowTests | 44 passed | `20261112-103912-385675-32832-EditorAssetWorkflowTests.log` |
| StaticMeshThumbnailTests | 10 passed | `20261112-104041-983423-17696-StaticMeshThumbnailTests.log` |
| ThumbnailTests | 74 passed | `20261112-104057-564443-34292-ThumbnailTests.log` |

All 333 executed cases passed; two Windows permission skips remain unqualified.
The thumbnail white-box targets require the ContentBrowser Public include
directory now that their shared item lives there; no DLL dependency was added.
Only test indentation/line endings and documentation changed after the receipts.
All workspace production/test roots were checked for removed extension item
names and the old private-qualified item name; no remaining hits exist.
This checkpoint uses focused affected consumers rather than the final all-build
gate: it changes a value type's ownership and extension representation, not GPU
behavior, provider lifecycle or package operations. The full Stage 2 gates remain
open and these receipts cannot qualify their future implementation.

### Redundancy Review

| Observation | Decision and retained behavior |
| --- | --- |
| Browser item versus extension-only item and Folder/Directory enum translation | Removed in the first Stage 2 checkpoint. Extensions retain value-owned selection/primary snapshots, including ordinary-file paths; no asset loading is introduced. |
| Proposed registration-of-source-classes plus activation factory | Removed from the selected design after checking UE's direct instance registration. Preserve available/active separation and activation generations; they protect different lifetimes. |
| Private concrete source and public provider appearing to own the same role | Private implementation renamed to request context and reused as one mutation/recovery substrate. Generic dispatch is source-owned; no forwarding aliases or second mutation engine were retained. |
| AssetTools and native fixtures importing Engine private package collection declarations | Stage 5 replaces both include-directory injections with one public weak-identity Engine bridge. AssetTools owns dirty/transaction policy; Engine retains the one GC/flag/retirement implementation. |
| Batch unload success based on candidate submission | Stage 5 reports actual candidate package retirement; no separate success flag can claim a wholly retained batch succeeded. |
| New coarse source-change notification | Replaced with UE-shaped `FContentBrowserItemDataUpdate`/`QueueItemDataUpdate`, sourced from committed effects rather than operation attempts. |
| Native Asset/File sources both contributing the same physical folder | Stage 3 collapses the duplicate executable identity. Mixed native selections share one atomic backend; unrelated providers retain separate contributors and require explicit transfer support. |
| Discovery preparation retained in the mutation request context | Stage 3 separates per-view owned captures into the service-bound data query. Panels hold no request context; query completion uses ordinary provider enumeration. |
| Panel-specific asset/file command branches and physical-path drag reconstruction | Stage 3 replaces them with item capabilities, virtual destinations and retained owner identities. No parallel legacy panel operation path remains. |
| `NotifyMountedContentMutation` versus `NotifyScopedContentMutation` host callbacks | Retained at the native adapter for external create/import and registry reconciliation consumers. Provider frame updates drive browser state; the unscoped fallback still expresses unknown external coverage and is not a second mutation engine. |
| Virtual path, physical path and package identity stored on an item | Not proven redundant: unmounted files, logical folder navigation and package-backed operations use different identity domains. Provider payload migration should move ownership rather than delete required identities. |

### Stage 3: Migrate browser presentation and external consumers

Follow-up review, 2026-11-12, based on `d645748ba`: native item payloads now
retain shared immutable policy instead of a mutation executor and deletion-session
map. Commands create execution contexts on demand; pending deletion and temporary
creation alone retain them across calls. Original source/mount admission guards,
batch policy deduplication and one atomic mixed native backend remain intact.
This follows the UE provider/payload responsibility boundary, without claiming
that the private Durin recovery implementation has an identical UE counterpart.

Validation: Windows `windows-msvc-x64` / `Win64-Debug-DurinEditor`, outside-sandbox
MSVC, final native inputs: `ContentBrowserWorkflowTests` 163 passed with two
existing symlink-permission skips (`20261112-160149-332088-39172-ContentBrowserWorkflowTests.log`);
`ContentBrowserDataTests` 22 passed (`20261112-160533-498677-40096-ContentBrowserDataTests.log`).
Receipts are under `Build/.agent-state/logs/`. The affected selector also lists
EditorAsset, PythonScriptPanel, SceneImport and thumbnail targets by module label;
these are not rerun because this change is private native payload/execution lifetime,
with no public API, extension, import or thumbnail changes. Workflow/provider suites
cover the changed routing and lifecycle. No all-build or application-startup gate
is claimed; Stage 6 remains outstanding.

Dependencies: Stage 2. Outcome: every browser uses the data service; panel state
and user confirmation remain local to each browser.

Implementation decisions, 2026-11-12: extract pure discovery preparation from the
mutation request context into per-view query state. Pass completed native
snapshots through the provider filter/enumeration contract on the owner thread;
never invoke a reflected provider on a worker. Keep a weak data-subsystem binding
in the browser host. Native Asset/File adapters explicitly support mixed native
batches through their one existing atomic backend. Collapse their duplicate
physical-folder operation identity while retaining unrelated providers' logical
folder contributions. Expose immutable provider-neutral deletion previews, with
the validated execution capability still private to its provider. Creation/import
and definition registration remain independent of provider membership.

Scope: ContentBrowser Panels/Model/Query/refresh coordinator/operations/public
host contracts; MainFrame; AssetForgeBuiltins; LevelEditor, MaterialEditor,
TextureEditor, StaticMeshEditor; RoadWeaverEditor contributions and all tests.

- [x] Replace panel-facing direct request-context dispatch with a weak/service-bound data
  subsystem reference. Keep selection, search, navigation, cancellation cursors
  and presentation settings per panel; do not put them in shared providers.
- [x] Migrate queries, menu capabilities, shortcuts, clipboard and drag/drop to
  `FContentBrowserItem`/`FContentBrowserItemData` and virtual destination paths.
- [x] Preserve independent create/import/details extensions and metadata-driven
  asset definitions. Do not merge browser provider registration with definitions.
- [x] Delete panel-level execution dispatch by item kind. Keep family-specific
  validation inside native request mechanics where required for atomic mixed
  package/file folder operations; do not duplicate staging/rollback by provider.
- [x] Update the implemented Content Browser contract and affected consumer docs
  after the production migration is complete.

Validation: `ContentBrowserWorkflowTests` and affected cases in
`EditorAssetWorkflowTests`, `EditorHostToolTests`, `AssetEditorFamilyTests` and
thumbnail targets that consume browser items. Verify two independent browsers,
refresh after committed operations, ordinary files, assets, redirectors, folder
operations, import/reimport, async teardown and project retirement. Compile
RoadWeaverEditor and affected Sandbox/Engine consumers.

Acceptance: one source-routing path serves every browser and contributed action;
a test provider works through ordinary panel commands. Existing file/asset
workflows and destructive-operation guarantees remain covered. Search all
workspace source/test roots for removed APIs before closing the stage.

Stage 3 final-input evidence, 2026-11-12, working inputs based on `6dcb2ff4b`,
Windows `windows-msvc-x64` / `Win64-Debug-DurinEditor`, outside-sandbox MSVC:

| Selection | Result | Receipt under `Build/.agent-state/logs/` |
| --- | --- | --- |
| ContentBrowserWorkflowTests | 163 passed, 2 existing symlink-privilege skips | `20261112-134854-575041-36068-ContentBrowserWorkflowTests.log` |
| ContentBrowserDataTests | 22 passed | `20261112-134910-132385-19040-ContentBrowserDataTests.log` |
| EditorAssetWorkflowTests | 44 passed | `20261112-134918-525672-10836-EditorAssetWorkflowTests.log` |
| EditorHostToolTests | 39 passed | `20261112-134922-041302-33424-EditorHostToolTests.log` |
| AssetEditorFamilyTests | 7 passed | `20261112-134924-780864-21720-AssetEditorFamilyTests.log` |
| ThumbnailTests | 74 passed | `20261112-134939-647465-3232-ThumbnailTests.log` |
| StaticMeshThumbnailTests | 10 passed | `20261112-134944-607146-35652-StaticMeshThumbnailTests.log` |
| Editor all, Engine/Sandbox/RoadWeaver closure | passed | `20261112-134947-900791-36124-cmake.log` |

These are 359 executed passes and two unqualified permission skips. New tests
exercise a provider with no physical item storage through ordinary panel commands,
two independent browsers and selection migration, target policy rechecks during
clipboard/drop routing, withdrawal/reactivation, native confirmation replacement
and retry, mixed native batching and deferred creation. Unrelated source updates
do not restart another view; source revisions cannot bypass a publication fence.
Existing coverage retains ordinary files, packages, redirectors, companion policy,
folder rollback, import/reimport, asynchronous cancellation and editor retirement.

All source/test roots of Engine, Sandbox and RoadWeaver were searched. MainFrame
now supplies the weak service binding. Feature-editor and RoadWeaver contributions
already use the shared item/extension contracts and needed no separate operation
adapter or registration migration. Panel dispatch no longer references the native
mutation request context or its save-mode/physical-destination APIs. Native
maintenance commands remain explicit asset-provider utilities, independently of
generic item routing. The lasting contracts are in
[Content Browser](../../../Editor/Architecture/Assets/ContentBrowser.md) and
[data providers](../../../Editor/Architecture/Assets/ContentBrowserData.md).

The affected selector expands to the entire Engine test project because a test
CMake declaration changed and private query sources were added. The named owning
and consumer targets above bound the changed behavior; unrelated rendering,
physics and transport suites were not run. The all build covers public host/API
layout, provider vtables/delegates and consumers across all workspace projects.
No rendering algorithm changed, and no GPU qualification or full application
startup is claimed. Stage 6 retains its later final-input/application gates.
Raw inventories and final input hashes are under
`Build/EditorResponsibilityAndUEInterfaceAlignment/stage3-consumers.txt` and
`stage3-inputs.json`. Changed-document and all-plan validation passed; subsequent
changes after these native receipts are documentation only.

### Stage 4: Place shared texture preview mechanisms in DurinEd

Dependencies: Stage 0; execute after Stage 3 in the default sequence. Outcome:
MaterialEditor no longer links TextureEditor solely for a shared preview helper.

Scope: TextureEditor `TexturePreview.h`, its implementation and shared resource
shutdown; DurinEd `Public/Preview` and `Private/Preview`; MaterialEditor graph
previews; texture thumbnails; module dependencies and shader/resource discovery.

- [x] Move `FTexturePreview`, options/channel/interpretation types and
  `RenderTexturePreview` into the shared Durin namespace and Preview folders,
  exporting them from DurinEd. Use `Preview/TexturePreview.h` consistently.
- [x] Keep texture editor toolbars, source/built selection, asset-specific
  settings and volume inspection UI in TextureEditor. Do not move GPU algorithms
  or change their pixel interpretation as part of the ownership migration.
- [x] Transfer shared render-resource teardown to the owning shared lifecycle;
  closing/unloading TextureEditor must not invalidate MaterialEditor previews.
- [x] Migrate all consumers and remove the MaterialEditor-to-TextureEditor
  dependency once no other real use remains. Do not introduce a replacement
  feature-to-feature dependency or compatibility namespace alias.

Validation: affected cases in `TextureThumbnailTests`, `MaterialThumbnailTests`
and `MaterialEditorInteractionTests`; compile every preview consumer. Run a
bounded existing case from `ThumbnailVulkanTests` to verify real texture display
output/resource lifetime across the export/resource-owner change. Stage 0 must
identify the case covering channel/normal interpretation and backend teardown;
extend meaningful coverage if missing. Full GPU qualification is not required
for a mechanical move with unchanged rendering behavior.

Acceptance: MaterialEditor builds without TextureEditor as a dependency, both
features retain correct preview output, and shared resources are released once
after their consumers retire and before the render thread stops.

Stage 4 final-input evidence, 2026-11-12, inputs based on `caede8f7f`,
Windows `windows-msvc-x64` / `Win64-Debug-DurinEditor`, outside-sandbox MSVC:

| Selection | Result | Receipt under `Build/.agent-state/logs/` |
| --- | --- | --- |
| TextureThumbnailTests | 14 passed | `20261112-151148-179655-26992-TextureThumbnailTests.log` |
| MaterialThumbnailTests | 8 passed | `20261112-151242-257395-22612-MaterialThumbnailTests.log` |
| MaterialEditorInteractionTests | 67 passed | `20261112-151337-811194-3740-MaterialEditorInteractionTests.log` |
| ThumbnailVulkanTests, Stage 0 raw/channel/aspect and built-normal cases | 2 passed | `20261112-151432-942444-25364-ThumbnailVulkanTests.log` |

All 91 executed cases passed without skips. The Vulkan fixture releases shared
preview resources before renderer/thread/RHI teardown. Selected test builds
compile all preview consumers, including both texture editor toolkits and the
material graph, with MaterialEditor's TextureEditor dependency removed. Workspace
source/test inventory is in `Build/EditorResponsibilityAndUEInterfaceAlignment/stage4-consumers.txt`;
no old include, qualified shared type or shader-program consumer remains.
The affected selector expands through shared module labels; these named tests
bound this mechanical ownership change, while Stage 6 retains the all-build gate.
Only documentation changed after native validation.

UE 5.8 source was rechecked locally: `UnrealEd/Public/Texture2DPreview.h`
exports `FBatchedElementTexture2DPreviewParameters`, implemented with preview
shader registration in `UnrealEd/Private/Texture2DPreview.cpp`. TextureEditor
viewport clients and UnrealEd texture thumbnails consume it. Durin aligns that
shared responsibility, not an identical class signature: `FTexturePreview`
retains its Mona registration, bounded uploads and RHI resource ownership.
TextureEditor retains toolbars, Source/Built policy and volume slicing. DurinEd
module shutdown now releases the shared renderer after dependent modules retire
and before Launch stops the render thread; TextureEditor no longer releases it.
Shader source and GPU algorithms are unchanged. No compatibility alias or
forwarding header remains. Lasting contracts and SDK export ownership notes
were updated alongside the module map.

Stage 4 resource simplification follow-up, 2026-11-12, inputs based on
`f8bd0fd73`, same Windows profile/preset and outside-sandbox MSVC environment:
shared resources now live only in the creation slot payload, borrowed during a
draw. Interactive outputs omit CPUReadback; scheduled thumbnail captures opt in
explicitly. Synchronous uploads and rendering interpretation are unchanged.
All Engine/Sandbox/RoadWeaver production/test roots were searched for callers.
The affected selector expands through DurinEd labels; focused texture/material
consumer tests and the two existing Vulkan cases cover this resource-only change.

| Selection | Result | Receipt under `Build/.agent-state/logs/` |
| --- | --- | --- |
| TextureThumbnailTests | 14 passed | `20261112-152213-775879-31544-TextureThumbnailTests.log` |
| MaterialThumbnailTests | 8 passed | `20261112-152224-564772-6772-MaterialThumbnailTests.log` |
| ThumbnailVulkanTests, same two preview cases | 2 passed | `20261112-152335-654892-22744-ThumbnailVulkanTests.log` |

All 24 final cases passed, no skips. Vulkan coverage now checks both interactive
and capture allocation flags as well as the existing raw/channel/aspect and
built-normal pixel output and backend teardown. The initial Vulkan run
`20261112-152247-946513-27552-ThumbnailVulkanTests.log` had one passing case and
one failure from a new assertion made while asynchronous resource preparation
was pending. The test now waits for capture readiness before asserting interactive
allocation flags; production code was unchanged for the successful rerun.
Earlier CPU receipts remain applicable after this test-only correction.
Only documentation changed after the final native run.

### Stage 5: Expose UE-shaped package tools through an explicit engine bridge

Dependencies: Stage 0; execute after Stage 4 in the default sequence. Outcome:
editor policy consumes a declared mechanism rather than Engine's private tree.

Scope: AssetTools `PackageUnloading`, its public API and callers; Engine
`Private/Asset/Tools/PackageCollection.h` and implementation; reflected header
registration where required; package and asset-workflow fixtures.

- [x] Introduce the editor-side abstract reflected `DPackageTools` facade,
  matching UE's `UPackageTools` role, with static `UnloadPackages` overloads for
  packages, packages/error/dirty policy, and `FUnloadPackageParams` options.
  Map containers and errors to Durin conventions; add reflection only for
  supported scripting signatures, not arbitrary span-based functions.
- [x] Preserve the AssetTools policy/Engine mechanism split. Define a narrow
  exported package-collection bridge under Engine Public/Asset, with explicit
  admission, candidate identity and collection-result semantics. Do not expose
  unrelated Engine internals or transfer GC ownership to AssetTools.
- [x] Align the outer bool with UE: true means the loaded-package set changed,
  not merely that candidates were submitted. Preserve detailed errors for dirty
  or still-referenced packages and use the mechanism's actual outcome.
- [x] Migrate `PackageTools::UnloadPackages` consumers and remove the superseded
  namespace API. Delete the private Engine include-directory injection and
  direct `AssetPrivate` usage from AssetTools.

Validation: `AssetPackageTests`, `AssetRuntimeLifecycleTests` and affected
`EditorAssetWorkflowTests` cases. Cover clean/dirty packages, still-referenced
exports, no-op requests, partial success, collection admission during callbacks,
object retention and accurate bool/error results. Compile Engine, AssetTools
and each affected workspace consumer; inspect the Game dependency closure for
accidental editor imports without adding an unrelated Game runtime gate.

Acceptance: no cross-module private include remains in this bridge; policy
results reflect actual collection outcomes and no package schema/format changes
are needed.

Stage 5 final-input evidence, 2026-11-12, inputs based on `e1ce45ae1`,
Windows `windows-msvc-x64` / `Win64-Debug-DurinEditor`, outside-sandbox MSVC:

| Selection | Result | Receipt under `Build/.agent-state/logs/` |
| --- | --- | --- |
| AssetPackageTests | 242 passed | `20261112-153838-411233-31268-AssetPackageTests.log` |
| AssetRuntimeLifecycleTests | 1 passed | `20261112-153225-559151-3300-AssetRuntimeLifecycleTests.log` |
| EditorAssetWorkflowTests | 44 passed | `20261112-153438-531447-31700-EditorAssetWorkflowTests.log` |
| StaticMeshEditor consumer build | passed | `20261112-153444-953307-39120-cmake.log` |

All 287 final cases passed without skips. New coverage verifies dirty rejection
and explicit discard, duplicate candidates, stale weak identity versus a replacement
resident instance, collection-time rejection, and transaction history retaining a
package until reset is enabled. Existing tests retain clean/dirty mixed batches,
partial success, surviving standalone flags and sibling collection. Empty and
wholly referenced batches now correctly return false with appropriate diagnostics.
Guarded package-loading callbacks exercise the public collection admission path
through native fixture cleanup. The editor facade rejects before transaction reset
or flag mutation when collection is inadmissible; Engine rechecks at execution.

The abstract reflected `DPackageTools` and its nested `FUnloadPackageParams`
follow UE 5.8 `UnrealEd/Public/PackageTools.h`. Only the class is reflected;
span overloads are native, as UE's unload functions are not UFUNCTIONs. The
options own their package list, include dirty policy and `bResetTransBuffer`,
and preserve output diagnostics. Durin uses the documented changed-set bool
meaning even for empty input, deliberately differing from UE 5.8's true-valued
empty-array early return. No world replacement or new package schema is added.

Engine's bridge accepts weak instance identities rather than paths that could
select a replacement object. It returns admission, actual collected count and
referenced candidate paths; private flag/GC/resource-retirement/cache mechanics
remain in Engine. Runtime saved-dependency policy reuses that same collector.
AssetTools retains dirty-package/export pinning and transaction policy. Removed
namespace/header APIs and both private include-directory injections have no
remaining production/test consumers in Engine, Sandbox or RoadWeaver.

Consumer and removed-API inventories, source hashes and the Game closure inspection
are under `Build/EditorResponsibilityAndUEInterfaceAlignment/stage5-*`.
The Game required-module closure and existing Game Ninja graph contain no
AssetTools/DurinEd runtime imports; runtime module manifests are unchanged.
The additional DurinEd test link is conditional on DURIN_WITH_EDITOR. No Game
runtime or GPU execution was required. Package test builds cover Engine,
AssetTools and reflection; workflow and explicit mesh builds cover both changed
feature importers. Sandbox/RoadWeaver have no affected API consumers.

Affected selection expands to all tests because shared fixture CMake changed.
Those edits remove an include-path workaround and migrate one fixture helper;
the named owning/lifecycle/workflow targets bound the affected behavior. Stage 6
retains the combined all-build and application gates. Later edits after lifecycle,
workflow and mesh receipts only add package-test coverage/metadata and docs;
their production inputs and environment remain unchanged.

Resolved intermediate diagnostics: the initial build log
`20261112-152915-196550-38136-cmake.log` found a missing private guard qualifier;
`20261112-153503-592164-22900-cmake.log` and
`20261112-153556-108524-26112-cmake.log` found missing test dependency/justification
metadata. The first transaction test run
`20261112-153735-294164-22280-AssetPackageTests.log` passed 241 cases and failed
the new fixture because its asset lacked Transactional; adding the flag yielded
the 242-case final pass. These are resolved failures, not acceptance passes.
Lasting residency/package contracts, the module map and SDK export notes are
updated; subsequent changes after native validation are documentation only.

### Stage 6: Align toolkit identities and close integrated validation

Dependencies: Stages 1-5. Outcome: material/function and 2D/volume texture assets
use their respective shared controller implementations, concrete controllers
live in module Private/ roots, and final evidence covers the complete migration.

Scope: toolkit controllers, document/session integration, asset definitions and
factories, preferences, public LevelEditor includes, module manifests,
Engine/Sandbox/RoadWeaver consumers and owning architecture/module documentation.
Execute the following increments in order; keep the final all-build gate once
after consolidation and consumer migration.

#### 6.1: Freeze consolidation and persistence mappings

- [x] Refresh the controller/factory/definition and test inventory across all
  three workspace projects. Record the UE material/function factory overloads
  and texture volume handling as the implementation reference, distinguishing
  shared C++ controller types from toolkit instances and document identities.
- [x] Record how each existing asset family selects its controller mode,
  document/session policy, toolkit ID, layout profile/version and settings.
  Preserve existing serialized IDs and restore behavior through the merge,
  including distinct family IDs where currently required. One implementation
  may serve multiple explicit family modes; do not create separate derived
  toolkit controllers or compatibility wrappers to retain the old split.
- [x] Inventory public LevelEditor controller consumers and select the minimal
  public module/interface access they need before moving its header private.
  Migrate every workspace consumer without public forwarding headers or private
  include-directory injection. Preserve required callable behavior through the
  public module/interface boundary, not concrete controller exposure.

Stage 6.1 decisions, 2026-11-16: the production/test inventory covers all six
Engine/Sandbox/RoadWeaver roots and build metadata. No affected project consumer
exists outside Engine. The former public LevelEditor controller is used only by
LevelEditor implementation files; external access already uses FLevelEditorModule
and DAssetEditor/FAssetEditorToolkit. Retain that public boundary without exposing
the concrete renamed controller. Raw inventory is
`Build/EditorResponsibilityAndUEInterfaceAlignment/stage6-consumers.txt`.

| Asset family | Reflected editor/factory retained | Shared controller mode | Existing persistence retained |
| --- | --- | --- | --- |
| Material and material instance | DMaterialAssetEditor | FMaterialEditor / Material | MaterialEditor toolkit/root, layout version 4, existing material preferences |
| Material function | DMaterialFunctionAssetEditor | FMaterialEditor / Function | MaterialFunctionEditor toolkit/root, layout version 5, MaterialFunctionPreferences.yaml |
| Texture2D | DTextureAssetEditor | FTextureEditorToolkit / Texture2D | TextureEditor toolkit/root and existing preview/settings policy |
| Volume texture | DVolumeTextureAssetEditor | FTextureEditorToolkit / Volume | VolumeTextureEditor toolkit/root and axis/slice/mip/channel state |

Reflected editor class identities, per-instance ownership, role/asset-set keys and
snapshot schemas remain unchanged. Material profile storage continues to use
`MaterialEditor/Profiles/<layout-profile-hash>.yaml`, including function sessions.
The controller mode is selected by the retained family factory, not serialized
as a replacement for old IDs. Sharing an implementation does not permit grouping
incompatible reflected editor families into one instance. Material parameter
collections and cube texture inspection retain their existing separate policies.

#### 6.2: Consolidate material and texture controller implementations

- [x] Merge `MMaterialEditor` and `MMaterialFunctionEditor` into `FMaterialEditor`.
  Route both asset-definition factories to that implementation. Preserve
  material Compile/Apply/Save and function graph/interface/input editing,
  navigation and validation. Function editing now uses isolated transient working
  copies, validated Apply publication and Apply-before-Save, following UE 5.8
  InitEditorForMaterialFunction/UpdateOriginalMaterial/SaveAsset_Execute.
- [x] Merge `MTextureEditor` and `MVolumeTextureEditor` into
  `FTextureEditorToolkit`, with both asset-definition factories using the shared
  implementation. Preserve texture-specific details/import/build behavior and
  Source/Built selection, plus volume axis/slice/mip/channel preview controls.
  Keep selection, preview resources, errors and editable document state scoped
  to their owning asset and lifetime.
- [x] Consolidate shared open/activate/close, commands, Save/Discard, Undo/Redo,
  resource remapping, package reload, host changes and teardown through each
  merged controller. Retain family-specific helpers/models/widgets as needed,
  without a second independent toolkit dispatch/lifecycle path. Verify multiple
  open assets and alternating asset families do not share mutable session state.
- [x] Remove the superseded material-function and volume-texture controller
  classes, factories and source files after migrating consumers. Do not introduce
  `FMaterialFunctionEditor` or `FVolumeTextureEditorToolkit` as replacement types,
  aliases or wrappers.

#### 6.3: Finish controller names, placement and public boundaries

- [x] Rename `MStaticMeshInspector` to `FStaticMeshEditor` while preserving its
  read-only policy; UE's name does not imply adopting all UE mesh editing tools.
- [x] Rename `MLevelEditor` to `FLevelEditorToolkit`. This is an explicit Durin
  adaptation: UE's `SLevelEditor` is a Slate surface/host, while this Durin type
  is a `FBaseAssetToolkit` controller, not a Mona widget.
- [x] Place `FMaterialEditor`, `FTextureEditorToolkit`, `FStaticMeshEditor` and
  `FLevelEditorToolkit` headers/implementations directly under their modules'
  `Private/` roots. Migrate the current public LevelEditor controller header to
  private ownership using the boundary selected in 6.1. Retain feature namespaces
  and actual widgets under `Widgets/`; add no `Toolkits/` controller folders.
- [x] Migrate definitions/factories, preferences, includes, module manifests,
  test dependencies and all workspace consumers. Preserve the 6.1 persistence
  mapping without data migration or legacy C++ aliases. Remove obsolete names,
  headers and duplicate execution paths before closing this stage.

#### 6.4: Document and validate the consolidated final inputs

- [x] Update implemented contracts in the owning Framework, Assets and Materials
  documents and the module ownership map. Record UE parity and every deliberate
  adaptation, shared controller implementations and family-specific session/
  persistence policy. Reconcile shared evidence with the existing asset-editor
  plan without qualifying interactions excluded from its completed scope.
- [x] Complete final integrated build, behavior checks and documentation
  validation, recording remaining failures/skips without converting them to passes.

Validation: affected cases from `EditorOperationTests`, `EditorHostToolTests`,
`EditorShellTests`, `AssetEditorFamilyTests`, `MaterialEditorInteractionTests`
and `ContentBrowserWorkflowTests`, plus registry-selected texture/volume editing
and preview cases affected by the merge. Query current membership rather than
assuming thumbnail-only tests cover controller behavior. Add focused regression
coverage for material/function factory dispatch and graph editing, material
Apply/Save, function Save/Discard and Undo/Redo, 2D/volume factory dispatch,
volume axis/slice/mip controls, and document/preview isolation across multiple
open assets. Verify open/focus/close/restore, host transfer, dirty-close
Save/Discard/Cancel, resource remapping/package reload, read-only mesh inspection,
stable family layouts/settings and provider retirement. Validate restoration of
pre-merge family IDs/snapshots as well as new snapshots; a shared implementation
must not silently merge existing family persistence identities. Cover preview
release on close/reload and shared backend teardown with bounded existing GPU
cases where affected. A bounded normal-editor startup/shutdown smoke covers
service ordering, source activation and shared preview teardown; it does not
qualify native interactions excluded from the other plan's completed scope.

Final build gate: one incremental default-profile Editor `all` build. The risk
is the combined exported-header, reflection-input and dependency-graph migration
across Engine, Sandbox and RoadWeaver, including removal of the public concrete
LevelEditor header; focused owner builds alone do not cover that combined
closure. Do not repeat this broad gate after each consolidation or rename.

Acceptance: all five review items have the selected responsibilities and public
interfaces; material/function and 2D/volume definitions use their respective
single controller implementations; all four concrete controllers are owned by
module Private/ roots and public consumers use declared module/interfaces.
Removed symbols/headers have no workspace consumers; family behavior and
persistence remain intact; relevant final inputs have passing evidence or
explicitly unresolved gates. Earlier rename-only or browser acceptance does not
qualify controller consolidation. The plan is not complete while a required
gate remains open.

### Stage 6 UE document simplification

This decision supersedes the earlier function Session and package-Discard
adaptations. UE references are MaterialEditor.cpp InitEditorForMaterialFunction,
UpdateOriginalMaterial, OnRequestClose and PostUndo, plus MaterialEditor.h PostRedo.
The graph/compiler/Cook contracts of MaterialAttributesAndExecutionContractsRefactor
remain unchanged. ToolkitManager retains sole toolkit ownership.

- [x] Consolidate function state into one private document owned by the toolkit;
  delete the Session API/map, duplicate Working pointer and source-path cache.
- [x] Reuse working-package transaction checkpoints for draft dirty state; remove
  deep Applied snapshots and per-frame graph/property comparisons. Keep a source
  revision token for Durin's supported concurrent roles, without a parallel graph
  mutation or compilation authority.
- [x] Protect publication with a scoped document/source lease; reject resetting,
  ordinary close and reload during publication. Forced toolkit retirement releases
  preview presentation immediately and lets the borrowed publication finish safely.
- [x] Discard recreates the draft from the current source and never reloads disk.
  Keep explicit package reload separate. Undo/Redo uses existing transaction
  notifications to publish only affected function documents, matching UE PostUndo.
- [x] Cover public Save/Apply reentry into Discard and retirement, discard after
  Apply, Undo/Redo publication, cross-document history, conflict/reload/relocation,
  and unchanged material attribute behavior. Update lasting contracts and receipts.

Validation: current registry and affected analysis; owning persistence,
interaction, family and session/host/shell selections; one final incremental
Editor all build and bounded normal-editor smoke. Preview rendering and GPU
algorithms are unchanged; preserve existing applicable GPU evidence boundaries.

Simplification implementation, 2026-11-16: working changes based on
`d5abd0a5098c510908b80718c0691e29d962797b`, Windows `windows-msvc-x64` /
`Win64-Debug-DurinEditor`, outside-sandbox MSVC. One private `FFunctionDocument`
now owns the duplicate function, working package, canvas and derived preview.
The separate `FMaterialFunctionEditingSession`, same-key Session map, borrowed
Working alias, cached source path and deep Applied graph/presentation copies are
removed. Dirty queries use only the working package's existing transaction
checkpoint; Apply and successful replay establish its published checkpoint while
the original source's disk dirty state remains independent.

The source revision token checks semantic and package edits for concurrent Durin
roles. It is refreshed after source checkpoint invalidation, which itself advances
the package edit revision. A local shared document/source lease spans synchronous
publication notifications; a single scoped publishing flag vetoes destructive
reentry. Forced close unregisters history notifications, hides/releases preview
presentation and prevents a late disk Save. Drawing borrows the same document and
checks membership after callback boundaries. Reload admission uses the existing
document replacement participant, with weak prepared bindings and draft revisions;
it adds no source owner or persistent registry.

Discard now preserves applied in-memory source changes. Explicit reload uses the
normal package replacement and completion notification to rebase a clean draft.
Undo/Redo publication listens to existing transaction events and selects only
affected working packages, including history invoked from another document.
Discard/retirement forget working-package history. Separate derived-preview and
working packages remain necessary because preview mutation must not dirty drafts.
Shared graph commands, material attributes, compiler worker snapshots, Cook and
M14 ownership/profile boundaries are unchanged.

Registry and affected receipts are under
`Build/EditorResponsibilityAndUEInterfaceAlignment/stage6-simplification-*`.
The shared test registration/header changes expand affected analysis across Engine;
the bounded selections below cover document semantics, integrated editor lifetime
and unchanged shared function/attribute graph behavior. The final all build covers
workspace consumers and linking; no runtime/compiler API changed.

| Selection | Result | Receipt under `Build/.agent-state/logs/` |
| --- | --- | --- |
| MaterialEditingPersistenceTests | 26 passed | `20261116-181853-462420-43684-MaterialEditingPersistenceTests.log` |
| MaterialEditorInteractionTests | 67 passed | `20261116-181908-681087-43816-MaterialEditorInteractionTests.log` |
| AssetEditorFamilyTests | 13 passed | `20261116-181930-853639-2100-AssetEditorFamilyTests.log` |
| EditorOperationTests | 388 passed | `20261116-181607-775982-43764-EditorOperationTests.log` |
| EditorHostToolTests | 39 passed | `20261116-181628-237547-35132-EditorHostToolTests.log` |
| EditorShellTests | 64 passed | `20261116-181631-093909-22560-EditorShellTests.log` |
| MaterialFunctionTests | 30 passed | `20261116-181648-072597-43076-MaterialFunctionTests.log` |
| MaterialGraphEditingTests | 105 passed | `20261116-181721-776540-36664-MaterialGraphEditingTests.log` |
| Default Editor incremental all build | passed | `20261116-181947-242132-46012-cmake.log` |
| Normal Sandbox editor, --exit-after-ticks=3, 180-second external bound | exit 0 | `20261116-181952-007141-31512-DurinEditor.log` |

All 732 selected cases passed without skips. Final persistence coverage retains
the former public Save -> source notification -> Discard crash as a regression,
plus close/Undo/reload reentry, forced retirement with GC during publication,
notification edits that must remain dirty, Apply/Save isolation, applied-source
Discard, published Undo/Redo, cross-document history, discarded-history cleanup,
external-role conflicts, recursion rejection, explicit reload and relocation.
The existing reopened-volume retirement regression also passed unchanged.

The operation/host/shell and shared function/graph receipts precede the last
private function preview-hide/include cleanup and final test assertions. Those
changes do not affect their source, fixtures, runtime settings or tested behavior;
the final persistence/interaction/family runs cover the changed implementation
and preview retirement boundary.
No shader, rendering algorithm or GPU execution path changed; existing historical
GPU evidence is not represented as a new qualification run.

### Stage 6 review follow-up: function publication and texture retirement

Decision: UE 5.8 duplicates the edited function into a transient working object;
its shared FMaterialEditor publishes changes through UpdateOriginalMaterial and
SaveAsset_Execute applies before saving. Durin will retain family IDs and its
existing reflected editor factories while adopting those ownership/publication
semantics. Function Apply performs authored-graph/dependency validation; the
transient preview material remains the shader-compilation consumer. Original
function object identity and dependent-material references stay stable on Apply.
The owning reflected editor retains the source; working sessions borrow its
identity weakly and release their transient packages/transaction history at close.

- [x] Retire texture compilation and document state at logical close; a retained
  closed toolkit's destructor must not cancel work belonging to a reopened editor.
- [x] Introduce isolated function working sessions, shared graph/port editing and
  Undo/Redo on the working package, source-conflict checks and validated Apply.
- [x] Save applies the selected function before persisting the source; Discard
  drops unapplied edits and reloads applied-but-unsaved source changes. Rebase
  working state on source reload and preserve resource/profile identity.
- [x] Cover retirement/reopen, multiple roles and function edit isolation,
  Apply/Save/Discard, Undo/Redo, dependency notifications, conflicts, invalid
  publication and reload. Update lasting contracts and final-input receipts.

Validation: targeted AssetEditorFamilyTests, MaterialEditingPersistenceTests,
MaterialEditorInteractionTests and affected session/host selections. Refresh
registry/affected analysis. Use one final incremental Editor all build for the
combined session/controller integration, plus the bounded normal-editor smoke;
reuse unchanged GPU-preview evidence because preview rendering code is unchanged.
Keep the existing symlink and native-interaction exclusions explicit.

Follow-up final-input evidence, 2026-11-16: working changes based on
`bac47219d`, Windows `windows-msvc-x64` / `Win64-Debug-DurinEditor`,
outside-sandbox MSVC. Current registry and affected analysis are recorded under
`Build/EditorResponsibilityAndUEInterfaceAlignment/stage6-followup-*`.
Shared native-test CMake expands affected selection broadly; the owning
persistence/interaction/family and session/host/shell targets cover this private
controller/session change, while the all build covers the workspace link graph.

| Selection | Result | Receipt under `Build/.agent-state/logs/` |
| --- | --- | --- |
| MaterialEditingPersistenceTests | 19 passed | `20261116-172629-233470-42504-MaterialEditingPersistenceTests.log` |
| MaterialEditorInteractionTests | 67 passed | `20261116-172654-010746-37572-MaterialEditorInteractionTests.log` |
| AssetEditorFamilyTests | 13 passed | `20261116-172744-884159-41752-AssetEditorFamilyTests.log` |
| EditorOperationTests | 388 passed | `20261116-172803-683272-31660-EditorOperationTests.log` |
| EditorHostToolTests | 39 passed | `20261116-172820-763639-43816-EditorHostToolTests.log` |
| EditorShellTests | 64 passed | `20261116-172823-997842-36216-EditorShellTests.log` |
| Default Editor incremental all build | passed | `20261116-172903-647960-34960-cmake.log` |
| Normal Sandbox editor, --exit-after-ticks=3, 180-second external bound | exit 0 | `20261116-172910-736390-31596-DurinEditor.log` |

All 590 executed follow-up cases passed without skips. The permanently registered
retirement regression reproduces the prior cancellation failure and now preserves
the reopened volume build. Function regressions cover draft isolation from
source/dependents/ordinary source saves, Apply notifications, Save applying first,
close cancellation, Undo/Redo, separate-role conflicts, rejected prospective
recursion without source mutation, reentrant Apply rejection, clean-source
Discard, applied-source disk reload/rebase and resource relocation with stable
profile/draft identity. Layout ordering normalization prevents false initial,
Undo or Discard dirty states.

The 10 changed native input hashes in `stage6-followup-inputs.json` were verified
after the final build/smoke; later changes are documentation only. No new GPU
interpretation, shader, upload or preview-rendering implementation changed.
The two earlier bounded Vulkan preview receipts remain applicable to those
mechanisms; new function publication/lifetime behavior is qualified by the
current owning tests and startup smoke, not by relabeling old GPU results.
The two historical browser symlink-privilege skips and the related plan's native
interaction exclusions remain unqualified; no new acceptance pass is claimed for
those cases.

Resolved intermediate diagnostics: initial new tests attempted a private callback
entrypoint and were migrated to the public transaction context. Expanded tests
then exposed comparison of unsorted source layout nodes against normalized
working layouts; canonical snapshot comparison fixed the initial/Undo/Discard
false dirty results. The final passing receipts above cover the corrected inputs.
Lasting material/function ownership and texture-retirement contracts are updated.

### Stage 6 final-input evidence (2026-11-16)

Inputs are the Stage 6 working changes based on `c9d49eae8`, Windows
`windows-msvc-x64` / `Win64-Debug-DurinEditor`, outside-sandbox MSVC. Native
registry membership was queried before execution. Affected analysis expands to
all ordinary tests through shared native-test CMake/header inputs; the named
owning interaction, persistence, operation, host, shell, browser and family
selections bound the changed behavior. The one explicit incremental all build
covers the combined workspace header, reflection and dependency closure.

| Selection | Result | Receipt under `Build/.agent-state/logs/` |
| --- | --- | --- |
| MaterialEditorInteractionTests | 67 passed | `20261116-132909-270407-22188-MaterialEditorInteractionTests.log` |
| MaterialEditingPersistenceTests | 13 passed | `20261116-132945-009196-28628-MaterialEditingPersistenceTests.log` |
| EditorOperationTests | 388 passed | `20261116-133009-049122-34936-EditorOperationTests.log` |
| EditorHostToolTests | 39 passed | `20261116-133107-292498-1212-EditorHostToolTests.log` |
| EditorShellTests | 64 passed | `20261116-133119-455925-6116-EditorShellTests.log` |
| ContentBrowserWorkflowTests | 196 passed, 2 skipped | `20261116-133141-558092-19220-ContentBrowserWorkflowTests.log` |
| AssetEditorFamilyTests | 12 passed | `20261116-133159-273251-37476-AssetEditorFamilyTests.log` |
| TextureThumbnailTests | 11 passed | `20261116-133228-586071-37052-TextureThumbnailTests.log` |
| ThumbnailVulkanTests, the two Stage 0 preview cases | 2 passed | `20261116-133343-538892-13632-ThumbnailVulkanTests.log` |
| Default Editor incremental all build | passed | `20261116-133243-240280-38836-cmake.log` |
| Normal Sandbox editor, --exit-after-ticks=3, 180-second external bound | exit 0 | `20261116-133421-610136-7708-DurinEditor.log` |

All 792 executed cases passed. The two browser skips require unavailable Windows
file/directory symlink privileges; they remain unqualified baseline limitations,
not passes or controller-consolidation failures. The smoke completed normal
presentation and exited without error/assertion diagnostics. The all build linked
the Engine, Sandbox and RoadWeaver editor consumer closure.

New regressions verify identical controller types across each merged family,
legacy toolkit IDs/layout versions and snapshot/profile restoration, independent
family dirty/focus state, close cancellation, 2D/volume preview isolation and
volume selection retention across package reload. The retained-toolkit renderer
teardown regression now opens both material and function previews and verifies
that closing releases their scenes before controller destruction. Existing
interaction/persistence coverage retains graph/port editing, Undo/Redo and
material Apply/Save. CPU slice tests and bounded Vulkan cases retain axis,
channel, source/built interpretation and backend teardown coverage.

Source/test hashes, refreshed consumer/affected inventories, result summary and
boundary audit are under `Build/EditorResponsibilityAndUEInterfaceAlignment/stage6-*`.
All 24 changed native input hashes were rechecked after the final tests/build/
smoke; subsequent edits only record documentation. No removed controller type
or header has a remaining workspace source/test consumer. SDK include-ownership
notes are updated without claiming SDK packaging acceptance. The related asset
editor plan's explicit native interaction exclusions remain unqualified.

Resolved intermediate failures are not acceptance evidence: the first compile
found an incorrectly migrated document-manager method call; the first new family
fixture left a close confirmation pending. New preview-test iterations exposed
duplicate compiler initialization and cached-fixture mount reuse; the final test
covers material/function teardown in one correctly initialized fixture. Regression
review also caught and corrected resetting volume selection during reload. The
passing final-input receipts above supersede those failed attempts.

## Validation And Handoff Policy

Follow the [build workflow](../../../Agents/BuildAndRun.md) and
[test selection/result reuse workflow](../../../Agents/Testing.md); query the registry
again before execution instead of assuming target membership remains unchanged.
Run affected-selection explanation for behavior changes and justify any narrower
case selection. Test commands build their selected dependencies; avoid redundant
owner builds when the same closure is already covered.

Keep raw receipts, logs and inventories under ignored
`Build/EditorResponsibilityAndUEInterfaceAlignment/`. For each completed stage,
record the tested revision, relevant input changes, profile/environment, case
selection, pass/failure/skip counts and receipt paths here. Reuse evidence only
when its relevant inputs and environment remain applicable. Known baseline
failures require reproduction and a disposition; they are not acceptance passes.

Document-only authoring needs changed-document validation, all-plan validation
and diff review; it does not require native builds or runtime tests. During
implementation, update this plan and owning lasting contracts in the same commit.
Use exact `Plan` provenance `Documentation/Plans/Archive/2026-11/EditorResponsibilityAndUEInterfaceAlignment.md`
and the corresponding `Stage N: <stage title>` trailer; do not borrow stage
completion or provenance from the related asset-editor plan.
