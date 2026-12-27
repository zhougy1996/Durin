# UE 5.8 ShaderMap and Binding Ownership Plan

Summary: Make logical shaders own their bindings, select vertex factories independently, and restore complete shader maps from one portable content format.

Last reviewed: 2026-12-28

Status: Active
Completed:

## Current Status

Stages 0, 1 and 2 landed in `509844d45`, `cb3c1c4e9` and `2590c809a`.
Stage 3 unifies shader binding restoration in RenderCore. The registered
shader owns its submission data. Stage 4 is next, starting with the
relationship between generated declarations and uniform cache resources.
The preceding
[parameter architecture plan](UE58ShaderParameterArchitecture.md) established
compiler-owned allocations, registered host layouts and reflection-free
runtime data. Its native macOS gate remains open.

## Goal

Given a published shader map, a logical key selects exactly one shader instance
with complete bindings and a reference to a compatible physical resource. A
different key can reuse that resource without inheriting the first shader's
owners. Game restores these instances without selecting compile permutations,
reconstructing allocations or reading compiler output.

### UE reference and selected boundaries

Use UE 5.8.2 CL 56702186 under `Engine/Source/Runtime` as the reference.

| UE source and symbol | Decision for Durin |
| --- | --- |
| `RenderCore/Public/Shader.h` (`FShader`), `RenderCore/Private/ShaderMap.cpp` (`FShaderMapBase::Serialize`) | Separate instance bindings from the resource index. Retain portable member references and target relocation instead of copying UE memory images. |
| `Engine/Private/Materials/MeshMaterialShader.cpp` (`BeginCompileShader`), `RenderCore/Public/VertexFactory.h` (`CreateShaderParameters`) | Select shader type, VF type and permutation independently. Resolve VF parameters per frequency and logical owner. |
| `Renderer/Private/ShaderBaseClasses.cpp` (material shader constructors), `RenderCore/Private/ShaderParameterStruct.cpp` (`BindForLegacyShaderParameters`) | Construct common and specialized bindings together. Allow explicit owner-specific fields under one allocation completeness check. |
| `Engine/Private/Materials/MaterialUniformExpressions.cpp` (`CreateBufferStructs`) | Generate the material uniform layout from the uniform expression set, including resource positions. |
| `Engine/Private/Materials/MaterialShader.cpp` (`FMaterialShaderMap::IsComplete`) | Distinguish content restoration from checking a requested inventory. Preserve completeness checks and useful missing-shader diagnostics. |

Keep ShaderFormat as the physical interface and backend artifact owner. ShaderBuild
owns reflection, compiler jobs and cache production. RenderCore owns registered
layouts, the common binding operation, logical records, resource references and
their codecs. Engine supplies material owners, uniform expressions and package
integration. Renderer selects pass shaders and supplies pass resources. Keep
material and renderer types out of RenderCore and logical bindings out of RHI.
Exclude new bindless, root parameter, loose constant and material graph features.

### Invariants at every cutover

- Within a map, use stable shader type, permutation and optional VF type as the
  logical key. Resolve names to registered objects once. Ordinary and global
  shaders have no VF. Every mesh material instance has a concrete VF, including
  fragment instances sharing code. Reuse the existing variant and map key
  concepts. Remove duplicate representations when they serve the same lifetime.
- Each logical record carries its resource reference and complete portable
  bindings, partitioned by owner where needed. The resource table owns target,
  entry, execution metadata, physical interface and code reference. Compare
  the full device interface before sharing a resource. Byte hashes deduplicate
  code independently. Never derive logical identity from array position.
- Preserve compiler-only ParameterMap and immutable output. Bind all owners of
  one logical shader against that output in one operation. Restore the same
  result by resolving saved member references against current metadata. Check
  both paths before atomic publication. Preserve lazy code reads and RHI creation.
- Replace each production path and its callers together. Version affected DDC
  keys, library records and material packages at their owning cutover. Recompile
  stale producer caches and reject incompatible cooked input with a recook
  diagnostic. No dual readers, shadow arrays, migration switches, reflection
  fallback, synthetic empty owners or test-only construction paths.
