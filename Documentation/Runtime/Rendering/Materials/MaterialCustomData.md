# Primitive and Instance Material Data

Summary: Runtime numeric channels vary shared materials per primitive and stable StaticMesh instance without publishing new material owners.
Modules: Engine, RenderCore, Renderer, MaterialEditor

Last reviewed: 2026-12-20

## Numeric contract

`FPrimitiveCustomData` contains 32 finite float channels, initially zero.
`DPrimitiveComponent::SetCustomPrimitiveData(First, Values)` writes a checked
contiguous range. Empty ranges, out-of-range indices and nonfinite values reject
the entire update. Signed zero is canonicalized. Unchanged updates publish no
new state. These APIs belong to the game thread.

Scene initializes the proxy from the component's private data. Direct scene
updates validate the full array before queuing a copy. The render thread
assigns that copy to the live proxy and updates the uniform and GPUScene data.

`DMaterialExpressionPrimitiveCustomData` and
`DMaterialExpressionInstanceCustomData` expose `DataIndex` and `ResultType`.
Float, Float2, Float3 and Float4 reads consume consecutive channels; the complete
range must fit within 0-31, including reads that cross a four-component slot.
Unsupported types and indices fail graph/MIR validation. Both reads are legal
in vertex and pixel evaluation. Instance data has independent zero defaults;
it does not fall back to primitive data.

Runtime values live outside material parameter declarations, render proxies and
shader identities. Changing a node's index or type changes material code;
changing an object's values does not compile or publish a material. The node
types use the reflected graph catalog and authored package persistence.
ISM channel values persist with the authored rows described below. Render
packets and tracking state are transient.

## Stable StaticMesh instances

`DInstancedStaticMeshComponent::SetRenderInstances` accepts at most
4096 `FStaticMeshRenderInstance` records. Each record has a unique nonzero uint32
`Id`, an invertible finite affine `LocalToPrimitive` transform, and 32 custom
float channels. Invalid records reject the whole snapshot. The instance
transform composes after the component transform in local-to-world evaluation.

The component owns the authored rows in reflected `PerInstanceData`. Each row
stores four matrix columns and a custom float vector with omitted trailing
zeros. Load and transaction restore validate rows and rebuild the ID lookup.
Failed validation preserves the previous rows and lookup. `ExportRenderInstances()`
returns an independent vector in authored order with zero-filled channels.

`SetInstanceCustomData(Id, First, Values)` and `RemoveRenderInstance(Id)` use
stable IDs. A channel edit validates and updates one row. Identical values
succeed without dirtying the package or publishing. Removal preserves order
and repairs shifted indices. Proxy creation and structural edits use full
replacements. `ClearRenderInstances()` schedules an empty replacement. An ordinary
static mesh has one implicit instance with zeroed instance channels.

