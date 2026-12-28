# Volume Textures

Summary: Define source import, normalized data, deterministic build, cooked payload,
and owned GPU-resource update contracts for package-backed volume textures.

Modules: Engine, TextureCompressor, AssetForgeBuiltins, RHI, VulkanRHI

Last reviewed: 2026-12-26

## Asset boundary

`DVolumeTexture` is a `DTexture` leaf for one non-array 3D color texture. Its
authored package uses the common reflected `DTexture::Source` and import pointer,
while `DVolumeTexture` retains reflected `FVolumeTextureBuildSettings` only with
`DURIN_WITH_EDITORONLY_DATA`. Source and recipe-input types share this boundary;
runtime consumes `FVolumeTexturePlatformData`. Source
data is validated tightly packed authored BulkData with width, height, depth,
and one of five portable formats:
`R8_UNORM`, `RG8_UNORM`, `RGBA8_UNORM`, `R16_FLOAT`, or `RGBA16_FLOAT`.
Dimensions are nonzero and no greater than 2048; the common texture payload byte
ceiling is authoritative. Materials, streaming, and volume-rendering algorithms
are outside this boundary.

The source payload is one atomic reflected `FEditorBulkData` value inside the
generic texture-source descriptor. Its default-planning
cost is independent of voxel count, while package and allocation byte ceilings
still apply. The supported baseline contains only this current schema; the
historical `Array<UInt8>` and byte-Blob voxel fields are no longer registered or
loaded. Assets from those retired schemas must be upgraded by a compatible
older build before entering the current repository baseline.

## Single-file DDS import

One 3D DDS may decode to any of the five portable formats above.
Explicit sRGB and non-finite floating values are rejected. Each authored
level packs contiguous Z slices. Width, height and depth each shift
right with a minimum of one, including odd depths such as 5, 2, 1.
A supplied chain must reach 1x1x1. The single `dds` import record supports
both stored-hint and selected-file reimport.

## PNG atlas source import

Atlas inspection returns `expected<FVolumeTextureAtlasInspection,
Image::FImageDecodeError>`. An inspection without a confident layout is successful
and retains its dimensions and suggestions. Settings validation returns expected
void. Translation reads encoded bytes and returns a canonical linear
`FTextureSource` or a typed error retaining settings, dimensions and decode
causes. The import record owns file provenance. The translator only needs
the optional filename for diagnostics. The reimport handler reports errors through
`FReimportResult`. `FReimportManager` reports optional persistence separately in
`SaveResult`.

The VolumeTexture factory supports one `PNG Row-Major Atlas`: each tile is one
Z slice, tiles advance left-to-right and then top-to-bottom, and unused cells
after `depth` are ignored. The Content Browser's direct From File action is
currently Texture2D-only; the former volume import form has been removed.
Existing VolumeTexture assets retain editor and reimport support.

The source-inspection helper decodes actual PNG dimensions and sampled channel
content without interpreting its filename. Cubic layouts whose slice size
divides both atlas axes are ranked by power-of-two dimensions and atlas-cell
utilization. Factory callers supply the chosen slice width, height, depth,
columns, rows, and channel settings explicitly. The selected channel is
one of `red`, `green`, `blue`, `alpha`, `luminance`, or `rgba`. Scalar selections
produce `R8_UNORM`; `rgba` preserves all four channels as `RGBA8_UNORM`. Luminance is
`(54R + 183G + 19B + 128) / 256` using integer arithmetic.

The PNG dimensions must exactly equal `(slice width * columns) x (slice height *
rows)`, the grid must contain at least `depth` cells, and decoded image and
volume sizes are bounded before allocation. `DVolumeTextureImportData`
serializes an optional explicitly based source hint and XXH3-128 provenance
together with channel selection, slice dimensions, depth, and grid. PNG
row-major atlas interpretation and the decoder version are importer behavior,
not persisted replay selectors. Details may display the hint and
interpretation as read-only properties, but never probes the physical file.

Import and Reimport From File capture the selected PNG without copying or
moving it. The importer unpacks the decoded atlas directly into a single
volume source. Reimport resolves the retained hint only after explicit
invocation and preserves its path base.

DDS and atlas imports prepare a typed VolumeTexture build request and
validate provenance before creating a new asset. The factory defers the
package dirty notification until the build succeeds and the matching
import record is installed. A missing or malformed PNG, extent
mismatch, build failure, or cancellation leaves the previous asset and render
resource intact; a save failure preserves the prior disk bundle and leaves the
complete new live state Dirty. Cook excludes normalized authoring data and
provenance by default and never loads a PNG decoder at runtime.

