# Material Shader Stage Selection and Sharing

Summary: Material geometry and Pass usages select an atomic required stage set whose compatible binaries share independently through ShaderBuild.
Modules: Engine, RenderCore, Renderer, RHI, ShaderBuild

Last reviewed: 2026-12-16

## Declared usages

`FMaterialStaticProperties::GeometryUsage` and `PassUsage` are serialized base
material declarations, inherited by material instances. They participate in
shader identity and ordinary material edit invalidation. Defaults preserve all
existing editor uses. Instance property overrides do not replace these masks.
Set them through `DMaterial::SetStaticProperties`; invalid or empty masks are
rejected transactionally.

| Geometry bit | Generated vertex entry | Availability |
| --- | --- | --- |
| 1 | `VertexMain` | Local direct and indirect draws |
| 2 | `SplineVertexMain` | Spline direct draws |
| 4 | Reserved legacy usage | Normalized away; no generated stage |

| Pass bit | Generated fragment entry |
| --- | --- |
| 1 | `FragmentMain` |
| 2 | `GeometryFragmentMain` |
| 4 | `ShadowFragmentMain` |
| 8 | `HitProxyFragmentMain` |
| 16 | `SingleLayerWaterFragmentMain`, `SingleLayerWaterDepthFragmentMain` |

Single Layer Water color usage selects the water entry and retains the Forward
entry for diagnostics. Its GBuffer usage canonicalizes away. The water entry
evaluates Opacity, masked coverage when present, and the dedicated water
output roots. The ordinary Forward view does not demand those optical roots.

Registered `FMaterialShaderType` / `FMeshMaterialShaderType` descriptions own
Shader type/source-entry pairs, frequency, domain, geometry/pass eligibility,
blend applicability, permutation ID and editor selection. The type constructor
supplies its actual registered name, source entry and frequency; no separate
material entry table or alias registry participates. `SelectMaterialShaderEntries`
returns selected variants in deterministic order. Each variant identifies its registered
Shader type, local permutation ID, and vertex factory when the entry requires one.
A type may declare additional local permutation IDs. Type and factory policies
evaluate each ID independently. Selection, stage compilation, reuse, map
completeness and runtime lookup preserve that identity within the map. Semantic entry roles
remain only for attribute/resource analysis.

`FShaderPermutationParameters` carries target, permutation ID and optional VF.
`FMaterialShaderPermutationParameters` adds detached domain, static material
properties, quality, feature level and editor policy. Type and VF policies see
these captured facts; workers do not query authored objects. Their environment
callbacks contribute effective macros to both request identity and compilation.
Callbacks preserve the registered target, entry and frequency.

`FMaterialCompilationOutput::Entries` stores full RenderCore Shader keys sorted
by full key. Compiled products occupy the corresponding canonical slots; typed
runtime lookup resolves the exact contract before selecting its code slot.
Different types/VFs may use the same entry spelling without substituting each
other's product. Keys include material identity/layout, actual Shader type, entry,
target, frequency, permutation, pass version and output layout. Vertex requests
also carry the registered VF mesh key. Renderer composition adds its mesh-pass
key without rewriting the compiled type or VF identity. Local and Spline use
`FStaticMeshVertexShader` and `FSplineMeshVertexShader` across all passes; GBuffer
has no duplicate vertex types. Opaque and masked shadow fragments use their
respective registered types with the canonical `ShadowFragmentMain` entry.
PostProcess uses the registered `FPostProcessMaterialShader`. Fixed custom
vertex implementations exclude generated vertex contracts even when source
entry names collide. Opaque mask thresholds canonicalize before key comparison.
HitProxy live-time cache invalidation consumes the coverage and selected vertex
entry contexts rather than unrelated whole-module surface requirements.
Pixel products remain shared
across factories.
All declared passes share the selected geometry entries. The compiler excludes
HitProxy when `FMaterialCompilerEnvironment::bIncludeEditorPasses` is false.
The default selects six stages with editor passes and five without them.
A Local Forward-only material selects two.

GPU grouping remains an optional renderer optimization. Local geometry uses its
same vertex stage with either direct or GPU-selected IDs; GeometryUsage no longer
selects a culling algorithm. New materials default to mask 3. Load/edit and
identity canonicalization strip legacy bit 4. Fixed custom vertex
factories keep independent fixed Shader contracts; the built-in geometry bits
remain valid before Renderer registration. Registered VF descriptions may
contribute additional usage bits.