- If a consumer blocks deletion, record the failing case, dependency direction,
  impact and root fix here before expanding scope. Move the dependent work into
  the same cutover when splitting it would require an adapter. Keep unrelated
  changes separate. Update evidence and current status with each implementation.

## Implementation Stages

Execute in order. Each stage requires the preceding stage's gates. Search Engine
and Sandbox sources and tests for every changed shared API. Update the owning
runtime contracts and remove superseded fixtures in the same change.

### Stage 0: Enforce logical identity and binding completeness

Outcome: registered shader admission can distinguish an empty interface from
missing owners, and stale logical layouts fail before publication.

- [x] Trace ordinary, global, material, VF, RDG and raw backend consumers from
  registration to draw. Identify any legitimate hand-bound or static allocations
  and their owning declarations. Resolve any ambiguous owner before removing
  the bypass. Capture fixed shader keys, material IDs and representative draw
  inputs for comparison across stages.
- [x] In `ShaderParameterSchema.cpp`, include logical member kind and exact
  parameter type, owner, path, extent, optionality, scope and static semantics
  in compatibility identity. Keep host offsets and native pointers local.
  Preserve independent compiler request, physical interface and byte identities.
  Update signature consumers and stale cache handling together.
- [x] Remove the unconditional empty return in `FShaderType::BindParameters`
  and the zero-identity validation skip in `ShaderCookedLibrary.cpp`. Require
  every allocation to be claimed exactly once across applicable owners. A
  genuinely empty interface remains legal. Raw ShaderFormat artifacts retain
  their independent anonymous descriptor contract.
- [x] Replace the same-identity graph conversion expectation in
  `ShaderFoundationTests.cpp` and unregistered `View` success fixtures in
  `ShaderCookedLibraryTests.cpp`. Prove graph vs ordinary identity differs
  even with equal optionality, offset-only relocation succeeds, and missing,
  duplicate, unclaimed and falsely empty bindings fail cold, warm and cooked.

#### Stage 0 findings and evidence

The registration path used to erase graph semantics before hashing and keep
the exact type only in the offset traversal. Signature v4 now hashes the exact
logical type on the canonical field. ShaderBuild keys and material signatures
consume that identity. Offset-only movement still reuses the signature. The
compiler join now emits portable members directly for ordinary, global and
combined material, pass and VF owners. This moves the member emission part of
Stage 3 forward because converting allocations back from physical types would
lose the distinction again. Static declarations claim their own allocations.
RDG pruning uses the resolved type. No additional hand-bound production owner
was needed in Engine or Sandbox.

A missing layout previously bypassed the compiler join and zero identity
skipped descriptor coverage on load. DSLB 21 requires a recook. Raw backend
artifacts remain independent. Direct map initialization also rejects absent
bindings for a nonempty ordinary or global interface. The former editor replay
fixture used unregistered types for resource-bearing programs. TexturePreview
now exercises a registered fragment and an empty vertex interface, in canonical
type-name order. The existing ImGui draw fixture uses local typed submission
instead of searching physical descriptors by type.

Fixed comparisons use `FTestFragment/FragmentMain` with View at set 1,
binding 5 and `FTestVertex/VertexMain` with no resources. The relocation test
moves View to offset 16. Material stage cache tests use base IDs
`FGuid{0x58A0, 0, 0, 1}` and `FGuid{0x58A0, 0, 0, 2}` for the default and
roughness 0.4876123 inputs. The existing draw fixture uses a 4 by 4 target
and scissor (1, 0, 2, 3).