Runtime platform data owns the selected `EPixelFormat` and a complete mip chain.
Every `FVolumeTextureMipData` records width, height, depth, exact row pitch,
exact depth pitch, and owned bytes. Successive axes independently halve with
`max(1, previous / 2)` until the final `1x1x1` mip. Validation rejects missing
tail mips, incorrect pitches or byte counts, unsupported formats, excessive
dimensions, and malformed progression before result application.

PlatformData uses one bidirectional Archive customization with explicit stable
target context. The shared texture container borrows its declared body extent,
checks the bounded record count before allocation, and retains the existing
76-byte header, 40-byte records, alignment and checksum. Loading fills the
caller-owned destination in place; callers discard failure and check exact
completion before resource publication. Buffer callers construct a canonical
memory Archive with target context and call the same customization; replacement
transactions belong to the publishing caller.

## Deterministic build and cache

TextureCompressor owns the volume build operation through `ITextureCompressorModule`.
`BuildVolumeTexture` returns `std::optional<FVolumeTexturePlatformData>` by value,
logs failures inside the module, and accepts no cancellation control. The external
build system owns cancellation and discards completed results for canceled requests.
It preserves complete authored chains. For base-only input it uses a
three-axis box filter in linear numeric space to build the complete chain
for all five formats. Odd extents include each valid
source voxel exactly once in the corresponding clamped two-texel footprint;
floating inputs must be finite. Numeric filtering explicitly converts at the
`std::byte` boundary; cached, cooked, mip, and RHI upload bytes retain their
`uint8` platform representation and byte identity.

The canonical DDC key includes the canonical voxel identity and dimensions,
source/output format, mip filter, opaque builder identity, adapter and shared-output
schema versions, and
requested target platform and profile. It excludes source hints and physical files. A
validated cache hit and a rebuild apply the same platform value.
Corrupt or incompatible entries are misses; a failed candidate never replaces
the asset's last-known-good CPU or GPU result. Engine supplies a definition and typed adapter to the
[shared build protocol](../Build/DerivedDataBuild.md). Requests retain a torn-off source;
PostLoad queries from metadata before acquiring voxels. A valid hit reads no
source payload. Only misses invoke the volume recipe, with best-effort persistence
and GameThread result application. TextureCompressor never receives cache policy or mutates a
`DVolumeTexture`.