## Independent stage products

Detached translation retains generated evaluation source for diagnostics.
`Material/SurfacePasses.slang` owns fragment entry bodies, GBuffer packing and
lighting execution; `Material/SurfacePassResources.slang` owns pass resource
declarations. RenderCore's `FVertexFactoryShaderDescription` owns geometry module
imports, material entry includes and generic policy/environment callbacks. Local
and Spline entry bodies live under `VertexFactory/`; their shared geometry
adapter calls typed material evaluation. Spline's macro belongs to its VF.
The expression generator consumes the selected VF description without choosing
Local/Spline implementations itself. Module/include names are relative to the
Engine shader mount. Registered roots outside the base compiler environment
closure receive separate fingerprints and join its verified immutable source
capture; missing or changed roots reject before compilation. The import closure
remains conservative and reads no uncaptured filesystem fallback. Registered
VF sources need not reside in the built-in VertexFactory directory. The Engine
mount prefix bounds imports; the verified capture determines the available files.

Before graph capture, `FMaterialShaderMapLayout` resolves the ordered variants,
registered descriptors, factories, macros, source roots and attribute and custom
output roots. The compiler binds current source fingerprints before sharing the
immutable layout. Capture, identity, stage projection and finalization consume
that layout. Completed maps keep the required variants for completeness checks.
Cooked input validation independently derives expected variants and roots.
The source manifest uses a separate default inventory across materials.

After normalization, `LinkMaterialEvaluation` uses
those roots to produce projected roots, ordered MIR node indices and resource
requirements. It also records the shared interpolator and custom-data slots. Slang emission
uses the linked roots and evaluation order, and compilation output publishes
the entry requirements from the same plan.
Forward/GBuffer request applicable surface attributes. Unlit GBuffer evaluates emissive output and masked coverage. Shadow and HitProxy request only masked coverage. Vertex entries evaluate WPO and transport the union
of interpolators needed by selected pixel passes. Pixel analysis stops at explicit
VertexInterpolator boundaries. Each closure records active attribute/parameter IDs,
compact resource indices, collection IDs, interpolator semantics, WPO/mask flags
and material evaluation context. Logical scene inputs remain empty for Surface.
The whole-module layout and context are conservative; they do not replace these
per-entry requirements or the pass adapter's own camera/lighting bindings.

Stage generation reads values from the normalized module through the linked
plan. Authored maps retain the normalized module, linked evaluation and
translation identities together in immutable `TranslationData`. Compatible
source-only reloads reuse the linked evaluation and the separate source map.
Fresh and reused analysis produce the same semantic output before finalization
checks reflection and installs bindings. Job inspection and compilation use
the same stage projection. Only explicit source inspection emits the whole
material on demand. The returned source belongs to the caller. Cooked admission derives expected entry and root
identities from descriptors and validates the stored contract and reflection.
Shadow/HitProxy
therefore do not gain bindings from unrelated surface expressions. Shared
layout/varying changes and pixel IR symbol numbering can still invalidate a request. Vertex symbols use dense local
indices, preserving reuse across pixel edits. Vertex and pixel requests retain
the shared uniform layout and varying slot allocation; changing either can
invalidate otherwise reusable products. Selected coverage-only programs also
remove unrelated parameters from their whole-module layout.

Stage virtual paths derive from evaluation source content independently of the
whole-material identity. ShaderBuild additionally keys entry/frequency, effective
macros, target, compiler environment and immutable module dependencies. Vertex
requests use neutral pixel macros plus the selected type/VF environment.

