# Cube Textures

Summary: Define cube-texture assets, source capture, platform payloads, upload, and rendering use.

Modules: Engine, AssetForgeBuiltins, TextureCompressor, Renderer, RHI

Last reviewed: 2026-12-26

This document defines the coordinate, face-order, and source-image orientation
contract shared by cube-texture import, the RHI, VulkanRHI, and sky rendering.

Runtime Engine owns reflected source provenance, TextureCube runtime/platform
values, serialization, editor-only DDC orchestration, Cooked loading, detached result application, and render
resources. AssetForgeBuiltins owns format admission, source translation,
direct import and reimport. The caller handles any subsequent package save.
One immutable source capture supplies the bytes, hash, size, path, and fingerprint used by each operation. TextureCompressor
owns source-independent face/panorama recipes and recipe versions behind
`ITextureCompressorModule`. Engine owns typed request variants, canonical
decoded values, DDC keys and Get/Put policy, derived-only result validation,
uncooked PostLoad, object result application, diagnostics, and resource invalidation. AssetForgeBuiltins captures
and translates physical sources through Engine contracts and has no compile-time
TextureCompressor dependency.

Six-face decoding, LDR panorama projection, and recipe requests use
`FTextureCubeFaceImages`: six shared RGBA8 images, one common source channel
count, and a per-face transparency mask, with a 512 MiB aggregate pixel limit.
Import translation rejects channel-count mismatches before producing this value.
The image collection and `ITextureCompressorModule` interface are available only with
`DURIN_WITH_EDITORONLY_DATA`; cooked runtime consumes platform data. The collection
has no reflected fields, bulk storage, schema, or independent content identity. `ReadTextureCubeFaces`
reads the installed `FTextureSource` and returns images sharing its decoded
allocation; they remain valid after source-memory release or source destruction.
Current-asset cache requests retain a torn-off `FTextureSource`. Both synchronous
and asynchronous requests query DDC before acquiring face or panorama pixels.
`FTextureCubeBuildRequest` borrows the six-face collection by const reference
for a synchronous call. The caller must keep it alive and unchanged until return.
A panorama request holds an immutable `FImageView` sharing the decoded buffer.
RGBA8 decoding transfers its bytes into the view. Radiance decoding writes
linear RGBA32F with alpha one directly. Neither path copies pixels into a request.
Engine packs the source for storage and uses that source for construction and
installation. Detached construction returns only platform data. Import validation
reads layout and dimensions from the request. The recipe projects only on a cache miss.
RGBA8 panoramas produce LDR output. Linear RGBA32F panoramas can produce
tone-mapped LDR or HDR output. The source format and output mode participate
independently in the build key.

## Coordinate System

Durin uses the following world-space basis:

- forward is `+X`
- right is `+Y`
- up is `+Z`

A skybox shader reconstructs a world-space direction from the current view. It
removes camera translation and applies the inverse skybox-component rotation
before sampling the cube texture.

## Face and Array-Layer Order

One `TextureCube` is one square two-dimensional image with six physical array
layers. Layers always use this order:

| Array layer | Face | Principal world direction |
| ---: | --- | --- |
| 0 | `+X` | forward |
| 1 | `-X` | backward |
| 2 | `+Y` | right |
| 3 | `-Y` | left |
| 4 | `+Z` | up |
| 5 | `-Z` | down |

The source images are stored top-to-bottom in normal image-file row order.
Import does not apply an implicit horizontal or vertical flip.

## Source-Image Orientation

The following table defines what world direction lies at each edge when a face
image is viewed normally, with its first row at the top. `U` increases from the
left edge to the right edge and `V` increases from the top edge to the bottom
edge.

| Face | Image center | Top edge | Right edge | Bottom edge | Left edge |
| --- | --- | --- | --- | --- | --- |
| `+X` | `+X` | `+Y` | `-Z` | `-Y` | `+Z` |
| `-X` | `-X` | `+Y` | `+Z` | `-Y` | `-Z` |
| `+Y` | `+Y` | `-Z` | `+X` | `+Z` | `-X` |
| `-Y` | `-Y` | `+Z` | `+X` | `-Z` | `-X` |
| `+Z` | `+Z` | `+Y` | `+X` | `-Y` | `-X` |
| `-Z` | `-Z` | `+Y` | `-X` | `-Y` | `+X` |

This orientation follows cube sampling after adapting the texture-coordinate
row direction to Durin's top-to-bottom source images. Import UI and validation
errors must display the face names and must not require users to know layer
numbers.

