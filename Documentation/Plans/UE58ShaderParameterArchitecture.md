# UE 5.8 Shader Parameter Architecture Plan

Summary: Restore per-stage compiler parameter maps, bind shader owners once, and load bound ShaderMap content independently of shared device code.

Last reviewed: 2026-12-28

Status: Active
Completed:

## Current Status

Planning baseline `9c916f3af`. Stage 0 established the portable member contract
on `dc67219b1` in `7067a65f5`. Stage 1 migrated per-entry publication, batch
consumers and caches together in `99217a393`. Stage 2 unified registration
and structured request keys. Registration checks full host ranges and map
preparation checks shared static uniform declarations. Stage 3 binds all
applicable owners against one compiler map and restores ordinary and global
content from DSLB. Stage 4 resolves material and scene providers during map
construction and restores material binding content from packages. Stage 5
moves all shader reflection processing to ShaderBuild. Runtime maps restore
portable content and consume physical descriptors. Native macOS qualification
remains open.
Stages 1 through 5 correspond to A through E. Each stage replaces its old
production path. A dependency that prevents replacement belongs in the owning
stage. Record its cause, affected consumers and resolution before proceeding.
Do not introduce a second binder, compatibility switch, test-only constructor
or Game fallback to compiler reflection.

## Goal

Make the compiler authoritative for parameter locations, registered metadata
authoritative for host layout, and ShaderMap content authoritative for runtime
bindings. Keep multi-entry Slang compilation, custom vertex factories, shared
compilation, incremental Cook, lazy code resolution, device shader reuse,
RDG pruning, static uniforms and batch-level pipeline ID reuse.

Use the local UE 5.8 source under `Engine/Source/Runtime` as the reference for
ownership and lifetime. Durin keeps its own portable archive, backend addresses
and immutable shared outputs. This plan does not introduce UE memory images,
change material graph evaluation or redesign PSO ownership.

| UE reference | Decision for Durin |
| --- | --- |
| `RenderCore/Public/ShaderCompilerCore.h`, `FShaderCompilerOutput` and `RenderCore/Private/ShaderCore.cpp`, `GenerateOutputHash` | Each stage owns compiler allocations and output identity. The batch owns diagnostics and completion. |
| `RenderCore/Private/ShaderParameterMetadata.cpp`, `Append` and `ShaderParameterStruct.cpp`, `BindForLegacyShaderParameters` | Derive layout signatures and offsets from metadata. Resolve compiler names at construction. |
| `Engine/Private/Materials/MaterialUniformExpressions.cpp`, `CreateBufferStructs` and `Renderer/Private/ShaderBaseClasses.cpp`, material shader constructors | Build one logical material layout. Material, collection and VF owners consume the same stage map. |
| `RenderCore/Public/Shader.h`, `FShader` and `RenderCore/Private/ShaderMap.cpp`, `FShaderMapBase::Serialize` | Persist the bound content separately from its code resource. Preserve only the runtime parameter information consumers need. |

## Final data model and module ownership

| Owner | Authoritative data and lifetime |
| --- | --- |
| RenderCore | Own source-independent request and result types, registered metadata, allocation lookup, binding generation, generic ShaderMap content, versioned content codecs and library reader. Keep compiler SDKs and Engine material types out. |
| ShaderBuild | Run Slang once per requested batch, collect each entry's reflection, produce allocations and target artifacts, manage compiler flights, DDC and library production. Exclude from Game. |
| ShaderFormat | Validate the physical interface, encode backend data and optional validation information, finalize target code and verify artifact identity. Depend on Core/RHI values only. Never require RenderCore parameter types here. |
| Engine | Own material uniform declarations, collection/provider selection, material ShaderMap content and package Cook integration. Preserve material instance overrides separately from shared content. |
| Renderer | Declare pass and scene providers, supply runtime views and resources by resolved offsets, and consume bound shaders. Register provider metadata without adding an Engine dependency on Renderer. |
| RHI, VulkanRHI, MetalRHI | Consume device code, static bindings, physical descriptor layouts and optional validation data. Keep parameter ownership and compiler names out of normal device submission. |

### Compiler and registration

- The outer compilation result owns status, diagnostics and ordered outputs.
  Each requested entry has one immutable `FShaderCompilerOutput` with frequency,
  source entry, target, `FShaderParameterMap`, `FShaderCode` and `OutputHash`.
  Match outputs to full request keys before publication. Failed or canceled
  batches publish no partial set. A stage can serve several logical instances.
