# Texture Format & DDS Import Plan

Summary: Import legacy and DX10 DDS textures through checked format, source, build and cook boundaries, including headless FBX references and verified reuse of compatible BC blocks.

Last reviewed: 2026-12-30

Status: Archived
Completed: 2026-12-30

## Current Status

Stages 0 through 8 complete. The DDS parser and import helpers have no UI
dependency. The final change extends only the existing Metal test and this plan.

### Stage 8 acceptance

On 2026-12-30, `3ddd402a7` plus the sampling assertions passed on Apple M4
with native BC support (`Build/DDS-device.log`), MacOS-arm64-Debug-DurinEditor
and `DURIN_RHI_VALIDATION=on`. Reports below are relative to `Build/`.

- `DDS-metal.xml` and `DDS-metal-cases.log` record 69 passing
  MetalRHIHeadlessTests cases. Inline and threaded compute sampled a 4×4
  R16 UNORM field (0x4000) and a BC3 block (RGB565 endpoint 0x8000).
  Expected red bytes were 64, 132 linear and 59 sRGB, within one unit.
  Transfer coverage includes R16 bytes, pitched BC3 rows, cube faces,
  mip tails and rejected usages.
- `DDS-final.xml` records passes for ImageCodecTests, RHITransferValidationTests,
  TargetPlatformTests, TextureTests, TextureCompressionQualificationTests,
  DerivedDataTextureQualificationTests, TextureImportWorkflowTests,
  AssetImportTests, SceneImportTests and SceneImportRenderingTests.
  Its Metal run failed during fixture development. The final run above
  supersedes it after correcting upload state and synchronizing repeated
  writes to the sample buffer. No other target consumed the changed test.
