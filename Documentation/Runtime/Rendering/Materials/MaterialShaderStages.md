# Material Shader Stage Selection and Sharing

Summary: Material pass and geometry selection, independent stage compilation, and shader availability for drawing and Cook.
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
the domain and pass eligibility. Each variant is keyed by registered shader
type, permutation ID and, for mesh shaders, vertex factory. Multiple keys
can share a compiled stage.

`FMaterialShaderSelectionContext` supplies the target, quality, feature
level and editor-pass policy. Static properties and domain are explicit
inputs. Authored layout selection and cooked admission apply the same
permutation rules. The layout cache keys this context with domain and
canonical properties. Default surface fallback requires coverage of the
default passes for the admitted configuration.

`FShaderPermutationParameters` carries target, permutation ID and optional VF.
`FMaterialShaderPermutationParameters` adds detached domain, static material
properties, quality, feature level and editor policy. Type and VF policies see
these captured facts. Editor builds also register environment callbacks
to supply effective macros for request identity and compilation. The vertex
factory owns geometry-specific macros, including the spline mesh define.
RenderCore applies the parameter schema and stage spaces once the type's
callback has run. Game retains eligibility and binding registration.
Callbacks preserve the registered target, entry and frequency.

The material map owns its identity, uniform layout and runtime semantics,
including logical scene reads and mesh displacement. Draws look up the
selected shader within its factory partition. Local and Spline use
`FStaticMeshVertexShader` and `FSplineMeshVertexShader` across all passes; GBuffer
has no duplicate vertex types. Opaque and masked shadow fragments use their
respective registered types with the canonical `ShadowFragmentMain` entry.
PostProcess uses the registered `FPostProcessMaterialShader`.

Engine owns the Local and Spline type objects behind
`FStaticMeshBatchBinding::StaticType()` and `FSplineMeshBatchBinding::StaticType()`.
Each geometry extension supplies a stable, uniquely named `FVertexFactoryType`.
Renderer registers `FMeshMaterialShaderPass` selections with a factory, a
pass mask, a vertex shader type and a permutation. Pass masks for one factory
must be disjoint. A factory may use different vertex types across passes.
A vertex type may serve multiple factories. The factory owns vertex input,
compilation policy and parameter declarations per frequency. It must outlive
the registrations and instances that reference it.

Each processor supplies its fragment type. Drawing and PSO collection call
`FMaterialShaderTypes::SelectMeshPass` to request both stages in the same
factory partition. Production evaluates both stages against the pass mask,
authored properties, shader and factory policies. Each accepted permutation
contributes its own key. Cook records the stable factory name.

Opaque mask thresholds canonicalize before key comparison.
HitProxy bypasses reuse for a running clock when a selected stage uses
material time. Camera and viewport reads alone do not imply animation.
Each selected type, permutation and vertex factory gets a logical compile
job. ShaderBuild shares equivalent inputs across jobs. RenderCore shares a
resource slot when both the compiler output hash and the physical shader
identity match. A shared pixel product still produces a separate shader
instance for each factory. The built-in default selects ten logical shaders
with editor passes and eight without HitProxy. A Local Forward-only material
selects two.

GPU grouping remains an optional renderer optimization. Local geometry uses its
same vertex stage with either direct or GPU-selected IDs; GeometryUsage no longer
selects a culling algorithm. New materials default to mask 3. Load/edit and
identity canonicalization strip legacy bit 4. Independent factories register their own material vertex entries.
The built-in geometry bits remain valid before Renderer registration. Registered VF descriptions may
contribute additional usage bits.

## Independent stage products

Editor and Cook resolve the shader map ID from the same material inputs,
including the selected layout, target, compiler and source dependencies.
Requests for the same ID share one compilation. The last job queues a single
delivery. Assembly follows logical job order and requires successful
code and bindings for every selected variant. Only the complete map reaches
the resident cache and its consumers.

Cooked runtime validates the installed map and uses its stored ID without
accessing source files or the compiler.

Translation generates one request per selected entry. Entries can share a
compiled stage while keeping their own bindings.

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

One layout drives shader map identity, graph root selection, source generation
and binding checks. Sharing requires equivalent compiler inputs, including
source dependencies. Cooked loading verifies the complete shader inventory
and resource references before publication.