Component reads and saves see edits immediately. Until the next
[publication](../Scene/SceneRepresentation.md#deferred-instance-publication),
the manager tracks touched authored indices once with a bit per row and a
sparse list. A structural edit supersedes the list and includes subsequent
writes in the replacement. Each dirty component sends one owning
`FInstanceUpdateChangeSet` through `UpdatePrimitiveInstances`. A patch carries
the stable ID and final bank of 32 floats for each touched row. The proxy
finds each row using its stable-ID order.
Unknown IDs, invalid values and unchanged banks leave scene state untouched.
Individual draws copy the latest bank at collection. Grouped draws read the
patched GPUScene payload. Prepared work retains the values it captured.
Masked picking depends on instance channels, so publishing them invalidates
viewport picks. Mesh bounds and winding depend on geometry and transforms.
Stable occluders exclude masked materials and vertex displacement, so a
channel edit preserves the occlusion revision.

An ISM scene proxy takes ownership of the published rows and computes aggregate
transformed local bounds on replacement. Batch collection can group
compatible instances into GPUScene runs. Selected asset LOD, geometry records and materials
remain shared. LOD selection currently belongs to the aggregate component, not
to independent per-instance distance selection. ISM collects dynamic batches
and retains cached geometry and material descriptions across instance edits.
Instanced physics bodies and an instance-painting editor are outside this API.

GPUScene reads the proxy's rows synchronously in stable-ID order and patches
changed records and payloads. See [GPUScene storage](../Scene/GPUScene.md)
for the borrowing and publication rules.

Custom primitive data also reaches SplineMesh through the ordinary mesh
collection context. Other mesh providers must copy the context's custom
channels into their published `FMeshBatch` fields. Batch admission rejects
nonfinite custom values, including the retained-geometry fast path.

## Rendering and ownership

Preparation copies both channel banks into immutable per-batch facts. The
primitive-state cache comparison includes both banks; changed values rebuild
dependent uniform/binding packets while prepared older frames retain their
previous storage. Geometry descriptions, shader maps and material parameters
remain shareable. Once published, instance updates obey scene
command queue order. Setter order alone does not place them ahead of an
independently submitted transform or material update.

`MaterialPrimitiveUniform` remains a 512-byte semantic adapter: a 256-byte
transform/origin prefix followed by 128 Primitive and 128 Instance bytes.
Built-in Local/Spline, shadow and HitProxy vertices construct it from selected
[GPUScene records](../Scene/GPUScene.md#shader-access-and-submission). Unsupported
factories retain the explicit `FMeshFallbackPrimitiveUniform` ABI. Only those
factories populate sparse `FallbackPrimitiveUniforms`; ordinary scene meshes
allocate no per-view Primitive uniform array. Generated flat varyings carry only referenced
four-component slots to fragments; object-space pixel expressions load the
selected Instance ID. A grouped fragment never depends on the representative
draw's numeric channels.

Material vertex shaders classify the optional Material uniform as dynamic, just
as material fragments do. Geometry preparation leaves that binding to material
composition. This permits parameter-driven WPO and pixel parameters to share the
same buffer without conflicting pipeline descriptor types.

Per-view GPU binding canonicalization includes compatible packets restored from
persistent commands. Mixed cache hits and misses therefore share one packet
when their full material group, shader and primitive-dependency key agrees.

[GBuffer GPU grouping](../Pipeline/GBuffer.md#pass-and-resource-lifecycle)
requires compatible Local indexed draws. Explicit runs and individually emitted
ISM instances can share an indirect draw despite different numeric values.
Eligible standalone GBuffer and ShadowDepth meshes use ordered GPU IDs.
Forward draws and unsupported inputs use CPU IDs.
Different material bindings or geometry still prevent merging. The 4 MiB transient limit
charges eight bytes per run, 16 per workgroup, four per visible ID slot and
20 per indexed argument. Scene-buffer capacity is separate; no transform
array is generated per view. Attribute upload bytes and retained scene capacity
must accompany draw-count comparisons.

WPO reads use the same selected data before clip transformation; masked shadows,
hit proxies and GBuffer share the accepted vertex product. WPO does not expand
bounds or change collision geometry. Authors must keep bounds conservative for
their maximum displacement, as required by [vertex evaluation](MaterialVertexEvaluation.md).

The [shader stage selection contract](MaterialShaderStages.md) describes how
the compiler shares stage products that consume these channels. The material
parameter layout version is independent of primitive and instance channels.

## Design references

The ownership model follows UE's
[Custom Primitive Data](https://dev.epicgames.com/documentation/unreal-engine/storing-custom-data-in-unreal-engine-materials-per-primitive?lang=en-US)
and [ISM custom data](https://dev.epicgames.com/documentation/unreal-engine/instanced-static-mesh-component-in-unreal-engine)
separation. Durin selects a fixed 32-float bound for each bank and stable-ID
snapshot APIs; UE also exposes a configurable per-instance float count and
[ID-based updates](https://dev.epicgames.com/documentation/unreal-engine/API/Runtime/Engine/UInstancedStaticMeshComponent/SetCustomDataById).