On Windows MSVC x64, the Stage 0 changes over `c42a12a7d` passed
`Win64-Debug-DurinEditor` all and `Win64-Debug-DurinGame` Sandbox. Later edits
affected only tests and documentation. Editor Debug passed `ShaderFormatTests`,
`RenderShaderBuilderTests`, `RenderShaderCacheTests`, `RenderShaderCookIntegrationTests`,
`RenderShaderCookedLibraryTests`, `RenderContractTests`, `MaterialCompilerTests`,
`MaterialCookTests`, `RendererSceneContractTests` and `RendererSceneTests`.
`RenderShaderContractTests` passed separately after fixing the preview fixture's
noncanonical request order. `EditorGridVulkanTests` compiled only. GPU execution,
paired cooked Game draws and macOS qualification remain outside this receipt.

### Stage 1: Separate logical shader records from physical resources

Outcome: ordinary and global maps use the final RenderCore content model.

- [x] Replace positional `Entries`, `Stages` and `Bindings` arguments in the
  migrated paths with keyed records and an independently indexed resource
  table. Make `FShaderMapBase` validate the record against its referenced
  resource, including target, entry, frequency, descriptor coverage, static
  slots, shape and constant layout where declared. Reject duplicate keys and
  out-of-range references before exposing any shader.
- [x] Migrate inline, shared library, global and ordinary producers and readers
  together. Remove `Resource == Index`, the parallel binding cursor and any
  implicit requirement that logical count equal resource count. Canonicalize
  records deterministically and remap references when ordering resources.
  Keep the current material producer isolated until its direct migration in
  Stage 2. Do not translate new records back to positional arguments.
- [x] Round-trip two keys with distinct owner bindings referencing one compatible
  resource, plus a third key referencing another resource in a different order.
  Verify exact lookup and submission, deterministic encoding, failed publication
  on swapped incompatible interfaces, and lazy shared code reads. Equal bytes
  with incompatible execution or physical metadata must keep distinct resources.

#### Stage 1 findings and evidence

The compiler requires unique entry and frequency pairs within a batch.
Prepared maps previously expanded products into type order, and the library
codec expected a physical stage per request member. Shared entries now compile
once per batch with a combined layout signature. Each owner independently
binds that product. The producer hands RenderCore the complete records and
resources. DSLB 22 orders records by registered type name and remaps indices
after sorting resources by frequency, source entry and device identity.
Earlier libraries require a recook. The DSHD 16 compiler cache still checks
the original requested entries. Shared metadata has its own physical count.

Map initialization builds lookup domains privately before publication.
The material producer supplies the new input object directly, retaining its
own layout validation and VF selection pending Stages 2 and 3. The ordinary
and global inventory uses permutation zero and no VF. The source plugin
consumer also resolves registered owners when reading the library.

The shared-entry fixture uses two fragment owners with different host offsets
and one vertex owner. Three logical records restore two physical slots and
one byte digest. Reversing both type and compiler output order produces
identical library bytes. Inline and shared submission resolve offsets 16 and
96 at binding 5. A separate equal-byte, same-entry fixture preserves distinct
bindings 5 and 11 and rejects swapped references. Tests also reject wrong
shape, static slot, constant layout, missing and duplicate keys and invalid
indices. A damaged lazy payload fails on code access after metadata admission.

On Windows MSVC x64 the Stage 1 changes over `509844d45` passed
`Win64-Debug-DurinEditor` all and `Win64-Debug-DurinGame` Sandbox.
`PluginFixturePluginBuild` and `PluginFixtureProbe` built in both presets
with the temporary fixture project. The original workspace was restored.
Editor Debug coverage includes `ShaderFormatTests`, `RenderShaderBuilderTests`,
`RenderShaderCacheTests`, `RenderShaderContractTests`,
`RenderShaderCookIntegrationTests`, `RenderShaderCookedLibraryTests`,
`RenderContractTests`, `MaterialCompilerTests`, `MaterialCookTests`,
`RendererSceneContractTests` and `RendererSceneTests`. Submission checks
inspect resolved RHI parameters. Live GPU draws, staged plugin execution,
paired cooked Game draws and native macOS validation are outside this receipt.

### Stage 2: Select mesh shader types independently of vertex factories

Outcome: mesh passes request explicit shader types and permutations for the
mesh VF. Cooked mesh partitions preserve every selected logical combination.

