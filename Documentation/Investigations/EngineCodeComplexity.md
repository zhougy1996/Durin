# Engine Code Complexity

**Status:** Open

**Last reviewed:** 2026-12-20

## Scope And Verdict

At `5a622ad1e`, the strongest opportunity to simplify a runtime contract is
instance publication. A normal update can validate the same records three
times, yet direct scene callers can still supply unchecked data. The smallest
independent cleanup is an unread editor field. The clearest example of rules
already diverging is the asset tool's command inventory. The
[Engine and Renderer follow-up](#engine-and-renderer-publication) traces
what survives the command queue and where CPU work precedes upload filtering.
The smallest local opportunity in those paths is reusing an already built
material collection snapshot.

This is a static survey using the [code quality principles](../Development/Standards/CodeQuality.md).
The inventory covers tracked engine files. Only selected candidates received
call-site review. Counts describe search coverage, not defect rates or time
spent at runtime. No build, benchmark, or interactive reproduction was run.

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

All entries are open at the review date above. Priority reflects the value
of investigating a change, independent of its implementation cost. P1 covers
repeated work on a traced path or observed disagreement. P2 covers repeated
maintenance of a shared rule. P3 covers small cleanup or uncertain payoff.
The alternatives and verification examples below remain proposals.

### P1 — Instance publication repeats content validation

For a changed, valid batch on a registered component with a live matching
proxy, [publication](../../Engine/Source/Runtime/Engine/Private/Components/InstancedStaticMeshComponent.cpp)
checks the input at line 22, copies it, and forwards the snapshot.
[Scene submission](../../Engine/Source/Runtime/Renderer/Private/Scene.cpp)
checks it at line 964. The queued command calls
[the proxy setter](../../Engine/Source/Runtime/Engine/Private/Rendering/InstancedStaticMeshSceneProxy.cpp)
which checks it again at line 28. An unchanged batch stops at the component.

Each [validation](../../Engine/Source/Runtime/RenderCore/Public/Rendering/InstancedStaticMeshRenderData.h)
constructs an ID set and attempts an inverse per valid transform. At the
4,096-record limit this path alone can attempt 12,288 inverses across the
three checks. This is a source-derived count. Frame-time impact is unknown.

The public alias permits any shared pointer to a const vector, including
one with a writable alias. [GPUScene tests](../../Engine/Tests/Native/EngineTests/Private/GPUSceneTests.cpp)
call the scene directly with populated, empty and null inputs at lines
2144–2157. Deleting the two later checks would leave an unchecked entry.

**Candidate.** Compare a constrained, owning snapshot with keeping validation
at each raw entry and using a narrower internal handoff. Preserve the
[instance contract](../Runtime/Rendering/Materials/MaterialCustomData.md#stable-staticmesh-instances),
including rejection of an invalid batch as a unit. Target lookup at execution
still handles unregistration. Content validity cannot establish target lifetime.

**Verify.** Extend the cases in [MaterialCompilerTests](../../Engine/Tests/Native/EngineTests/Private/Materials/MaterialCompilerTests.cpp)
around lines 408–428 with prior-state preservation, direct malformed input,
load, clear, and removal before command execution. Compare changed and unchanged
batches separately before claiming savings.

### P1 — Asset tool command inventories disagree

In [AssetToolMain.cpp](../../Engine/Source/Programs/DurinAssetTool/Private/AssetToolMain.cpp),
`OperationName` names `stage-info` at line 145, the parser accepts it at
375, and dispatch reaches `RunStageInfo` at 1113. The usage block at 201–219
omits it. The operation mask allows output at 255. Only Cook checks for
missing and relative output at 286–295, while stage inspection canonicalizes
the supplied path at 1061. These are distinct paths into the
[Cook output](../Runtime/Assets/Build/Cooking.md) contract.

**Open question.** Is inspection deliberately internal? The omission is
observable in source, but public visibility and identical path requirements
for reading and writing are unconfirmed. A small shared name lookup with
explicit visibility could keep parsing and diagnostics aligned. Keep
operation-specific validation local. Compare help, unknown command diagnostics,
and inspection with missing, relative and valid manifest roots.

### P2 — Two import dialogs maintain the same material workflow

[glTF](../../Engine/Source/Editor/AssetForgeBuiltins/Private/GltfAssetImportDialog.cpp)
lines 366–425 and [FBX scene](../../Engine/Source/Editor/LevelEditor/Private/Assets/SceneImportDialog.cpp)
lines 263–322 match for 60 lines, including override insertion/removal,
dirty tracking and preview refresh. Their import bodies also match at
250–272 and 230–252. A change to when selections become visible needs two
edits across modules.

**Candidate.** Look for an existing common owner of material selection in
the [import architecture](../Editor/Architecture/Assets/AssetImportFramework.md).
Keep format filters, coordinate defaults and output presentation local.
Compare toggling an override, changing defaults, retrying preparation and
submitting both formats. A new module dependency solely to share UI text
would weaken the case.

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

### P2 — Test support repeats production attribute conversion

[Content Browser helpers](../../Engine/Source/Editor/ContentBrowser/Public/ContentBrowserItemAttributeHelpers.h)
and [fixture helpers](../../Engine/Tests/Native/EngineTests/Private/Editor/ContentBrowserItemTestSupport.h)
match at lines 6–58. Both implement typed extraction, including converting
nonnegative signed values to unsigned and defaulting missing values to zero.
The fixture also selects between direct fields and attribute access at 80–83.
Changes to [provider semantics](../Editor/Architecture/Assets/ContentBrowserData.md)
can leave setup code reading a different value from the browser.

**Candidate.** Distinguish fixture convenience from independent expectations.
Reuse existing accessors where tests only need data. Where conversion itself
is under test, assert literal expected results for missing, negative and
wrong-type values. Computing expected values with the implementation under
test would hide regressions.

### P2 — Material rendering tests duplicate scene setup

[Collection qualification](../../Engine/Tests/Native/EngineTests/Private/MaterialCollectionRenderQualificationTests.cpp)
lines 53–88 and 90–125 match [Vulkan rendering](../../Engine/Tests/Native/EngineTests/Private/MaterialRenderingVulkanTests.cpp)
lines 1814–1849 and 1851–1886. The duplicated setup builds declarations,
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

**Status:** Open. **Last reviewed:** 2026-12-20 at `9649dab94`.

This follow-up traces component changes through [Scene.cpp](../../Engine/Source/Runtime/Renderer/Private/Scene.cpp)
to proxy state, retained commands, [GPUScene.cpp](../../Engine/Source/Runtime/Renderer/Private/GPUScene.cpp)
and hit testing. Locations below refer to that revision. Priorities use the
same criteria as the survey. The traces establish source-level work and
ordering. They do not establish frame cost, cache miss frequency or visual bugs.

### Which changes reach which consumers?

| Input | Where changes collapse | What survives to the render side |
| --- | --- | --- |
| Component transform | Scene.cpp 926–940 overwrites the pending matrix per scene info. Lines 626–651 skip detached or unchanged entries before attachment. | World bounds, uniform and GPU transform update. Validity or winding changes also retire commands. |
| Primitive custom floats | [PrimitiveComponent.cpp](../../Engine/Source/Runtime/Engine/Private/Components/PrimitiveComponent.cpp) 69–77 skips equal values. Direct scene calls bypass this comparison. | Each delivered write updates the proxy and attempts a fallback uniform update. A pure primitive-data dirty mask skips instance work. |
| ISM custom floats | [InstancedStaticMeshComponent.cpp](../../Engine/Source/Runtime/Engine/Private/Components/InstancedStaticMeshComponent.cpp) 20–70 compares the entire ordered batch. | Each changed publication replaces instance data and refreshes bounds. GPUScene can later skip identical packed records. |
| Spline deformation | [SplineMeshComponent.cpp](../../Engine/Source/Runtime/Engine/Private/Components/SplineMeshComponent.cpp) 401–415 submits parameters with conservative bounds. | Each accepted write updates the spline uniform, clears geometry bindings and refreshes bounds. Submission order matters. |
| Material binding | [MeshComponent.cpp](../../Engine/Source/Runtime/Engine/Private/Components/MeshComponent.cpp) 242–247 selects a slot or all slots. | Binding acceptance, command retirement and scene reference changes occur at different points. |
| World collection | Override equality suppresses an ordinary no-op. Asset refresh compares schema and packed payload. | Scene keeps the latest snapshot. Compatible writes reuse a uniform and can share one buffer update. |

**Lifetime boundary.** Scene removal erases ID membership immediately on the
render thread but retains the detached info through the pending transform
drain (Scene.cpp 908–923, 626–651). A replacement can reuse the ID. The old
transform points to the old info. GPUScene additionally stamps queued work
with a slot generation and checks it at 332–339. Keep both protections.
[GPUSceneTests.cpp](../../Engine/Tests/Native/EngineTests/Private/GPUSceneTests.cpp)
2163–2203 exercises coalescing, removal and reuse.

### P1 — A single instance value travels as a structural replacement

The earlier three validation calls cover only part of the work. For one
changed channel on an attached ISM with a live proxy, the path is as follows.

1. `SetInstanceCustomData` copies the vector, finds an ID and edits its
   channels. Publication copies accepted records into immutable storage.
   `SetRenderInstances` then rebuilds every reflected record, trims trailing
   zeroes and marks the package dirty. Loading reverses that conversion at
   lines 78–103. The [component header](../../Engine/Source/Runtime/Engine/Public/Components/InstancedStaticMeshComponent.h)
   keeps both representations. The [numeric contract](../Runtime/Rendering/Materials/MaterialCustomData.md)
   calls values transient and excludes asset serialization from the API.
   Confirm intended persistence with a save/reload comparison before removing
   either representation or treating the setter as a transient update.
2. [InstancedStaticMeshSceneProxy.cpp](../../Engine/Source/Runtime/Engine/Private/Rendering/InstancedStaticMeshSceneProxy.cpp)
   26–73 copies records into scene buffers, sorts indices by stable ID,
   builds winding runs and traverses transforms again when bounds are requested.
   Authored order remains visible to individual draws at 121–130.
3. Scene.cpp 960–979 advances hit and occlusion revisions and resets mesh
   preparation. [RefreshBounds](../../Engine/Source/Runtime/Renderer/Private/SceneInfo.h)
   93–97 passes the existing matrix to `SetTransform`. The
   [proxy](../../Engine/Source/Runtime/Engine/Public/Rendering/PrimitiveSceneProxy.h)
   skips rebuilding an equal transform, but scene info still requests
   `Transform` at 717, followed by `InstanceData` at 978.
4. GPUScene.cpp 295–305 ORs the two reasons into one queue entry. Refresh
   at 142–197 copies and sorts records again, checks IDs and custom values,
   repopulates the ID list and packs composed world transforms. This also
   happens on a transform-only refresh with an unchanged instance source.
   Byte comparison at 117–121 filters uploads after the CPU work.

**Static command caveat.** Scene.cpp 976–977 calls `AddStaticMeshes` for an
indexed ISM and requests a static update. The built-in proxy's
`DrawStaticElements` at 76–79 emits no batches. Scene.cpp 466–489 therefore
clears the retained list and updates compact flags. The guard at 591 skips
queueing when the list is absent. A mesh preparation reset here does not
imply a retained command rebuild. Preserve the flags and check subclass
behavior before bypassing this path.

**Evidence limit.** The [GPUScene storage contract](../Runtime/Rendering/Scene/GPUScene.md#update-transactions)
and GPUSceneTests.cpp 2115–2132 support zero upload on reorder and one
128-byte payload patch on a single edit. That test replaces a fixture
source directly. It bypasses the component and ISM proxy. The adjacent
typed-proxy case covers empty, null and wrong-kind targets separately.

**Candidate.** First compare one stable-ID ordering owned by the published
data with the independent proxy and GPU sorts. Preserve authored order,
mixed winding, implicit single versus explicitly empty instances, and
validation of other [proxy providers](../../Engine/Source/Runtime/Engine/Public/Rendering/PrimitiveSceneProxy.h).
The GPU path clears an invalid explicit source at 157–159, whereas component
rejection preserves the previous snapshot. Those failure policies differ.
Only consider a separate payload update if measurements justify another path.
Custom channels can affect vertex displacement or masking, so unchanged
matrices alone cannot justify retaining all visibility or picking results.

**Reproduce.** Compare one changed float, a reorder, a parent transform and a
mixed edit before one drain at 1 and 4,096 instances. Observe snapshot copies,
sorts, bounds visits, CPU refreshes and uploaded bytes separately. Check stable
ID lookup, grouped and individual draws, and a remove/re-add between writes.

### P1 — Collection refresh builds the same accepted payload twice

[SetDefaultValue](../../Engine/Source/Runtime/Engine/Private/Materials/MaterialParameterCollection.cpp)
332–353 notifies [live world subsystems](../../Engine/Source/Runtime/Engine/Private/Materials/MaterialInterface.cpp)
at 193–202. For an existing world state, `RefreshCollection` at 568–585
builds a candidate for version + 1. If the schema or payload differs,
`Publish` at 437–450 copies the overrides by value and calls `BuildSnapshot`
again with the same layout, overrides and next version. Both builds copy
defaults, look up fields, pack overrides and allocate a snapshot. Only the
second snapshot is published. An equal refresh builds once and publishes none.

Separately, even a valid nonempty batch repeating the same override calls
`FindOrCreateState` before equality at 510. Lines 380–403 call `BuildLayout`
which validates, orders declarations and compiles the uniform layout at
227–250. A no-op counter alone cannot show how much work was avoided.

**Candidate.** Commit the successful candidate once, keeping comparison and
commit separate. Reusing layouts would additionally need evidence that schema,
asset identity and default edits invalidate the right data. Avoid introducing
a second cache to solve the duplicate snapshot build.

**Verify.** Follow [MaterialParameterCollectionTests.cpp](../../Engine/Tests/Native/EngineTests/Private/Materials/MaterialParameterCollectionTests.cpp)
211–231 with two worlds, one overriding the edited default. Compare effective
values, prior snapshot stability, version increments and publication counters
for a changed default, masked default, repeated override and rejected batch.
Temporary build counts can distinguish construction from publication.

**Preserve three binding outcomes.** Scene.cpp 260–271 and
[SurfaceMaterial.cpp](../../Engine/Source/Runtime/Renderer/Private/Renderers/SurfaceMaterial.cpp)
201–204 distinguish absence (use defaults), present but dirty/incompatible
(reject draw), and a usable range. The scene-wide dirty flag skips scanning
collections while each entry's flag protects reads before upload at 595–617.
Collapsing them would lose part of the [world collection contract](../Runtime/Rendering/Materials/MaterialSystem.md#world-scoped-parameter-collections).

### P1 — Binding rejection follows cache and reference changes

Scene.cpp 720–728 begins deferred static mesh work and removes old material
scene references before asking the proxy to apply a binding. The
[static](../../Engine/Source/Runtime/Engine/Private/Rendering/StaticMeshSceneProxy.cpp)
and [spline](../../Engine/Source/Runtime/Engine/Private/Rendering/SplineMeshSceneProxy.cpp)
proxies delegate to [ApplyTo](../../Engine/Source/Runtime/Engine/Private/Materials/MaterialRenderProxy.cpp)
108–124. A bad slot or mismatched array length returns false without changing
materials. Scene references are then added back. The mesh preparation reset
and command retirement have already occurred. No frequency of bad requests
from ordinary gameplay has been established.

On success for an indexed primitive with retained meshes, both the deferred
path at 583–588 and `AddStaticMeshes` at 466–467 call
[RemoveCachedMeshDrawCommands](../../Engine/Source/Runtime/Renderer/Private/Renderers/MeshPassProcessor.cpp)
1044–1049. Each enters the task wait helper and increments the command
revision. This does not establish two blocking waits or two rebuilds.
The queue index deduplicates requests. The revision helps
[asynchronous installation](../../Engine/Source/Runtime/Renderer/Private/Renderers/StaticMeshRenderer.cpp)
99–104 reject stale owners even when identity and list still match.

**Candidate.** Examine whether one owner can validate the binding shape and
retire the prior commands once before mutation. Preserve old material
lifetimes while references move. Do not postpone synchronization until
after mutation. Compare bad slot, wrong length, same proxy, changed slot
and pending command generation. Verify old draws survive rejection, new
draws use the right material and stale task results cannot install.

### P2 — Hit testing records some attempts as changes

Scene.cpp advances the hit revision before checking visibility equality
(897–903), target membership for custom data (950–955), binding acceptance
(990–992), spline acceptance (1005–1009) and collection presence on removal
(252–256). Transform and ISM updates advance it after their guards.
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
  20–28 also checks float representability. Failure at proxy line 49
  suppresses grouping while keeping individual collection available.
  Compare singular, nonfinite and double-invertible but float-invalid inputs.
- [Primitive custom data](../../Engine/Source/Runtime/RenderCore/Public/Rendering/PrimitiveCustomData.h)
  validates the written span. Direct callers can still supply arbitrary
  arrays. Scene.cpp 948 checks all 32 floats, captures by value, then
  ignores the proxy setter's repeated validation result at 953. Consider
  simplifying this handoff only if other setter callers remain protected.
  Compare nonfinite direct calls, partial edits and initial proxy creation.
- [MeshBatch.h](../../Engine/Source/Runtime/Engine/Public/Rendering/MeshBatch.h)
  203–211 and [MeshBatchValidationCache.h](../../Engine/Source/Runtime/Engine/Public/Rendering/MeshBatchValidationCache.h)
  17–35 duplicate bounds and channel predicates in alternative branches.
  Share the predicate if practical. Keep the cache's exact value comparisons.
  Repeat a batch ID with changed bounds or nonfinite channels and compare
  cached and uncached rejection. These branches do not run in series.

### P3 — Light and cloud registries repeat admission under assertions

Scene.cpp 125–136 and 199–209 retain a raw component token after accepting
ownership transfer. The scene checks lifecycle, proxy and descriptor at
1085–1094 and 1176–1181. Registry insertion checks the descriptor again
under `check` at 1054 and 1116. Keep runtime admission separate from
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