ShaderBuild's existing bounded memory cache (128 outputs / 256 MiB) and DDC own
stage retention. Immutable `FSharedByteBuffer` allocations share across accepted
programs. Whole-material semantic joining and its existing retention bounds
remain in place. The program compiling manager submits at most two selected stages
concurrently through a reentrancy-safe dispatch loop, tracks each request in a
plain compile record for cancellation/priority/draining, and never
blocks a material worker on ShaderBuild I/O. The built-in default selects six requests; registered extensions may add
requests within the existing bounded job/output limits. Completed stage metadata and backing capacities charge
the existing aggregate 8 MiB material result cap before retention. Each submitted
request receives the remaining aggregate output allowance; retained outputs plus
the two live reservations total at most 16 MiB. This preserves the active-output
allowance and separate 8 MiB assembly overlap. Results occupy canonical request
slots, so arrival order cannot reorder the program. Failure stops new submissions
and drains accepted requests before assembly; the first failing canonical slot
selects the Shader diagnostic. Cancellation also drains accepted requests.
Inline callbacks update slots without recursively submitting more work.
On a generated material stage miss, ShaderBuild can supply serialized Slang
imports to a fresh compiler session. Its process-local FIFO retains up to 128
modules and 32 MiB of IR. Each stage compiles its own generated root and entry.
Reuse requires the same compiler environment, target, ordered search roots,
captured file paths and contents, and effective macros. Stage-specific parameter
schema salts can share imported IR when the captured sources cannot reference
those salts. The full macro set still participates in the stage key.
A failed or diagnostic-bearing compile with cached imports retries against the
original sealed sources.

The finer granularity trades extra cold session submissions for reuse: a full
cold editor material now has six independent ShaderBuild compilations, where
the former request compiled all entries in one session. Local Forward-only
uses require two. Warm whole-program reuse submits no compiler work; pixel-only
constant edits reuse both compatible vertex products and require at most
four pixel compilations. These are work/artifact counts, not a cold-time or
frame-time speedup claim.

## Logical bindings and runtime projection

Each parameter owner shares its declaration list between Slang and registered
C++ parameter metadata: View, Primitive, Surface, GPUScene, Spline, HitProxy and
SceneTextures. Members describe names, shader types, resource/runtime kinds,
required/optional policy and Draw/Pass lifetime scope. They contain no descriptor
numbers or ordinal pass masks. Material resources and collections use
`FShaderParametersMetadataBuilder`; their qualified identities contain parameter
or collection GUIDs. Registered Shader and VF metadata compose with that dynamic
schema before compilation. Extensions add owner metadata and source declarations
without changing a global resource enum or material selection switch.

ShaderBuild reflects compiler allocation, resource dimensions and top-level
constant member offsets/sizes. ShaderFormat owns the named graphics root-layout
exception: default-space graphics descriptors occupy set 0 for vertex products
and set 1 for fragment products, keeping independently optimized stages disjoint.
It rewrites SPIR-V and reflection together, rejects collisions and preserves
explicit nonzero spaces. Resources within each stage retain compiler allocation.
Uniform payload packing remains version 5; admission checks its expected members
against compiler constant layout.

After reflection validation, each immutable entry publishes canonical logical
`FMaterialShaderBinding` names, qualified identities, owner/provider references,
runtime kind and lifetime scope together with the compiler's actual set, binding,
resource kind, dimension, array size and constant-buffer size. Translation carries no accepted
bindings. Final assembly requires the exact optimized binding
sequence to match reflection, with no unknown, duplicate, mistyped, wrong-array or
out-of-scope resource. Material/collection reads must belong to the analyzed entry
closure. Conservative analysis can exceed optimized reads; mandatory HitProxy and
PostProcess alpha/input resources must remain present. Semantic matching uses names
and types. Binding schema version 3
travels with compilation output and incompatible versions reject before publication.
Each entry retains a semantic schema identity and a product-bound allocation
identity covering Shader/VF/target/permutation, code, locations and constant layout.
The material compiler environment hashes registered Shader/VF parameter-owner
schemas so metadata edits invalidate translated products. Generated stage requests
also include their exact composed schema identity. Parameter metadata does not
introduce separate per-type backend macro variants.

Compilation and cooked loading call `FMaterialShaderMap::FinalizeContent`
before publication. Each admitted stage owns a typed shader with accepted
bindings. A lookup uses the registered type, permutation and applicable
vertex factory. The selected shader indexes its own resource code directly.
Multiple passes can share one vertex shader. Resident hits reuse the same
content. Finalization works without a device.

Pass selection retains the typed shaders and their owning maps. The first
RHI lookup uses the shader's resource index. Concurrent readers can create
candidates independently. The resource publishes one pointer per index
and releases unused candidates through RHI deferred deletion. Cooked maps
also share a stage by shader identity across materials. Pipeline state holds
its own shader references through command recording and submission.