File-backed material functions resolve through the active project's registered
plugin shader roots. Unknown roots fail compilation. Source changes participate
in reload through the registered paths.

Each quality and feature level must satisfy its own factory bindings.
A failure in one configuration leaves other configurations available.
Only reachable expressions contribute domain restrictions, interpolators
and custom-data requirements.
Forward/GBuffer request applicable surface attributes. Unlit GBuffer evaluates emissive output and masked coverage. Shadow and HitProxy request only masked coverage. Vertex entries evaluate WPO and transport the union
of interpolators needed by selected pixel passes. Pixel analysis stops at explicit
VertexInterpolator boundaries. Traversal state ends after source generation.
Each entry binds the resources reflected in its output against the shared
material declarations and its registered shader and factory fields.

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
layout together in one immutable uniform expression set.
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
A cache miss or forced build requires local compilation. Each result is bound
against its declarations before publication. Job inspection and compilation use
the same stage projection. Only explicit source inspection emits the whole
material on demand. The returned source belongs to the caller.
Shadow and HitProxy entries only acquire bindings from their own expressions.
Both vertex and pixel stages name temporary values in local dependency order.
Changing another entry's local numbering leaves their source intact. The shared
uniform layout and varying slots can invalidate all affected requests. Selected coverage-only programs also
remove unrelated parameters from their whole-module layout.

Stage virtual paths derive from evaluation source content independently of the
whole-material identity. ShaderBuild additionally keys entry/frequency, effective
macros, static uniform bindings, target, compiler environment and immutable module dependencies. Vertex
requests use neutral pixel macros plus the selected type/VF environment.