- Map emitted names to compact allocations containing set, binding, array extent
  and resource type. Preserve the distinction between logical names and physical
  addresses. Borrow the map by const reference through the compiled initializer.
  No waiter or factory writes a shared bound bit. Keep any completeness tracking
  local to construction of the applicable owners.
- Compiler reflection is temporary. Compare declared shape and constant members
  against compiler facts before discarding them. Pass the applicable declaration
  requirements into production and validate the same contract on cache hits.
  Keep any facts required for deferred compiler-side checks in the compiler
  result only. Never copy constant member arrays into each allocation.
- Static metadata owns names, nesting, field types, optionality, offsets and
  signatures. Cache traversal data there only when needed. Dynamic material
  declarations belong to the uniform expression set. A single complete logical
  layout describes constants, textures and samplers. Collections retain their
  own uniform identity. Backends may expand logical resources to distinct slots.

### Bound content and identities

- Key logical shaders by registered type, permutation and optional VF. Store the
  stage resource index, categorized bindings, descriptor counts and owner-specific
  compact layouts. Share immutable layouts across compatible instances only.
  Keep VF-specific records distinct when a shared stage has different owners.
- Use stable member identifiers and array indices for portable host references.
  Resolve them once against the target's registered layout on load, then use
  target offsets in memory. Serialize the resolved compiler addresses and
  categories. No name search against reflection or replay of shader constructors
  is needed to determine allocations. Validate member kind, extent, bounds and
  order. Never serialize host pointers, process-local indices or Cook-host offsets.
- Keep compile semantics separate from host compatibility. The request key covers
  source closure, target/settings, entry, permutation, VF policy, static uniforms
  and semantic declaration signature. Content compatibility covers registered
  member identities, owner, structure, types, extents and serialization version.
  Offset-only movement can reuse code if target resolution remains valid.
- Compute output identity from executable content and canonical parameter
  allocations. Retain the byte hash for library deduplication and a device key
  covering target, entry, execution and physical interface. A shared byte hash
  does not establish layout compatibility. ShaderMap identity covers logical
  selection and dependencies. Remove material `ParameterMapIdentity` after
  its compatibility checks have explicit owners.

## Serialization boundaries

| Boundary | Write | Read and validate |
| --- | --- | --- |
| Compiler DDC and shared output | Per-entry map, output identity, target artifact and required compiler facts. Preserve independent bulk code storage. | Validate request association, counts, keys, target and integrity before sharing the immutable result. Cache rejection permits normal recompilation by the producer. |
| Cooked global and ordinary requests | Bound logical content, registration compatibility, resource references and target profile | Restore content against current registered types. Reject missing members, stale layouts and invalid indices before publishing. |
| Cooked material package | Required shader keys and VF partitions, uniform layout and preshader, collection identities, compact material, scene and VF bindings, code references | Resolve providers and target members once. Preserve instance overrides, required-entry checks and normal unavailable-material diagnostics. |
| Inline code and shared library | Identical target artifact semantics, inline bytes or addressable shared bytes, backend interface and static slots | Keep metadata available without opening every byte range. Check references at admission and code integrity on demand. Preserve missing/corrupt-stage failure behavior and lazy RHI creation. |

Version affected DDC keys, compiled payloads, Cooked records, material packages
and library formats at the owning cutover. Invalidate incompatible cache entries
and recook affected content. Reject obsolete Game content with a useful diagnostic.
Do not write two equivalent representations or decode old data through a second
path. A new format does not by itself require changing bytecode hashes.

## Implementation Stages

The stages order responsibilities. They do not require five separate format
changes. Define the common content schema in Stage 0. Switch each owner as a
unit, including its compiler consumer, Cook writer and Game reader. C owns the
generic content codec and ordinary/global cutover. D owns the material cutover.
E closes backend dependencies and removes remaining compiler data from Game.
If two owners cannot switch independently, land them together and record both
acceptance results. Keep the old path only for owners still awaiting migration.

### Stage 0: Establish the portable content contract

Prerequisite for A. Settle cross-module constraints before changing public values.

- [x] Trace one multi-entry ordinary request and one local/spline material from
  Slang through shared output, DDC, inline content, Cook and Game. Inventory
  Engine and Sandbox consumers, including Metal's second compilation step.
- [x] Specify stable member keys for nested/include fields, resource arrays, VF
  and scene providers. Prove target-side relocation with different host offsets,
  reordered reflection and incompatible member types. Decide the exact encoding
  and version numbers before changing writers. Reject ambiguous or missing keys.