## Direction-to-Face Ground Truth

For a nonzero sampling direction `D = (X, Y, Z)`, select the component with the
largest absolute magnitude. Ties use the first matching axis in `X`, `Y`, `Z`
order. Let `Ma` be that magnitude. The selected face and normalized image
coordinates are:

| Selected face | Condition | `U` | `V` |
| --- | --- | ---: | ---: |
| `+X` | `X > 0` and `abs(X)` is largest | `(-Z / Ma + 1) / 2` | `(-Y / Ma + 1) / 2` |
| `-X` | `X < 0` and `abs(X)` is largest | `( Z / Ma + 1) / 2` | `(-Y / Ma + 1) / 2` |
| `+Y` | `Y > 0` and `abs(Y)` is largest | `( X / Ma + 1) / 2` | `( Z / Ma + 1) / 2` |
| `-Y` | `Y < 0` and `abs(Y)` is largest | `( X / Ma + 1) / 2` | `(-Z / Ma + 1) / 2` |
| `+Z` | `Z > 0` and `abs(Z)` is largest | `( X / Ma + 1) / 2` | `(-Y / Ma + 1) / 2` |
| `-Z` | `Z < 0` and `abs(Z)` is largest | `(-X / Ma + 1) / 2` | `(-Y / Ma + 1) / 2` |

The six principal-axis cases all produce `(U, V) = (0.5, 0.5)` on the
corresponding face. Directional test images use a distinct center color per
face and labeled edge markers matching the source-orientation table.

## Editor Thumbnail Sampling

The TextureCube provider presents the authored cube as an opaque 100-degree
environment and samples through the face, row, and direction contract above.
It retains an immutable allocation snapshot and supplies its fixed texture reference as one submission-local view
environment; accepted work retains no asset, concrete resource, Actor,
Component, or Scene membership. Provider identity, scheduling, snapshot acceptance,
persistence, failure, and reset behavior are owned by
[Asset Thumbnails](../../../Editor/Architecture/Assets/AssetThumbnails.md).

## Equirectangular Panorama Import

An equirectangular panorama is retained as the authoritative single-slice
`LongLatCube` source. LDR input remains RGBA8 sRGB and Radiance HDR is stored as
finite RGBA32F linear data with alpha one. Projection, exposure, tone mapping,
face generation, and platform encoding are derived recipe work, so changing
face dimension or exposure rebuilds without reopening the imported file.

Older LDR panorama imports may contain only projected six-face pixels.
The stored source kind selects the recipe even when import provenance says
panorama. These assets remain buildable. Reimport the original panorama to
restore projection controls.

### Source Layout and Compatibility

`DTextureCube` serializes an `ETextureCubeSourceLayout` value with these stable
numeric values:

| Serialized value | Enumerator | Authoritative source |
| ---: | --- | --- |
| 0 | `SixFaces` | Six ordered normalized source-provenance values |
| 1 | `EquirectangularPanorama` | One normalized panorama Source plus provenance |

The property initializer is `SixFaces`. Packages written before the property
existed therefore retain value 0 when deserialization leaves the missing
property at its initialized value. Unknown serialized values are invalid and
must not be inferred from nonempty source strings. Only the active layout owns
source files; inactive-layout strings never participate in rebuild, move, or
delete.