- [x] Remove `FShaderType::BoundFactory`, `BindVertexFactory`,
  `FVertexFactoryType::VertexShader` and `GetVertexShader()`. Migrate registration,
  pass processors, draw lookup and PSO collection to the same explicit selection.
  Keep VF input and frequency-specific parameter declarations on the VF.
- [x] Carry the complete variant key through material enumeration, eligibility,
  compile environment, request sharing, caches, required entries and lookup.
  Evaluate applicable pass, shader and VF policy at production. Share compiler
  results only for equivalent compile inputs. Bind each selected key separately.
- [x] Publish material variants directly as Stage 1 records under Engine's
  material envelope. Remove `FactorySlots`, `CheckFactorySlots`, inference from
  vertex entry order and the blanket rejection of required fragment VF fields
  on shared code. Move any resource-indexed binding ownership needed for this
  cutover into the shader now. Do not create a temporary per-key layout table.
- [x] Exercise two VS types on one VF, one VS type across two VFs, a nonzero
  permutation, a policy-excluded pair and shared fragment code with distinct
  VF owners. Check actual pass selection, cache isolation, cooked lookup and
  missing required VF fields. Delete tests enforcing a unique VS per VF.

#### Stage 2 findings and evidence

Indexing draw layouts or material view requirements by resource could give
two factory owners the same binding state. The cutover therefore also removed
`FMaterialShaderContent::Layouts` and its map downcast. RenderCore passes an
owned specialized layout to the shader without depending on Engine. Stage 3
still owns common construction and the remaining category-specific resolution.

Renderer registers a vertex type and permutation per factory and pass mask.
Production checks both stages for the concrete factory. Draw and PSO collection
use the same explicit selection. Generated requests share only on full input
equality. Each logical owner binds the immutable result separately. Authored
map key v6, pass contract 43 and material schema 21 require a new Cook.
The material resource table now holds `FShaderCode` directly.

The pass fixture selects two vertex types on one factory and the same type
on two factories. It exercises permutations 37 and 38, rejects a disallowed
pair, checks separate resources for different vertex macros and submits
offsets 16 and 32 through distinct owners of one fragment resource. Omitting
the required fragment field rejects compilation. The default Editor surface
has ten logical shaders over six requests. Cooked replay checks Local and
Spline fragment owners, resource sharing, expected code hashes and pixels.

Windows MSVC x64 validation over `cb3c1c4e9` used `Win64-Debug-DurinEditor`
with `MaterialCompilerTests`, `MaterialCompileLifecycleTests`, `MaterialCookTests`,
`MaterialShaderReloadTests`, `RenderContractTests`, `RenderShaderContractTests`,
`RenderShaderCookedLibraryTests`, `RendererSceneContractTests`, `RendererSceneTests`,
`MeshPSOPrecacheTests`, `StaticMeshRenderPreparationVulkanTests`,
`MaterialRenderingVulkanTests` and `MaterialSceneTexturesVulkanTests`.

An intermediate schema 21 fixture predated removal of redundant mesh fields.
Reusing it failed nested material admission. A fresh `MaterialCookTests` export
with `DURIN_MATERIAL_GAME_CORPUS_DIR=Build/Stage2MeshPassReplay` passed, as did
incremental Cook in that directory. `MaterialCookGameDrawTests` replayed the
same corpus on Editor and `Win64-Debug-DurinGame` with Vulkan. Game also ran
`MaterialGamePreparationTests`. Editor `all` and Game `Sandbox` built.
`MaterialCreationQualificationTests` was built only. Native macOS and Metal
remain unverified.

### Stage 3: Construct and restore bindings on each shader instance

Outcome: every shader is complete when constructed, independent of the concrete
map class and the order in which other shaders are created.

- [x] Give the common initializer one validated logical record. Let registered
  shader construction consume common, material, collection, pass and VF portions
  through their owners. Keep specialized members on `FMaterialShader` and
  `FMeshMaterialShader`. Preserve target-local offsets and RDG traversal.
