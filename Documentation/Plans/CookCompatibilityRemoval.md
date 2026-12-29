# Cook Compatibility Source Digest Removal Plan

Summary: Remove the workspace source digest from native builds and check cooked data against the readers in the selected Game product.

Last reviewed: 2026-12-29

Status: Active
Completed:

## Current Status

Stage 0 is complete for Win64 at `e361d4c39`. Stage 1 is planned and
paused by request while object serialization is being refactored in another
worktree. No Stage 1 implementation has landed. Resume from the integrated
serialization revision. macOS execution is deferred until platform qualification.
The current [build rules](../Development/Build/BuildSystem.md) feed one
source digest to Projects, GameReceipt and ExportComponent. A Vulkan buffer
edit can recompile PluginCook and relink Projects. A source comment can also
reject an otherwise compatible Cook. Conversely, equal source bytes cannot
prove that conditional compilation produced matching readers.

The Win64 experiment supports a smaller implementation. Reuse CoreDObject's
existing registration batch in a short-lived process and stop after metadata
linking. Do not initialize the Game application, add a second reflection
generator, or enumerate exported symbols in production. Keep the existing
guard during qualification. All experimental code and raw logs are local to
`Build/Stage0/`. The only Stage 0 product change is the Release CRT policy.

## Goal

Delete the source scan, generated header, build target and all serialized
copies of CookCompatibility. Keep Debug Editor tools capable of producing
Release Game content. Reject incompatible products before publishing a Cook,
including on warm reuse. Explain failures by naming the provider, type or
format and the conflicting versions. Keep ordinary native builds independent
of Cook admission.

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
  can assume a matching reader. Durin supports separately supplied receipts
  and retains an explicit check between actual products.

### One owner per question

| Question | Authority | Consequence of a change |
|---|---|---|
| Is the native product current and intact? | Existing GameReceipt inputs, product hashes, plugin inventory and export component file inventory | Rebuild stale source products or reject invalid supplied products |
| Can this package reuse earlier output? | Engine CookState, class and object declarations, producer versions, target settings and DDC recipes | Invalidate affected outputs, or the whole cache for a global serialization change |
| Can Game interpret the bytes being emitted? | Runtime format owners and the selected Game readers described below | Reject incompatible Cook with a specific diagnostic |
| Is Stage deploying the Game admitted by Cook? | Exact availability receipt hash in the snapshot, selected receipt and verified product closure | Reject swapped receipts or products even when formats match |

