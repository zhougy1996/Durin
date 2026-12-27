# Global Shaders

Summary: Define registration, atomic map publication, typed lookup, reload recovery, and lifecycle for fixed non-Material shaders.

Modules: Engine, RenderCore, Renderer, ShaderFormat

Last reviewed: 2026-12-28

## Category and Ownership

`FGlobalShader` is the fixed, non-Material shader category. Its
`FGlobalShaderType` reuses the ordinary compiler, binding content, parameter
metadata, shader-map resource code, and lazy RHI shader implementation.
Material programs use the sibling `FMaterialShader` category. Mesh passes
select `FMeshMaterialShader` instances by type and permutation within a
single vertex factory partition. Both categories belong to material maps.

Engine owns the process `FGlobalShaderMap` and the Global/Material Shader categories. Renderer does not own private
`FShaderMapBase` instances for global shaders. A shader class declares its
metadata with `DURIN_DECLARE_GLOBAL_SHADER`; exactly one translation unit
defines registration with `DURIN_IMPLEMENT_GLOBAL_SHADER`. Static registration
finishes while the defining module loads. Duplicate names fail immediately,
and hot unload of registered implementations after normal rendering demand is
not supported.

`GetGlobalShaderMap()` is an accessor only. It does not compile, refresh,
retry, or invalidate a section.

Global sets and feature programs are registered by their owning modules:

| Category | Families | Ownership |
| --- | --- | --- |
| Global | EditorGrid, Gizmo, SimpleElement line/sprite, Buffer Visualization overview, SkyBox, PostProcess Copy/FXAA, ContactVisibility compute/fragment, DeferredDirectionalLighting, GTAO raw/filter, VolumetricCloud compute/fragment/temporal/composite, VolumetricCloudShadow compute/fragment | Declared by Renderer and published by Engine |
| Editor-only global | Texture2D preview, TextureCube projection and display | Declared by DurinEd, published by Engine and shared by the thumbnail and interactive preview |
| Material | Post-process material fragments | Engine `FMaterialShaderMap` payloads built from Engine's accepted immutable compiler result |
| Vertex-factory/mesh | Local and Spline forward, GBuffer, shadow and hit-proxy passes | The same exact typed map API using `FMeshMaterialShader` identity |
| Finite Editor-only | Mona ImGui backend programs | Stable feature-program contributions owned by their defining modules; excluded from Game Cook |

Generated Material programs remain generated rather than global. No eligible
fixed Renderer family retains a private-map compatibility path.

## Global Shader Map Publication

Renderer startup prepares the registered global sets eligible for the active profile.
It joins authored compilation or loads cooked outputs, then queues publication before
renderer startup resources. The render thread publishes the complete map only after
every section passes shader-map initialization. Each pass obtains its stages through
`GetGlobalShaderMap().GetShader<T>()`. A `TShaderMapRef<T>` retains the
section that owns the shader, including its parameter bindings and code.
Pass owners retain the references used during submission.

The cook registry supplies each eligible program's exact entry points. A
graphics pipeline uses both stages, so programs sharing a fullscreen vertex
shader can have different bindings. Compute uses its own shader.
EditorGrid, Gizmo and
SimpleElement programs are eligible only in editor profiles. In Authored mode
set construction asks ShaderBuild for a complete output. In Cooked mode the
same typed construction consumes ordered bound content from the qualified
`DSLB` library. Material package entries use the same portable binding codec.
Both paths resolve registered target offsets before publication
and create RHI shaders on demand.