[ShaderBuild](../Shaders/ShaderCache.md#storage-layers-and-ownership) handles
stage reuse independently of the lifetime of a material shader map.

The shader compiling manager owns the private `FMaterialShaderMap` from
admission through finalization. Translation writes the uniform program,
compilation output, target and dependencies directly into that map. The batch
retains immutable layout entries and shared resource declarations. Each job
owns its binding signature, material time flag and compiler result.
Translation errors complete the batch with diagnostics. All logical jobs
are registered before submission.

Material and global jobs share the manager's concurrency budget. A targeted
wait promotes the map's queued stages. RenderCore assigns resource slots as
the game thread processes each output. Each shader is constructed immediately
with a local binding context. Editor shader instances keep portable bindings alongside their
assigned resource indices. Cook walks the finalized domains directly.
Removing the last consumer drops queued stages and prevents publication.
Cook can still wait for submitted work by compilation ID. Editor and Cook
publish only complete maps. Each draw uses one version throughout.

On a generated material stage miss, ShaderBuild can supply serialized Slang
imports to a fresh compiler session. Its process-local FIFO retains up to 128
modules and 32 MiB of IR. Each stage compiles its own generated root and entry.
Reuse requires the same compiler environment, target, ordered search roots,
captured file paths and contents, and effective macros. Parameter signatures
participate in stage compilation keys only. Imported IR reuse includes every
source macro and requires no source scan for identity-only defines.
A failed or diagnostic-bearing compile with cached imports retries against the
original sealed sources.

Warm whole-program reuse submits no compiler work. Pixel-only constant
edits can reuse compatible vertex products. The number of logical jobs
does not predict the number of compiler invocations or device shaders.

## Logical bindings and runtime projection

Each parameter owner shares its declaration list between Slang and registered
C++ parameter metadata: View, Primitive, Surface, GPUScene, Spline, HitProxy and
SceneTextures. Members describe names, shader types, resource/runtime kinds,
required/optional policy and Draw/Pass lifetime scope. They contain no descriptor
numbers or ordinal pass masks.

The uniform expression set and collection layouts define the first group
of portable member ranks. The material uniform comes first, followed by a
texture and sampler pair per physical slot, then collections in layout order.
Render layout version 8 covers the uniform byte count and ordered resource
dimensions. Parameter names and sampler overrides stay with uniform expressions.
Translation generates one transient declaration list for both Slang generation
and binding, including the reserved header and constant member offsets.

Registered shader fields and then factory fields follow the resource ranks.
One compiler map binds all three groups and checks completeness across them.
The content signature combines shader identity, registered parameter and
provider semantics, render layout identity and ordered collection GUIDs and
layout identities. It excludes instance values and target host offsets.

ShaderBuild reflects compiler allocation, resource dimensions and top-level
constant member offsets/sizes. ShaderBuild owns the named graphics root-layout
exception: default-space graphics descriptors occupy set 0 for vertex products
and set 1 for fragment products, keeping independently optimized stages disjoint.
It rewrites SPIR-V and reflection together, rejects collisions and preserves
explicit nonzero spaces. Resources within each stage retain compiler allocation.

Engine supplies the material and collection declarations. RenderCore
resolves portable bindings against the registered shader and vertex
factory fields before publishing the map. Missing required members,
unclaimed locations or incompatible resource types reject the candidate.
Rendering uses the
resolved layouts.

`FMaterialShader` maps live owner slots to indexed material and collection
resources, view constants and scene providers. Optimization may remove
optional reads. Each shader owns its draw layout and material time dependency.
`FMeshMaterialShader` owns the relocated
parameters for its factory and frequency. Post-processing retains the map
and uses the selected layout's scene mask and registered offsets.
The graph supplies current resources at execution.

The material shader map owns the typed shader instances. Its resource
owns the stages and creates device shaders on demand. Several entries
can select the same stage.

Renderer resolves static uniform membership from RDG metadata at shader
registration. Generated compile requests carry the static slots
and resource indices by shader name. ShaderBuild assigns static slots
before publishing the stage identity. Cook and runtime validate binding
locations, uniform layouts and Preshader limits before use. Editor maps
keep their source dependencies for reload. Shader layouts retain direct material
resources and fullscreen view constants.
Mesh view constants and the editor HitProxy uniform use static slots.
PostProcess consumes the accepted description directly for material and scene
bindings. Mesh pass/material lifetime filtering follows provider semantics rather
than descriptor set numbers; instance-selection replacement retains its accepted
location instead of assuming set 0/binding 31. RDG continues to own declared scene reads, texture views and resource
lifetimes; physical binding metadata does not manufacture graph dependencies.

## Atomic admission

Cook stores runtime material semantics, keyed shader bindings and stage
references. Loading checks the keys against the registered pass policy
independently of record order. Missing, duplicate or unsupported variants,
unclaimed stages and incompatible interfaces reject the entire candidate.

Mesh draws, PSO collection, hit proxies and post processing select
shaders by registered type and permutation. Mesh passes also select the
vertex factory partition. Lookup borrows the instances from the current
map. A failed query returns no shaders.

Selection uses the prepared layout without creating device shaders. A successful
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

`BuildMeshDrawCommands` prepares parameters and reuses one minimal pipeline
ID across the selected elements of a batch. Recording resolves device shaders
from the resource when it needs a full graphics initializer. The command list
provides the active targets. `AddGraphicsPipelineStateInitializer` resolves
the same stages immediately for precaching and supplies the pass targets.
If device shader creation fails, recording rejects the draw or collection
skips the initializer. Neither path changes the material selection.

Count logical instances across the root and all eligible factory partitions.
Count shared outputs by resource slot and distinct binaries by code hash.
A cache hit can supply a slot without a compiler invocation.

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

DMSM v24 separates material configuration, compilation output and uniform
data from the logical RenderCore ShaderMap archive using a bounded section
offset. Registered pass permutations supply the keys for direct restore.
The resource hash selects shared stage metadata and RHI slots in the library. Saving the package records the association in the library. Recook existing outputs. Reload replaces the publication as a unit.
Recorded mesh pipelines retain the resource. Post processing retains the map while it uses the layout.

Mesh draw and PSO precache preparation resolve the same vertex and fragment
pair before creating RHI shaders. Post processing pairs each effect or copy
fragment with the actual full-screen vertex shader. They use the
[RHI binding layout contract](../RHI/RHIPublicAPIStability.md#resource-header-dependencies).
The minimal pipeline identifies the stages by resource and index. The RHI
pipeline key identifies the compiled stages. Reload publishes new stages while
existing commands can finish with their original owners.

Compatible dynamic instances share the accepted shader map and allocation
records; numeric updates replace parameter payloads without compiling another
program. Optimized stages may have no live bindings.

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
combined owner declarations before publication. Cook retains the target-specific
stage products so Game can load them without authoring data or a compiler.
