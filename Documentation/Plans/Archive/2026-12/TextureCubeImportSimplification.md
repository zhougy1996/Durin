# TextureCube Import Simplification Plan

Summary: Remove repeated source selection and split publication from TextureCube import while preserving DDS, six-face and panorama behavior.

Last reviewed: 2026-12-26

Status: Archived
Completed: 2026-12-26

## Current Status

Stages 0 through 3 completed on 2026-12-26. See
[Cube Textures](../../../Runtime/Assets/Families/CubeTextures.md) for publication
and provenance rules.

- Baseline `bf59919aa` (production sources unchanged from `c2c9baf07`) passed
  both targets before and after adding missing compatibility cases. The
  registered target for the EngineTests texture sources is `TextureTests`.
  Existing tests cover detached builds, six-face order, panorama settings,
  source reload, tail alpha and Volume. Detached validation and non-import
  callers still need their build inputs.
- The old face and panorama paths allocated and validated import data
  after installing pixels. More directly, `DPackage::MarkDirty` broadcasts
  synchronously even for an already dirty package. Listeners could see
  stale provenance, and those two paths marked dirty twice. The existing
  build context can defer this notification. No Engine API change was needed.
- Removed `FCapturedCubeSource` and its duplicate path and hint state,
  separate face and panorama rebuild routines, late metadata publication
  and parallel stored-path and explicit-path dispatch. The two handler
  overrides remain required by the editor. They share one implementation.
  DDS keeps its pre-creation validation and cancellation shared with Volume.
  Private functions share capture and Cube publication across both readers.
- Production diff against baseline adds 191 lines and removes 289. Tests
  add 92 and remove 12. No new persistent state, public API or build pass.
- Final code and fixtures on top of `bf59919aa` passed `TextureTests` and
  `TextureImportWorkflowTests` together on Windows MSVC x64,
  `Win64-Debug-DurinEditor` (2/2, 2026-12-26, 19:46 local). New coverage
  includes missing hints and roles, incompatible overwrite, count and
  dimension errors, cancellation, stored DDS reimport, package observers
  and preservation of clean state on decode and build rejection. Subsequent
  documentation edits do not affect these inputs.

The [DDS import plan](../../TextureFormatAndDDSImport.md) retains its Metal gate.
This work covers Cube only. Preserve Volume behavior in shared DDS code.
Defer Texture2D, scene transactions, new UI support and registry changes.

## Goal

Use the existing import record to answer which files to read. Use the
existing Cube source and settings to answer what to build. Keep these two
decisions separate even when they produce the same layout.

| Existing source roles | Files in import order | Engine layout |
| --- | --- | --- |
| `dds` | One cube DDS | `SixFaces` |
| Existing six face roles | Six images in `FaceRoles` order | `SixFaces` |
| `panorama` | One panorama | `EquirectangularPanorama` |

AssetForgeBuiltins owns file selection, capture, decoding and import records.
Engine owns Cube source initialization, build and resource updates. Keep
file roles and extensions out of Engine. Follow the
[Texture System](../../../Runtime/Assets/Families/TextureSystem.md) for source
identity, settings and derived data.

Prefer deleting branches and moving checks before mutation. Use local
functions and existing types. Avoid a persisted source kind, a second
payload hierarchy, a generic transaction, or a new public build/commit pair.
If a change only moves a decision behind a wrapper, drop it.

## Implementation Stages

### Stage 0: Establish the Cube behavior baseline

- [x] Trace creation, overwrite, stored-path reimport and explicit replacement
  through `TextureCubeImport.cpp`, `TextureDDSImport.cpp` and
  `TextureCubeBuild.cpp`. Identify callers of detached validation and
  non-import builds before removing any inputs.
- [x] Map existing `TextureTests` coverage in `TextureCubeTests.cpp`,
  `SingleAssetImportTests.cpp` and `TextureFailureTests.cpp` to the table.
  Add only missing observable cases. Include a one-file DDS and six images
  with the same layout, incomplete hints with explicit replacement, and
  rejection of incompatible overwrites. Distinguish missing hints from
  missing roles. Preserve supported legacy fallback behavior.
- [x] Record the passing baseline and any exposed gaps. Identify which
  operations can still fail after the first live asset change. Proceed when
  the expected outcome for each affected path is clear.

### Stage 1: Remove duplicate Cube reimport dispatch

- [x] After Stage 0, derive required roles once per operation from existing
  provenance and layout. Reuse the same rule for overwrite compatibility
  and capability checks. Keep DDS header inspection at file admission.
- [x] Let stored-path reimport resolve hints in role order and explicit
  replacement supply paths directly. Route both through one Cube execution
  path. Remove duplicate role walks, file-count branches and repeated DDS
  selection. Reuse DDS capture and cancellation without resolving paths
  twice or copying Volume logic into Cube.
- [x] Verify all three input forms, wrong counts, unavailable hints, settings
  preservation and single completion on failure or cancellation. Finish
  when only path acquisition differs between the two entry points and
  neither repeats format dispatch.

### Stage 2: Finish fallible preparation before updating the Cube

- [x] After Stage 1, prepare and validate provenance from the same captured
  bytes used for decoding. Secure any required import-data object before
  replacing live state. Remove late validation in `PublishCubeImportData`
  and redundant dirty marking while respecting the build context.
- [x] Reuse the existing Cube build input for DDS and ordinary faces.
  Keep panorama validation and conversion in their current owner. Use
  one successful Cube update sequence for the three inputs. Keep the
  detached validation path free of asset writes and avoid a second build.
- [x] Check whether existing Engine publication exposes new pixels with old
  provenance to observers. If ordering requires an Engine change, record
  the concrete observer and adjust the existing operation in place. Search
  all workspace consumers before changing a shared signature. Remove
  superseded paths in the same change.
- [x] Verify successful replacement updates source, settings, platform
  data and provenance together. On malformed input, cancellation before
  publication or failed build, verify the previous asset and dirty state
  survive. Keep save failure separate. Exercise reachable failures through
  existing boundaries without adding production test hooks.

### Stage 3: Verify the reduction and stop at Cube

- [x] After Stage 2, compare against the baseline. List removed decisions,
  fields and entry points, plus the production diff separately from tests.
  Account for any added state or API with a concrete caller. Remove
  forwarding helpers and unused compatibility paths.
- [x] Verify face order, mip chains, tail alpha, sRGB overrides, panorama
  settings and saved provenance after reload. Include Volume regression
  coverage if shared DDS code changed. Follow the [test workflow](../../../Agents/Testing.md)
  and [build workflow](../../../Agents/BuildAndRun.md) for affected consumers.
- [x] Record tested revision, selection, results and applicability to final
  inputs. Update owning documentation if a lasting contract changed.
  Close when one source-selection rule and one Cube update sequence remain,
  with no new serialized state or duplicated format policy. Leave any
  cross-family extraction for a separately demonstrated need.