Preserve [native receipt selection](../Runtime/Application/GameDeployment.md#native-receipt-selection).
The availability receipt binds the Cook. The selected receipt binds delivery.
Keep GameBuild where startup verifies Core identity. A changed receipt still
requires a new bound Cook snapshot, even when every package can be reused.
Do not silently rebind old snapshots. Removing this scan does not remove
legitimate GameReceipt source freshness checks.

### Obtain reader information from the product

Use the existing GameReceipt as the only persisted inventory of reader
capabilities. At explicit GameReceipt production, run a bounded, headless
inspection of the just-built Game modules in a minimal Game-variant process
linked to Core and CoreDObject. Supply the build's candidate product list
and verified module paths before final receipt publication. Never load Game
DLLs in the Editor. Never require a completed receipt or cooked content to
produce that same receipt. Scope inspection to supported native host targets.

Record canonical, sorted declarations by stable module/provider and type or
format ID. Keep optional plugin entries attributable to their owners. Resolve
only the frozen selection at admission. Bind inspection to the exact inspected
product bytes, verify them again before atomically publishing the receipt, and
reject missing, duplicate, inconsistent or stale records. Fail closed if
inspection cannot complete. No second mutable sidecar or global equality hash.

Use the platform library loader on the verified dependency closure. Keep
libraries resident until process exit. Initialize thread identity, names
and InitDObject. Share the part of ProcessNewlyLoadedDObjects through class,
struct and function linking with normal startup. Visit the linked batch
directly. Only normal startup constructs defaults, completes registrants and
marks the object runtime ready. Keep inspection terminal with no global
mode toggle. Deduplicate intrinsic and repeated registrations by stable type
identity, preserving origin. Isolate mutually exclusive dependency closures
in separate processes. Never unload one provider and reuse its registries
for another. Reject an undeclared transitive load or an origin conflict.

The running Cook host obtains writer requirements from its loaded types and
format owners. Engine compares them with the copied target data after plugin
selection and before reuse or emission. Check global formats first, then
class and payload requirements for reachable runtime exports. Cover nested
types, default-elided fields, generated exports, cooked-only serializers,
bulk payloads and the shader library even with zero ordinary packages.
Recheck any requirements discovered during emission before commit. Warm hits
must supply equivalent requirements through existing discovery or verified
package metadata. Force discovery again when that evidence is incomplete.

| Owner | Check | Exclude from reader comparison |
|---|---|---|
| ObjectSystem and package codec | DAST and object stream support, retained property identities, recursive types and encodings | Editor-only declarations, offsets, pointers, compiler layout |
| Core registry and family serializers | Required custom GUIDs, emitted versions within actual supported ranges, family-specific restrictions and native payload versions | Unused registrations and producer-only changes |
| RenderCore and target format providers | Library schema, target backend, payload format and compatible decoder versions | Shader compilation cache keys and scheduling |
| Projects | Project, platform, architecture, toolchain, engine, variant, plugin selection and provider ownership | Host configuration equality with Game |

Start with exact equality for the retained wire schema of each used type
unless its owner already defines a stronger compatibility rule. Use the same
field retention policy on both sides. A writer algorithm change bumps a
producer declaration. A change to interpretation, including implicit defaults,
also needs a reader-visible version change. Unversioned native behavior is a
release blocker until its owner declares coverage. Reuse existing constants
and loader predicates. Add no universal Cook GUID in parallel with CookState.

Projects owns target identity and plugin selection. Keep the low-level receipt
view independent of Engine, RenderCore and GameExport. Pass owned plain data
through the existing target value. Engine coordinates comparisons through
owner APIs. GameExport validates evidence and stages products without a second
implementation of serialization rules. DBT packages declarations without
interpreting asset types.

### Build and reuse policy

- Ordinary Editor, Game, Projects and test targets never run inspection.
  The explicit GameReceipt target owns it and reuses unchanged results.
- Keep [source export](../Runtime/Application/GameExport.md) Build=auto and
  Build=reuse. Auto builds the requested GameReceipt incrementally. Reuse
  performs no build. Use prepared host tools. Keep preview read-only.
- Keep existing target-bound AssetTool Cook and standalone Stage. Stage
  starts no children. Prebuilt export remains reuse-only with no compiler,
  source tree, inspection or fresh Cook. Validate the original receipt,
  snapshot, manifest and products before staging.
- A new receipt-free CookOnly command is outside this migration. It would
  require separate rules for startup roots, plugin selection and promotion
  into a deployable snapshot. Preserve existing untargeted Engine requests.

## Implementation Stages

### Stage 0: Prove the reader boundary and capture a baseline

- [x] Trace all consumers in Engine and Sandbox, including DBT commands,
  schemas, fixtures, plugins, component bundling and direct clients. Reconcile
  the old preservation requirement in [Game Export Pipeline](GameExportPipeline.md)
  and the manifest boundary in [Cook Output and Deployment Layout](CookOutputAndDeploymentLayout.md).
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
history and test that the new projection preserves selected reader facts.
Keep the two v4 manifest layouts and Stage's verified single-manifest read
from [Cook output layout](CookOutputAndDeploymentLayout.md). Schema changes
inside evidence do not require new layout magic.

#### Reader audit at the tested revision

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

### Stage 1: Separate format ownership from producer invalidation

Requires the Win64 Stage 0 evidence and the integrated object serialization
changes. Keep the old guard active through Stage 2. This stage establishes
the data that a host and a Game can each describe locally. Leave process
launch, receipt serialization, deployment admission and graph removal to
Stages 2 and 3.

#### 1A. Reconcile ownership after integration

- [ ] Record the integrated revision and trace one reflected field, one
  default-omitted field, one native field and one nested container from
  declaration through Cook save and Game load. Refresh the Stage 0 table
  where registration timing, field retention or supported versions changed.
- [ ] Identify the serialization owner's canonical field traversal, logical
  type representation, version checks and handling of defaults. Use its
  existing read-only view where possible. If it requires live objects,
  isolate the metadata portion at that owner before adding Cook consumers.
  Do not copy the previous Archive implementation into Engine or DHT.
- [ ] Repeat the Win64 metadata probe if registration, linking or default
  construction moved. Stop if linked metadata requires constructors or
  provider startup. Resolve that boundary before choosing an API.

#### 1B. Derive a runtime class description

- [ ] Project a single linked class and its bases using the Game save
  policy before per-instance omission. Include stable declaring identity,
  serialized name, logical encoding, fixed dimensions, nested containers,
  struct serialization versions, enum storage and reference constraints.
  Keep aliases used solely for authored migration and editor presentation
  in the existing producer projection. Preserve all current reuse inputs.
- [ ] Traverse in canonical order with explicit recursion and size limits.
  Report the class and member on unresolved metadata, duplicate identities
  or overflow. Exercise this with no class defaults, graphics device, DDC,
  editor builders or calls to AppendCookSchema. Compare canonical records
  before considering compact per-class digests.
- [ ] Use the same projection in host and Game. Avoid a second type parser,
  per-platform C++ layout measurements, raw property flag masks and a new
  global registry. Preserve required plugin ownership for later selection.

#### 1C. Consolidate native reader and producer declarations

- [ ] Reuse [version checks](../Runtime/ObjectSystem/Versioning.md) for
  supported ranges, mandatory GUIDs and inheritance. Let each owner declare
  any narrower serializer predicate once. Check missing versions independently
  of out-of-range values. Recheck MaterialOutput against the merged serializer
  and correct its documentation with the implementation.
- [ ] Separate always-required manifest, registry, package and shader formats
  from per-family requirements. Cover texture shape and codec support, mesh
  render and collision data, material programs, typed parameter arrays,
  shader bindings, instance limits and plugin-defined payloads. Keep each
  declaration beside the relevant reader. Avoid an Engine-wide type switch.
- [ ] For an omitted native default, declare the interpretation change in
  the owning family or class version. Demonstrate that old data is rejected
  or explicitly migrated. If the merged serializer always writes the value,
  prove that property with a fixture and omit the extra version.
- [ ] Keep builder, compiler, source-only and recipe revisions in
  [Cook dependencies](../Runtime/Assets/Build/Cooking.md). Feed byte-format
  changes into reuse as well as reader admission. Delete a duplicate literal,
  check or recipe contribution only after proving the surviving owner reaches
  both warm reuse and cold emission. Keep CookState and the global serializer
  version independent of Game reader identity.

#### 1D. Prove the separation

| Controlled change | Expected reader result | Expected Cook behavior |
|---|---|---|
| Same runtime type across Debug host, Debug Game and Release Game | Equal retained records, including inherited and nested fields | Existing target and receipt binding remains in force |
| Editor-only field, tool path or producer-only version | Same reader requirements | A producer bump recaptures affected packages and leaves an independent control reusable |
| Nested element type, fixed dimension, required native encoding or omitted default semantics | Detect mismatch or an owner-supported migration | Invalidate affected cached output |
| Missing mandatory GUID, below minimum, supported endpoints and future version | Reject missing and unsupported values, admit both supported endpoints | Cold and warm paths agree |
| Only the global package serializer version changes | Same runtime description when bytes remain compatible | Reject previous serializer records, then hit on the next unchanged run |
| Water disabled, enabled and loaded late | Stable base records and attributable plugin additions | No requirement on an unselected provider |

- [ ] Extend the owning serialization and asset-family tests. In
  CookFunctionalTests vary the producer revision and stored serializer
  version independently. Preserve the existing retired-publisher test.
  Compare actual records across configurations, since counts alone can
  conceal changed types. Run affected consumers in Engine and Sandbox
  following the [build](../Agents/BuildAndRun.md) and [test](../Agents/Testing.md)
  workflows. Retain the tested revision, selectors and results here.

Exit when each row has evidence, the projection is usable without editor
services, and no new persisted compatibility contract has been introduced.

### Stage 2: Bind Game readers to the receipt and enforce admission

Requires Stage 1.

- [ ] Add inspection to explicit receipt production. Test deterministic
  output, incremental scheduling, failure cleanup, module substitution during
  capture and retirement of stale success markers. Keep metadata external
  to the runnable tree. Use an internal migration fixture until schema cutover.
- [ ] Compare actual host requirements with selected reader declarations on
  cold and warm Cook paths. Exercise the new decision independently of the
  old guard in tests. Report rejection before transactional publication and
  preserve previously committed output. Prove an old host cannot borrow a
  newer identity by reading current workspace files.
- [ ] Verify the selected receipt projection excludes unselected providers,
  preserves original receipt provenance and supports offline validation.
  Test absent and conflicting providers, incompatible shader-only output,
  a swapped Game receipt and an incompatible cached package.

Exit when the replacement rejects every incompatible fixture with the old
comparison disabled in tests. Do not ship a bypass flag or two public formats.

### Stage 3: Remove the source digest and obsolete contracts atomically

Requires Stage 2. Migrate writers, readers, fixtures and build rules together.

- [ ] Remove CookCompatibility.cmake, top-level registration, Projects
  dependency and include directory, generated header, manifest, depfile,
  sha256 output and DBT command, input registration and implementation.
  Preserve independent DHT, native source discovery and receipt dependencies.
- [ ] Remove the compatibility macro, FGameCookTarget comparison string,
  Host and target evidence copies, runtime snapshot field, receipt field,
  compat-file row, component argument and Stage comparisons. Consolidate
  repeated parsing in shared typed readers. Keep checks at independent trust
  boundaries, including admission of directly constructed target values.
- [ ] Remove the component's synthetic source-based EngineBuild if unused.
  For consumers needing component identity, use the existing verified file
  inventory and protocol metadata. Keep Game Core identity independent.
  Audit protocol consumers before dropping required fields.
- [ ] Advance affected strict schemas and decoders together, including target
  receipt v1 and runtime Cook v2. Reject obsolete or mixed evidence with
  rebuild, recook or rebundle guidance. Preserve unrelated wire versions.
  Replace digest tests with behavioral tests and migrate all fixtures.
- [ ] Reconfigure an existing tree with stale generated artifacts present
  and configure a fresh tree. Confirm no build edge or tool reads them.
  Search active source, schemas and tests for old names, flags and paths.

Exit when no ordinary or export target computes the workspace digest and
no compatibility fallback accepts the retired formats.

### Stage 4: Qualify deployment and incremental cost

- [ ] Deferred from Stage 0 by request. Before adopting inspection on macOS,
  repeat the loader experiment there. Revise the design if startup violates
  isolation. Never substitute unverified source declarations.

Requires Stage 3. Follow the [build](../Agents/BuildAndRun.md),
[test](../Agents/Testing.md) and [documentation](../Agents/Documentation.md)
workflows. Reuse passing results when inputs and environment still match.

- [ ] Run affected DBT, DHT, GameExport, PluginResolutionTests, EngineTests
  and format-owner tests across both workspace projects. Build all native
  products for the affected Editor and Game presets once because the shared
  Projects dependency and build graph change. Select native tests separately.
- [ ] Qualify Win64 and macOS native loading and staging with Debug host to
  Debug and Release Game, plus Release host to Release Game. Cover Water
  enabled and disabled, automatic source build, source reuse, standalone
  Stage, isolated prebuilt reuse and detached startup. Verify an old receipt,
  stale source product or altered module fails without modifying delivery.
- [ ] Replay Stage 0 edits under identical conditions. Require zero digest
  tasks, zero inspection during ordinary builds, and zero PluginCook
  recompiles or Projects relinks caused solely by unrelated changes.
  Distinguish legitimate header dependencies. Report wall time, task counts,
  explicit inspection cost and warm Cook cost separately.
- [ ] Demonstrate that rebuilding Game after an unrelated edit can refresh
  the receipt and snapshot without rebuilding unaffected packages. Verify
  incompatible changes still fail and a compatible rebuild restores export.
- [ ] Update BuildSystem, Cooking, GameDeployment, GameExport, plugin and
  schema contracts with final ownership and migration instructions. Record
  revision, fixtures, results, log locations and outstanding gates here.

Exit when all required platform and rejection cases pass and both fresh and
incremental graphs demonstrate removal of the cross-module cost.