Six separate images retain one physical source hint per canonical face role.
A [single DDS](#single-file-dds-import) uses the same layout with one `dds`
role. Panoramas retain one `panorama` hint. Stored-path reimport requires
all active hints. Explicit replacement can supply paths when hints are
missing. Legacy cubes without import records use their layout to determine
the required image files.

The importer validates the source record and secures its destination before
building. It defers the package dirty notification until the successful build
and matching provenance are both installed. Failed replacement leaves the
prior data and dirty state intact. Saving is a separate operation.

Provenance stores exact XXH3-128 encoded-source hashes. Generic Source identity
covers decoded pixels and interpretation; projection version 3 is part of build
identity. Import never copies, moves, or deletes source art, and
moving or deleting a package does not affect potentially shared source files.

### Derived Data and Cooking

Builder identity covers the active source layout and hashes, face dimension,
finite exposure, sRGB policy, schema versions, target platform, and profile.
Texture payload schema 3 uses exactly six matching slices in the frozen
`+X/-X/+Y/-Y/+Z/-Z` order. Cook strips source provenance
and publishes the payload under stable ID
`d52878ce-8f50-48c7-a3c7-ff846e2c4c5a`. Cook projects the same TXPL value into
the lazy `PlatformData` field; generic DDC, build-session, raw-segment, and
runtime fallback rules are defined by
[Asset Data Lifecycle and Storage](../Packages/AssetDataLifecycle.md) and
[Texture System](TextureSystem.md).

### Projection Coordinates

The decoded panorama has nonzero dimensions and must satisfy `Width ==
2 * Height` using checked arithmetic. It uses normal top-left image origin.
The horizontal center looks toward `+X`, moving right rotates toward `+Y`, and
the top edge approaches `+Z`.

For a normalized direction `D`:

```text
U = 0.5 + atan2(D.y, D.x) / (2 * pi)
V = 0.5 - asin(clamp(D.z, -1, 1)) / pi
```

`U` is reduced to `[0, 1)` so the longitude seam wraps. `V` is clamped to
`[0, 1]`. For a face of dimension `N`, pixel `(x, y)` uses
`u = (x + 0.5) / N` and `v = (y + 0.5) / N`. With
`a = 2 * u - 1` and `b = 2 * v - 1`, normalize the following vector to obtain
the panorama sampling direction:

| Face | Unnormalized direction |
| --- | --- |
| `+X` | `( 1, -b, -a)` |
| `-X` | `(-1, -b,  a)` |
| `+Y` | `( a,  1,  b)` |
| `-Y` | `( a, -1, -b)` |
| `+Z` | `( a, -b,  1)` |
| `-Z` | `(-a, -b, -1)` |

This table is the algebraic inverse of the direction-to-face ground truth
above. Projectors must use the shared implementation of this inverse.

For bilinear sampling, continuous texel coordinates are
`X = U * Width - 0.5` and `Y = V * Height - 0.5`. Both horizontal tap indices
wrap modulo `Width`; both vertical tap indices clamp to
`[0, Height - 1]`. Fractional weights are computed before index wrap or clamp.
This makes the seam continuous and extends the first and last source rows to
the poles without an out-of-range read.

The default face dimension is `max(1, floor(Width / 4))` using integer
division. An explicit override is in `[1, 4096]`. It replaces only the output
dimension and never changes coordinate or filtering behavior.

### LDR Color

PNG, JPEG, BMP, and TGA panorama RGB channels are sRGB encoded. Each bilinear
tap is decoded to linear before interpolation:

```text
linear(c) = c / 12.92                              when c <= 0.04045
linear(c) = ((c + 0.055) / 1.055) ^ 2.4           otherwise
```

Here `c` is the normalized encoded channel. Interpolated linear RGB is encoded
with the inverse transfer:

```text
srgb(c) = 12.92 * c                                when c <= 0.0031308
srgb(c) = 1.055 * c ^ (1 / 2.4) - 0.055           otherwise
```

Clamp encoded RGB to `[0, 1]` and quantize with
`floor(value * 255 + 0.5)`. Alpha is linear, receives the same bilinear
weights, is clamped and quantized by the same rule, and promotes the complete
cube to BC3 when any projected byte is below 255.

### Radiance HDR Color

Radiance `.hdr` pixels decode to finite, nonnegative linear RGB float values
and opaque alpha. Malformed input, a negative or nonfinite decoded channel, or
a nonfinite exposure result fails the build before publication. Exposure is a
finite EV value in `[-16, 16]` and is applied first:

```text
x = decodedLinear * exp2(EV)
```

`ETextureCubeOutput::LDR` (serialized value 0) preserves the original behavior
and is the default when older packages omit `Output`. In this mode each exposed
channel uses the fixed ACES fitted filmic curve:

```text
filmic(x) = clamp(
    (x * (2.51 * x + 0.03)) /
    (x * (2.43 * x + 0.59) + 0.14),
    0, 1)
```

The curve is evaluated independently per channel. Zero maps to zero. Input
validation rejects negative and nonfinite values rather than silently
clamping them. Values whose finite curve result exceeds one are clamped to
one; there is no adjustable white point. The result is converted to sRGB and
RGBA8 with the LDR encoding and quantization rule above.

`ETextureCubeOutput::HDR` (value 1) instead preserves exposed linear radiance in
uncompressed `RGBA32_FLOAT` platform data with alpha one and `bSRGB=false`.
Only float panoramas are admitted; face dimensions are limited to 512 and exposed
channels to 16384. Invalid values fail before publication. There is no filmic
curve, sRGB encoding or BC compression in this recipe. The import dialog exposes
**Preserve HDR radiance**, and ordinary reimport preserves the selected mode.

HDR projection bypasses legacy RGBA8 imported-face scratch data and borrows the
canonical RGBA32F panorama without allocating a packed RGB copy. Validation and
sampling read RGB only; stored alpha is ignored and output alpha remains one.
LDR and tone-mapped HDR projection share face traversal, seam wrapping, and
bilinear sample coordinates while retaining distinct color conversion kernels.
Projection adapters still clear their face output on failure. Mip zero samples
panorama directions at cube pixel centers. Each lower ordinary mip integrates an
8-by-8 grid over its angular footprint directly from the original panorama,
weighted by the cube solid-angle Jacobian. These are radiance texture mips, not
GGX prefilter levels. The existing viewport/thumbnail display mapping runs after
GPU sampling and never modifies stored radiance.

The HDR DDC key contains the canonical panorama identity, requested dimension,
exposure, linear color policy and recipe versions; it cannot alias the LDR face
recipe. The opaque Cube builder identity includes its private projection/recipe revisions
and invalidates prior derived results when they change. TXPL schema 3 retains stable
pixel-format ID 13 for RGBA32F and removes the producer word; existing IDs retain their meanings. Ordinary package source,
lazy cooked platform data and upload share the existing texture mechanisms.

The following LDR scalar cases are golden ground truth. Decimal intermediates are
shown for review; the final byte is authoritative for tests and rebuilds.

| Linear input | EV | Exposed | Filmic | sRGB | Byte |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 0 | 0 | 0 | 0 | 0 | 0 |
| 0.18 | 0 | 0.18 | 0.2668989204 | 0.5534575720 | 141 |
| 0.18 | 2 | 0.72 | 0.7250070156 | 0.8677025342 | 221 |
| 1 | 0 | 1 | 0.8037974684 | 0.9082304957 | 232 |
| 4 | 0 | 4 | 0.9734171097 | 0.9882227102 | 252 |
| 16 | 0 | 16 | 1 after clamp | 1 | 255 |

### Import Allocation Limits

All products below are checked in `uint64` before conversion to `size_t` or
allocation. Failure clears the destination result.

| Quantity | Checked formula | Limit |
| --- | --- | ---: |
| Encoded source | file byte count | 512 MiB |
| Panorama pixels | `Width * Height` | 33,554,432 pixels |
| LDR decode | `Width * Height * 4` | 128 MiB at the pixel limit |
| HDR decode | `Width * Height * 3 * sizeof(float)` | 384 MiB at the pixel limit |
| Projected RGBA8 cube | `6 * FaceDimension * FaceDimension * 4` | 384 MiB at dimension 4096 |

Each source dimension must also be at most 16384. The exact 2:1 check, pixel
limit, and byte checks occur before decoded or projected storage is allocated.
Tests cover zero dimensions, ratio mismatch, values just above each limit,
`uint32` dimension products that would overflow without promotion, and a face
override of 4097.

The analytical fixtures in
`Engine/Tests/Native/EngineTests/Data/EquirectangularPanorama` are the executable
color and orientation ground truth. `AnalyticalLDR.tga` uses paired longitude
bands so all four equatorial principal axes are exact under bilinear sampling,
constant pole rows, a wrapped seam pair, and deterministic 45-degree edge
mixtures. `AnalyticalHDR.hdr` uses the same layout with exactly representable
RGBE values below and above display range. Its accompanying README lists every
source pixel.

## Single-file DDS import

A complete square DDS cube uses the six-face source layout and one
`dds` import record. Decode transposes face-major chains to mip-major
RGBA8 with the face order above. Each level keeps the original row
orientation. A base-only source generates lower mips. A supplied chain
must reach 1x1 on every face and drives compression level by level.
Alpha on any face at any level selects BC3 for the whole cube.

An explicit transfer override takes precedence over DX10 metadata.
Legacy color defaults to sRGB. Reimport from the stored hint or a
replacement DDS preserves the authored transfer setting. The source
identity covers all levels, independent of the physical filename.

## Validation Rules

- Width and height must be equal and nonzero.
- A cube must contain exactly six layers in the order above.
- All faces use the same dimensions, pixel format, mip count, and source row
  convention.
- Decoded faces remain RGBA8 source data. Desktop platform data uses one BC
  format for the complete cube: opaque color uses BC1 and any transparency in
  any face at any level promotes all six faces to BC3.
- Texture2D uploads use array slice 0. Cube uploads name their face explicitly
  and translate it to the corresponding array slice.
- Vulkan cube images use the cube-compatible image flag and one cube image view
  spanning base layer 0 through layer 5.
- Cube render resources query backend format support before image creation and
  preserve unsupported-format diagnostics separately from general upload
  failures.

## Validation Readback and Layout Tracking

- Textures intended for CPU verification opt into `CPUReadback`, which adds
  transfer-source usage. `RHIReadTexture2D` synchronously copies exactly one
  named mip and array slice into tightly packed bytes; compressed subresources
  retain their block-row representation. This is a validation and diagnostic
  path, not a per-frame renderer path.
- Vulkan readback transitions only the requested subresource from its tracked
  layout to transfer source and back. It finalizes the command list, waits for
  completion, invalidates noncoherent staging memory, and copies the result
  before destroying the staging allocation.
- Render-pass attachment final layouts are committed to each Vulkan texture's
  per-mip/per-slice layout tracker when the pass ends. Later upload, readback,
  and sampling barriers therefore start from the layout actually established
  by the render pass rather than a stale creation or upload layout.
- Cube render resources opt into readback so the hardware-backed Vulkan
  integration test can compare every face and every mip with panorama-derived
  LDR and tone-mapped HDR platform data before checking rendered pixels. The
  same test samples both sides of the panorama longitude seam and a cube-face
  boundary, then covers component replacement and resource retirement while
  Vulkan Validation is active.

## Sky Materials and Texture Lifetime

- A level sky uses an ordinary static mesh and its world transform. Assign
  `DefaultCubeSky` or a material instance to a mesh slot. The instance can
  override `SkyTexture`, `SkyTint` and `SkyIntensity`.
- The abstract `DTexture` base owns the shared source/import state, cooked bulk
  slot, stable `FTextureReference`, owned update and terminal result, and current
  generic texture resource for every texture leaf. `DTextureCube` owns its cube
  build settings, installed typed platform data, family codec, and the hook that
  snapshots validated data into an `FTextureCubeResource`. Common rebuild
  publication retargets the stable RHI reference, so material instances and
  preview proxies observe a new cube without reacquiring the asset or concrete
  resource.
- Scene removal, proxy closure, thumbnail cancellation, and accepted queued
  draws drop their counted stable references independently. A copied stable
  reference may keep the targeted GPU texture alive until RHI deferred
  deletion, but never keeps the concrete C++ resource alive.

## Sky Rendering

- Any ordinary static mesh can bind an opaque, Unlit Surface material marked
  `Is Sky`. The mesh contributes its own geometry to the forward or hybrid sky
  pass. Its sky sections skip ordinary base, GBuffer, depth and shadow draws.
- The forward background draws before opaque meshes. The hybrid scene-color
  bootstrap tests for equal far depth with writes disabled. Both draw the
  material emissive output before water snapshots and cloud composition.
- Sky draws use the view's fitted viewport and scissor, preserving black
  letterbox regions. A view with no sky mesh uses its clear color.
- The default cubemap material samples through its material texture binding.
  Missing, rebuilding, failed, or deleted resources bind the renderer-owned
  black cube. A scene with no active sky issues no sky draw.
- sRGB cube formats perform hardware conversion to linear on sampling. The
  shader multiplies that linear value by `Tint * Intensity`, writes Scene
  Color, and leaves the existing post-process/output conversion path unchanged.

## Editor Workflow

The user-facing import, inspection, reimport, and Sky Box workflow is documented
in [Texture Cube Workflow](../../../Editor/Guides/TextureCubeWorkflow.md).

## Related Code

- `Engine/Source/Runtime/Core/Public/Math/Vector.h`
- `Engine/Source/Runtime/RHI/Public/RHIDefinitions.h`
- `Engine/Source/Runtime/RHI/Public/RHIResources.h`
- `Engine/Source/Runtime/VulkanRHI/Private/VulkanTexture.cpp`
- `Engine/Source/Runtime/Engine/Public/Components/StaticMeshComponent.h`
- `Engine/Source/Runtime/Engine/Public/Rendering/SceneInterface.h`
- `Engine/Source/Runtime/Renderer/Private/Scene.cpp`
- `Engine/Source/Runtime/Renderer/Private/Renderers/BaseSceneRendering.cpp`
- `Engine/Shaders/Slang/Material/SurfacePasses.slang`
- `Engine/Source/Editor/LevelEditor/Private/Assets/TextureCubeImportDialog.cpp`

Independent procedural capture and transient environment generations follow
[Sky Lighting](../../Rendering/Features/SkyLighting.md).
