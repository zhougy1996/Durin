# Material Shader Stage Selection and Sharing

Summary: Material geometry and Pass usages select an atomic required stage set whose compatible binaries share independently through ShaderBuild.
Modules: Engine, RenderCore, Renderer, RHI, ShaderBuild

Last reviewed: 2026-12-28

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

`FGlobalShaderType`, `FMaterialShaderType` and `FMeshMaterialShaderType` derive
directly from `FShaderType`. Material descriptors share a compilation policy.
Post-process shaders use Material. Both frequencies of mesh passes use
MeshMaterial, including opaque shadow fragments. Material descriptions own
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

`FMaterialShaderSelectionContext` supplies the target, quality, feature
level and editor-pass policy. Static properties and domain are explicit
inputs. Authored layout selection and cooked admission apply the same
permutation rules. The layout cache keys this context with domain and
canonical properties. Cooked validation reads the context from the map
target and compilation output. Default surface completeness checks the
pass policy of the admitted output, including during Editor cooked replay. Entry identity uses
`MaterialPassContractVersion` independently of compiler build versions.

`FShaderPermutationParameters` carries target, permutation ID and optional VF.
`FMaterialShaderPermutationParameters` adds detached domain, static material
properties, quality, feature level and editor policy. Type and VF policies see
these captured facts. Editor builds also register environment callbacks
to supply effective macros for request identity and compilation. The vertex
factory owns geometry-specific macros, including the spline mesh define.
RenderCore applies the parameter schema and stage spaces once the type's
callback has run. Game retains eligibility and binding registration.
Callbacks preserve the registered target, entry and frequency.

The material map owns its ID, canonical static properties and uniform layout.
`FMaterialCompilationOutput::Entries` orders variants by shader type, entry
point, target, permutation, frequency, pass version and output layout.
Each compiled product occupies its corresponding slot. Vertex requests also
identify the factory. The runtime lookup uses a registered type and permutation
in the selected partition. Equal entry names cannot substitute for type or
factory selection. Local and Spline use
`FStaticMeshVertexShader` and `FSplineMeshVertexShader` across all passes; GBuffer
has no duplicate vertex types. Opaque and masked shadow fragments use their
respective registered types with the canonical `ShadowFragmentMain` entry.
PostProcess uses the registered `FPostProcessMaterialShader`.

Engine owns the Local and Spline type objects behind
`FStaticMeshBatchBinding::StaticType()` and `FSplineMeshBatchBinding::StaticType()`.
Each geometry extension supplies a stable, uniquely named `FVertexFactoryType`.
Its binding, component precache data and vertex shader descriptor all reference
that same object. The type must outlive its shaders. During module initialization
the mesh material vertex shader with base permutation zero links itself to
the factory. Each mesh pass selects its fragment shader. Static commands,
dynamic draws and PSO collection require overlapping vertex and fragment
`PassUsage` masks from the registered descriptors. Material compilation
also applies the authored usage mask when constructing shader-map partitions.
Other permutations remain accessible through typed shader-map queries.
The compiler and cooked variants use the factory name for persistent identity.

Opaque mask thresholds canonicalize before key comparison.
HitProxy detects live-time dependencies from the coverage and selected vertex
entry contexts so the viewport can bypass reuse.
Pixel products remain shared
across factories.
All declared passes share the selected geometry entries. The compiler excludes
HitProxy when `FMaterialCompilerEnvironment::bIncludeEditorPasses` is false.
PSO collection observes this exclusion through the accepted compilation output.
The default selects six stages with editor passes and five without them.
A Local Forward-only material selects two.

GPU grouping remains an optional renderer optimization. Local geometry uses its
same vertex stage with either direct or GPU-selected IDs; GeometryUsage no longer
selects a culling algorithm. New materials default to mask 3. Load/edit and
identity canonicalization strip legacy bit 4. Independent factories register their own material vertex entries.
The built-in geometry bits remain valid before Renderer registration. Registered VF descriptions may
contribute additional usage bits.

## Independent stage products