Authored PostLoad and `BeginCachePlatformData()` submit through the shared texture
compiling manager. Source/settings mutation cancels and retires the old request;
worker completion only produces detached platform data. Explicit finish and the
normal completion pump install once on GameThread, preserving source storage and
package dirty state. Cancellation and destruction discard unapplied results.
The shared [texture cache contract](TextureSystem.md#derived-platform-data) defines
timeout, retry and synchronous-cache behavior for all three texture families.

## Authored source bulk data

Normalized source voxels use the base-owned generic `FTextureSource` schema 3
and `FEditorBulkData` with stable storage
payload id words `{6fe21a38, 494340a7, a304c2d5, 26f22931}`. Source payload
descriptors record one volume block and one layer for the current family adapter;
the layer format carries the portable voxel format. Legacy schema 1 dimensions
and schema 2 raw descriptors remain loadable and migrate to canonical decoded
size/hash metadata during PostLoad;
unsupported values fail domain validation. Import provenance remains on the
texture's import-data object rather than participating in source identity.
The source identity accessor performs no I/O and excludes raw versus lossless
storage encoding. The first `FMipData` request reads and decodes the source into
the non-persistent, locally locked `LockedMipData` cache; build capture shares
that immutable allocation in a detached snapshot and build operation code never consults
the live asset. Import and
reimport replace the complete payload atomically. The VolumeTexture fields
define voxel meaning and require a tightly
packed row-major depth-slice encoding whose exact byte width comes from
`EVolumeTextureFormat`; DAST/package-resource
placement and replacement remain authored-only capabilities.

Ordinary and explicit saves emit canonical DAST v19 and only the authored
BulkData field. Small voxel values stay inline in Values. External values carry
a descriptor pointing into the stable headerless
`<package-stem>.dbulk` segment. Other DAST versions and nested authored-bulk
containers are unsupported in production.

The 256 KiB authoring threshold changes placement,
not reflection identity, DDC key input, platform payload, cooked field, or upload
bytes. The production `16384 x 128` atlas therefore keeps its exact normalized
2 MiB source while ordinary `.dasset` Value bytes contain only the descriptor.

## Payload and cook

Cook projects the validated VolumeTexture TXPL value into the cooked
`PlatformData` BulkData field. Post-load validates target/profile field
metadata without reading the range. First platform-data or resource access
locks the field and decodes transactionally into
`FVolumeTexturePlatformData`; no common descriptor or provider translation
participates.

The owner-selected texture payload schema 3 uses dimension value 3. Stable pixel
format identifiers 8 through 12 were appended for the five portable formats;
existing 2D and cube identifiers retain their meanings. Volume records reuse
the fixed 40-byte record layout and store depth and depth pitch in fields whose
interpretation is selected by the dimension. Ranges are 16-byte aligned,
non-overlapping, checksummed with XXH3-128, bounded, and validated across all
three axes before allocation.

The private volume algorithm revision is part of its opaque module build identity;
see [texture build identities](../Build/DerivedDataBuild.md#family-boundaries). TXPL compatibility
depends on schema 3, with no producer word. Older payload schemas require recook. The primary cooked payload ID is
`672b164e-4e19-4871-a7b8-41dfe3208b15`. Cook accepts Win64/Game and MacOS/Game and emits
one uncompressed field value. Cooked loading requires valid field metadata and
payload, strips authored source by default, does not query DDC or invoke an
importer, and fails transactionally on missing or corrupt bulk. New output is
canonical DAST v19 plus its exact optional headerless raw `.dbulk` segment.

## GPU resource and diagnostics

The texture editor inspects the loaded VolumeTexture and reports source, DDC/platform,
cooked field/segment, decoded CPU, and GPU stages. Missing/corrupt authored bulk
maps to restore, canonical resave, or reimport; DDC failure maps to rebuild,
cooked failure maps to recook. Native GPU allocation failures terminate through
RHI; live inspection has no native-failure resource retry action.

`FVolumeTextureResource` creates a public `Texture3D` descriptor with sampled
usage, qualifies the exact format/extent/mip set, and uploads every mip through
`UpdateTexture3D` using its row and depth pitch. Publication uses the shared
`DTexture` reference, owned update, terminal handoff, replacement, deferred cleanup, and
last-known-good rules. Engine never inspects Vulkan handles.

Logical payload bytes are the sum of exact mip voxel byte counts. Upload bytes
are the same sum because each mip is recorded once with no caller padding.
Backend allocation bytes are exposed per texture by
`FRHITexture::GetBackendAllocationBytes()` and may exceed logical bytes because
of device alignment and tiling; they are deliberately not a serialized asset
constant. For the qualification fixture, a `1x1x2 RGBA8` source records 8
logical/upload bytes, and the Vulkan test asserts a nonzero allocation at least
that size. Memory and transfer diagnostics remain bounded by the existing RHI
snapshot counters rather than retaining per-volume history.

## Public RHI contract

`FRHITexture::GetSizeZ()` is authoritative for volume depth. 2D and cube
textures report one. `FUpdateTextureRegion3D` carries independent source and
destination XYZ offsets, extent, row pitch, and depth pitch. Validation checks
block geometry, pitches, footprint arithmetic, mip bounds, and destination
bounds before recording. Recorded commands pack and own exactly the referenced
source box, so caller memory may change immediately in inline or threaded mode.

3D views use one layer and may be sampled or storage views. Generic texture copy
regions use their existing Z offset and depth extent. Public transitions track
the mip subresource; Z slices do not become array-layer states. Vulkan maps the
resource to `vk::ImageType::e3D`, `arrayLayers = 1`, and
`vk::ImageViewType::e3D`, while `RHIIsTextureSupported` remains authoritative
for every exact format and usage combination.

## Related Documentation

- [Asset data lifecycle](../Packages/AssetDataLifecycle.md)
- [Texture system](TextureSystem.md)
- [RHI capabilities and Vulkan startup](../../Rendering/RHI/RHICapabilitiesAndVulkanStartup.md)
- [Render resource lifecycle](../../Rendering/Pipeline/RenderResourceLifecycle.md)

## Related Code

- `Engine/Source/Runtime/Engine/Public/Texture/VolumeTexture.h`
- `Engine/Source/Runtime/Engine/Private/Texture/VolumeTextureDerivedData.cpp`
- `Engine/Source/Runtime/Engine/Private/Texture/VolumeTextureRenderResource.cpp`
- `Engine/Source/Developer/TextureCompressor/Private/Texture/VolumeTextureMipGenerator.cpp`
- `Engine/Source/Editor/AssetForgeBuiltins/Private/VolumeTextureImport.cpp`
- `Engine/Source/Runtime/RHI/Public/RHIResources.h`
- `Engine/Source/Runtime/VulkanRHI/Private/VulkanTexture.cpp`
