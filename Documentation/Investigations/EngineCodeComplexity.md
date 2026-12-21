# Engine Code Complexity

**Status:** Open

**Last reviewed:** 2026-12-21

## Scope And Verdict

The remaining findings are P2 and P3. The smallest independent cleanup is
the unread level editor field. [Deferred primitive recreation](../Runtime/Rendering/Scene/SceneRepresentation.md#deferred-primitive-recreation)
removed the incremental slot setter that retired commands before rejecting
a binding. [World collection publication](../Runtime/Rendering/Materials/MaterialSystem.md#world-scoped-parameter-collections)
packs each dirty collection once at render submission.

Cloud Vulkan and [qualification tests](../../Engine/Tests/Native/EngineTests/Private/VolumetricCloudQualificationTests.cpp)
now use the [production RDG passes](../../Engine/Source/Runtime/Renderer/Private/Renderers/VolumetricCloudRendering.cpp).
The complete route executes one graph per frame. Tests extract the outputs
they inspect and read production telemetry. This removes four standalone
execution paths, caller-owned target wrappers and a copy counter that
always returned zero. The separate CPU integrator and slab solver only
exercised their own tests. [Vulkan coverage](../../Engine/Tests/Native/EngineTests/Private/VolumetricCloudVulkanTests.cpp)
now checks the rendered transmission for cameras below, inside and above
the layer. See [qualification](../Runtime/Rendering/Features/VolumetricCloudLightingAndShadows.md#qualification)
for timing and memory coverage.

The asset tool removed `stage-info` in `c457aa9b8`. The two import dialogs
share material editing and submission through `SceneImportDialogState`
in `46001df83`. The [ISM migration](../Plans/Archive/2026-12/InstanceDataPipeline.md)
in `dbf438e21` addressed both repeated full-batch validation and structural
replacement for single-channel edits. The old three-pass inverse count no
longer describes component publication.

This is a static survey using the [code quality principles](../Development/Standards/CodeQuality.md).
The inventory covers tracked engine files at `5a622ad1e`. Only selected candidates received
call-site review. Counts describe search coverage, not defect rates or time
spent at runtime. The original survey did not include runtime measurements.

| Area under Engine | Files | Physical lines |
| --- | ---: | ---: |
| Source/Runtime | 1,556 | 253,684 |
| Source/Editor | 676 | 94,318 |
| Source/Developer | 152 | 15,925 |
| Source/Programs | 89 | 16,297 |
| Plugins | 30 | 2,554 |
| Shaders | 65 | 5,049 |
| Tests | 609 | 295,589 |
| Scripts | 7 | 511 |
| CMake and root CMakeLists.txt | 8 | 96 |
| **Total** | **3,192** | **684,023** |

### Reproduction and limits

At the recorded revision, list tracked files with
`git -c safe.directory=<absolute-checkout-path> ls-files Engine`. Exclude
`Engine/Content`, `ThirdParty` and `External`. Include `.cpp`, `.mm`, `.h`,
`.inl`, `.py`, `.slang`, `.cmake`, `.bat` and `CMakeLists.txt`. Count decoded
lines including blanks and comments. Group Source by its next directory.
Tests inside Programs stay in Programs. Sandbox and RoadWeaver are outside
the inventory.

To reproduce the candidate search, group calls and declarations matching
`Validate\w+\(` by name. Inspect private Boolean declarations with few
identifier references, distinguishing assignments from reads. For copies,
compare windows of 12 trimmed lines totaling over 240 characters after
skipping blanks and lines starting with `#`, `//`, `/*` or `*`. Confirm matches
in the original files. The exact spans below retain blank lines and ignore
leading and trailing whitespace only.

These searches miss renamed copies, indirect calls and generated behavior.
An identifier count cannot establish reachability. File length alone did
not qualify a finding. No independent issue was confirmed in Scripts or CMake.

## Verified Findings

The following findings remain open. Priority reflects the value
of investigating a change, independent of its implementation cost. P1 covers
repeated work on a traced path or observed disagreement. P2 covers repeated
maintenance of a shared rule. P3 covers small cleanup or uncertain payoff.
The alternatives and verification examples below remain proposals.

### P2 — Cloud passes encode the same intersection rules

[Spatial](../../Engine/Shaders/Slang/VolumetricCloud.slang) lines 45–63 and
[temporal](../../Engine/Shaders/Slang/VolumetricCloudTemporal.slang) lines
30–48 repeat world reconstruction and layer intersection. Both use the
same near-horizontal threshold, inclusive height bounds and distance clamp.
The first pass samples the volume and the second uses the interval for
[temporal reconstruction](../Runtime/Rendering/Features/VolumetricCloudTemporalReconstruction.md).
Changing only one could produce different eligibility near the horizon.
No visual mismatch was established.

**Candidate.** Consider sharing just the math with explicit matrix and layer
inputs. Compare rays on both layer boundaries, either side of the threshold,
and beyond the distance limit across shader variants. Keep each pass's
resource bindings and history policy separate.

### P2 — Cloud body and shadow duplicate the density model

[Spatial](../../Engine/Shaders/Slang/VolumetricCloud.slang) and
[shadow](../../Engine/Shaders/Slang/VolumetricCloudShadow.slang) separately
compute height falloff, coverage and detail erosion. Share the density
calculation while keeping the camera and orthographic ray intervals separate.
Check visible density and receiver occlusion with the same weather inputs.

### P2 — Material rendering tests duplicate scene setup

[Collection qualification](../../Engine/Tests/Native/EngineTests/Private/MaterialCollectionRenderQualificationTests.cpp)
lines 53–88 and 90–124 match [Vulkan rendering](../../Engine/Tests/Native/EngineTests/Private/MaterialRenderingVulkanTests.cpp)
lines 1833–1868 and 1870–1904. The duplicated setup builds declarations,
snapshot values and red/green worlds. The Vulkan case additionally exercises
proxy retirement during invalidation.

**Candidate.** Share the input construction if both tests can keep explicit
world lifetimes and separate expectations. Preserve the different command
sequences and [qualification conditions](../Development/Build/NativeTestQualification.md).
Check each case in isolation for independent setup and teardown.

### P3 — Level editor records an unread activity flag

[FLevelEditorToolkit.h](../../Engine/Source/Editor/LevelEditor/Private/FLevelEditorToolkit.h)
declares `bWasActive` at 165. [OnDrawToolkit](../../Engine/Source/Editor/LevelEditor/Private/FLevelEditorToolkit.cpp)
writes it at 397 but uses the current argument and focus at 423. Searching
`bWasActive` across Engine, Sandbox and RoadWeaver finds only the declaration
and assignment. No previous-frame decision reads the stored value.

**Candidate.** Remove the field and assignment together. Keep current-frame
focus handling. Check [toolkit lifetime](../Editor/Architecture/Framework/AssetEditors.md)
by switching tabs, refocusing a floating window and reopening the editor.

### P3 — Shader target encoding has two copies with distinct schema owners

[ShaderBuild](../../Engine/Source/Developer/ShaderBuild/Private/ShaderSharedOutput.cpp)
lines 57–74 and [RenderCore](../../Engine/Source/Runtime/RenderCore/Private/Shader/ShaderCompiledOutput.cpp)
lines 17–34 match. Both serialize four target tags and two digest halves.
The outer records independently check the shared output schema and package
payload version. [Shader cache ownership](../Runtime/Rendering/Shaders/ShaderCache.md)
allows those containers to evolve separately.

**Candidate.** Verify that the target byte layout must evolve together
before sharing a codec. Otherwise keep the copies. Compare fixed bytes,
truncation, target mismatch and version rejection for each container.
Preserve independent validation at both read boundaries.

### P3 — Water queries recheck editable geometry

[Lake and ocean queries](../../Engine/Plugins/Water/Source/Water/Private/WaterBodyComponent.cpp)
at 293–324 validate rings that setters already checked. Validation visits
vertices for finiteness and area before containment traverses edges.
[Zone mesh generation](../../Engine/Plugins/Water/Source/Water/Private/WaterZoneMesh.cpp)
calls `QueryBase` inside polygon processing at 257. Repetition depends on
the number of polygons and candidate bodies.

**Constraint.** [Boundaries and exclusions](../../Engine/Plugins/Water/Source/Water/Public/WaterBodyComponent.h)
are editable reflected properties. Setter checks alone give no guarantee for
loaded or edited data. Retain guards unless a [water](../Runtime/World/WaterSurfaces.md)
operation can prove stable inputs throughout a batch. Measure repeated
queries first. Check degenerate rings, edits, undo and reload before
considering any longer-lived state.

## Engine and Renderer Publication

**Status:** Open. **Last reviewed:** 2026-12-21.

This follow-up traces component changes through [Scene.cpp](../../Engine/Source/Runtime/Renderer/Private/Scene.cpp)
to proxy state, retained commands, [GPUScene.cpp](../../Engine/Source/Runtime/Renderer/Private/GPUScene.cpp)
and hit testing. Priorities use the
same criteria as the survey. The traces establish source-level work and
ordering. They do not establish frame cost, cache miss frequency or visual bugs.

### Which changes reach which consumers?

| Input | Where changes collapse | What survives to the render side |
| --- | --- | --- |
| Component transform | Scene.cpp 920–934 overwrites the pending matrix per scene info. Lines 631–656 skip detached or unchanged entries before attachment. | World bounds, uniform and GPU transform update. Validity or winding changes also retire commands. |
| Primitive custom floats | [PrimitiveComponent.cpp](../../Engine/Source/Runtime/Engine/Private/Components/PrimitiveComponent.cpp) 69–77 skips equal values. Direct scene calls bypass this comparison. | Each delivered write updates the proxy and attempts a fallback uniform update. A pure primitive-data dirty mask skips instance work. |
| ISM custom floats | [Deferred publication](../Runtime/Rendering/Scene/SceneRepresentation.md#deferred-instance-publication) gathers final values for touched rows. Structural changes supersede patches. | Scene.cpp 954–983 queues payload updates by stable ID for accepted patches. Only full replacement refreshes bounds here. |
| Spline deformation | [SplineMeshComponent.cpp](../../Engine/Source/Runtime/Engine/Private/Components/SplineMeshComponent.cpp) 401–415 submits parameters with conservative bounds. | Each accepted write updates the spline uniform, clears geometry bindings and refreshes bounds. Submission order matters. |
| Material slot | [Component assignment](../../Engine/Source/Runtime/Engine/Private/Components/MeshComponent.cpp) skips identical overrides. The World coalesces proxy recreation. | A new proxy resolves all slots at publication. Existing material parameter updates remain independent. |
| World collection | Equal overrides skip updates. World publication packs the final values of each dirty collection. | Scene keeps the latest payload and reuses a compatible uniform. |

**Lifetime boundary.** Scene removal erases ID membership immediately on the
render thread but retains the detached info through the pending transform
drain (Scene.cpp 902–917, 631–656). A replacement can reuse the ID. The old
transform points to the old info. GPUScene additionally stamps queued work
with a slot generation and checks it during queue processing at 282 and 348–352. Keep both protections.
[GPUSceneTests.cpp](../../Engine/Tests/Native/EngineTests/Private/GPUSceneTests.cpp)
2278–2319 exercises coalescing, removal and reuse.

### P2 — Hit testing records some attempts as changes

Scene.cpp advances the hit revision before checking visibility equality
(891–897), target membership for custom data (944–949),
spline acceptance (995–999) and collection presence on removal
(255–259). Transform and ISM updates advance it after their guards.
[HitProxyRenderer.cpp](../../Engine/Source/Runtime/Renderer/Private/Renderers/HitProxyRenderer.cpp)
71–88 and 184–188 include the revision in the lookup key. Thus repeating
visibility alone can change the key with unchanged scene contents.

**Candidate.** Establish whether the revision promises request ordering or
visible change. Start with an identical visibility write on a stable,
non-frame-dependent view. Compare cached map reuse and picked IDs with a real
visibility toggle. Include the missing-target spline sequence in
[RendererSceneContractTests.cpp](../../Engine/Tests/Native/EngineTests/Private/RendererSceneContractTests.cpp)
2898–2930. Keep ordered accepted writes and replacement isolation.

### P2 — Some value checks repeat while others strengthen admission

- [Instance validation](../../Engine/Source/Runtime/RenderCore/Public/Rendering/InstancedStaticMeshRenderData.h)
  checks matrix finiteness immediately before [TryInverse](../../Engine/Source/Runtime/Core/Public/Math/Operations.h)
  324–335 checks it again. This local predicate is a narrow removal candidate.
  The [scene transform](../../Engine/Source/Runtime/Engine/Public/Rendering/PrimitiveSceneTransform.h)
  20–28 also checks float representability. Failure at [proxy grouping](../../Engine/Source/Runtime/Engine/Private/Rendering/InstancedStaticMeshSceneProxy.cpp) lines 97–98
  suppresses grouping while keeping individual collection available.
  Compare singular, nonfinite and double-invertible but float-invalid inputs.
- [Primitive custom data](../../Engine/Source/Runtime/RenderCore/Public/Rendering/PrimitiveCustomData.h)
  validates the written span. Direct callers can still supply arbitrary
  arrays. Scene.cpp 942 checks all 32 floats, captures by value, then
  ignores the proxy setter's repeated validation result at 947. Consider
  simplifying this handoff only if other setter callers remain protected.
  Compare nonfinite direct calls, partial edits and initial proxy creation.
- [MeshBatch.h](../../Engine/Source/Runtime/Engine/Public/Rendering/MeshBatch.h)
  203–211 and [MeshBatchValidationCache.h](../../Engine/Source/Runtime/Engine/Public/Rendering/MeshBatchValidationCache.h)
  17–35 duplicate bounds and channel predicates in alternative branches.
  Share the predicate if practical. Keep the cache's exact value comparisons.
  Repeat a batch ID with changed bounds or nonfinite channels and compare
  cached and uncached rejection. These branches do not run in series.

### P3 — Light and cloud registries repeat admission under assertions

Scene.cpp 128–139 and 202–212 retain a raw component token after accepting
ownership transfer. The scene checks lifecycle, proxy and descriptor at
1075–1084 and 1166–1171. Registry insertion checks the descriptor again
under `check` at 1044 and 1106. Keep runtime admission separate from
configuration-dependent diagnostics. Duplicate membership and packed light
indices are render-thread facts. Exercise rejected creation, queued removal
and repeated registration before changing token handling. The registry
implementations also differ in removal order, so similarity alone gives
little reason to unify them.

## Checks Worth Keeping

- [TimerManager](../../Engine/Source/Runtime/Engine/Private/Engine/TimerManager.cpp)
  clears a slot on cancellation, but queued entries retain shared ownership.
  Activity and revision still matter after callback execution at 253–256.
  Slot presence cannot replace both checks.
- [DynamicRHI](../../Engine/Source/Runtime/RHI/Private/DynamicRHI.cpp),
  [Vulkan](../../Engine/Source/Runtime/VulkanRHI/Private/VulkanTexture.cpp)
  and [Metal](../../Engine/Source/Runtime/MetalRHI/Private/MacOS/MetalDynamicRHI.cpp)
  each call `ValidateBufferViewDesc` in buffer-view creation. Backend
  overrides are alternative implementations. Counting the three sites as
  successive checks on one request would overstate duplication.