- The [Win64 formatter verification](ArchiveFormatterComposition.md#verification-for-stages-34)
  at `b9823b989` passed all 136 ordinary Debug Editor targets after the
  archive and bulk integrity changes, including TextureCookIntegrationTests
  and VulkanRHIIntegrationTests. Reported skips were unrelated to DDS.
  Compared with that revision, DDS fixtures, cooked texture serialization,
  the sliced DDS cook case, Vulkan texture upload and sampling tests are
  unchanged. Later tracing edits affect event labels and profiling. The
  debug triangle helper moved in a separate material draw case. Current
  scene rendering and import coverage passed on Mac as recorded above.
  This reuses Windows evidence. No Windows rerun was performed on Mac.

### Earlier Windows evidence

Windows receipts below use Win64-Debug-DurinEditor with Vulkan under
`Build/.agent-state/logs/`.

Import simplification on `2a4d6bb05` plus this change

- `20261226-192251-176582-64932-ctest.log` passed seven targets including
  DerivedDataTextureQualificationTests. The retained input probe measured
  one attachment read per build on both hits and misses. Later changes
  touched only editor import code outside this qualification target.
- `20261226-192444-096286-16848-ctest.log` passed TextureTests, SceneImportTests,
  SceneImportVulkanTests, TextureCookIntegrationTests, TextureImportWorkflowTests,
  EditorAssetWorkflowTests, AssetImportTests and EditorOperationTests after
  removing redundant embedded file copies and sharing DDS transfer policy.
  Two unrelated symlink deletion cases skipped as below. Cache key formats
  and cooked payloads are unchanged.

Initial Stage 6 and 7 implementation on `dcd746934` through `2a4d6bb05`

- `20261226-190911-124851-64236-ctest.log` passed 13 targets. The unchanged
  ImageCodecTests, RHITransferValidationTests, TextureCompressionQualificationTests,
  DerivedDataTextureQualificationTests and VulkanRHIIntegrationTests results
  cover the final Core, Engine, compressor and Vulkan inputs.
- `20261226-191214-239113-64584-ctest.log` passed all eight affected targets
  after the final factory policy and normalized role test changes. These were
  SceneImportTests, AssetImportTests, TextureTests, TextureImportWorkflowTests,
  TextureCookIntegrationTests, SceneImportVulkanTests, EditorAssetWorkflowTests
  and EditorOperationTests. Two unrelated asset deletion cases skipped because
  the Windows account lacks symlink privileges. No DDS case skipped.
- `20261226-191311-622940-36828-cmake.log` built all non-test targets including
  Sandbox after the shared reflected source layout change.
- `StaticModelMaterials/DDS.fbx` uses two diffuse references to one external
  texture and one embedded texture. Missing and malformed siblings publish
  nothing. The two valid texture outputs match direct import, preserve relative
  hints and cook. Normalized color and mask fetches remain distinct. The
  glTF negative fixture rejects the same DDS extension.
- The version 1 attachment lives on the editor-only Texture2D source snapshot
  so replacement, detached builds and reimport move both representations
  together. The reflected list contains zero or one entry because empty bulk
  values have no valid package instance ID. No change to the decoded identity
  scheme or TXPL. The attachment costs the original block bytes plus the
  128 or 148 byte layout header, version, binding and package metadata.
  The 4x4 BC1 fixture adds 172 bulk bytes. The cold reload and cooked comparison
  checks every mip after deleting the DDS. Observed encoder calls were zero
  on reuse. Distinct encodings of identical pixels, fallback cache sharing,
  malformed attachments and unsupported profiles have regression tests.
- `20261226-191002-DDS-memory.log` records the isolated
  `FDerivedDataTextureQualificationTests.BoundedDDSWorkingSet` case. The 2048²
  BC1 chain has 12 mips, 2,796,364 bytes shared by capture and retention,
  22,369,620 decoded bytes, 191 stored canonical bytes and 2,796,216 bytes
  of output views. Reuse allocates no encoder scratch. The Windows process
  peak commit of 187,932,672 bytes bounds all live allocations including
  decoder and compression scratch, runtime and test overhead for this case.
  It is not an allocator-only measurement. Layout-only probes straddle both
  512 MiB limits. Compilation and cook estimates include retained storage.

Stage 5 validated on Win64-Debug-DurinEditor against `d3409dd50` plus this
stage's changes. Local receipts under `Build/.agent-state/logs/`

- `20261226-173952-377898-12396-ctest.log` passed eight targets including
  ImageCodecTests, TextureCompressionQualificationTests and
  DerivedDataTextureQualificationTests.
- `20261226-174239-971606-9636-cmake.log` built all non-test targets.
- `20261226-174414-248002-3504-ctest.log` passed TextureTests,
  TextureCookIntegrationTests, SceneImportTests, TextureImportWorkflowTests,
  EditorAssetWorkflowTests and EditorOperationTests after preserving factory
  header diagnostics.

Stage 5 decisions

- Extension collisions use a bounded factory header probe. Core owns DDS
  inspection and decoding. Each factory validates the captured bytes and
  admits only its own dimension. Raw DXGI R16_FLOAT joins the finite
  half-float path. Volumes reject explicit sRGB.
- Cube faces and volume slices are packed by mip. The shared sliced input
  resolver reads verified source bytes only on a cache miss. Revised input
  and recipe versions invalidate old derived values without changing
  authored source or cooked payload schemas.
- The Vulkan cook test changes only the tail, reimports, removes the files,
  reloads cold and samples 42 face locations and eight Z slices across mips.
  Stage 8 covers Metal separately.

Stage 4 validated on 2026-12-26 against `2a70a7b45` plus this stage's
changes on Win64-Debug-DurinEditor, MSVC 14.44 outside the sandbox.
Local receipts under `Build/.agent-state/logs/`

- `20261226-165003-682700-19612-ctest.log` passed all six targets including
  TargetPlatformTests, VulkanRHIIntegrationTests and
  TextureCompressionQualificationTests. Vulkan sampled three distinct
  levels of all five linear outputs and the desktop BC families. These
  tests call the platform and compressor directly and remain applicable
  after restoring the existing RGBA8 DDC version.
- `20261226-165323-362182-21868-ctest.log` passed TextureTests (161),
  TextureCookIntegrationTests (4) and SceneImportTests (50) with the final
  version and incompatible replacement regression. Coverage includes
  typed TXPL round trips, cache repair, task cancellation, changed input,
  prior packages and the NPOT DDS save, delete, reload, cold and warm
  rebuild, cook and Vulkan runtime material sample.
- `20261226-165349-784721-1988-cmake.log` passed the all build for shared
  interface coverage. Only documentation changed after these checks.

Stage 4 import refactor verified on 2026-12-26 against `fe5495852` plus
the follow-up changes, using the same preset and toolchain.

- `20261226-171333-228789-5068-ctest.log` passed TextureTests,
  TextureImportWorkflowTests, SceneImportTests, TextureCookIntegrationTests,
  AsyncTaskPilotLifecycleTests, CookFunctionalTests and MaterialRenderingVulkanTests.
  Coverage includes consistent preflight errors without submitting a build,
  unchanged state on rejection, terminal failure text and silent cancellation.
- `20261226-171429-690154-27852-cmake.log` passed the all build.

Stage 4 decisions on 2026-12-26

- Preserve the three usage IDs. TargetPlatform accepts resolved raw format,
  usage, transfer and transparency independently. This avoids encoding
  precision in semantic usage or introducing a dependency on Engine assets.
  Typed DDC representations are distinct from the existing RGBA8 action.
- DDS replacement waits for the texture compiler's owner-thread result so
  the synchronous reimport result reflects publication. Existing image
  reimports keep their independent compilation contract. The asset boundary
  enforces complete supplied chains. Low-level block compression still
  supports the shared partial slices used by worker callers.
- Sharing binary16 conversion exposed a subnormal exponent one below its
  correct value. The shared helper now preserves the smallest finite half.
  Volume recipe revision 4 invalidates affected derived data. Stage 4 did
  not yet enable volume DDS import. Existing source and payload schemas are unchanged.
- Windows Vulkan is the supported Stage 4 sampling backend. Metal translation
  and BC capability checks were validated in Stage 8. See [Texture System](../../../Runtime/Assets/Families/TextureSystem.md)
  for the active import and recipe contract.

Stage 3 boundary revision: keep cancellation in asset tasks and
build execution contexts. Synchronous decoding and compression finish once
started. This keeps callbacks and polling out of pixel and block loops at
the cost of waiting for one recipe. UE 5.8 also checks cancellation before
translation in InterchangeTaskTranslator.

Stage 3 boundary revision validated on 2026-12-26 against `392ad3ff8`
plus this change on Win64-Debug-DurinEditor, MSVC 14.44 outside the sandbox.
ImageCodecTests (32), TextureTests (156), SceneImportTests (50) and
TextureCompressionQualificationTests (1) passed. Coverage includes skipping
cache access for a pre-canceled owner, discarding completed results before
application and preserving serial versus parallel compression output.
Local receipt: `Build/.agent-state/logs/20261226-162102-977037-24088-ctest.log`.
Only documentation changed after this run.

Stage 3 validated on 2026-12-26 against `a49005bba` plus this stage's code
and tests on Win64-Debug-DurinEditor, MSVC 14.44 outside the sandbox.
ImageCodecTests passed 32/32 including all BC7 modes, all signed and unsigned
BC6H mode prefixes with zero endpoints, nonzero HDR vectors, partial blocks,
alpha gradients and tails, padded rows, mip and slice ordering, aggregate
limits, cancellation, and PNG, JPEG, TGA and Radiance regressions.
The decoder compiles without PCH. Separating platform base macros from
platform services broke a CoreAPI include cycle exposed by that build.
The all build passed including Sandbox. All 15 dependency manifests passed
validation and the built Core DLL contains the MIT notice. Local receipts in
`Build/.agent-state/logs/` are `20261226-160506-132449-7764-cmake.log` and
`20261226-161221-005012-20144-ctest.log`. No production inputs changed
after the all build. Apple Clang runtime and GPU checks remain outstanding.

Stage 2 validated on 2026-12-26 against `d1319348d` plus this stage's code
and tests on Win64-Debug-DurinEditor, MSVC 14.44 outside the sandbox.
ImageCodecTests passed 25/25 including six DDS cases. The native fixtures
cover 24 typed codes, nine FourCC aliases, five mask patterns, array,
cube and volume indexing, padded rows, truncation and arithmetic limits.
The fixed index reuses one chain across faces and layers. Inspection caps
logical subresources at 65,536 before indexing. See the
[Core contract](../../../Runtime/Core/ImageCodec.md). Local receipt
`Build/.agent-state/logs/20261226-155432-427925-3424-ctest.log`.
Only documentation changed after this run.

Stage 1 validated on 2026-12-26 against `15c607ad9` plus this stage's source
and test changes, Win64-Debug-DurinEditor, MSVC 14.44. ImageCodecTests,
RHITransferValidationTests, RHICommandListTests, TextureTests and
TextureCompressionQualificationTests passed (5/5). The all build passed
including Sandbox for shared PixelFormat.h coverage. The sandboxed build
hit C1902. Both successful runs used the same preset outside the sandbox.
Local receipts in `Build/.agent-state/logs/` are
`20261226-154335-717053-11452-ctest.log` and
`20261226-154540-596122-22908-cmake.log`. Only documentation changed after
these checks.

Use synthetic fixtures throughout. The first end-to-end milestone is a
2D DDS imported, saved, rebuilt without its source file, cooked and sampled
after Stage 4. Stage 7 adds optional block reuse as a required capability.

## Goal

Make DDS a source of durable Durin textures. A caller can predict the accepted
shape, channel interpretation, mip treatment and resulting format before
publishing assets. A clean cook works from saved packages on another machine.
Existing non-DDS assets keep their interpretation and cache behavior.

Exclude Mona, dialogs, file filters, previews, inspector changes, DDS export,
new array asset classes, streaming, general FBX material expansion, glTF DDS
extensions and actual Bistro ingestion. Use existing programmatic entry points.
A future scene exercise can consume the result without a UI migration dependency.

## Baseline and reference

- [Core image codec](../../../Runtime/Core/ImageCodec.md) separates byte decoding
  from asset admission. [Texture System](../../../Runtime/Assets/Families/TextureSystem.md#source-capability-matrix)
  documents narrower family inputs than the raw format enum. Schema 3 hashes
  decoded texels. Source storage compression and GPU block encoding have
  different lifetimes and identities.
- [RHI formats](../../../../Engine/Source/Runtime/RHI/Public/PixelFormat.h) already
  enumerate BC1 through BC7. The 2D recipe emits BC1/3/5/7. A declared GPU
  format gives no guarantee of a CPU decoder, encoder or device capability.
- [Scene import](../../../Editor/Architecture/Assets/AssetImportFramework.md#scene-import)
  validates image bytes before candidate construction. SceneImport.cpp also
  derives images and supplies usage settings before building detached textures.
  Extending only Texture2DImport.cpp would leave earlier checks inconsistent.
- Local comparison under `E:\Programs\Epic Games\UE_5.8\Engine`:
  `Source/Runtime/ImageCore/{Public/DDSFile.h,Private/DDSFile.cpp}`
  separates header inspection, layout and mip reads.
  `Plugins/Interchange/Runtime/Source/Import/Private/Texture/InterchangeDDSTranslator.cpp`
  resolves shape, transfer metadata, base-only versus full chains and sliced
  payloads. Compare `Source/Runtime/Core/Public/PixelFormat.h` for block
  metadata. Adopt that separation. Qualify BC decoding independently. UE
  sources and binaries are reference material only and never build inputs.

## Ownership and data flow

1. Core Image owns immutable byte views, checked storage geometry, DDS field
   parsing and CPU decode to raw images. Keep DXGI numbers, FourCC aliases and
   third-party types private. Expose a texture container view with a shape,
   encoding, transfer hint, alpha mode and indexed byte ranges. Retain the
   backing buffer for the lifetime of those ranges. Keep single-image APIs
   explicit so no caller silently receives only face zero or mip zero.
2. RHI owns GPU format traits, upload constraints and backend capabilities.
   Share the checked block arithmetic in Core. Map RHI traits to that helper
   inside RHI. Keep raw image, source and GPU enums distinct. Engine owns the
   mapping from normalized storage to candidate platform formats.
3. AssetForgeBuiltins captures immutable input once, resolves import intent,
   and adapts direct import, reimport and supported FBX images. AssetTools
   retains task and publication policy. Engine validates family invariants
   again for programmatically constructed sources.
4. Engine owns FTextureSource, build requests, keys, payload validation,
   asynchronous application, package versions and cook. TextureCompressor
   consumes immutable values and implements deterministic transforms and
   output selection within the requested target profile. Runtime loading
   needs only cooked platform data. No dependency from Core to RHI or Engine,
   from recipes to DDC, or from runtime to editor importers.

## Required capability matrix

Each row requires deterministic decoding and the stated 2D build result.
Input encodings do not require a matching new encoder. The reuse column
applies only after all Stage 7 checks. Use DX10 typed variants where defined.

| DDS input | Canonical texels | Default 2D recipe | Eligible original blocks |
| --- | --- | --- | --- |
| RGBA8, BGRA8, BGRX8, DXT1/3/5, BC1/2/3/7 | RGBA8, X becomes opaque | Existing usage and alpha selection | BC1/3/7 on exact match |
| R8, R16 UNORM, ATI1/BC4 UNORM | G8 or G16 | Linear scalar R8 or R16 UNORM | None |
| RG8, ATI2/BC5 UNORM | RG8 | Linear RG8 data or explicit BC5 normal | BC5 normal on exact match |
| R16F, BC4/5 SNORM | R16F or RGBA16F with signed values | Linear float data, preserve channel meaning | None |
| BC6H unsigned or signed, RGBA16F | RGBA16F, missing alpha one | Linear RGBA16F | None |

- Preserve signed ranges and HDR. Reject non-finite samples. Fill absent
  color components with zero for vector data. Never infer a normal map from
  BC5 alone. Record normal convention and reconstruct Z only for an explicit
  normal recipe that requires it.
- Explicit caller or scene role wins over file hints. Data, normal and HDR
  stay linear. For color use explicit transfer, then DX10 typed transfer,
  then sRGB for legacy color. Report conflicting hints and persist effective
  settings. Treat legacy DXT1 transparency by decoded coverage across mips.
  Reject premultiplied and custom alpha modes including DXT2/4 until a
  conversion contract exists. Reject contradictory opaque declarations.
- Accept one base level or a complete chain to 1x1 (1x1x1 for volume).
  Generate missing levels only from base-only input under the family policy.
  Preserve supplied levels through build, including deliberately different
  lower levels. Reject partial chains. Array and 1D descriptors may be
  inspected but have no asset destination. Reject typeless, depth, planar,
  unknown mask layouts and incomplete cubes with actionable diagnostics.

## Stage 0 decisions and evidence

### Format and consumer audit

Audited Engine and Sandbox source and test roots at `ac35b9910`. Core
`ERawImageFormat` and Engine `ETextureSourceFormat` can already represent all
canonical texels above. Keep those enums free of BC and DXGI values. The
existing Core decoders do not parse DDS. The following limits apply **before**
implementation.

| Source or operation | Existing path | Required change |
| --- | --- | --- |
| RGBA8 | 2D supplied mips, cube faces, volume | Decode color blocks and masks. Extend cube and volume mip preservation. |
| G8/G16 | 2D gray expands to color for compression | Add explicit scalar outputs. Keep existing gray defaults. |
| RG8, R16F, RGBA16F | Volume recipes only among these DDS destinations | Admit 2D vectors and floats through validation, mip generation and payload mapping. |
| BC1/3/5 UNORM/7 | Desktop encoders. 2D and cube stable formats include these and their applicable sRGB variants | Add input decode and exact-match 2D reuse. |
| BC2, BC4, signed BC5, BC6H | GPU enums and Vulkan mappings only in this pipeline | Decode to the canonical rows. No new encoder or direct upload needed. |

`Texture2D.cpp` hardcodes RGBA8 in supplied-chain initialization. Route the
generalization through `InitLayered`. Share mappings between
`TexturePlatformFormat.h` and volume conversion while keeping separate family
allowlists. Preserve source schema 3, source format ordinals 0..9, source
kind, compression and gamma IDs, and usage 0..2. Keep payload schema 3,
dimension IDs 1..3, primary cooked GUIDs and the 32-slot mip ID stride.
[TextureDerivedData.h](../../../../Engine/Source/Runtime/Engine/Public/Texture/TextureDerivedData.h)
reserves stable formats 1..7 for BC, 8..10 for R8/RG8/RGBA8 and 11..13 for
R16F/RGBA16F/RGBA32F. Append R16_UNORM as 14. Reject unknown IDs. Never
serialize RHI ordinals. Keep existing payload bytes and keys for unchanged
recipes. Version new output policies separately.

- Layout call sites include RHI upload, VulkanTexture, MetalCommandContext,
  Engine texture output and derived data, TextureBCEncoder, Renderer RDG
  allocation and DurinEd preview. Keep the public RHI adapter and invalid
  zero layout. Extract its existing checked arithmetic into Core.
- Searches for raw image, source, usage, build, platform and pixel format
  symbols also found AssetMaintenance, TargetPlatform, AssetForgeBuiltins,
  StudioCubeGenerate, DurinAssetTool, RenderCore, Launch, ContentBrowser,
  MainFrame, MaterialEditor, TextureEditor, Mona and MonaImGui. Preserve
  existing UI-facing contracts. Tests span CoreTests, AssetTests, EngineTests,
  RHITests, RenderCoreTests and both backend test directories. No direct
  matches in Sandbox. Recheck consumers when changing shared APIs.

### Target selection and persistence

- Keep `ITargetPlatform::GetTextureFormat` responsible for profile selection.
  Engine passes immutable profile and intent to the recipe and validates
  stable output. Stage 4 removes the BC3 transparency inference in
  `TextureMipBuilder.cpp`. Carry source alpha independently of compression.
- Win64 Vulkan maps the entire matrix. Existing Vulkan sampling coverage
  includes BC1/3/5/7. MacOS Metal maps BC1/5/7 and the required raw outputs
  except R16_UNORM. Both desktop profiles currently request BC3 for alpha,
  yet MetalResourceDescriptors and MetalDynamicRHI omit it. Add BC3 linear
  and sRGB to translation and device checks, and R16_UNORM translation.
  Verify sampled/filterable support, staging pitch, mip readback and sRGB
  conversion on each backend. A mapping alone is insufficient.
- For both desktop profiles prefer the matrix output. Fall back from block
  retention to the regular recipe when incompatible. If a target lacks a
  required recipe format, fail before publication with profile and format.
  No implicit precision loss, device-dependent cook or runtime transcoding.
- Keep optional blocks in a separate versioned editor-only bulk attachment
  on Texture2D. Absence means legacy decoded-only behavior. Introduce the
  optional field through package versioning in Stage 7. Do not change
  FTextureSource schema just to retain BC bytes since its schema participates
  in source identity. Bind attachment version, layout, source hash and block
  digest. Revalidate on load. Limit combined stored source and retained bytes
  to 512 MiB and decoded source independently to 512 MiB. Check sums before
  allocation. Explicit retention over budget fails with required byte count
  and decoded-only guidance. No silent discard. Keep the 1 GiB recipe
  admission gate and 2 GiB platform payload ceiling separate.

### Input contract and fixtures

Use the [DDS layout guide](https://learn.microsoft.com/en-us/windows/win32/direct3ddds/dx-graphics-dds-pguide)
for header ordering. Generate the corpus from
[golden.py](../../../../Engine/Tests/Data/AssetImport/DDS/golden.py) with a fresh
output directory under `Build/` as its sole argument. `expected.json` describes
the expected samples and rejection categories. These are authored inputs,
independent of decoder output.

- Accept legacy 32-bit RGBA and BGRA masks in byte order with high alpha
  byte, plus BGRX with zero alpha mask. Require matching RGB and alpha flags.
  Accept L8/L16 with all luminance bits set and other masks zero. FourCC
  allowlist is DXT1/3/5, ATI1/2, BC4U/S and BC5U/S. Use DX10 for all other
  matrix formats. Reject numeric legacy D3DFMT and vendor aliases including
  BC6H/BC7L even where UE recognizes them. Treat legacy transfer as unknown.
- Default to tight layout. Accept an explicitly padded legacy raw top pitch
  only when it uniquely selects DWORD-aligned rows throughout the chain.
  For an equal tight and aligned top pitch use tight lower levels. Require
  exact total length. BC linear size, when supplied, must equal one top
  surface including its volume depth, excluding other faces. Reject
  conflicting pitch flags, trailing bytes and truncated chains.
- Use [Durin face order and orientation](../../../Runtime/Assets/Families/CubeTextures.md)
  directly, +X, -X, +Y, -Y, +Z, -Z, top row first, no implicit flips.
  The cube fixture identifies face, row and column in RGB. Resolve unknown
  alpha from pixels, straight alpha as stored and opaque only after checking
  alpha. X is always opaque. Default BC5 to linear data. Explicit normals
  take R as X and G as Y with positive green, no DXT5nm swizzle. Map UNORM
  to [-1,1] and reconstruct positive Z from max(0, 1-X²-Y²) by square root
  when needed. A requested Y inversion is a transform and prevents reuse.

### Decoder qualification

Select [bcdec 0.985](https://github.com/iOrange/bcdec/blob/80859ed3b7afb1c527a2a99d70c61457bea72d0c/bcdec.h)
under its MIT option. Preserve the copyright and permission notice in
redistribution. Pin that commit via the direct-source bootstrap model in
Stage 3, verifying `bcdec.h` SHA-256
`134520764d96f70a27db814173616c89ad85db95fbd3328417c7a8c77e7ca189`.
The existing pinned bc7enc_rdo exposes BC1/3/4/5/7 unpackers but lacks
BC2, signed BC4/5 and BC6H. Keep it as encoder and independent BC7 oracle.
No dependency was added to the engine during qualification.

- Use one private C++20 implementation unit with BCDEC_BC4BC5_PRECISE.
  Require signed plain char for its signed endpoint casts and disable strict
  aliasing locally on Clang. Use aligned typed output scratch. Admit exactly
  8 bytes for BC1/4 or 16 for the others before calling the unchecked block
  API. Pitch counts output elements for float and half functions. Use float
  for signed BC4/5 and half RGB for BC6H. Reject reserved BC6H/7 modes
  before decode. Clip edge pixels when copying out.
- Golden values use hand-packed BC endpoints, the
  [BC6H mode 11 layout](https://learn.microsoft.com/en-us/windows/win32/direct3d11/bc6h-format)
  and [BC7 mode layouts](https://learn.microsoft.com/en-us/windows/win32/direct3d11/bc7-format-mode-reference).
  Require exact bytes and half bits on these vectors, including signed
  saturation and intermediate HDR endpoints. For wider independent tests
  allow one 8-bit step on interpolated BC1..5, one half ULP step after
  signed float conversion, exact BC6H half bits and exact BC7 bytes.
- Windows x64 standalone probe under `Build/DDSStage0`, MSVC 14.44 /O2,
  Python 3.13. Two generations of 32 DDS files and expectations matched.
  Checked header lengths, payload sizes, mask and face markers. All 304
  texels in 19 typed blocks matched with intact output guards. Compared
  BC7 against bc7decomp /Od on 256 blocks per mode, all 2,048 matched.
  Python Random(12345) used one getrandbits(127-mode) per block above
  the unary mode prefix, then 512 randbytes blocks per DXGI code
  71,74,77,80,81,83,84,95,96,98 in order. All 5,120 MSVC and Clang 17.0.2
  / x64 results matched. Random input checks measure agreement only.
  Clang also emitted an arm64-apple-macos13 object. Apple Clang execution,
  full decoder mode coverage, parser bounds and GPU tests remain later gates.

## Implementation Stages

### Stage 0: Freeze contracts and qualify dependencies

Depends on the baseline above. Resolve these decisions before public API work.

- [x] Inventory existing Core, RHI, source, recipe and payload mappings and
  all Engine and Sandbox consumers. Record gaps by decode, family, encode,
  upload and sampling capability. Identify persisted IDs that must stay stable.
- [x] Select a portable CPU BC decoder after checking existing dependencies,
  redistribution, deterministic output, signed endpoints, BC6H accuracy,
  BC7 modes, bounds and supported toolchains. Record version and independent
  test-vector provenance. Keep any new dependency private and reproducible.
- [x] Pin supported legacy masks, pitch conventions, cube face orientation,
  alpha defaults, normal swizzles and target fallback profiles in fixture
  expectations. Decide the stored-byte budget and migration strategy for
  optional block retention before committing a schema change.
- [x] Exit with a reviewed matrix, decoder decision, small reproducible golden
  corpus and per-stage test ownership. Report missing decoder coverage or
  incompatible persistence requirements with evidence, impact and options.
  Record changed decisions here before narrowing any gate.

### Stage 1: Unify checked storage layout

Depends on Stage 0. Establish one implementation of block arithmetic.

- [x] Compute block counts, tight row pitch, slice size, mip offsets and total
  bytes with checked arithmetic before narrowing. Separate file pitch from
  GPU staging alignment. Use ceil division and at least one block per axis
  for positive sub-block dimensions. Shrink volume depth only.
- [x] Migrate overlapping RHI layout calculations and texture payload size
  checks. Preserve existing IDs and public behavior for valid layouts.
- [x] Exit when Core and RHI tests agree on all mapped formats, including
  1x1, 3x5, 7x9, long thin chains, zero dimensions and overflow. A 7x5
  BC1 level consumes 32 tight bytes and BC7 consumes 64.

### Stage 2: Parse and validate DDS containers

Depends on Stage 1. Deliver allocation-bounded inspection without pixel decode.

- [x] Read little-endian fields explicitly. Validate magic, header sizes,
  flags, masks, DX10 dimensions, face bits, array counts, depth and mip
  bounds. Distinguish invalid data from recognized unsupported encodings.
- [x] Index layer, face, mip and depth ranges in file order. Verify every
  span against captured length before use. Accept only documented pitch
  variants, remove row padding on read and reject ambiguous layouts. Cap
  descriptor count before allocating the index. Header inspection alone
  never authorizes publication.
- [x] Exit with table-driven positive and negative fixtures for both headers,
  every accepted alias, truncated headers and final blocks, conflicting
  shape flags, bogus pitch, extreme counts and offset wrap. Return owned
  errors with field or subresource context and no partial result.

### Stage 3: Decode and normalize subresources

Depends on Stage 2 and the selected decoder. Deliver canonical mip views.

- [x] Implement the matrix, channel reorder, edge cropping, transfer and
  alpha metadata propagation. Keep block decoding independent of usage.
  Check aggregate decoded bytes before allocating output. Decode directly
  into final ranges where practical and bound scratch by a row or block set.
- [x] Compare against independent expected pixels for every row, signed
  extrema, BC1 cutouts, alpha gradients, BC7 modes, HDR over one, padded
  rows and asymmetric edge blocks. Set per-format numeric tolerances in
  Stage 0. Require exact channel order and mip boundaries.
- [x] Exit when malformed inputs and limit failures release
  buffers, publish nothing and preserve existing PNG/JPEG/TGA/HDR results.

### Stage 4: Complete the Texture2D pipeline

Depends on Stage 3. Establish a rebuildable decoded path for every matrix row.

- [x] Extend the existing source translation and layered initialization
  boundary to carry all levels and effective semantics. Preserve immutable
  snapshot provenance. Keep existing grayscale import defaults intact with
  explicit scalar and vector output settings for the new recipes.
- [x] Extend family validators, mip filters, recipe output, payload codecs
  and upload checks together. Preserve finite signed and HDR values, use
  linear-light filtering for sRGB color, and normalize generated normals.
  Validate target support before cook. Fail unsupported profiles explicitly.
- [x] Route direct import and replacement through existing task, build and
  owner-thread completion paths. Check cancellation around synchronous decode
  and build calls and discard canceled results before publication. Test the
  DDS path at those boundaries. Include output-affecting settings, profile
  and recipe versions in keys. Keep source paths and lossless storage choices
  out. Reject stale completions and retain prior state on failed replacement.
- [x] Exit after save, remove original input, reload, cold build, warm DDC
  hit, cook and runtime sample on a supported backend. Compare each mip
  against expected values with compression tolerances. Test corrupt cache,
  changed settings, reimport with changed bytes, canceled builds and old
  packages. Require no file read during rebuild and no editor source in cook.

- [x] Share detached preparation across first import and both reimport paths.
  Keep recipe checks and candidate publication in Engine. Return the terminal
  diagnostic to the caller without exposing private compiler types.

### Stage 5: Extend cube and volume families

Depends on Stage 4. Share source translation while retaining shape policy.

- [x] Admit a single complete square cube in the RGBA8 canonical subset and
  one 3D texture in the existing volume source formats. Transpose DDS face
  chains into family order and shrink depth per mip. Reject other combinations
  before asset creation. Preserve current panorama and slice-stack workflows.
- [x] Extend cube and volume initialization, build validation and recipes to
  consume supplied chains. Use existing generation only for base-only input.
  Include shape and every level in identity. Exercise direct reimport.
- [x] Exit with orientation markers on all six faces, unique mip colors and
  depth ramps surviving reload, cook and GPU sampling. Test missing faces,
  mismatched flags, non-square cubes, odd depth and truncated last slices.

### Stage 6: Integrate headless FBX references

Depends on Stage 4. Can proceed independently of Stage 5.

- [x] Admit supported external and compressed embedded 2D DDS in the Assimp
  adapter, encoding validation, source capture, output planning and detached
  build. Keep path containment, byte limits and cancellation. Retain glTF
  MIME rules. Reject unsupported derivations before staging any packages.
- [x] Share effective settings with direct import. Deduplicate identical
  source and usage combinations while separating transfer, sampler and
  derivation variants. Preserve one-time scene import semantics.
- [x] Exit with a small synthetic FBX referencing shared diffuse DDS,
  embedded DDS and a missing or malformed sibling. Verify output counts,
  relative references, matching direct-import results, cook and atomic
  failure. Exercise conflicting roles through normalized scene tests without
  widening FBX material support.

### Stage 7: Preserve compatible BC blocks through builds

Depends on Stages 4 and 5. Limit initial reuse to 2D. Keep decoded source
authoritative for editing and portable rebuilds.

- [x] Add explicit opt-in preservation of a validated immutable block stream
  and layout alongside decoded source in editor packages. Version the reader
  and writer. Old packages default to decoded builds. Bind retained bytes to
  source identity and invalidate them on edits or replacement. Verify
  integrity before use and exclude retained data from cooked packages.
- [x] Have one pure eligibility check require a complete chain, exact target
  format, transfer, channel and alpha semantics, supported profile and no
  required filtering, coverage changes, swizzle or other pixel transform.
  Resolve eligibility before key creation. A valid mismatch selects the
  standard recipe with an observable reason. Corrupt retained data fails
  validation. Never read the original file to recover missing bytes.
- [x] Key reuse by mode, block digest, layout, profile and algorithm version
  in addition to the effective recipe identity. Two streams decoding to the
  same pixels may produce different output bytes. Keep decoded-only keys
  independent of retained bytes. Validate reused output like encoded output.
- [x] Exit with byte-exact mip comparisons after cache eviction, save/reload
  and cook. Demonstrate zero encoder calls on reuse, deterministic fallback
  on every disqualifier, no alias across distinct streams, invalidation on
  reimport and rejection of tampered side data. Report storage overhead.

### Stage 8: Qualify and publish contracts

Depends on Stages 5 through 7. Close only with reproducible evidence.

- [x] Exercise the full matrix with tiny generated files and bounded stress
  inputs. Test just below and above the 512 MiB stored and decoded source
  limits using layout tests before large allocations. Account for retained
  blocks, captured bytes, scratch and output separately. Measure peak live
  bytes against the current 1 GiB 2D recipe admission estimate. Adjust
  admission before enabling any path that exceeds its reservation.
- [x] Run headless regressions for existing texture families and scene formats,
  editor-free cooked loading, supported backend uploads and unsupported
  profile diagnostics. Verify no UI dependencies were introduced.
- [x] Publish implemented contracts in [Core](../../../Runtime/Core/ImageCodec.md),
  [textures](../../../Runtime/Assets/Families/TextureSystem.md),
  [cubes](../../../Runtime/Assets/Families/CubeTextures.md),
  [volumes](../../../Runtime/Assets/Families/VolumeTextures.md) and
  [import](../../../Editor/Architecture/Assets/AssetImportFramework.md).
  Update RHI and module ownership documentation for changed boundaries.
- [x] Record tested revisions, configurations, fixtures, target selections,
  raw evidence locations, remaining platform gaps and applicability to final
  inputs in Current Status. Validate documentation and close the plan only
  once required gates have passed.

## Validation and escalation

Follow [build](../../../Agents/BuildAndRun.md) and [test](../../../Agents/Testing.md)
workflows. Use ImageCodecTests and RHITransferValidationTests in Stage 1,
ImageCodecTests in Stages 2 and 3, TextureTests, TextureCompressionQualificationTests
and TextureCookIntegrationTests in Stages 4 and 5, SceneImportTests in Stage 6
and TextureTests plus DerivedDataTextureQualificationTests in Stage 7.
Stage 8 consolidates these results with VulkanRHIIntegrationTests and
MetalRHIHeadlessTests on their respective hosts. Add missing cases in the
owning stage. Recheck registration when selecting targets.
Cover affected Engine and Sandbox consumers of changed public APIs. Expand
to a full build if foundational header or dependency changes prevent bounded
coverage. Select full tests independently by affected behavior.

At each stage report a blocking dependency, incompatible existing contract,
unavailable backend or exceeded budget as soon as observed. Include the
reproducer, affected gate, recommended action and any decision needed. Continue
independent work. A skipped backend, substituted decoder or dropped format
cannot count as a passing gate.