- [x] Identify who supplies each declaration before compiler facts expire,
  including generated material inputs and raw RHI requests without metadata.
  Record the existing cache key, code-sharing and stale-content rejection cases.
- [x] Establish a reproducible baseline for paired Editor Cook and Game replay,
  shader library deduplication and representative binding output. Keep generated
  artifacts outside Git. Record the compared revision and target settings.

Exit when every persisted field has one owner and a reader, and target layout
resolution works without compiler reflection. If a provider lacks a stable
identity, fix registration first.

#### Stage 0 findings and selected wire contract

- Ordinary vertex/fragment batches follow `CompileModule` (compose and reflect
  each entry), `ShaderSharedOutput` (metadata plus indexed code and descriptor
  values), `ShaderBuilderAsync`, then `ShaderMapPreparation` and
  `FShaderMapBase::Initialize`. The inline resource keeps code. Cook uses
  `ShaderLibraryProducer` and `ShaderCompiledOutput::Encode(Shared)`.
  `ShaderData` loads metadata, checks library membership and constructs logical
  shaders. Shared code resolution and RHI creation occur on demand.
- Variant v10 covers backend, target/settings, compiler environment/build,
  virtual path, closure and normalized macros including ordinary schema policy.
  Build constants additionally carry ordered entry/frequency pairs and static
  slots. Preserve full request association on both fresh and cached reads.
  Native Metal follows the MSL flight with `MetalLibraryBuild` v2 and
  `FinalizeMetalLibrary`. Keep the interface, replace the target and code,
  and recompute identities. ShaderFormat already validates stage visibility,
  unique locations, extent and constant ranges. At baseline the fresh shared
  reader bypassed validation while cache reads verified metadata and code.
- Engine supplies generated declarations from the translated uniform set,
  collections, registered shader and frequency-specific VF before dispatch.
  `MaterialShaderCompilation` pairs selected variants with stages.
  `FinalizeMaterialCompilationOutput` and `ValidateMaterialShaderMap` currently
  repeat reflection matching around `MaterialCookedProgram::SerializeMap`.
  Local uses no VF draw block. Spline adds the spline macro, module and
  `SplineMesh` vertex uniform. Keep separate VF partitions even when fragments
  share bytes. Engine owns required keys, static properties, preshader, layout,
  parameter IDs, collection GUIDs/defaults, requirements and instance overrides.
  Renderer owns pass declarations. `PostProcessPasses.cpp` registers
  `SceneTexturesParameters.inl` fields including sampler and uniform providers.
  Resolve the SceneTextures owner and qualified leaf against Renderer metadata
  in D. Raw RHI supplies physical facts only. Anonymous slots are valid there.
- Workspace search found Engine consumers in ShaderBuild, RenderCore, Engine,
  Renderer and native shader, material, cook, Vulkan and Metal fixtures. Sandbox
  source and tests have no direct compiler result, parameter or ShaderMap use.
