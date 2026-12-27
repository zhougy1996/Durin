# Material Vertex Evaluation

Summary: Material programs evaluate World Position Offset in the vertex stage and expose explicit bounded vertex-to-pixel interpolators.
Modules: Engine, RenderCore, Renderer, MaterialEditor
Last reviewed: 2026-12-27

## Authoring and semantics

The Surface material terminal exposes a `World Position Offset` Float3 input
with zero default. Its GUID-keyed binding belongs to the same typed attribute
set as the pixel properties and participates in Material Attributes mode. Graph commands,
transactions, working copies, Apply and package persistence use the ordinary
terminal input contract.

WPO interprets a vertex-legal Float3 as a world-space offset. Use an explicit
transform when supplying an offset expressed in another coordinate system.
The root selects Vertex evaluation; `Both` remains a legality mask, without
automatic hoisting or interpolation.

`Vertex Interpolator` is an independent adaptive numeric expression. Its input
must allow Vertex evaluation; its output preserves width
and is Pixel-only. Pixel-only inputs, implicit texture sampling and nested
interpolators are rejected. A reachable interpolator used inside a material
function obeys the same semantic checks after expansion.

Up to eight reachable interpolators receive deterministic TEXCOORD locations
after the four existing mesh UV channels. Interpolator inputs execute once per
vertex, and rasterization interpolates their values for pixel consumers. They
also support authored customized UV calculations by connecting the interpolated
Float2 to a texture sample's UV input. Nonlinear math before interpolation can
produce results that vary with tessellation; interpolate inputs first when the
operation requires per-pixel precision.

`WorldPosition` is Both/World/Position in [translated world space](../Scene/CameraRelativeRendering.md#material-positions): the vertex stage reads the position after
vertex-factory deformation and before material WPO, while the pixel stage reads
the interpolated displaced position. `VertexNormal` remains Vertex/World/Normal.
WPO does not reconstruct normals or update collision geometry. Existing geometry
bounds remain unchanged; displacement beyond them requires conservative authored
bounds for visibility and shadow culling.

## Compilation and execution

MIR keeps WPO as a separate vertex root. Selected vertex entries contribute
WPO to the active layout and generated vertex source. Pixel evaluation stops at each
explicit interpolator. Its first live use allocates a shared varying slot.
Vertex entries evaluate the source of each slot alongside WPO. Traversal
preserves operand order and tracks stage use independently. A shader expression
may execute separately in each stage. A supported numeric expression shared by
WPO and a pixel root has one [Preshader output](MaterialSystem.md#preshader-evaluation).
Both stages read the same packed lanes. This sharing neither consumes a varying
nor permits a pixel-only operand in WPO. Vertex legality and interpolator limits
are checked before extraction.

Accepted programs contain the exact declared geometry/Pass stage set, selected
from four fragment entries and `VertexMain`/`SplineVertexMain`. Direct and
indirect drawing share those geometry entries. A pixel-only edit can reuse
cached vertex products when the effective vertex requests stay identical.
A change to a shared varying or uniform layout can invalidate both stages.
ShaderBuild checks each request independently. For the key and entry rules,
see [shader stage selection and sharing](MaterialShaderStages.md). Registered Shader types and VF descriptions own executable selection and
geometry source imports. The immutable source capture remains conservative;
[Shader/VF stage contracts](MaterialShaderStages.md) owns this boundary and its
current derived-format versions.

Local and Spline vertices apply WPO after vertex-factory deformation using the
selected GPUScene instance transform. Clip displacement transforms the
world offset as a homogeneous direction, preserving the active view projection.
[Primitive and Instance custom data](MaterialCustomData.md) are Both-stage
numeric reads; grouped fragments receive the selected instance's flat values.
Forward, GBuffer, opaque/masked shadows, hit proxies, material previews and
thumbnails use the accepted vertex artifact with their selected fragment.

Vertex parameter batches combine geometry bindings with reflected material,
view and collection bindings. Their reuse key includes primitive, material,
pass and shader so sections with distinct WPO parameters cannot share stale
vertex bindings. Opaque shadows select a resource-free fragment in the same
factory partition as the vertex shader. Displacement keeps the material's own
map. Hit proxies use world collection snapshots with the same schema checks
as mesh passes. Cooked games load the complete default material map for fallback.