Registered direct, prepared and Cook requests apply the same
[parameter allocation policy](ShaderParameters.md#registered-parameter-layouts).
The Editor adapter projects each compiler result into ordered `FShaderCode`
stages. Both domains bind registered fields using the named allocations,
shapes and constant layouts from each stage's reflection. Shared parameter owners
share names and types, not descriptor coordinates. Editor-only finite programs
remain excluded from Game inventory; cooked initialization performs the same
admission and layout construction without source compilation.

Compiled stages retain immutable code and opaque, versioned target metadata.
ShaderFormat validates physical descriptors and owns the Metal metadata
codec. ShaderBuild assigns stage spaces during compilation. RenderCore
allocates no native slots.
DSHD v16, shared compiler output v17, and DSLB v20 preserve those bytes.
Cook binds each registered type against its immutable compiler output.
Game loads the ordered binding content and resolves target offsets before
publishing the set. Device bytecode remains independently addressable.
ShaderFormat publishes complete identity for the final compiler output and
verifies it when external data is read. The identity covers target
settings, format version, stage/group size, binary entry point, code digest,
physical descriptors, static uniform assignments, shape, constant layout
digests and platform metadata. `FShaderCode::GetCodeHash()` remains the separately
checked code-only hash. Obsolete cache values miss; incompatible cooked libraries
require recooking. Material cooked payload/family schema v28 uses the same opaque
metadata and shader validation rather than serializing Metal fields itself.
In both Authored and Cooked domains the integration stage identifies the
renderer BRDF LUT. Sky generations track filtering and SH projection separately.
Backends prepare descriptor sets or native binding operations from compiled
stages at pipeline creation. Identity-only
cache and serialization paths do not construct code owners or layouts.

## Publication and Failure Recovery

Shader reload prepares a replacement for the published map. Render-frame processing
installs it once all sections succeed. Pending, failed, and canceled replacements
leave the published sections available to typed lookups. Passes supply their RHI
shaders and render state to the graphics or compute PSO cache.
An unchanged initializer reuses its pipeline across frames and map publications.
Compilation errors are reported once by the producer with the program name
and compiler diagnostic.

## Lifecycle

The Editor target supplies ShaderBuild. Launch loads it for authored work.
Editor Engine reaches it through RenderCore's module interface and registers
the shader compiler with the asset compiling manager. Job submission,
prepared source maps and source reload exist only in Editor. Game resolves
registered sets through the cooked library and publishes them through the
same render-thread map. An Editor process can also select cooked data when
ShaderBuild is unloaded. The frozen runtime request inventory survives
shader data shutdown. A different target or profile requires a fresh
process. In Game the registration still supplies permutation eligibility
while the compilation environment callback is absent.

`FShaderCompilingManager::PrepareJobs` creates an existing job-group control without
starting compilation or invoking its completion. `SubmitJobs` returns `void` and
is the sole entry that starts the prepared group. ShaderBuild starts its existing
subscriber immediately through the private backend compile entry points; it has no
separate prepared/submitted phase. Handles only cancel, prioritize, query and wait.
Submitted controls remain waitable through completion. Canceling an unsubmitted
group completes it locally without registering it or consulting ShaderBuild.
Repeated submission, including after cancellation, does not start duplicate work.

Fixed aggregate Shader admission thresholds no longer reject requests. Existing
execution windows and Task scheduling control execution; single-request source and output limits remain
validated. Failed dispatch and invalid inputs arrive through `FShaderCompilerResult`.
Submission after shutdown or owner retirement completes as canceled. Callbacks run
outside state locks, may run synchronously during submission or cancellation, and
finish once. Waits from callbacks return `WouldBlock`. ShaderBuild retains source,
cache and compiler ownership without depending on Engine.

`FShaderMapPreparation` can prepare exact registered programs before a thumbnail
submission. Engine submits it through `FShaderCompilingManager`, sharing
in-flight and completed CPU outputs per target, type set, macros, and accepted
Shader generation. Reload and manual retry retire earlier preparations. Forced
reload forces replacement compilation. Failed requests remain terminal until
invalidation. Preparation does not construct typed maps or RHI objects on workers.
During thumbnail capture, `FPreparedShaderMapScope` restricts lookups to
existing preparations and forbids synchronous compilation. Thumbnail passes
read global shaders directly from the published map. Missing prepared output
returns `Pending` and the thumbnail owner can retry after preparation.
Material passes read the
[accepted game-thread map for PSO collection and the installed map for drawing](../Materials/MaterialShaderStages.md#atomic-admission).

Global map lookup and publication occur on the rendering thread after
Engine initialization. A retained section allows workers to resolve its
RHI shaders concurrently. Shutdown drains those users before releasing
the published sections. One process owns one RHI lifetime.
Renderer owns command admission but passes values
and callbacks explicitly; RenderCore has no dependency on Renderer and no
pointer to `FRendererResourceCoordinator`.

Shutdown closes Renderer admission, releases consumer pipelines and typed
refs, clears the global map, and only then permits RHI
and module teardown. RHI also broadcasts a pre-shutdown resource-release event;
Engine registers and removes its callback with module startup/shutdown so
standalone RHI lifecycle users cannot carry shader modules across device exit.
The supported module contract is static registration for
the module lifetime; future plugin hot unload requires a separate retirement
protocol before callable factories can be removed safely.

## Related Documentation

- [Shader Cache](ShaderCache.md)
- [Renderer Resource Recovery](../Pipeline/RendererResourceRecovery.md)
- [Viewport Rendering](../Pipeline/ViewportRendering.md)
- [Code Modules](../../../Workspace/CodeModules.md)