A pass retains the selected content and merges the reflected layout of
only its selected stages, including any fixed stages. Other permutations
do not contribute bindings. Renderer uses the accepted physical locations.
Surface providers resolve compiled C++ member offsets using generic typed binding.
Uniform-kind policy comes from owner metadata.
PostProcess consumes the accepted description directly for material and scene
bindings. Mesh pass/material lifetime filtering follows provider semantics rather
than descriptor set numbers; instance-selection replacement retains its accepted
location instead of assuming set 0/binding 31. RDG continues to own declared scene reads, texture views and resource
lifetimes; physical binding metadata does not manufacture graph dependencies.
Failure rejects the complete candidate and preserves existing published content.

## Atomic admission

The compilation output records typed entry selections and requirements.
Admission checks the canonical full-key sequence, exact supported
selection, target, pass/output ABI, factory and layout identity. Binary stages
are paired with contracts in canonical full-key order and checked for entry and
frequency agreement. Missing,
extra, duplicate or mistyped entries reject the candidate. Reflection validates
the closed pass allowlist and requires material resource/collection bindings to
belong to that entry's analyzed closure. Optimization may remove conservative
requirements; it may not introduce unrelated bindings. No partial set publishes.

Mesh draw commands, PSO collection, hit proxies and post processing use
`FMaterialShaderMap::TryGetShaders`. The selection retains the contributing
maps and typed stage references. A missing generated permutation fails lookup.
Selection neither merges reflection nor creates device shaders. A successful
query establishes stage availability. Cross-stage incompatibility can still
reject pipeline preparation.
The accepted program supplies the opaque or masked shadow fragment selected
by the pass. Independent factories can select a fixed vertex stage.
Built-in draws without an accepted program use fixed stages for both
frequencies. The Game library must include `Surface.Forward`,
`Surface.GBuffer` and `Surface.OpaqueShadow`. Rebuild older libraries
when the registered request inventory changes.

Each fixed resource owns its shader job and publishes the typed shader
after binding validation. Cooked requests use the same publication step
with library bytecode. Shader reload or explicit retry retires these
resources and cancels outstanding jobs. Existing selections keep their
maps through use. Failure diagnostics persist until invalidation. Global
shader shutdown retires fixed material stages before module unload.

Mesh draw and PSO precache preparation resolve the same vertex and fragment
pair before creating RHI shaders. Post processing pairs each effect or copy
fragment with the actual full-screen vertex shader. They use the
[RHI binding layout contract](../RHI/RHIPublicAPIStability.md#resource-header-dependencies).
The minimal mesh pipeline retains the shared descriptor and compares
layouts by value when references differ. The complete initializer includes
the descriptor value in its PSO identity. Reload publishes new stages while
existing commands can finish with their original owners and descriptor.

Compatible dynamic instances share the accepted shader map and allocation
records; numeric updates replace parameter payloads without compiling another
program. Optimized stages may retain no bindings when their entire parameter
closure is unused; required-resource validation follows the accepted per-entry
contract rather than a blanket nonempty-binding rule.

ShaderBuild owns persistent stage caching. Material translation runs in memory.
For the current Material Cook support boundary, see the
[compile lifecycle](MaterialSystem.md#compile-lifecycle).

The design follows UE's separation of material shaders, mesh material shaders
and Vertex Factory permutations, and its sparse compilation selection described
in [Shader Development](https://dev.epicgames.com/documentation/en-us/unreal-engine/shader-development-in-unreal-engine)
and [FMeshMaterialShaderType](https://dev.epicgames.com/documentation/en-us/unreal-engine/API/Runtime/Engine/FMeshMaterialShaderType).
Durin uses registered Shader/VF descriptions, bounded authored usage declarations
and sparse typed requests. Full UE permutation domains remain outside this contract.

### UE 5.8 alignment and Slang differences

Durin follows UE's separation of the material resource, shader map layout,
MIR analysis and target translation. A resource resolves its base through a
weak owner so that editor reparenting and garbage collection do not leave a
stale base pointer. Owner-side traversal detaches graph values before worker
analysis to keep mutable assets off the compiler threads.

`FMaterialIRToSlangTranslation` projects one linked entry at a time. This
lets a pixel edit reuse compatible vertex binaries and gives ShaderBuild a
bounded job with explicit module dependencies. Slang reflection provides the
physical allocations. Finalization checks those allocations against the
logical parameter schema before publication. Cook retains the target-specific
stage products so Game can load them without authoring data or a compiler.