- [x] Consolidate matching and portable member emission in RenderCore. Remove
  manual allocation conversion in `MaterialShaderMapValidation.cpp` and the
  second rank interpreter in `FMaterialShaderBindingLayout::Initialize`.
  Supply dynamic owners from Engine without casting physical types back to
  logical types. Validate exact owner coverage before exposing the instance.
- [x] Delete residual category skips in `CreateShaders`, map downcasts,
  `FMaterialShaderContent::Layouts`, borrowed layout pointers, obsolete map
  overloads and pointer-only `HasCompleteBindings` checks. Retain only
  specialized data that the shader needs at submission.
- [x] Compare inline and cooked bindings for every category after releasing
  compiler and staging data. Verify owner-specific failure, shared-resource
  isolation, optional pruning, VF draw submission and safe map destruction.
  Remove tests coupled to backing arrays, pointer identity or category skips.

#### Stage 3 findings and evidence

The old material path reconstructed ranks a second time and checked generated
uniform sizes without checking the complete constant layout. Both paths now
use the same owner order for emission and restoration. RenderCore validates
each live logical member against the physical facts and resolves ordinary
and VF offsets in target traversal order. Engine supplies declarations for
the admitted expression set and collections. Material shader construction
checks live resources against entry requirements and projects pass providers.
The mesh shader keeps its factory bindings. No construction context survives
publication. The serialized order, identities and record formats are unchanged.

The shared-resource test releases compiler products and restores ordinary
and global owners with different host offsets. The material Cook fixture
compares draw resources and provider roles for surface and post-process
shaders by logical key across inline compilation and cooked replay. It does
not depend on record order or the storage of discarded staging data.

Windows MSVC x64 validation over `2590c809a` passed the 13 Stage 2 Editor
test targets plus `RenderShaderCacheTests` and `RenderShaderBuilderTests`.
`MaterialCookTests` produced `Build/Stage3OwnerReplay`. Vulkan
`MaterialCookGameDrawTests` replayed it on `Win64-Debug-DurinEditor` and
`Win64-Debug-DurinGame`. Game also passed `MaterialGamePreparationTests`.
Editor `all` and Game `Sandbox` built. Native macOS and Metal remain unverified.

### Stage 4: Derive material and pass resources from owner metadata

Outcome: a draw consumes resolved resources without knowing material packing
rules or interpreting shader names.

- [ ] Generate constant and resource members once from the uniform expression
  set. Drive declarations, uniform cache publication, collection references
  and binding construction from that layout. Store final resource indices.
  Delete hard-coded texture/sampler arithmetic in `SurfaceMaterial.cpp` and
  independent rank conventions in `MaterialShaderBindings.cpp`.
- [ ] Register static slots and members with their uniform metadata. Replace
  owner-name switches in `ResolveSurfaceStaticUniform` and field-name dispatch
  in `ResolveProvider` with explicit registered relationships. Resolve target
  offsets once. Keep pass-specific resource supply in Renderer and retire
  redundant Engine provider switches and role tables.
- [ ] Trace `BufferVisualizationData.cpp`, `PostProcessVisualizeBuffer.cpp`
  and scene texture setup. Keep semantic eligibility separate from surviving
  bindings. Select the actual shader for draw dependencies and remove
  `Entries.front()` assumptions. Preserve conservative policy where required.
- [ ] Test reordered and sparse resources, optimized-out inputs, static
  conflicts, collection overrides, material instances, depth, GBuffer,
  filtered post-process inputs and missing providers. Verify unused resources
  introduce no draw dependency and required resources fail with owner context.

### Stage 5: Restore cooked maps without replaying compilation policy

Outcome: Game validates and publishes the cooked selection through one content
reader. A material package supplies only its domain data and shared map content.

- [ ] At Cook, establish the expected logical inventory from selection policy
  before assembly. Require exact coverage and persist a canonical inventory
  digest tied to map identity, selection inputs, dependencies and policy version.
  Validate against the expected package or request identity on load. Avoid a
  second stored key list. Keep requested pass and default-material completeness
  queries independent of the deserializer.
