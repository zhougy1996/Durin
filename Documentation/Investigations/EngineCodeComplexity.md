# Engine Code Complexity

**Status:** Open

**Last reviewed:** 2026-12-20

## Scope And Verdict

At `5a622ad1e`, the strongest opportunity to simplify a runtime contract is
instance publication. A normal update can validate the same records three
times, yet direct scene callers can still supply unchecked data. The smallest
independent cleanup is an unread editor field. The clearest example of rules
already diverging is the asset tool's command inventory.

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