- Use little-endian binary fields, u32 counts and byte lengths, UTF-8 names,
  hash low then high u64. Content v1 stores logical entries in type name,
  permutation u32, VF name (empty if absent) order. Each references a u32
  stage index in its enclosing target/profile and carries owner blocks keyed
  by owner name and frequency u32. Reject duplicate keys, wrong registrations,
  incompatible stage references and trailing data before publication.
  RenderCore owns block resolution using the
  [portable member contract](../Runtime/Rendering/Shaders/ShaderParameters.md#registered-parameter-layouts).
  Encode schema hash, count (at most 4096), then ascending canonical member
  index, host type, set, binding and extent, all u32. Array element indices
  are implicit from zero. Derive counts and categories once on load. VF keys
  include registered factory name and frequency. Dynamic material paths use
  texture/sampler slot within the uniform layout or collection GUID. Scene
  fields use the registered owner and path. Never persist RDG offsets.
- Stage A [format versions](../Runtime/Rendering/Shaders/ShaderCache.md#compatibility)
  account for the DSHD header embedded in DSLB. C owns library 19 and runtime
  request 7. D owns material map 17 and binding schema 10.
  ShaderFormat owns target metadata, static slots, execution, physical
  interface and artifact integrity. Library code hashes reference byte ranges
  independently of content. Bump affected formats again if E changes them.
  Reject stale Game data and regenerate stale compiler caches.

#### Stage 0 validation

Baseline `dc67219b1`, Win64 Debug Editor, Vulkan Game, fresh
`DURIN_MATERIAL_GAME_CORPUS_DIR=Build/ShaderStage0Replay`. Passed
`MaterialCookTests`, `RenderShaderCookedLibraryTests`, `RenderShaderContractTests`
and paired Game `MaterialCookGameDrawTests`, `MaterialGamePreparationTests`.
The library fixture restores FragmentMain then VertexMain, View at set 1
binding 5, rejects a changed schema and produces identical bytes with a
duplicate material stage. Game exercises missing/corrupt code and pixel
readback. Compare within each corpus because generated GUIDs can vary.
Stage 0 changes passed Editor all and the same targets with
`Build/ShaderStage0Verified` plus Editor `RenderContractTests`,
`MaterialCompilerTests` and `RendererSceneContractTests`. The relocation
fixture restores sampler (2,9) at offset 8 and two graph textures (1,7)
at offset 32 after destroying the Cook registration and reversing field order.
Native macOS qualification remains open.

### Stage 1: A — Restore per-stage compiler outputs

Depends on Stage 0. Start at `SlangShaderCompiler.cpp`, `ShaderCompilerCore.h`,
`ShaderSharedOutput.cpp`, `ShaderCompiledOutput.cpp` and `ShaderFormat.cpp`.

- [x] Migrate batch callers and caches together. Emit lightweight allocations
  directly from compiler facts. Validate duplicate or empty names where named
  binding applies. Keep raw physical ShaderFormat interfaces valid without names.
- [x] Move address uniqueness, stage, array validity and constant-range checks
  to artifact publication. Keep declared type, shape, member and required-field
  compatibility at the declaration boundary. Audit the trusted fresh-output
  reader separately from the cache reader.
- [x] Preserve MSL to native Metal interface sharing, recomputing target-specific
  artifact and output identities. Update retention accounting, cancellation,
  cache-hit reconstruction and shared waiter ownership.
- [x] Replace manual allocation mutation tests with compiler output and corruption
  cases. Verify equal code with different allocations, swapped stages, missing
  entries, malformed cached products and cold/warm equivalence.

Exit when fresh and cached stages supply identical allocations without rebuilding
them from reflection. Keep existing runtime consumers working until their owning
cutover. Do not add a new reflection adapter.

#### Stage 1 evidence

Starting revision `7067a65f5`. See [compiler results](../Runtime/Rendering/Shaders/ShaderCache.md#results-and-diagnostics)
for ownership and [compatibility](../Runtime/Rendering/Shaders/ShaderCache.md#compatibility)
for format changes. Removed the local reader's unchecked RHI constructor.
One compiler descriptor codec now serves DDC and inline stages. The shared
library embeds the versioned DSHD header, so DSLB must reject v17 at open
even though only inline payloads gain the compiler output hash. The first
test pass flagged the old v14 golden bytes. The v15 fixture includes the
new hash and separately checks damage to its last byte.

Win64 Debug Editor all passed. Passed the seven compiler/cache/contract
targets in final acceptance, all six material/scene Editor targets there
and `VulkanRHIIntegrationTests` (14 total). The same Editor run generated
`Build/ShaderStageAVerified` via `DURIN_MATERIAL_GAME_CORPUS_DIR`.
Win64 Debug Game passed `MaterialCookGameDrawTests`, `MaterialGamePreparationTests`
and `RenderShaderCookedLibraryTests` with that corpus. The Game `Sandbox`
target built successfully. Verified
different allocations for identical bytes, canonical allocation order,
real Slang relocation through both codecs, shared waiter ownership,
stage swaps, missing entries and cancellation. Built without running
`ShaderBuildQualificationTests`, `VulkanQueueQualificationTests`,
`VulkanAsyncComputeQualificationTests`, `VulkanCreationQualificationTests`
and `TextureCookIntegrationTests`. The optional plugin fixture is outside
the declared workspace. Its stale Game load call now uses metadata and
addressable code reads. That project and the application-hosted cloud
fixture were not built.
Native macOS compilation and validation-off coverage remain open.

### Stage 2: B — Make registered metadata authoritative

Depends on A. Cover `ShaderParameterSchema.cpp`, `Shader.cpp`, VF registration,
runtime request keys and `SlangModuleCache.cpp`.

- [x] Derive semantic signatures and ordered host traversal from the owning
  metadata. Handle nested names, includes, arrays, graph views, static uniforms,
  optional fields, cycles and conflicting declarations at registration.
- [x] Move identity-only schema macros into structured compilation keys. Keep
  source-affecting defines and module reuse behavior. Verify invalid metadata
  cannot select valid cached output.
- [x] Remove independent ordinary host-name copies and generic detached schema
  APIs as consumers migrate. Keep material composition local until D. Replace
  offset-independent identity tests with separate semantic and relocation cases.

Exit when registration has one declaration source, semantic changes invalidate
the relevant requests, and offset-only changes resolve safely on the target.

#### Stage 2 evidence

Starting revision `99217a393`. Shader types and VF frequencies now own
[registered layouts](../Runtime/Rendering/Shaders/ShaderParameters.md#registered-parameter-layouts).
Material composition remains private to Engine. Resolving static slots during
composition left registration unaware of the final semantic identity. Renderer
now supplies the resolver at registration. Inventory lookup also compared only
owner and name, accepting stale members. Full requests now match registered
membership. Variant v11 and constants v9 carry per-entry signatures separately
from source defines, removing the need to inspect Slang source for schema salts.

Win64 Debug Editor all and Game Sandbox built successfully. The seven
compiler/cache/contract targets and six material/scene Editor targets below
passed together with `VulkanRHIIntegrationTests`. The Editor run produced
`Build/ShaderStageBReplay` via `DURIN_MATERIAL_GAME_CORPUS_DIR`. Win64 Debug
Game passed `MaterialCookGameDrawTests`, `MaterialGamePreparationTests` and
`RenderShaderCookedLibraryTests` against the same corpus. Reran
`RenderShaderBuilderTests` with a warm cache regression. Relocation reused
the memory entry, a shape change requested a distinct DDC key, and invalid
metadata failed without another lookup. Native macOS and validation-off
coverage remain open.

Follow-up on `d5801dd86` (2026-12-28). The map builder inherited stale
static annotations and could overwrite a conflicting assignment by name.
It now derives annotations from registration and rejects disagreements
in either stage order. Checking only starting offsets also missed arrays
overlapping the next resource. Registration checks full ranges and orders
ordinary resources by offset while preserving RDG declaration checks.

Win64 Debug Editor all and Game Sandbox built. Editor passed
`RenderShaderContractTests`, `RenderShaderBuilderTests`,
`RenderShaderCookIntegrationTests`, `RenderShaderCookedLibraryTests`,
`RenderContractTests` and the six material/scene targets in final acceptance.
Game passed the same three Game targets listed above with the fresh Editor
corpus at `Build/ShaderStageBRegistration`.

### Stage 3: C — Unify shader and vertex factory construction

Depends on A and B. Change `FShaderType::CreateShaderInstance`, the initializer,
`FShaderParameterBindings`, material shader construction and `VertexFactory.cpp`.

- [x] Bind ordinary and global resources, material owners and VF fields from
  the same const stage map. Preserve optimized-out optional views, array counts,
  static uniform roles, custom geometry and nested offsets. Skip automatic host
  binding when there is no declaration. Diagnose unclaimed named allocations
  only after all applicable owners have had a chance to bind.
- [x] Emit classified bindings in host offset order. Test RDG pruning with
  interleaved resources in a different reflection order and independent draw
  and pass objects. Keep graph uniform ownership and asynchronous recording.
- [x] Remove ordinary `FromReflection`, `BuildShaderParameterMapFromCanonicalSchema`,
  the old `BindRegistered` conversion and VF reflection scans. Drop unused map
  enumeration and equality interfaces. Keep published material layouts immutable.
- [x] Implement the shared content codec and switch ordinary/global Cook
  writers and Game readers together. Restore categorized bindings directly.
  Do not land a Game path that creates a map from serialized reflection.

Exit when all migrated owners use compiler assignments directly, bindings survive
the compiler result's destruction, and shared stages do not mutate one another.

#### Stage 3 evidence

Starting revision `65ec651b5` (2026-12-28). Material finalization used to
discard compiler maps before owner binding, forcing the factory to scan
reflection. The complete declaration set now consumes one immutable output.
Local claim tracking permits repeated use of a shared product. Compiler-only
fact indices preserve canonical allocation hashing. Factory provider indices
carry member ranks through material binding schema 10 and cooked map 17.
Material admission still checks the stored projection against stage facts.
Stage 4 retires that package representation.

The ordinary Game loader previously rebuilt a map because the library had
only stage metadata and code. [DSLB v19](../Runtime/Rendering/Shaders/ShaderCache.md#compatibility)
requires registered owners during encoding and stores binding content v1.
Tests cover producer destruction, target relocation, malformed member order,
truncation, stale identities, lazy code reads and atomic rejection. The RDG
pruning test submits distinct pass and draw objects in a different order
from the compiler interface.

Win64 Debug Editor passed the seven shader and six material/scene targets
in final acceptance plus `VulkanRHIIntegrationTests`. The current registry
names the Vulkan scene target `RendererSceneTests`. Game generation first
failed because a relocated outliner fixture was missing from the non-Editor
exclusion list. The independent source ownership fix in `19eeabcff` restored
Game configuration and the Editor `ViewportTests` target built.

After enforcing owner registration for every library writer, reran
`RenderShaderContractTests`, `RenderShaderCookedLibraryTests`,
`RenderShaderCookIntegrationTests` and `MaterialCookTests`. The final Editor
run produced `Build/ShaderStageCFinal` via `DURIN_MATERIAL_GAME_CORPUS_DIR`.
Win64 Debug Game passed `MaterialCookGameDrawTests`, `MaterialGamePreparationTests`
and `RenderShaderCookedLibraryTests` against that corpus. Editor all and Game
Sandbox built successfully. Native macOS, validation-off builds and the
optional plugin project outside the workspace remain unverified.

### Stage 4: D — Resolve material resources and scene providers once

Depends on B and C. Migrate `MaterialBindingSchema.cpp`, `MaterialProgramGenerator.cpp`,
`MaterialCompilationOutput.cpp`, `MaterialShader.cpp` and `MaterialSceneTextures.cpp`.

- [x] Generate the entire material layout from uniform expressions, resource
  dimensions and collections. Use it for source declarations and owner binding.
  Keep indexed providers, collection GUIDs, 2D/cube distinctions and sampler
  overrides. Do not restore per-field temporary metadata builders.
- [x] Resolve scene texture members, uniform and sampler roles at construction.
  Pass the compact binding layout to post-processing. Resolve current RDG views
  and actual values at execution. Never persist graph objects or frame resources.
- [x] Replace free-form owner/name dispatch with registered owner projections.
  Retire long-lived `FMaterialShaderBinding` vectors, detached material schemas,
  `GetMaterialParameterMapIdentity` and public candidate revalidation once their
  final package consumers move. Switch material Cook and Game to the content
  codec from C with material-specific owner records in Engine.
- [x] Exercise local, spline and custom VF variants, shared fragments, collection
  updates, material instances, post-process scene textures and missing providers.
  Prove changing a value does not force recompilation of a compatible layout.

Exit when no draw or pass preparation searches a binding by string, and each
logical owner can restore its compact data without a compiler-side object.

#### Stage 4 evidence

Starting revision `832c84620` (2026-12-28). The separate material schema
duplicated generated declarations and kept names for later provider dispatch.
Translation now derives the declaration group from the uniform expression
layout and ordered collections. The shader and VF groups claim the remaining
compiler allocations in the same operation. Registered signatures v3 drop
the redundant provider index. Render layout v8 and cooked map v18 require a
fresh Cook with the matching library.

The package stores binding content v1 per entry. Construction resolves the
portable ranks against the current providers and verifies physical locations
against stage facts. Scene input selection used to inspect entry requirements
again during pass preparation. A live provider mask now drives graph setup.
Only the selected layout stores target offsets. No graph resource is persisted.

Win64 Debug Editor passed the seven shader and six material/scene targets
in final acceptance plus `VulkanRHIIntegrationTests`, `MaterialRuntimeTests`,
`MaterialSceneTests`, `MaterialPackageTests` and `MaterialShaderReloadTests`.
Coverage includes shared instance maps with independent values, collection
updates, relocated compiler allocations, missing scene inputs and resealed
package corruption. A follow-up `MaterialCompilerTests` run verified that a
separately compiled stage with a changed constant member and unchanged
buffer size fails before publication. `MaterialCookTests` produced `Build/ShaderStageDVerified`
via `DURIN_MATERIAL_GAME_CORPUS_DIR`. Win64 Debug Game passed
`MaterialCookGameDrawTests`, `MaterialGamePreparationTests` and
`RenderShaderCookedLibraryTests` against that corpus. Editor all and Game
Sandbox built successfully. The Editor `ShaderBuildQualificationTests` and
`WaterSurfaceRenderingTests` targets were build-only. Native Metal and
validation-off coverage remain open.

### Stage 5: E — Complete Cooked content and backend separation

Depends on A through D. Finish the coordinated format change in `ShaderData.cpp`,
`ShaderCookedLibrary.cpp`, `MaterialCookedProgram.cpp` and both backend consumers.

- [x] Switch remaining producers and readers together. Validate bounded sizes,
  duplicates, stable type and VF identities, resource indices, descriptor counts,
  provider references and target layout compatibility before atomic publication.
  Keep rejection of stale or corrupt content independent of compiler availability.
- [x] Restore typed instances from bound content. Remove Game schema composition,
  reflection-to-binding reconstruction and redundant binding/identity arrays.
  Confirm Game links without ShaderBuild, Slang or authored shader sources.
- [x] Publish Vulkan descriptor and stage data, Metal remaps, static uniform
  assignments and optional validation facts through their actual consumers.
  Remove retained full reflection from runtime code after the last reader moves.
  Preserve target validation, late resource resolution and device cache reuse.
- [x] Exercise clean and incremental Cook, library hits, changed dependencies,
  same-code sharing, stale versions, missing/corrupt stages and late code failure.
  Confirm inline and shared content produce equivalent draws.

Exit when Game restores bound content without traversing compiler reflection and
no obsolete codec, compatibility flag or second binding path remains.

#### Stage 5 evidence

Starting revision `6d35f87d4` (2026-12-28). The former stage retained names
and constant members so RHI could calculate uniform layout hashes and Metal
could verify remaps. Slang now validates the members and computes the digest
before discarding reflection. ShaderFormat validates physical descriptors and
the native slot map, and verifies artifact v6 against the code digest without
opening code ranges. Static assignments and uniform validation use descriptor
facts. The binary digest remains the code sharing key.

DSHD v16 and Shader.Output v17 encode names only for compiler results.
DSLB v20 and cooked material map v20 share the physical interface codec.
A repeated address could previously satisfy two lookups. Both owners now
claim each address once. Name-only changes preserve the device identity
while changing compiler output identity. Tests verify metadata-only reads,
absence of a compiler-only marker, stale digests and duplicate addresses.

The material package previously repeated each variant in two more arrays
and regenerated shared fragment partitions at load. One canonical entry
now pairs with its stage and ordered factory references. The six-resource
fixture checks ten logical instances in two factory partitions. Resealed
invalid references fail admission. Bound arrays and temporary stage records
are released after shared content construction.

Win64 Debug Editor passed all seven shader and six material/scene targets
in final acceptance, plus `VulkanRHIIntegrationTests`, `MaterialRuntimeTests`,
`MaterialSceneTests`, `MaterialPackageTests`, `MaterialShaderReloadTests`,
`RHICommandListTests`, `RHIResourceViewValidationTests` and
`EditorGridVulkanTests`. The DSHD golden record and range diagnostic now
check physical metadata and addresses. An initial Game run used a different
fixture path and failed before loading. The final Editor run exported seven
snapshots under `Build/ShaderStageEContent` via `DURIN_MATERIAL_GAME_CORPUS_DIR`.
Win64 Debug Game passed `MaterialCookGameDrawTests`, `MaterialGamePreparationTests`
and `RenderShaderCookedLibraryTests` against that same fresh export.

The unchanged Cook hit all six packages with byte-identical library output.
In the same export the three `NoDepthWrite` records had two map identities
and one fragment code hash. The `SingleSided` replay protected four unused
stage ranges. Missing code failed preparation. A damaged referenced stage
failed on first use. The Game draw tests verified pixels and dynamic updates
after the portable input arrays were released.

Win64 Debug Editor all and the additional fixture consumers
`RHIPipelineCreationTests`, `StaticMeshRenderPreparationVulkanTests` and
`ThumbnailVulkanTests` passed. The build-only targets were
`ShaderBuildQualificationTests`, `WaterSurfaceRenderingTests`,
`SceneRenderQualificationTests`, `ShaderDrawQualificationTests` and
`VulkanQueueQualificationTests`. The queue fixture now prints the execution
mode as text because GoogleTest could not stream the enum.

Win64 Debug Game built Sandbox and refreshed `SandboxGameReceipt`. Its
31-module receipt had no ShaderBuild or Slang dependency and no authored
shader source input or product. Win64 Shipping Game built Sandbox,
DurinLauncher, Renderer, VulkanRHI and Water with RHI validation compiled out.
PE imports for 22 binaries in each configuration had no ShaderBuild or
Slang dependency. Shipping coverage is build and link only. Source, test
and contract searches found the full reflection types only inside the
Slang producer. Native macOS Metal compilation, remaps and Game replay
remain required for final acceptance.

## Blockers and root causes

| Evidence at baseline | Cause and required resolution |
| --- | --- |
| One compiler result holds several code entries. ShaderBuild shared output and RenderCore compiled payloads encode reflection separately. | A batch-wide map aliases distinct entry namespaces. A must own assignments per entry, preserve full-key association and share the stage encoding rules. |
| ShaderFormat permits anonymous physical resources. Registered shader fields require unique names. | Physical and logical validation have different scopes. A must reject ambiguity at named admission without imposing a name requirement on backend-only shaders. |
| Semantic schema hashing ignores host offsets. RDG pruning advances ordered cursors. | Persisting Cook-host offsets or emitting in reflection order breaks relocation or pruning. Stage 0, B and C must demonstrate target order and member compatibility. |
| One fragment product may serve multiple factories and concurrent waiters. | Mutable per-map consumption state would leak across owners. C keeps completeness checks local and distinguishes shared code from factory-specific binding data. |
| Post-process preparation reads `Entries.front().Bindings` and searches RDG member names. | Removing name records first loses a live provider. D must register provider identities and resolve locations before retirement. |
| Material Cook serializes both semantic bindings and reflection. Ordinary Game loading calls shader creation again. | The package lacks bound content. Move the relevant E reader and writer into C or D before removing their inputs. A serializer dependency must be fixed at its owner. |
| Vulkan builds descriptors from reflection. RHI static slots and validation consume interface fields. Metal compiles in two steps. | E must supply target-owned physical data and validation facts before stripping reflection. A missing Metal environment leaves qualification pending. |

## Test and contract migration

- Delete `RejectsDuplicateNamesLocationsAndZeroArrays` as a hand-built map
  mutation contract. Retain producer-side collision and invalid-array coverage.
  Test duplicate logical names with distinct addresses through named binding.
- Rewrite `IdentityIsIndependentOfCppOffsets`, `NestedFieldsAreQualifiedAndCyclesAreRejected`
  and `RequestIdentityIncludesSemanticParameterSchema` against registered
  declarations, target relocation and stale request rejection.
- Replace internal mutation and sort-order assertions in
  `AdmissionRejectsInvalidReflectionAndBindingMaps` with malformed compiler
  outputs and damaged Cooked content. Retain wrong owner, required resources,
  wrong type, array, shape, constant member and permutation rejection.
- Migrate `SharedOutputRetainsColdCodeAcrossProducerAndConsumerCopies` and
  `CanonicalMetadataAndAddressableStages` to shared lifetime, output equivalence
  and addressable code. Test actual scene bindings through draws and RDG capture.
  Keep valid tests for arrays, pruning, static uniforms and missing code.
- Update [Shader parameters](../Runtime/Rendering/Shaders/ShaderParameters.md),
  [Shader cache](../Runtime/Rendering/Shaders/ShaderCache.md),
  [Global shaders](../Runtime/Rendering/Shaders/GlobalShaders.md) and
  [Material shader stages](../Runtime/Rendering/Materials/MaterialShaderStages.md)
  with each implemented contract change. Keep historical plans unchanged.

## Final acceptance

Use the [build](../Agents/BuildAndRun.md) and [test](../Agents/Testing.md)
workflows. Select affected targets per stage and reuse qualifying results.

- [x] Validate shared public header and ABI changes with the Editor all build
  and affected Game consumers across the workspace. Verify removal through
  source, test and active contract searches.
- [x] Cover compiler, cache, library and binding changes with `ShaderFormatTests`,
  `RenderShaderBuilderTests`, `RenderShaderCacheTests`, `RenderShaderContractTests`,
  `RenderShaderCookIntegrationTests`, `RenderShaderCookedLibraryTests` and
  `RenderContractTests`. Check cold, shared waiter and warm cache paths.
- [x] Cover material and draw behavior with `MaterialCompilerTests`,
  `MaterialCookTests`, `RendererSceneContractTests`, `RendererSceneTests`,
  `MaterialSceneTexturesVulkanTests` and `MaterialRenderingVulkanTests`.
  Use the [material Cook and Game workflow](../Runtime/Rendering/Materials/MaterialSystem.md)
  for fresh paired `MaterialCookGameDrawTests` and `MaterialGamePreparationTests`.
  Verify old incompatible content fails cleanly and a second unchanged Cook hits.
- [ ] Qualify native Metal compilation, resource remaps and Game restoration on
  macOS because Windows validation cannot cover native Metal or target ABI.
  Include backend validation enabled and disabled for the changed interfaces.
- [x] Record revisions, presets, selected tests, fixture provenance, observed
  sharing and code-load behavior, and remaining platform limitations here.
  Compare fixed inputs and stable material identities. Do not infer ShaderMap
  equality from separately generated material GUIDs or bytecode equality alone.
  Validate changed contracts and this plan before closing.