- [ ] Remove Game calls to `SelectMaterialShaderEntries`,
  `ResolveMaterialEntryRoots` and compile predicates from cooked admission and
  default surface readiness. Remove duplicated required-entry state where the
  map answers the query. Preserve target, ABI, registered type, VF, owner,
  inventory, integrity and code-reference checks. Report the failing key.
- [ ] Move remaining stage header encoding and validation from
  `MaterialCookedProgram.cpp::SerializeShader` into the RenderCore codec used
  by ordinary and global content. Retain bulk code storage, package dependencies,
  preshaders, uniform layouts and instance overrides at their existing owners.
- [ ] Exercise fresh Cook, unchanged Cook reuse and Game restore without
  compiler modules or policy evaluation. Reject omitted required entries,
  substituted variants, stale policy, truncated records, obsolete versions and
  missing code references. Verify corrupt lazy payloads fail at first use.
  Delete tests that require Game to reproduce the compiler's enumeration.

### Stage 6: Close unsupported contracts and qualify the full path

Outcome: every public parameter usage has an implemented consumer and the old
binding architecture has no production or test entry point.

- [ ] Restrict `Value` to metadata usages with real constant storage and
  submission support. Reject unsupported loose values during registration.
  Remove unused fields and tests promising unsupported behavior. Preserve
  uniform constants, nested structures and resource traversal.
- [ ] Audit source, tests, generated declarations and active contracts for all
  deletion targets. Remove redundant wrappers, compatibility fixtures and
  duplicate guarantees. Keep negative, relocation and end-to-end tests.
  Update [shader parameters](../Runtime/Rendering/Shaders/ShaderParameters.md),
  [shader cache](../Runtime/Rendering/Shaders/ShaderCache.md),
  [global shaders](../Runtime/Rendering/Shaders/GlobalShaders.md) and
  [material stages](../Runtime/Rendering/Materials/MaterialShaderStages.md).
- [ ] Close the acceptance gates below with evidence and explicitly record
  any outstanding platform work before changing plan status.

## Final acceptance

Follow the [build workflow](../Agents/BuildAndRun.md) and
[test workflow](../Agents/Testing.md#choose-execution). Select affected targets
per stage and reuse valid evidence for unchanged relevant inputs.

- [ ] Cover admission, cache sharing, deterministic content and restoration with
  `ShaderFormatTests`, `RenderShaderBuilderTests`, `RenderShaderCacheTests`,
  `RenderShaderContractTests`, `RenderShaderCookIntegrationTests`,
  `RenderShaderCookedLibraryTests` and `RenderContractTests`. Include cold,
  concurrent shared and warm outputs.
- [ ] Cover material selection, pass lookup and actual resources with
  `MaterialCompilerTests`, `MaterialCookTests`, `RendererSceneContractTests`,
  `RendererSceneTests`, `MaterialSceneTexturesVulkanTests` and
  `MaterialRenderingVulkanTests`. Follow the [material Cook and Game workflow](../Runtime/Rendering/Materials/MaterialSystem.md)
  for paired `MaterialCookGameDrawTests` and `MaterialGamePreparationTests`.
  Compare fixed identities, selected keys, resource sharing and submitted values.
- [ ] Validate Editor all and affected Game consumers across Engine and Sandbox.
  Shared shader, VF and map header changes affect registration and ABI beyond
  isolated tests. Check Game dependency isolation and fresh package startup.
- [ ] Qualify native Metal compilation, remaps, host relocation and Game draw
  on macOS with backend validation enabled and disabled. Windows cannot verify
  native target ABI. Share evidence with the preceding plan only where inputs
  and coverage match.
- [ ] Record tested revisions, presets, selections, fixture provenance,
  observed results and evidence reuse here. Validate changed documentation
  and plan lifecycle metadata. Close only gates supported by evidence.
