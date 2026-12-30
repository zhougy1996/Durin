# Cook Compatibility Source Digest Removal Plan

Summary: Let Cook produce reusable content without a Game build, verify native products at deployment and remove the workspace source digest.

Last reviewed: 2026-12-30

Status: Active
Completed:

## Current Status

**Stage 4 in progress.** Win64 deployment and incremental graph checks
passed on `2e3bcc2c9`. Two DHT directory symlink cases remain unverified
on this host. macOS qualification is pending. See
[Win64 results](#win64-results) for the measured scope and limitations.

Direct Cook and export-driven Cook now commit the same content evidence.
A matching Game build can follow Cook. [Stage](../Runtime/Application/GameDeployment.md#cook-target-binding)
binds the verified native products without rewriting Cook. The workspace
digest and component source identity have been removed. Earlier stage
notes describe the contracts exercised at the time.

Rebuild GameReceipt and ExportComponent, recook older snapshots and
regenerate prebuilt bundles. Keep the existing build trees. No legacy
reader, conversion step or compatibility bypass is provided.

Stage 0 recorded Win64 results under revision `e361d4c39`, which this
checkout could not resolve. Stage 4 compares the integrated change to its
direct parent on the same machine. Historical times remain context only.
The Release CRT policy was the only Stage 0
product change. The loader experiment established feasibility only.

## Goal

A developer can Cook Sandbox for a named Game target before building Game,
then stage that content with a matching build. A Debug Editor can produce
content for Debug or Release Game. An unrelated native rebuild requires a
fresh deployment with verified products and reuses unchanged Cook output.
A change to an actual Cook input invalidates the affected output. A failed
operation preserves the last successful result.

## Design decisions

### Lessons from UE 5.8

The reference paths below are relative to UE 5.8 Engine/Source.

- `Editor/TurnkeySupport/Private/TurnkeySupportModule.cpp` reuses Editor
  binaries. CookOnly omits the Game build and Package can request one.
  `Programs/AutomationTool/Scripts/BuildProjectCommand.Automation.cs` gates
  that build. Keep build policy in the export orchestrator.
- `Editor/UnrealEd/Private/Cooker/GlobalCookArtifact.cpp` uses module hashes
  for legacy iterative invalidation. The newer path uses CookIncrementalVersion
  and settings in CookGlobalDependencies.cpp. Both concern reuse across cooks.
- `Runtime/CoreUObject/Private/Serialization/UnversionedPropertySerialization.cpp`
  combines property schemas and class contributions. Epic documents
  [explicit native version changes](https://dev.epicgames.com/documentation/unreal-engine/cplusplus-cooking-development-reference).
  [Unversioned packages](https://dev.epicgames.com/documentation/en-us/unreal-engine/cooking-content-in-unreal-engine)
  can assume a matching reader. Durin keeps explicit package and payload
  validation in its loaders.

These examples motivate separate Build, Cook and Stage responsibilities.
They do not establish compatibility between arbitrary builds. Durin also
supports standalone Stage and offline prebuilt delivery, so native product
verification must work without access to the producer workspace.

### Target workflow and ownership

| Operation | Inputs and owner | Observable result |
|---|---|---|
| Native build | Build system and Projects use the selected target and actual source dependencies | Ordinary builds perform no workspace compatibility scan or reader inspection. Explicit GameReceipt production records product identity, inputs and inventory. |
| Independent Cook | Projects resolves project, platform, architecture, target configuration, settings, mounts and selected plugins. Engine uses those facts, startup roots and target formats. | AssetTool can publish a content manifest and frozen Cook inputs without Game binaries or a receipt. Missing target facts fail before writes. Existing untargeted Engine requests remain available. |
| Incremental Cook | Engine CookState, serializer and producer versions, asset dependencies and DDC recipes | Cold and warm results agree. Rebuild changed packages and dependents, preserve independent hits and invalidate globally only for global inputs. |
| Source export | GameExport coordinates the requested Build and Cook policies | Auto may build the selected Game. Build reuse invokes no compiler. Cook reuse requires valid existing content. Preview stays read-only. Independent inputs permit either production order without requiring parallel execution. |
| Stage | GameExport validates frozen Cook inputs against the selected target and verifies the availability receipt, selected projection, manifest and reachable product files | Bind exact receipt and file hashes, GameBuild and runtime configuration in a new delivery. Never edit a committed Cook to attach a new receipt. Standalone Stage starts no children. |
| Game startup and load | Core verifies the delivered native identity. Package, shader and asset readers apply their own supported formats and versions. | A detached Game loads the expected content. Unsupported bytes fail at the owning reader with a useful diagnostic. |

Keep [native receipt selection](../Runtime/Application/GameDeployment.md#native-receipt-selection)
and [export completion](../Runtime/Application/GameExport.md#invocation-and-completion).
Source reuse verifies completed products under the
[native build policy](../Runtime/Application/GameExport.md#native-build-policy).
Offline prebuilt reuse accepts only its
verified bundle without compilation, fresh Cook or source access. Preserve
the original availability receipt and selected projection. A different
receipt **before a new source Stage** may reuse content after validation.
A substitution **after selection** or inside a sealed bundle must fail.
A deployment failure leaves the new destination without a success marker.
Earlier deliveries and committed Cook output stay intact.

### Compatibility boundary

Qualify matching Editor and Game sources across the configurations below.
Compare project, engine, target, ABI, selected providers and frozen settings
where applicable. A different host configuration alone is valid. Reject
known mismatches before deployment and identify the conflicting input.
Require recooking for changed content inputs, rebuilding for stale native
products and restaging for a new verified product set.

Do not promise arbitrary historical Editor/Game pairing, automatic detection
of undeclared C++ semantic changes or proof that every package will load
before Stage. Actual read failures can first surface at load. Require
explicit owner versions for native interpretation changes and exercise real
loads in qualification. Startup verification stays optional for users.

No production Game inspector, receipt-wide type inventory, second reflection
generator or universal compatibility version is planned. Reopen inspection
only with a reproducible supported failure that existing owners cannot
detect, a reason it must fail earlier and platform feasibility evidence.

## Implementation Stages

### Stage 0: Prove the reader boundary and capture a baseline

- [x] Trace all consumers in Engine and Sandbox, including DBT commands,
  schemas, fixtures, plugins, component bundling and direct clients. Reconcile
  the old preservation requirement in [Game Export Pipeline](GameExportPipeline.md)
  and the manifest boundary in [Cook Output and Deployment Layout](Archive/2026-12/CookOutputAndDeploymentLayout.md).
  Preserve historical evidence. Update conflicting active gates before cutover.
- [x] Map every cooked reader to its owning constant, supported range,
  registration time and test. Audit native defaults, nested serializers,
  DHT retention, plugin providers and target-specific data. Identify which
  existing Cook projection fields are safe to share with runtime readers.
- [x] Prove a minimal Win64 Debug and Release Game inspection can register both
  base and optional Water types without a receipt, content, graphics device,
  user settings or arbitrary module startup. Check dynamic and linked modules.
  Resolve how mutually exclusive providers are isolated.
- [x] Record clean, no-op and incremental build graphs and timings for a
  Vulkan implementation edit, a Mona header edit and a real format edit.
  Capture cold and warm Cook, GameReceipt and export timings separately.
  Retain raw logs under ignored Build paths with revision and preset.
- [x] Complete the Release export baseline after the Win64 CRT policy
  discrepancy is resolved independently. Do not waive native admission.

Exit when each runtime format has an owner, inspection feasibility is
demonstrated and representative positive and negative fixtures are defined.

#### Consumer audit

The top-level registration, CookCompatibility, GameReceipt and ExportComponent
CMake rules reach DBT through command registration, `game_receipt_inputs.py`
(`compat-file`), `target_receipt.py` and component publication. The component
currently synthesizes `source:<digest>`. Its Files inventory already includes
the tool, backend, policy and schema bytes. Preserve validation of these bytes.
The C++ path is AssetTool → Projects target parsing → Engine CookCoordinator
→ Projects snapshot projection → GameExport projection and NativeDeployment.
Search both the macro and `FGameCookTarget::Compatibility` when cutting over.
Sandbox consumes this through its generated receipt. No independent Sandbox
digest reader was found.

Migrate GameExport contract schemas and README, the two GameExport JSON
fixtures, EngineTests/GameExportTests, PluginResolutionTests, DBT CLI and
CMake record tests, DHT plugin build tests and GameExport's compatibility,
receipt, runtime dependency and receipt-input Python tests. The older
GameExportPipeline preservation note records a v1 projection fix. Retain the
history and verify selected product identity and provenance at Stage.
Keep the two v4 manifest layouts and Stage's verified single-manifest read
from [Cook output layout](Archive/2026-12/CookOutputAndDeploymentLayout.md). Schema changes
inside evidence do not require new layout magic.

#### Reader audit at the tested revision

Historical design notes below describe the inspection candidate. The Stage 1
review supersedes its proposed implementation and admission requirements.

Values below identify test inputs. Production code must call the owners.
Test names identify coverage to extend, not tests run during the investigation.

| Reader and time of use | Authority and accepted data | Representative test or required case |
|---|---|---|
| Engine during manifest and registry open | CookedAsset checks layout magic and v4. CookOutputInternal defines CREG v1. CookState v9 and package serializer v9 govern reuse only | FCookManifestTests, corrupt registry version independently |
| CoreDObject before object construction | PackageFileSummary requires DAST 19. PackageReader and the tagged codec own framing, logical field descriptors, references and bulk ranges | FPackageReaderContractTests, FPackageAssetTests |
| Engine at library load, then linker and serializers | Static registrations give MaterialGraph 12, MaterialFunctionPorts 7, MaterialInstanceParameters 7, MaterialOutputNode 7 through 9 and CollisionResponseArray 2. Check required classes and serializer conditions too | FPackageAssetTests.CustomVersionsPersistAndValidateBeforeConstruction, missing required GUID and future version |
| Engine at library load, authored mesh only | StaticMeshSource 2 participates in producer dependency discovery. Its serializer skips filtered and cooked data | Cooked mesh without a source record must pass |
| Engine when unpacking texture platform data | TexturePayloadContainer checks schema 3 for 2D, cube and volume. Check target, shape, pixel format and codec support | FCookedTextureDataTests, unsupported target format for each shape |
| Engine when reading mesh and collision bulk | StaticMeshDerivedData requires 6 and PhysicsDerivedData requires 3. Native RenderData and CollisionData are separate fields | FCookedMeshLoadManagerTests, change each schema independently |
| Engine during material load | MaterialCookedProgram checks map schema 21, platform, binding content 1 and pass/layout identities. Material.cpp also serializes typed parameter definitions | Reject incompatible parameter encoding even when map schema matches |
| RenderCore when opening the library | ShaderCookedLibrary checks 22, backend, target/profile and compiled metadata. Check even with no ordinary exports | FShaderCookedLibraryTests, FMetalCookedScenePreparationTests |
| Project and plugin class registration | Sandbox and Water supply reflected types. No separate SerializeCooked override was found in these roots | Water present/absent, late registration, missing selected provider, FCookedWaterBodiesDemoTests |

Use the retained field policy and logical descriptors from CoreDObject
`Archive.cpp`. Share declaring type, serialized identity, scalar encoding,
array dimension, recursive struct version, enum representation, container
members and reference class constraints. Check nested and inherited fields
with cycle guards. DHT generates compiled registrations. Editor-only fields
can disappear in Game. CookDependencyDiscovery's full reflected digest also
includes flags and aliases, and its native digest includes producer settings.
Neither is an interchangeable reader signature. TextureCookIdentity and
StaticMeshCookIdentity require editor builders and report errors in Game.

The six GUIDs cannot prove all native semantics. Native fields introduced
by SerializeCooked, interpretation of omitted defaults, custom struct ops,
instance limits and target codecs need an owner test and explicit version
when interpretation changes. Never run constructors to infer those versions.
The material output row in [Versioning](../Runtime/ObjectSystem/Versioning.md)
lists 7 as current. MaterialCustomVersion.h writes 9 and the serializer also
accepts 7 and 8. Reconcile this in the owning contract during implementation.

#### Experiments and rejection cases

- Each Python probe ran in a new Win64 process with absolute DLL paths.
  Copy only DLLs into the fixture, using the receipt outside the child to
  verify the originals. Do not pass a receipt, project, content or settings
  to the child. Sandbox imports Engine. Water is loaded explicitly. Check
  class paths for DMaterial, Sandbox ADefaultGameMode and DWaterBodyComponent.
  Check Priority resolves and NotAField fails. Check ModuleManager reports
  Engine, Sandbox and Water inactive and Launch, Renderer and VulkanRHI are
  absent. DLL static initializers still run. This does not guarantee arbitrary
  future plugins are free of global side effects.
- Stock InitializeDObjectClasses creates material and Sandbox defaults.
  ADefaultGameMode builds gameplay tags. Direct calls to individual generated
  constructors resolved the sample fields, but a broader export walk on a
  retained Debug build hit CheckPropertiesMutable on DActorComponent.
  DObjectGlobals links immediately outside FTypeRegistrationBatch. Reject
  that shortcut. Keep deferred registration order and batch linking.
- The isolated variant recompiled a private copy of Object.cpp, replacing
  only the two default creation calls with metadata counters, and relinked
  against the other objects of the same preset. Its DLL was loaded only by
  the experiment. It deliberately differs from the original receipt.
  The child calls ProcessNewlyLoadedDObjects directly. A successful probe
  must leave IsDObjectInitialized false. Counts include inherited properties
  and repeated intrinsic entries, so they are not unique schema counts.
- Earlier retained Debug and Release binaries disagreed with their saved
  receipts on AssetRegistry and Projects respectively. Reject both as build
  evidence. Another mixed Debug set failed DLL loading with Windows error 127.
  Keep the product hash and import checks before loading any candidate.
- On macOS FPlatformLibrary uses absolute paths and dlopen with RTLD_NOW
  and RTLD_LOCAL. Verify actual install names, rpaths and loaded image
  provenance on a Mac. Local symbol scope cannot reset global registries.
  A Win64 process cannot qualify that path.

#### Win64 evidence

Source revision `7c776bb58`, MSVC 19.44.35219.0 x64, SandboxGameReceipt
from fresh Win64 Debug and Release DurinGame preset directories. The two
receipt SHA-256 prefixes are `4df79176f5fa` and `8171b950a868`. Original
DLL checks and stock controls are in `hereDebug.log` and `hereRelease.log`.
The split experiment used the corresponding private CoreDObject replacement.
See `split-*.log`, `late-*.log`, `repeat.log`, `probe.py`, `split.py`,
`isolate.py`, `late.py` and `repeat.py` under `Build/Stage0/`.

| Loaded roots | Class entries | Struct entries | Property visits including bases | Ready class defaults | Median child wall time Debug / Release |
|---|---:|---:|---:|---:|---:|
| Sandbox and imports | 193 | 49 | 970 | 0 | 279 / 232 ms |
| Sandbox and Water | 210 | 53 | 1,109 | 0 | 292 / 235 ms |

Both configurations produced the same counts and six version registrations.
Loading Water after the first batch yielded 23 class entries including six
intrinsics, four structs and 139 additional property visits. All 20 fresh
process samples passed in a DLL-only fixture without Launch, Renderer or
VulkanRHI files. Missing Water succeeded when unselected and failed when
requested. Wall times include Python startup and teardown, five runs per
cell during a shared build. They exclude product verification and receipt
publication. Equal counts cannot establish identical schemas.

The Release import table shows that DurinGame.exe pulls in Launch and
Engine before main. A small inspector avoids a public Game command and
retains control over the initial dependency set. Engine still imports RHI,
RenderCore and ApplicationCore. Loading those libraries did not require a
graphics device. A version-only reader would miss Water's 17 additional
class entries because Water added no GUID registration.

#### Build baseline

Fresh Debug and Release GameReceipt builds took 893.75 and 605.94 seconds
in the build step. The Debug repeat reported no work in 1.07 seconds. See
`debug.log`, `release.log`, `noop.log` and the DevTool logs they reference.
Other worktrees shared the job budget. These are descriptive observations.

The isolated Debug replay copied all 1,955 configured inputs and reproduced
the checkout digest `198d9a7a4469…`. It ran the DBT command, compiled the
unchanged PluginCook.cpp with its preset flags and shared PCH, then relinked
Projects against existing objects. Each edit was independently restored.
The DLL contained the expected digest each time. The table measures only
these three sequential tasks, excluding normal consumers and scheduling
overlap. See `baseline.py`, `baseline.log`, `replay.py`, `replay.log` and
`replay/.ninja_log`. The replay output is disposable and never deployed.

| Isolated graph input | Digest ms | Compile ms | Link ms | Wall ms |
|---|---:|---:|---:|---:|
| Fresh outputs | 2,084 | 1,173 | 292 | 3,594 |
| No change | 0 | 0 | 0 | 41 |
| VulkanBuffer.cpp comment | 1,907 | 1,251 | 203 | 3,395 |
| MControls.h comment | 2,312 | 1,135 | 230 | 3,729 |
| Shader library schema 22 to 23 | 1,809 | 992 | 161 | 2,994 |

#### Cook and export baseline

The Win64 Debug Editor ExportComponent build took 469.33 seconds in its
build step. Use the Sandbox project with Water selected, a fresh output and
empty per-target Cook DDC, then repeat against the same directory. Export
to a new destination with Build=reuse and Cook=reuse, without optional
startup verification or archive. Measured wall time includes DevTool.

| Target | Cold Cook | Warm Cook | Reuse export |
|---|---:|---:|---|
| Debug Game | 28.682 s | 4.034 s | 7.106 s, completion marker present |
| Release Game | 23.101 s | 3.601 s | 5.363 s after CRT policy repair |

Both cold runs published 11 packages and both warm runs reused all 11
with zero changed bytes. Logs under `Build/Stage0/` are `editor.log`,
`debugcold.log`, `debugwarm.log`, `debugexport1.log`, `cold.log`, `warm.log`
and `export1.log`. DDC and logs used the absolute `cache` and `logs` children.

Win64 Release DurinGame-Engine.dll imports `__std_smf_hypot3` from
`MSVCP140_2.dll` per MSVC dumpbin. The ReleaseCRTLibraries array in
`win64-system-v1.json` omits this DLL while the debug list contains its
debug counterpart. GameExport rejected the undeclared import and left no
Delivery. RenderCore also imports `_Aligned_get_default_resource` from
`MSVCP140_1.dll`. Both files ship in the installed MSVC x64 VC143.CRT
redistributable. On `6c8cb2d7e` with these two Release allowlist entries,
rebuilt ExportComponent and reused the same Release receipt and Cook.
`releaseCRT2.log` confirms success and `releaseCRT2/ExportComplete.json`
binds the delivered manifest. The VC redistributable remains a prerequisite.
This does not qualify clean-machine startup.

### Stage 1: Define observable contracts and reduce test coupling

#### Contract and test review

- [x] Compare UE 5.8 CookOnly, Package, incremental invalidation and property
  schemas with Durin's direct Cook, source export and offline Stage.
- [x] Separate the target workflow above from current receipt-bound behavior.
  Defer the inspector and remove its implementation gates from this plan.
- [x] Classify tests by the failure each protects. The last column applies
  only when the corresponding production behavior changes.

| Existing coverage | Keep | Change at the owning cutover |
|---|---|---|
| GameExport Python `test_cook_compatibility.py` and DBT `test_cli.py` | Incremental build behavior and remaining CLI command isolation | Retire the digest-only suite and command case with the digest. Measure unrelated rebuilds on the real graph. |
| DHT `test_plugin_build.py`, GameExport `test_game_receipt_inputs.py` and `test_runtime_dependencies.py` | Plugin discovery, dependency changes, source freshness and product closure | Remove digest fixtures, input membership and recompute assertions. Keep independent DHT invalidation coverage. |
| `test_receipts.py`, GameExport JSON fixtures and PluginResolutionTests | Strict schema decoding, target identity, mounts and selected providers | Drop synthetic compatibility fields with their schemas. Keep malformed and mixed-version rejection. |
| GameExportContractTests | Offline bundle identity, selected receipt provenance, copy-time substitution, cancellation and previous delivery preservation | Replace `ReceiptBoundCookRejectsReencodedReceipt` with the new Stage and substitution cases. Retire digest copy assertions. |
| CookFunctionalTests | Discovery, startup roots, transactional failure, generated exports, warm hits and retired publisher invalidation | Vary a producer revision and a global serializer revision independently. Assert outputs and reuse decisions without pinning private hash values. |
| Package, asset-family and shader tests | Actual reads, mandatory versions, unsupported formats and migrations | Add fixtures only for uncovered behavior. Avoid duplicating loader rules in export tests. |

#### Stage 1 baseline and target inputs

- [x] Scope the receipt-first rule in [Cook output layout](Archive/2026-12/CookOutputAndDeploymentLayout.md)
  and the projection and recook checks in [Game Export Pipeline](GameExportPipeline.md)
  to today's formats. Keep preflight, product provenance and both v4 layouts.
- [x] Trace receipt fields and distinguish inputs already available to Cook
  from evidence that only a completed native build can provide.

| Fact | Current source and check | Owner after separation |
|---|---|---|
| Project, platform, architecture, variant, configuration | AssetTool ResolveCookTarget selects a receipt directly or via backend. Projects ReadGameCookTarget and ValidateGameCookTarget check it against the request and host. | Projects resolves the project and named Game target. Use the target platform's architecture and an explicit or unambiguous target configuration. Never infer Release from the Editor. |
| EngineBuild, engine version, toolchain ABI | Projects checks the version prefix and ABI and snapshots the host engine version and ABI. Runtime checks GameBuild against Core. | Keep engine version and target constraints with the Cook inputs. Stage checks ABI and binds the actual GameBuild for startup. Host evidence remains external. |
| ReceiptSha256 and Compatibility | Projects hashes availability bytes, compares the compiled digest and projects both into evidence. NativeDeployment verifies them before selection. | Stage owns exact availability and selected receipt hashes. Retire the source comparison with its readers and writers. |
| Project descriptor, application ID, defaults, plugin startup, Water mounts and selection | CapturePluginCookSnapshot reads project and Engine configuration, resolves Game plugins, checks the admitted host closure and derives resources. Startup checks frozen selection and mounts. | Keep Projects as the source. Require matching providers even without a native inventory at Cook time. |
| Startup assets and shaders | CookCoordinator gates the default material on TargetGame presence. Game.DefaultLevel and Game.DefaultData come from project settings. TargetPlatform and Game profile select the shader library. | Preserve the default material for every project Game Cook even without a receipt. Keep settings, target resolution and untargeted Engine behavior independent. |
| Launcher, prerequisites, Inputs, BuildInputs, modules and products | NativeDeployment checks launcher identity, policy, source freshness, plugin inputs and the reachable file inventory. | Keep native checks in deployment, including offline verification from bundled evidence. No synthetic build identity is needed by standalone Cook. |

#### Test reductions and evidence

- [x] Remove the second digest implementation from the Ninja test. Exercise
  source, header, descriptor and membership changes, stable no-op outputs,
  restored inputs and missing output recovery. Exact private hash framing
  is retired. ExportComponent consumes a controlled digest and verifies
  republication without building a second source discovery graph.
- [x] Isolate exact receipt rejection from previous delivery protection.
  CorruptCookPreservesCommittedOutput now checks a real prior manifest.
  ChangedProjectDescriptorRequiresRecook starts from an intact Cook so a
  corrupt shader cannot mask descriptor drift. Reading the selected receipt
  and comparing whole manifests cover the removed file-existence and
  individual application-ID equality checks.

Coverage at the Stage 1 baseline, in final matrix order:

| Scenario | Existing evidence or gap |
|---|---|
| Independent Cook | ProjectDefaultDataTracksReferencesAndRejectsInvalidOrBlockedInputs and PreservesSourcesAndPriorOutputsOnFailure cover inputs and publication. Receipt-free AssetTool remains untested until supported. |
| Native edits | GameExport Ninja tests cover dependency changes. Full graph replay remains a qualification gate. |
| New receipt | ReceiptBoundCookRejectsReencodedReceipt protects today's opposite expectation. A compatible rebuild needs a future positive test. |
| Invalidation | CooksSavedFamiliesAndReusesValidatedOutputs, SecondaryClassSchemasControlReuseAndConflicts and CustomVersionsInvalidateStoredObjectDeclarations cover reuse. Independent version changes remain to qualify. |
| Target and plugins | CookedInventoryBindsDetachedSelectionConfigurationAndMounts and ReceiptRejectsWrongIdentityMissingEdgesEditorAndInactiveOwners cover frozen selection and native admission. |
| Corruption and formats | CorruptCookPreservesCommittedOutput covers Stage integrity. The Stage 0 reader table identifies loader fixtures and remaining negative cases. |
| Offline and mutation | PrebuiltRequiresMatchingReceiptAndCompleteGameInputs, ChangedPayloadDuringCopyLeavesNoMarker and test_game_receipt_incremental_publication cover distinct boundaries. |

On 2026-12-29 before and after the test edits, Win64-Debug-DurinEditor
`GameExportContractTests` passed via DevTool (CTest logs under
`Build/.agent-state/logs/`, `20261229-221611-610637-26292-ctest.log` and
`20261229-221729-731903-67524-ctest.log`). Pytest passed 14 cases with no
skips in GameExport's `test_cook_compatibility.py`, `test_runtime_dependencies.py`,
`test_receipts.py` and `test_game_receipt_inputs.py` using the checkout venv
and VS 2022 CMake and Ninja. Other cases above are mapped, not rerun.
These results qualify only the current contracts.

### Stage 2: Separate Cook inputs from deployment identity

Requires Stage 1. Keep the source guard on existing bound paths until Stage 3.

- [x] Resolve the same target inputs for direct and export-driven Cook.
  Preserve existing startup roots, plugin selection and path preflight.
  A standalone Cook cannot by itself authorize delivery.
- [x] Isolate binary evidence in the deployment projection under the v2 boundary below. Keep frozen content inputs
  immutable. Check target and selection on every Stage entry point, including
  reuse, and preserve the verified single-manifest read. Keep the existing
  export preflight before automatic Cook when a receipt is available.
- [x] Prove a valid re-encoded receipt and a compatible native rebuild can
  each start a new source Stage against unchanged content. Independently
  test a changed selection, tampering after admission and a modified sealed
  bundle. Check failure state as well as the diagnostic.
- [x] Review the merged Structured Archive traversal and `PackageCapture.cpp`.
  Cooking disables ordinary delta capture. Trace reflected, nested and
  native fields before adding default-related rules. Version omitted values
  only where the reader actually relies on their interpretation.
- [x] Reuse [version checks](../Runtime/ObjectSystem/Versioning.md) and
  [Cook dependencies](../Runtime/Assets/Build/Cooking.md). Verify native
  material parameter arrays, MaterialOutput versions, mesh/collision,
  texture codecs and shader libraries at their owners. Correct stale
  documentation with the implementation. Feed format changes into reuse
  keys and keep producer-only changes out of loader compatibility.

Exit when independent Cook and verified deployment work together, including
warm reuse. If strict evidence schemas require a coordinated switch, exercise
the new path in internal fixtures until Stage 3. Ship no public bypass or
intermediate format.

#### Implementation boundary

Like UE CookOnly, `DevTool cook --content-only --configuration Release`
uses prepared Editor tools. It requires no Game catalog, compiler or receipt.
The existing backend and explicit receipt routes still select a bound Cook.
AssetTool validates the target before log/cache writes. Projects captures
the same plugin closure, mounts and settings for both modes. The coordinator
retains the project default material, level/data and Game shader profile.

Projects decodes completed receipts for both tools. A binding can project
only fresh inputs. The original workspace manifest remains the single read
authority during Stage. Stage checks selection and product closure, then
rechecks the availability hash after copying. CopyPrebuiltCook retains the sealed
receipt check. No inspector or schema upgrade was added.

#### Serialization audit

- PackageCapture disables ordinary delta saves for Cook. Keep the existing
  struct baseline rules. Reflected fields use the structured traversal and
  editor-only filtering. CookDependencyDiscovery records dimensions, nested
  array/map types and struct operation versions for reuse.
- DMaterial writes bounded typed parameter sequences through SerializeCooked.
  MaterialOutput v9 retains explicit v7 and v8 post-process migrations.
  Custom version dependencies and MaterialCook's map schema remain in reuse.
  [Versioning](../Runtime/ObjectSystem/Versioning.md#material-package-versions)
  records the corrected reader range.
- StaticMeshCookIdentity records both mesh and collision payload schemas.
  TextureCookIdentity records the container schema alongside the build
  recipe. The corresponding loaders own byte and codec checks. Shader
  library open checks schema, profile, target and bindings. Warm Cook checks
  prior shader code before reuse and rebuilds the library for publication.
  No changed byte format or newly omitted value requires a version bump.

#### Win64 verification, 2026-12-29

Tested base `6ad913752` plus Stage 2 edits. The first two Stage attempts
with bound content exposed missing OS policy entries for ApplicationCore
(IMM32) and Mona (ICU). The isolated fix `7b8dedcbd` records the Microsoft
references and exact names. No compiler, content or receipt change was
needed to stage the same inputs after rebuilding ExportComponent.

- Win64-Debug-DurinEditor, Sandbox with Water, prepared ExportComponent,
  Sandbox and SandboxPluginBuild. Debug content-only Cook published 11
  packages under `Build/Stage2/DebugContent`, including the default
  material, project level and data. With a completed Win64-Debug-DurinGame
  SandboxGameReceipt, direct Stage rejected the unbound workspace for
  absent evidence and left no completion marker.
- Bound Cook in the same directory reused 11/11 packages (5,950,963
  bytes, zero changed package bytes). All 17 existing content files had
  identical SHA-256 values before and after binding. Stage to
  `Build/Stage2/Staged` passed, including the runtime manifest hash in
  ExportComplete.json and comparison of all delivered content files.
  Debug host to Release content-only warm Cook under `Build/Stage2/Standalone`
  reused 11/11 packages. Release Game deployment, detached startup and macOS
  remain Stage 4 checks.
- DevTool passed GameExportContractTests, PluginResolutionTests,
  CookFunctionalTests, MaterialCookTests, MaterialPackageTests,
  CookedMeshLoadingTests, RenderShaderCookedLibraryTests, AssetCookTests
  and AssetPackageTests. CTest logs under `Build/.agent-state/logs/` are
  `20261229-223519-069702-68708-ctest.log` and the final GameExportContractTests
  rerun `20261229-224352-566102-63372-ctest.log`. The other eight targets
  do not consume the revised import policy or export fixture.
- FreshBindingsStageTheSameFrozenContentWithoutChangingPriorCook uses
  the production projection and Stage with a re-encoded receipt and
  changed Core bytes. Only the test constructs fresh workspace envelopes
  from frozen inputs. Tests also reject wrong configuration, source guard
  drift, changed plugin startup, receipt substitution during Stage and a
  mismatched prebuilt receipt. No public rebinding mode exists.
- Checkout venv pytest passed 116 tests across DevTool `test_cook.py`
  and GameExport `test_contracts.py`. Later edits affected only native
  tests and documentation.

### Stage 3: Retire the workspace digest and obsolete evidence

Requires Stage 2. Switch writers, readers, tests and build rules together.

- [x] Remove CookCompatibility.cmake, top-level registration, Projects
  dependency and include path, generated header, manifest, depfile, digest,
  DBT command and component arguments. Preserve DHT and native receipt
  dependencies. Audit component EngineBuild consumers before retiring the
  synthetic source identity. Preserve verified file and protocol checks.
- [x] Remove the macro, target comparison string, evidence copies and
  compat-file row. Migrate strict target receipt v1 and runtime Cook v2
  consumers together. Reject obsolete or mixed evidence with rebuild,
  recook or rebundle guidance. Preserve unrelated versions and Game Core
  identity. Apply the Stage 1 test inventory in the same changes.
- [x] Check fresh and existing build trees with stale generated files.
  Search both projects, tooling, schemas and tests for retired dependencies.
  Update BuildSystem, Cooking, GameDeployment, GameExport, plugin and schema
  contracts with the implemented behavior.

Exit when no build computes or consumes the retired digest and neither
direct nor offline callers can bypass the remaining checks.

#### Implementation and validation

- Removed the workspace scan, generated header and DBT command, including
  the DHT descriptor export used only by that scan. DHT retains its own
  discovery and generation inputs. GameReceipt tracks its native closure.
- Direct Cook defaults to the host configuration. An explicit target receipt
  supplies target facts only. Export still owns Build policy. Both paths
  freeze ExportEvidence v2 and RuntimeCook v3 in one manifest. Stage binds
  the original and selected v2 receipts, validates the Core product and
  rejects replacement during copy. The outer Runtime.json stays v2.
- ExportComponent v2 uses its file inventory and protocol v1. Its old
  synthetic EngineBuild had no independent consumer. Prebuilt Stage checks
  the admitted receipt and any bundled Cook manifest against the inventory
  even if the process cached the component during preview.
- Win64 x64, changes on `2b1d2c48f`. Regenerated existing Debug Editor
  and Game trees with stale digest files in place. Configured a fresh
  Release Editor tree for graph inspection only. No Stage 4 timing or
  cross-platform qualification is claimed. No retired dependency appeared
  in the three regenerated Ninja graphs, CMake rules, receipt specifications
  or Engine/Sandbox source and test trees. Old generated files retained
  their timestamps. The fresh tree created none.
- Built ExportComponent, Sandbox, SandboxPluginBuild and SandboxGameReceipt.
  Default Debug Cook published 11 packages before rebuilding GameReceipt.
  The warm repeat reused 11/11 (5,950,963 bytes, zero changed).
  `Build/Stage3/Staged` and `Build/Stage3/Rebuilt` used different availability
  receipts (`8715514078c5` and `fb285af8260a`) with no intervening Cook.
  Both retained identical CookManifest (`4a1ca0544134`) and ExportEvidence
  (`ef4ac48dd2ed`) bytes. Both receipt forms, component and runtime snapshot
  passed their schemas. Stage rejected Stage 2 evidence with recook guidance
  and left no completion marker.
- GameExportContractTests, PluginResolutionTests, CookFunctionalTests and
  MaterialCookTests passed in `Build/.agent-state/logs/20261229-230202-413304-63988-ctest.log`.
  Fixtures cover receipt re-encoding, a changed Core, replacement during
  Stage, replacement after offline preview and mixed or obsolete evidence.
- Checkout venv pytest passed 276 cases across DBT, DHT plugin build and
  discovery, GameExport and DevTool Cook, export, target selection and
  workspace manifest tests, with CMake and Ninja available.

### Stage 4: Qualify the final workflow

| Acceptance case | Required observation |
|---|---|
| Fresh independent Cook, then warm repeat without Game products | Correct roots, plugin selection and shader library. Repeat reuses unchanged packages. Missing required settings fail without replacing committed output. |
| Vulkan comment, Mona header edit and no-op build | Zero digest or inspection tasks. No PluginCook compile or Projects relink solely from unrelated edits. Account separately for real header dependencies. |
| Compatible native rebuild | Fresh source Stage verifies the new receipt and binaries. Cook reuse leaves content and committed Cook evidence unchanged. Detached Game starts. |
| Producer revision, global serializer revision, format change | Affected packages miss with a reusable independent control for a local change. Global change invalidates old records. Next unchanged run hits. Unsupported bytes fail at the reader. |
| Water on/off, wrong project, platform, configuration or missing selected module | Matching selections work. Mismatches fail before successful delivery. Unselected optional providers are unnecessary. |
| Corrupt package, unsupported payload, shader-only Cook with no ordinary exports | Exercise the actual package, family and shader loaders, including missing mandatory versions, supported endpoints and future versions. |
| Offline reuse, altered native products, changed files during copy or swapped receipt after selection | Intact offline bundle stages without source tools. Invalid cases fail without a new completion marker or damage to prior output. |

- [x] Follow the [build](../Agents/BuildAndRun.md), [test](../Agents/Testing.md)
  and [documentation](../Agents/Documentation.md) workflows. Run affected
  DBT, DHT, GameExportContractTests, PluginResolutionTests, CookFunctionalTests and
  format-owner coverage across Engine and Sandbox. Build all affected Editor
  and Game presets because the shared Projects dependency changes.
- [x] Qualify Win64 with Debug host to Debug and Release Game,
  and Release host to Release Game. Cover source auto and reuse, standalone
  Stage, offline prebuilt reuse and detached loading of representative
  assets. Use targeted negative fixtures without repeating every permutation.
- [ ] Repeat the deployment matrix and affected preset gates on macOS.
- [ ] Rerun both skipped DHT directory symlink tests on a Windows host
  with symlink creation enabled.
- [x] Replay comparable Stage 0 edits. Record revisions, selectors, raw log
  locations, task counts, build time, cold and warm Cook and reuse export
  separately. Distinguish an unavailable baseline from a measured improvement.

Exit when every row has evidence on its owning path, both platforms pass
deployment qualification and the ordinary build graph is independent of Cook.

#### Win64 results

Tested `2e3bcc2c9` on Win64 x64 with MSVC 19.44.35228.0, Ninja 1.13.2
and 26 shared jobs. Raw logs, scripts and timing samples live under
`Build/Stage4/`. DevTool logs reference the corresponding
`Build/.agent-state/logs/` files. All four `all` builds passed. Debug
Editor/Game took 176.68/70.81 s and Release Editor/Game took
348.70/169.71 s in the build step. Only Release Game started without a
configured tree. These are acceptance runs with different initial states.

##### Incremental builds

`measure.py` applied the source and build differences back to parent
`0f639cee0`, verified the affected files, then restored the current revision
for the second series. Both used `SandboxGameReceipt` in the same
`Win64-Debug-DurinGame` tree. Exclude each transition build. Compare
three no-ops and two edit/restore cycles per input, counting each direction
as a changed build. Each row reports the median DevTool build step and
task count excluding Ninja's glob check. The last column isolates the
`Projects` target in a separate edit/restore cycle with `isolated.py`.

| Input | Tasks before → after | Receipt build seconds before → after | Projects seconds before → after |
|---|---:|---:|---:|
| No edit | 0 → 0 | 0.320 → 0.280 | 0.300 → 0.190 |
| VulkanBuffer.cpp comment | 6 → 3 | 5.235 → 4.240 | 2.140 → 0.180 |
| MControls.h comment | 21 → 18 | 9.220 → 9.330 | 2.215 → 0.315 |
| ShaderCookedLibrarySchemaVersion 22 ↔ 23 | 53 → 50 | 20.885 → 12.615 | 2.205 → 0.310 |

Every edit eliminated digest generation, PluginCook compilation and the
Projects link. No replacement inspector ran. All four final graphs were
free of the retired dependency. Real header consumers and DHT checks
remained. The Vulkan build step saved 0.995 s (19%).
Mona showed no wall-time improvement. The four old shader samples ranged
from 13.53 to 33.21 s under shared load, so the median difference cannot
be attributed solely to this change. Task removal is repeatable. Parallel
builds can hide its latency. The surviving receipt publication alone took
a median 2.89 s for Vulkan. Keep freshness checks when profiling that cost.
See `timings.jsonl`, `before-*`, `after-*` and `isolated-*` for wrapper
times, build logs, task lists and Ninja records.

##### Deployment matrix

Sandbox with Water enabled, separate empty Cook DDC roots and fresh
workspaces. Wall seconds include DevTool. Reuse export used Build=reuse
and Cook=reuse without archive or verification. Separate auto exports
used Build=auto, Cook=auto and bounded verification. The installed
prebuilt worker ran from its bundle with a system-only PATH and verification.

| Log prefix | Editor → Game | Cold Cook | Warm Cook | Stage | Reuse export | Auto and offline startup |
|---|---|---:|---:|---:|---:|---|
| DD | Debug → Debug | 8.240 | 1.387 | 2.318 | 2.418 | Both 30 ticks |
| DR | Debug → Release | 9.046 | 1.224 | 2.590 | 3.206 | Both 30 ticks |
| RR | Release → Release | 12.147 | 2.117 | 3.204 | 3.154 | Both 30 ticks |

- DR cold and warm completed before Release Game existed. Each cold run
  published 11 packages. Every warm and auto run hit 11/11. Warm runs
  reused 5,950,963 bytes with zero changed. `qualify.py` checked complete
  deliveries, receipt hashes, runtime files and unchanged committed Cook
  bytes during reuse. Each offline receipt substitution failed without a
  new marker. This tests bundled execution on the development host.
- `rebind.py` changed VulkanBuffer.cpp. Stage rejected the stale receipt.
  Rebuilding changed the delivered Vulkan DLL SHA-256 prefix from
  `aca39e6709ad` to `f69b1a359d37`. Standalone Stage and verified reuse
  passed with byte-identical Cook and previous delivery. `DDfinal` passed
  again after restoring the sources.
- Water disabled staged and ran without Water. Both selection mismatches,
  missing Water, wrong project/platform/ABI/configuration and a corrupt map
  failed. Missing Engine defaults preserved prior Cook. See `DDoff*`,
  `DDno-selected-provider`, `reject-*`, `DDdamaged-package` and
  `DDmissing-defaults` logs. Export tests cover substitutions during copy.
- An isolated static mesh recipe revision recaptured five packages and
  reused six. Serializer 9 → 10 recaptured all eleven. Each immediate
  repeat hit 11/11. Restoring version 9 repeated the global miss then
  full reuse. See `DDversion*`. All temporary edits were reverted.

##### Reader and tooling coverage

- `native.log` passed all 15 Debug Editor targets across GameExport,
  Projects, Cook, package, bulk, texture, mesh, material, shader and
  Sandbox gameplay. `water-cook.log` and `water-game.log` cover 16
  packages and actual Debug Game loading and drawing of WaterBodiesDemo.
- `probes.log` covers a bad registry version with valid manifest hash,
  registered version endpoints, older and future shader schemas and
  incompatible 2D, cube and volume texture payloads. Package tests cover
  missing mandatory versions. `DDshader-probe.log` and `DDshader-stage.log`
  exercise the real shader library with an empty package catalog.
  Temporary probes were removed and the affected targets passed again.
- `pytest.log` records 458 passed across DBT, DHT, GameExport and DevTool.
  The Windows account could not create directory symlinks (1314), even
  outside the sandbox. `symlinks.log` records the two skips in
  `test_plugin_resolution.py` and `test_build_configuration.py`.