Each material job contributes one entry to an ordered
[`FShaderCompilerResult`](../Shaders/ShaderCache.md#results-and-diagnostics).
The job group retains individual outputs until the group succeeds. Material
assembly extracts each stage artifact into the corresponding selected variant.
The map does not retain compiler allocation tables.

Engine computes authored map IDs and tracks source dependencies only in
Editor. The compiler identity contributes to the key and is discarded
after production. The admitted map carries the opaque ID, target, layout,
stage identities and code references. Both profiles use the same resident
registry. A cooked lookup reads the installed ID without rebuilding a key
or consulting source freshness. Only Editor maps can carry source dependency
manifests, live IR counts and compilation timing.

The active translation owns the module and selected entry analysis. Published
maps keep only runtime output, shader products, identities, dependencies and
small statistics. The optional live value count can be absent on a cooked
map. A missing count does not trigger compilation.

The editor requests whole-material Slang with the material and displayed
map ID. On the game thread, inspection checks current status and dependencies,
rebuilds the request for the rendering configuration and compares its ID
with the displayed ID. It captures and translates the current graph only on
a match. Stale or unavailable inputs produce diagnostics and no source. Inspection submits no
shader jobs and does not modify the installed map.

`PrepareMaterialShaderJobs` reads the translation and produces one generated
request per ordered entry. Generation failure or an empty group rejects the
map before submission. No job holds a pointer into the translation.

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
that layout. Finalization takes the selected variants and mesh partitions
directly. Completed maps keep the required variants for completeness checks.
The layout associates each mesh code variant with its eligible factories.
Generated vertex permutations establish factory membership and pass masks.
Independent factories register vertex source, pass masks and permutation
IDs through the same material descriptors as Local and Spline. Shared fragments apply the registered permutation policies
for each candidate. Cooked input validation independently derives expected
variants and roots. Loading rebuilds the same partitions from the validated
variant set and material settings. The source manifest uses a separate
default surface inventory for its target across materials.

During preparation, `AnalyzeMaterialEvaluation` visits each entry's demanded
roots in definition order and records dependencies before their users.
Each entry references the original module. The unpruned union of live values
supplies logical parameter declarations and MIR statistics. Only live uses
contribute domain restrictions and shared interpolator and custom-data slots. Preparation rejects excessive crossings
before shader work.
Forward/GBuffer request applicable surface attributes. Unlit GBuffer evaluates emissive output and masked coverage. Shadow and HitProxy request only masked coverage. Vertex entries evaluate WPO and transport the union
of interpolators needed by selected pixel passes. Pixel analysis stops at explicit
VertexInterpolator boundaries. Each closure records active attribute IDs,
compact resource indices, collection IDs, interpolator semantics, WPO/mask flags
and material evaluation context. Logical scene inputs remain empty for Surface.
The whole-module layout and context are conservative; they do not replace these
per-entry requirements or the pass adapter's own camera/lighting bindings.

After stage validation, Preshader analysis classifies each live value by
its operands and operation. A parameter-dependent expression becomes a
uniform output when a demanded root or GPU operation consumes it. Literal
operands used on both sides remain available to both. Unsupported operations,
texture samples and world collection reads stay in the shader. An eligible
child of a GPU operation can still be a uniform output.

Translation packs outputs across all selected entries, widest first
in stable dependency order within each width. Stage and inspection sources
select the same lanes as the CPU program. Contiguous views can alias a
value. Permutations require explicit operations. Internal CPU operations
leave the shader evaluation order. The compiler counts reads through
aliases and releases temporary ranges after their last use. It reserves
all loads and constants before allocating instruction results and never
reclaims an output. The map stores the resulting program and physical
layout together in one immutable uniform expression set. Entry contracts
retain resource indices without duplicating numeric input identities.
The translation-only mapping and admission tables are discarded. Scratch
contributes a slot count to the program. Its contents never enter a stage
key, cooked record or retained snapshot.

A change from add to multiply can change the CPU program while preserving
the packed shader reads. The new ShaderMap owns that program. For unchanged
source, bindings and compiler inputs, ShaderBuild can reuse each stage from
memory or derived data. A dynamic edit touches only the instance inputs.
CPU reuse requires both the evaluated ShaderMap and its exact uniform
program. Identical stage products or matching layout identities alone
cannot authorize it. The published layout determines whether the
logical uniform buffer can survive a map replacement.
See [Preshader evaluation](MaterialSystem.md#preshader-evaluation).

Stage generation reads values from the captured module through the linked
plan. Source reloads that miss the registered map cache translate again
and generate ordinary requests for every selected variant. ShaderBuild resolves
each effective request through its memory cache, in-flight work or DDC.
Only a miss or forced build requires local compilation. Finalization checks
reflection and installs bindings. Job inspection and compilation use
the same stage projection. Only explicit source inspection emits the whole
material on demand. The returned source belongs to the caller. Cooked admission derives expected entry and root
identities from descriptors and validates the stored contract and reflection.
Shadow and HitProxy entries only acquire bindings from their own expressions.
Both vertex and pixel stages name temporary values in local dependency order.
Changing another entry's local numbering leaves their source intact. The shared
uniform layout and varying slots can invalidate all affected requests. Selected coverage-only programs also
remove unrelated parameters from their whole-module layout.

Each generated Slang source, including its generated declarations and include
directives, may contain up to 1 MiB. One byte over clears the source and fails
request construction before job submission or publication. This limit is
independent of the text in the [input module](MaterialExpressionBuilding.md).

Stage virtual paths derive from evaluation source content independently of the
whole-material identity. ShaderBuild additionally keys entry/frequency, effective
macros, static uniform bindings, target, compiler environment and immutable module dependencies. Vertex
requests use neutral pixel macros plus the selected type/VF environment.

ShaderBuild's existing bounded memory cache (128 outputs / 256 MiB) and DDC own
stage retention. Immutable `FSharedByteBuffer` allocations share across accepted
programs. Whole-map joining by authored ID and its existing retention bounds
remain in place. The program compiling manager submits at most two selected stages
concurrently through a reentrancy-safe dispatch loop, tracks each request in a
plain compile record for cancellation/priority/draining, and never
blocks a material worker on ShaderBuild I/O. The built-in default selects six requests; registered extensions may add
requests within the selected entry limit. Each generated material request
allows up to 8 MiB of output. The registry independently excludes maps with
an estimated retained size above 8 MiB from resident caching.

The manager keeps results in submission order even when callbacks arrive
out of order. Failure stops new submissions and drains accepted requests.
Cancellation also drains accepted requests. Assembly rejects missing or
extra products and verifies the variant, target, entry point, frequency,
schema and reflected bindings in each slot. Cooked admission checks the
stored required variants against a fresh selection before validating the
same output contract.

On a generated material stage miss, ShaderBuild can supply serialized Slang
imports to a fresh compiler session. Its process-local FIFO retains up to 128
modules and 32 MiB of IR. Each stage compiles its own generated root and entry.
Reuse requires the same compiler environment, target, ordered search roots,
captured file paths and contents, and effective macros. Parameter signatures
participate in stage compilation keys only. Imported IR reuse includes every
source macro and requires no source scan for identity-only defines.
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
numbers or ordinal pass masks. The material builds dynamic schema fields directly
from the render layout and collection layouts. Material bindings use physical slot
indices and collection bindings use GUIDs. Registered Shader and VF metadata compose
with that dynamic schema before compilation. Extensions add owner metadata and source declarations
without changing a global resource enum or material selection switch.

ShaderBuild reflects compiler allocation, resource dimensions and top-level
constant member offsets/sizes. ShaderBuild owns the named graphics root-layout
exception: default-space graphics descriptors occupy set 0 for vertex products
and set 1 for fragment products, keeping independently optimized stages disjoint.
It rewrites SPIR-V and reflection together, rejects collisions and preserves
explicit nonzero spaces. Resources within each stage retain compiler allocation.
Render layout version 7 describes the uniform byte count and ordered texture
dimensions. Admission checks the reserved header and output members against
compiler reflection. Texture and sampler providers use physical resource
indices. Parameter names belong to the uniform expression set.

After reflection validation, each immutable entry publishes canonical logical
`FMaterialShaderBinding` names, qualified identities, owner/provider references,
runtime kind and lifetime scope together with the compiler's actual set, binding,
resource kind, dimension, array size and constant-buffer size. Translation carries no accepted
bindings. Final assembly requires the exact optimized binding
sequence to match reflection, with no unknown, duplicate, mistyped, wrong-array or
out-of-scope resource. Material/collection reads must belong to the analyzed entry
closure. Conservative analysis can exceed optimized reads; mandatory HitProxy and
PostProcess alpha/input resources must remain present. Semantic matching uses names
and types. Binding schema version 9
travels with compilation output and incompatible versions reject before publication.
Each entry retains a semantic schema identity and a product-bound allocation
identity covering Shader/VF/target/permutation, code, locations and constant layout.
The material compiler environment hashes registered Shader/VF parameter-owner
schemas so metadata edits invalidate translated products. Generated stage requests
also include their exact composed schema identity. Parameter metadata does not
introduce separate per-type backend macro variants.

Compilation and Cooked loading validate each stage against its complete
schema before constructing shader instances. Compilation reuses the same
schema for request generation and admission. Cooked loading reconstructs it
from the current declarations and checks the serialized bindings and identity.
The shader map owns a compact draw layout per compiled stage. Factory-specific
draw parameters use the compiler locations for that stage. Shared fragments
reuse the layout across eligible factories. The graph supplies scene textures
separately. Runtime lookup uses the registered type, permutation and factory.
The selected shader indexes its own resource code directly.
content. Finalization works without a device.

Pass selection retains the typed shaders and one owning map. The first
RHI lookup uses the shader's resource index. The resource publishes one
pointer per index. Authored and Cooked maps share the device's live shader
for the same validated compiled stage. Pipeline state holds its own shader
references through command recording and submission.

A pass retains the selected content. Backends prepare bindings from the
selected stages at native PSO creation. Renderer uses the accepted physical locations.
Renderer resolves static uniform membership from RDG metadata at shader
registration. Engine composes the registered fields with the generated
material declarations in a private material schema. Generated compile requests carry the static slots
and resource indices by shader name. ShaderBuild annotates reflected members
before publishing the stage identity. Material assembly validates these
annotations without modifying the published reflection. Each
`FMaterialCompiledShader` pairs its variant with a published stage. Map dependencies
remain available for reload tracking. Cooked map schema 16
stores those annotations, numeric and texture declarations, the Preshader
program, resource slots and collection layouts. The program header bounds
output slot, load, constant, instruction and scratch counts and the total record bytes
before allocation. Compile and Cook admission enforce the same operand
types, initialized reads, lane selection, output coverage and storage limits.
Shader instances use their owning map to access stage data. Their
material layouts retain direct material resources and fullscreen view constants.
Mesh view constants and the editor HitProxy uniform use static slots.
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
`FMaterialShaderMap::TryGetShaders`. The selection retains one map and
its typed stage references. A mesh query requires a factory even when
selecting only a fragment. A non-mesh query uses the root content. A mesh
query selects one factory partition before looking up any stage.
Every lookup in that partition uses the registered type and permutation.
Both index lookup and stage selection check the resident shader's resource
slot against the entry and compiled code, including bounds, variant, frequency
and entry point. A mismatch returns false and clears the entire selection.
A shared fragment has a separate instance in each eligible partition.
These instances use the same resource
index for their bytecode and lazy RHI shader. Cook and compilation operate on
code variants, so adding a reference to existing code adds no compile job.
Selection neither merges reflection nor creates device shaders. A successful
query establishes stage availability. Cross-stage incompatibility can still
reject pipeline preparation.

The render thread publishes dirty uniform caches before mesh workers run.
Workers start at the batch's material proxy and call the concrete pass's
`TryAddMeshBatch`. An irrelevant material, unsupported factory or deliberately
omitted editor pass ends the attempt without producing a command. A missing
permutation may retry the default material once. The selected material
supplies both the shader map and the uniform ranges. A failure to bind a
collection or build a command does not trigger another shader lookup.

PSO collection shares the pass's eligibility and shader query rules.
Ordinary collectors skip absent permutations. Shadow depth can substitute
the default for opaque non-water casters without vertex displacement in
both paths, retaining the requested material's raster settings.

`FMaterial::TryGetShaders` queries the current installation. The shader map
resolves types and permutations in the requested vertex factory partition.
`FMaterialShaders` retains the selected content. `SetupBoundShaderState`
stores the declaration, shader map resource and stage indices.

`BuildMeshDrawCommands` prepares parameters and reuses one minimal pipeline
ID across the selected elements of a batch. Recording resolves device shaders
from the resource when it needs a full graphics initializer. The command list
provides the active targets. `AddGraphicsPipelineStateInitializer` resolves
the same stages immediately for precaching and supplies the pass targets.
If device shader creation fails, recording rejects the draw or collection
skips the initializer. Neither path changes the material selection.

Count logical instances across the root and all eligible factory partitions.
Count compiled variants by resource slot and distinct binaries by code hash.
A cache hit can supply a slot without a compiler invocation. For memory
accounting, `FMaterialShaderMap::GetRetainedBytes()` charges each map for
its compiled code capacity and estimated metadata. Two maps can charge
the same backing storage. This estimate excludes separate typed content
allocations and device memory. Measure sharing by storage identity.

The accepted program supplies the opaque or masked shadow fragment selected
by the pass. The same partition must supply its vertex stage. A missing
partition or permutation fails immediately and clears the selection. Publication checks
the type, permutation and resource index. Draws use the finalized slot.
Select the default surface as a whole for missing publications. Shadow
depth may reuse the default for solid geometry without material displacement while retaining the
selected vertex factory and original raster state. Masked, displaced, sky
and water draws retain their own shadow material.

Drawing supplies installed properties and maps to this policy and switches
proxies only after selection. PSO collection supplies accepted game-thread
properties and maps. It queries the existing default resource for the requested
feature level, quality and backend without creating a configuration. Without a
matching default, the requested material must supply its own pass shaders.

Cook stores material map metadata in the package and shares each binary by
code hash across the library. Count the library once per Cook output.
Measure package program records by logical bulk length, including zero for
inherited records without a stored program. Cooked publication transfers
stage metadata to the shared map resource and discards the temporary stage
records. Completeness follows the finalized slots and required variants.
The runtime program inventory excludes material shader types. Library
schema 18 requires rebuilding cooked packages together.
Reload replaces the publication as a unit. Retained selections keep their
original map content alive through draw recording.

Mesh draw and PSO precache preparation resolve the same vertex and fragment
pair before creating RHI shaders. Post processing pairs each effect or copy
fragment with the actual full-screen vertex shader. They use the
[RHI binding layout contract](../RHI/RHIPublicAPIStability.md#resource-header-dependencies).
The minimal pipeline identifies the stages by resource and index. The RHI
pipeline key identifies the compiled stages. Reload publishes new stages while
existing commands can finish with their original owners.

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
