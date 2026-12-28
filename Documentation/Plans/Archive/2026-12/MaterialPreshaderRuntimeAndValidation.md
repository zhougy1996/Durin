# Material Preshader Runtime Evaluation and Structural Validation Plan

Summary: Admit immutable uniform programs at compilation or Cook load, then execute them without reconstructing structural proofs on every parameter refresh.

Last reviewed: 2026-12-27

Status: Archived
Completed: 2026-12-27

## Current Status

All seven stages completed on 2026-12-27.
The [initial Preshader migration](MaterialPreshader.md) remains historical
evidence. See [Preshader evaluation](../../../Runtime/Rendering/Materials/MaterialSystem.md#preshader-evaluation)
for the active runtime contract.

### Stage 7 final audit

Completed on 2026-12-27 over `48c615765`. The Windows matrix and the
scoped runs below cover the final relevant inputs. No compatibility
interpreter, second format or runtime validation mode remains.

- Audited Engine, Engine plugins, Sandbox and tests. The public evaluator
  accepts an admitted program and bound inputs. Only the admitted set
  can run the interpreter. Lane ownership is private to admission.
  Temporary placement dies with translation. No runtime reverse opcode
  lookup, layout-address cache key or retained scratch tail was found.
- Removed the test-only direct-load compiler. Layout and corruption
  fixtures now specify the records under test or use the real builder.
  Shader behavior uses production translation. Independent numerical
  references and malformed candidates remain. Reading the empty snapshot
  derives its layout directly without the old synthetic program admission.
- Numeric trace: `ApplyDynamicParameterUpdates` resolves the final edits.
  `UpdateMaterialParameters` prepares active inputs and queues a batch.
  `ApplyInputs_RenderThread` skips equal writes. The next demand writes a
  snapshot. A clean demand reuses it. Texture change invalidates only the
  bindings. `BindResources` refreshes references, sampler and fallback.
  Publication still goes through the map-checked cache and ordered RHI.
- Cook trace: `CookRejectsResealedInvalidProgramsBeforePublication` reseals
  a load with destination UINT16_MAX. Bounded decoding succeeds, then
  `FinalizeDecoded` rejects it in one admission. Oversized record counts
  fail before admission. Neither failure registers a map or publishes
  collections. Game also rejected missing and corrupt shader stages.
- Compiler 35, generator 44, adapter 28, pass 42, binding schema 9,
  render layout 7 and Cook schema 16 still describe the emitted products.
  No CPU-only metadata entered shader keys or the serialized format.

### Stage 7 correctness

MSVC Debug Windows. Built Sandbox, SandboxPluginBuild and DurinAssetTool
in Win64-Debug-DurinEditor and SandboxGameReceipt in Win64-Debug-DurinGame.
DevTool refreshed the native registry and built the plugin dependencies.
Ran all 25 Editor targets in the qualification matrix plus
`RendererSceneContractTests`, `MeshPSOPrecacheVulkanTests`,
`MaterialThumbnailTests`, `StaticMeshThumbnailTests`,
`AssetPackageReloadVulkanTests` and `EditorRenderingTests`. All 1039 cases
in 31 targets passed. Both Game targets passed all 10 cases against
fresh `Build/PR7Cook`. Zero failures or skips. Raw results are in
`Build/PR7-Editor.log` and `Build/PR7-Game.log`. Verified all 16 unique
dispatch combinations in `Build/PR7Dispatch.csv` and the Vulkan
numeric references with readback outside the timed pass. The Windows
host cannot validate Metal. No shared Metal consumer used the removed API.
DocTool validated all five changed documents. Validation of all plans
including archives exited successfully with 346 missing-link warnings
confined to existing archives (`Build/PR7-Plans.log`). Leave physical
archival to the normal archive cycle.

Game replay verified quality and inherited instance updates without
loading ShaderBuild. The Game object audit in `Build/PR7-FinalGameSymbols.log`
found no MIR or shader compiler references in Cook decoding, preparation,
input storage, admission, execution, cache or proxy objects. The authored
compile entry rejects requests in Game. Other Engine translation units
still contain general MIR and source-generation code. The runtime
dependency check applies to the Cook path. Removing all such code from
the Game binary is separate build work.

Outside timed intervals, one edited proxy per workload received two CPU
demands. Numeric workloads executed once. Texture updates rebound once
with zero numeric executions. All recorded zero admissions, zero CPU-only
publications and no dynamic shader requests. Stage 6 deferred tests
verified one publication for coalesced edits and no publication on clean
reuse. No driver allocation or transfer counter was available.

Ran `PixelEditsHitWarmVertexCacheAndRequiredSetsAdmitAtomically` twice
against initially absent `Build/PR7stageDDC`. Both resident requests reused
the map without stage requests. See `Build/PR7stage{1,2}.log`.

| Entries | First process initial / pixel | Fresh process initial / pixel | Replay in both |
| --- | --- | --- | --- |
| VertexMain, SplineVertexMain, HitProxyFragmentMain, ShadowFragmentMain | backend / memory | DDC / memory | memory |
| GeometryFragmentMain, FragmentMain | backend / backend | DDC / DDC | memory |

### Stage 7 timing and storage

Core i7-14700KF, RTX 3090, Vulkan 1.4.351, driver `0x9a100000`.
Shared-host diagnostics only. Eight warm-ups then 100 samples per series
per process. Verified indices 0–99. Cells show median/p95 µs at sorted
indices 50/95 for two independent processes. Ran consecutive pairs before
Stage 7 edits and on final inputs, repeating both due to noise. Raw CSVs
and logs use `Build/PR7{before,beforeRepeat,final,repeat}{cpu,gpu,warm}{1,2}`.
The Stage 1 baseline below predates the full refactor.

Render refresh and clean repeat from `NumericUniformRefresh`. Empty
and spill measure only the cache. Instances means the total for 32.

| Pair | Empty | Max spill | Direct | 32 adds | Batch | Instances | Texture | Instances clean |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| before | 1.1/1.1, 1/1.1 | 2.8/2.9, 2.8/2.9 | 6.8/11.3, 11.4/26.7 | 11.1/13.5, 13.6/26.8 | 11.5/18.1, 11.8/18.9 | 151.7/197.3, 156.6/192.5 | 6.6/13.7, 5.6/8 | 3.6/11.7, 3.6/4 |
| beforeRepeat | 2.1/3.1, 2.7/2.9 | 7.3/8.9, 7.1/7.6 | 52.8/74.6, 36.2/54.8 | 51.4/74, 40/56.8 | 60.9/90.4, 44.7/64.2 | 329.9/375.5, 279.6/330 | 32.7/45.6, 29.4/39.6 | 12.3/13.6, 11.9/13.1 |
| final | 1/1.1, 1.1/1.1 | 2.8/2.9, 2.9/3 | 6.9/12.8, 7.8/16.3 | 10.6/14.8, 12/18.5 | 11/14.8, 10.7/14.7 | 150.6/165.8, 159.2/176.7 | 5.6/7.6, 5.5/9.1 | 3.5/3.7, 3.5/3.8 |
| repeat | 1/1.1, 1.1/1.1 | 2.9/2.9, 2.9/3 | 4.9/9.7, 5.8/10.6 | 10.3/13.6, 8.4/14.1 | 9.6/16.6, 10.4/15.2 | 153/174.4, 150/156.2 | 5.9/10, 5.2/9.1 | 3.5/3.9, 3.5/3.6 |

Final first pair. Update includes game setters and queue submission.
Translation runs separately. Clean repeats follow a successful refresh.

| Workload | Update | Refresh | Clean | Translation |
| --- | --- | --- | --- | --- |
| empty | — | 1/1.1, 1.1/1.1 | 0.1/0.2, 0.1/0.1 | — |
| spill | — | 2.8/2.9, 2.9/3 | 0.1/0.2, 0.1/0.2 | — |
| direct | 180.6/217.5, 187/265.6 | 6.9/12.8, 7.8/16.3 | 0.4/0.5, 0.4/0.8 | 1643.8/1799.9, 1655.2/1854.6 |
| chain | 175.5/211.9, 177.4/256.4 | 10.6/14.8, 12/18.5 | 0.4/0.5, 0.4/0.6 | 1757.5/1893.3, 1764/2081.2 |
| batch | 220.5/268.3, 221.6/276.5 | 11/14.8, 10.7/14.7 | 0.4/0.5, 0.4/0.5 | 1765.1/1993.1, 1762.3/2141.1 |
| instances | 4366.2/4767.1, 4430.8/4759.4 | 150.6/165.8, 159.2/176.7 | 3.5/3.7, 3.5/3.8 | 1872.6/2205.9, 1983.1/2413.8 |
| texture | 212.4/265.8, 210.5/271.9 | 5.6/7.6, 5.5/9.1 | 0.3/0.4, 0.3/0.4 | 2199.3/2513.9, 2184.3/2424.1 |

Pack measures a typed scalar write including validation, conversion and
commit, averaged over 64 alternating writes per sample. Rebind measures
cache demand after resource invalidation with a texture asset. Vulkan
columns use the 8×8 input, 4×4 draw and 32 B upload. The last two columns
are separate `WarmInputTiming` requests.

| Pair | Pack | Rebind | Vulkan CPU | Upload | GPU pass | Large | Nested |
| --- | --- | --- | --- | --- | --- | --- | --- |
| before | — | — | 6.7/12.8, 9.2/20.7 | 3.2/3.7, 3.3/4.2 | 8.16/9.824, 8.352/9.696 | 446/579, 456/598 | 485/614, 491/629 |
| beforeRepeat | — | — | 10/20.3, 6.5/10.5 | 3.3/3.9, 3.1/3.5 | 8.288/9.632, 8.064/8.896 | 437/570, 437/475 | 472/621, 475/548 |
| final | 0.289/0.296, 0.29/0.295 | 0.6/1.4, 0.7/0.7 | 8.8/24.3, 14/32.5 | 3.2/3.9, 3.3/6.8 | 8.192/9.504, 8.512/9.952 | 440/524, 442/604 | 482/587, 480/556 |
| repeat | 0.29/0.298, 0.292/0.298 | 0.7/0.7, 0.6/0.7 | 7.7/14, 6.9/11.6 | 3.1/3.5, 3.1/3.4 | 8.192/9.76, 8.128/9.664 | 454/572, 438/539 | 490/589, 481/570 |

The pre-edit repeat slowed across empty, spill, setter and translation
work simultaneously on unchanged binaries. The final Vulkan CPU tail
also varied and did not persist in the repeat. Retained both pairs.
No timing threshold was changed. The four final 32-instance refresh
medians were 150–159.2 µs versus 368.2–371.7 µs before Stage 1.
Direct and chain refresh also fell in these samples. The shared host
cannot establish an isolated speedup.

Clean reads across 32 instances increased from 2.1 µs before Stage 1
to 2.9 µs in the final Stage 5 pair and 3.5 µs now. The path now checks
bound input completeness and locks the weak map association before
accepting the snapshot. Keep both checks to reject stale programs and
copied maps. The 3.5 µs result is consistent with 3.6 µs immediately
before Stage 7. Texture refresh medians of 5.2–5.9 µs overlap the
pre-edit 5.6–6.6 µs pair but exceed the Stage 1 4.5 µs. Rebinding alone
took 0.6–0.7 µs. Counts rule out extra numeric executions or admissions.
These aggregate differences do not isolate individual check costs.
Repeat on an exclusive host before setting budgets.

| Fixture | Inputs / loads / opcodes / outputs | Payload / scratch B | Map / estimated proxy B |
| --- | --- | --- | --- |
| Direct | 1 / 1 / 0 / 1 | 32 / 0 | 145064 / 360 |
| Chain, batch, each instance | 2 / 2 / 32 / 1 | 32 / 16 | 146137 / 376 |
| Texture | 1 / 0 / 0 / 0 | 16 / 0 | 147370 / 384 |
| Empty | 0 / 0 / 0 / 0 | 16 / 0 | cache only |
| Maximum spill | 0 / 0 / 1 / 1 | 32 / 65536 | cache only |

Sizes use the first final process. Map estimates include admitted records.
Proxy estimates include input lanes, resource entries and padded payload,
excluding shared objects and allocator metadata. Stage 5 documents the
temporary storage comparison. Direct execution writes in place with
zero extra output-copy bytes. The local 512 B capacity handles up to
32 scratch slots. The maximum fixture spills once for 64 KiB. No
per-instruction allocation or admission tables survive in the snapshot.

### Stage 6 cache ownership

Stage 6 implemented over `c22fded04` on 2026-12-27.

A numeric snapshot owns one reference to its exact admitted program
and obtains the layout from it. The cache associates that snapshot
with the evaluated ShaderMap through a weak reference. Reuse requires
the same live map and program. A copied map can share the program but
cannot inherit the snapshot. Replacing an owner within a proxy preserves
values only for an unchanged installed map, render state and inputs.
Each proxy has independent cache state.

A texture-free program needs no binding set. Otherwise the presence
of immutable bindings makes the CPU result ready. Texture refresh
drops only the bindings. Numeric invalidation clears the snapshot
and map association. Both hide the old publication from new draws.
Mesh and post-process consumers request a retained range for their
selected map. The cache owns the logical buffer and retains the published
layout independently for installation after invalidation. Prior ranges
retain their RHI resource. Shader contracts, serialized products, versions
and cache keys are unchanged.

### Stage 6 validation

Windows MSVC Debug. Built Sandbox, DurinAssetTool, SandboxPluginBuild
and SandboxGameReceipt. The initial Editor test build found two Vulkan
fixtures still reading the private buffer. Migrated both to map-checked
range acquisition. Ran all 25 Editor targets in the matrix below plus
`RendererSceneContractTests`, `MeshPSOPrecacheVulkanTests`,
`MaterialThumbnailTests`, `StaticMeshThumbnailTests`,
`AssetPackageReloadVulkanTests` and `EditorRenderingTests`. All 1039
cases in 31 targets and 10 cases in the two Game targets passed
without skips. Replayed fresh `Build/PR6Cook`. Verified all 16 dispatch
combinations in `Build/PR6Dispatch.csv`. See `Build/PR6-Editor.log`
and `Build/PR6-Game.log`. Metal remains unverified on Windows.

The scoped Editor observer counts demands, numeric execution attempts,
resource-only rebindings and calls to publish through the uniform buffer
for one cache on the observing thread. It excludes other proxies in a
drain. Publication counts do not measure physical driver transfers.

| Observation | Result |
| --- | --- |
| Add, multiply, add with the same GPU requests | Three executions returned 0.75, 0.125, 0.75 |
| Original map, clean repeat, copy, original | Three executions. The map expired independently of the retained snapshot. The program expired after the last snapshot was dropped. |
| Texture fallback change and restore | Two rebindings, zero numeric executions |
| Equal write, two edits, deferred drain, clean demand | Three CPU demands, one execution and one publication. Clean demands did no numeric or upload work. |
| Synchronous depth, overflow, correction | Three attempts and two publications. Draining after depth evaluation did not execute again. Failure hid the range and the sealed resource remained alive. |

The Win64 Debug retained proxy estimates for direct, chain and texture
fixtures were 360, 376 and 384 B respectively, each 16 B above Stage 5
for the weak map association. Map estimates were unchanged. This buys
exact map identity without keeping the ShaderMap alive.

Vulkan coverage includes 0.5 × 0.5 = 0.25 after post-process blending,
independent instances, quality replacement, fallback and sampler changes,
texture fences in both owner orders, package reload, mapless demand,
compatible and incompatible bindings, in-flight readers, teardown and
recovery. Final cross-stage cost qualification remains in Stage 7.

### Stage 5 input publication

Stage 5 implemented over `dd9e2a663` on 2026-12-27.

`FMaterialUniformInputs` retains the admitted program, one 16 B float4 per
numeric declaration and separate optional texture values. Full publication
resolves names, inherited values and the selected quality. A missing
numeric input is counted until its first finite write, including zero.
A missing texture uses the slot fallback. Editable records stay with
their owners. The proxy no longer mirrors the generic value table.

Single edits and batches prepare only active changes. One queued command
holds the exact program and converted writes. The render thread discards
stale programs and equal values, then commits the batch between depth
checks. The direct render-thread API uses the same preparation rules.
Invalid writes leave the previous input intact. Computed overflow still
fails evaluation and can invalidate opaque depth. Resource refresh keeps
numeric bytes. Retirement can clear an inactive proxy's texture references.

The executor accepts only dense float lanes and output and scratch spans.
MSVC Debug disassembly in `Build/PR5-Executor.log` contains no parameter
variant, binding lookup or conversion helper. `Build/PR5-Storage.log`
shows the completeness gate and conditional spill before execution.
The program, shader keys, generator and Cook records are unchanged.

### Stage 5 execution storage

Keep direct output writes. Compared with a temporary implementation
addressing outputs and scratch in one float4 array, then copying the
padded output prefix into the snapshot. Both used 32 local slots and
one exact-size allocation above 32. The contiguous implementation
sometimes improved the 32-instance refresh but showed no repeatable
end-to-end advantage across workloads. Removed it after measurement.

| Case | Direct scratch | Contiguous temporary | Extra copy in contiguous path |
| --- | --- | --- | --- |
| Empty | 0 B | 0 B | 0 B |
| Direct scalar | 0 B | 16 B | 16 B |
| 32 adds | 16 B | 32 B | 16 B |
| Maximum spill with one output | 65,536 B | 65,552 B | 16 B |

Sizes are live addressed bytes. Both reserve 512 B of local capacity.
Only the last row spills once per evaluation. There is no per-opcode
allocation. Direct loads need no heap scratch even for more than 32
outputs. Neither design retains the temporary array. Allocation evidence
uses executed slot counts, the allocation branch and element sizes,
excluding allocator overhead. No general allocation sampler was used.
Snapshot allocation and resource binding are separate costs.

The direct, chain and texture fixtures reported estimated retained
proxy plus input and payload sizes of 344, 360 and 368 B respectively,
including render texture entries but excluding allocation metadata and
shared objects. Corresponding map estimates were 145064, 146137 and
147370 B. The chain uses two inputs, two loads, 32 instructions, one
output slot and a 32 B payload. The same chain drives batch and instance
runs. The empty and maximum spill fixtures time cache evaluation alone.
The latter reads the final lane of slot 4096 and checks the negated
result and snapshot size.

Shared-host MSVC Debug diagnostics with the measurement fixtures below.
Ran two processes per variant then repeated in reverse order. Eight
warm-ups and 100 measured samples per process, verified indices 0–99.
Each cell gives both process medians/p95 in µs at sorted indices 50/95.
Raw files use `Build/PR5{direct,copy,repeatcopy,repeatdirect}{cpu,gpu}{1,2}`.
The second repeat-copy Vulkan run was noisy even during upload. No
isolated speedup is inferred. The comparison preceded final cleanup of
publication checks, which did not change either storage path.

| Workload | Direct | Copy | Repeat copy | Repeat direct |
| --- | --- | --- | --- | --- |
| Empty | 1/1.1, 1/1.1 | 1/1.1, 1/1.1 | 1/1.4, 1/1.1 | 1/1.1, 1/1.1 |
| Maximum spill | 2.8/2.9, 2.8/2.9 | 2.8/2.9, 2.8/3.7 | 2.9/2.9, 2.8/2.9 | 2.9/2.9, 2.8/2.9 |
| Direct load | 6.8/11.2, 7.1/9.9 | 5/9, 9.4/21 | 7.9/16.6, 6.6/9.1 | 9.9/24.9, 11/22.6 |
| 32 adds | 10/14.8, 9.9/14.8 | 10.4/13.7, 11.6/16.8 | 12.5/20.7, 11.8/16.1 | 11.6/17.1, 11.2/16.2 |
| Batch | 11.4/17.4, 9.4/14.5 | 9.5/13.1, 13.4/21.9 | 13.2/22.1, 11.8/18.3 | 10.7/16.9, 12/31.6 |
| 32 instances | 157.2/170.8, 152.9/165.8 | 148.4/169.2, 155.5/266.1 | 147.7/167.1, 146.3/162.4 | 159/203.9, 156.3/167.4 |
| Texture | 5.8/11.6, 4.4/7.5 | 5.3/7.4, 6/11.9 | 6.6/12.2, 4.5/8.3 | 5.7/11.5, 4.5/6.7 |
| Vulkan evaluation | 6.5/10.2, 6.2/8.8 | 6.7/13.2, 6.8/15.7 | 7.7/13.7, 62.8/80 | 6.4/11.9, 6.2/8.7 |
| 32 B upload | 3.1/3.4, 3.2/3.6 | 3.2/3.6, 3.2/4 | 3.3/3.7, 9/13.4 | 3.2/3.5, 3.2/3.5 |
| GPU pass | 8.224/9.28, 8.096/8.608 | 8.096/8.832, 8.224/9.696 | 8.192/9.632, 9.536/11.04 | 8.224/9.44, 8.16/9.12 |

### Stage 5 validation

Windows MSVC Debug Editor built Sandbox, SandboxPluginBuild and
DurinAssetTool. Ran all 25 Editor targets in the matrix below plus
`RendererSceneContractTests`, `MeshPSOPrecacheVulkanTests`,
`MaterialThumbnailTests` and `StaticMeshThumbnailTests` for the shared
fixture and API consumers. The initial focused run exposed a stale
expectation that rejected writes clear snapshots and fixtures supplying
unbound inputs to valid programs. After migration the three affected
targets passed. The expanded matrix passed 962 cases with one failure.
The shadow test still demanded invalidation for rejected inputs. Changed
it to verify unchanged snapshot and revision, retained occlusion and
continued invalidation for real coverage changes. All four cases passed
on the scoped rerun. Combined unique result is 963 passes across 29
targets, zero skips. See `Build/PR5-Editor.log` and `Build/PR5-Shadow.log`.

Tests cover missing versus zero, stale identity and type, identical layouts
with different programs, arithmetic failure and recovery, copy, interpolation,
dormant overrides, pinned Low/High isolation, inheritance after clears and
parent replacement, atomic mixed updates and texture-only reuse. Capacity,
padding, header, alignment and GPU readback tests passed. Verified all
16 combinations in `Build/PR5Dispatch.csv`. No runtime Metal validation
was available on this Windows host.

Built SandboxGameReceipt for Win64-Debug-DurinGame. Both Game targets
in the matrix passed all 10 cases with no skips against the fresh
`Build/PR5Cook` corpus. See `Build/PR5-Game.log`.

Repeated the direct path after publication cleanup (`Build/PR5final`).
Update includes game-thread setters and queue submission. Refresh
includes CPU snapshot construction on a cache miss. Clean is the
immediate second demand. The texture case exercises resource refresh.

| Workload | Update µs | Refresh µs | Clean µs |
| --- | --- | --- | --- |
| direct | 183.2/225.3, 180.5/226.4 | 6.8/8.6, 7/10 | 0.3/0.4, 0.3/0.4 |
| chain | 187.8/262.3, 176/216.9 | 12.5/19.4, 10.9/14.5 | 0.3/0.5, 0.3/0.4 |
| batch | 244.9/342.6, 221.9/270.8 | 13.3/22.2, 10.8/13.7 | 0.3/0.8, 0.3/0.4 |
| instances | 4425.8/5205.4, 4388.7/4733 | 160/192.8, 157.2/175.4 | 2.9/3.5, 2.9/3.1 |
| texture | 213.3/291, 213.7/258 | 5.4/8.1, 5.1/8 | 0.3/0.3, 0.3/0.3 |

Final Vulkan CPU evaluation, upload and GPU pass median/p95 pairs in µs
were (12.2/25.9, 8.3/16.9), (3.3/4.1, 3.3/3.7), (8.32/9.888, 8.192/9.92).

### Stage 4 dispatch

Stage 4 implemented over `8c408563a` on 2026-12-27.

The MIR descriptor owns the optional forward opcode and the independent
literal-fold policy. Admission and lowering use the same opcode shapes.
Execution dispatches once per instruction, with explicit make and swizzle,
scalar or vector lerp weights, and shared dot, cross and finite-result
kernels. No reverse operation table remains. The interpreter gathers all
operands before writing reused lanes. Arity controls that gather, result
width controls writes and source widths control reads, reductions and
broadcasts. Keeping these fields avoids runtime inference. Emitted records,
shader requests, versions and Cook schema are unchanged.

Inspected the MSVC Debug Editor object in `Build/PR4-Dispatch.log`.
`RunPreshader` directly calls DotProduct, CrossProduct and IsFinite.
UniformShape is called from ValidateOperands only. No EOperator, MIR,
reverse lookup, Describe or generic numeric Evaluate calls were present.
This compiled call-path inspection complements executable tests and
timings. It is not a sampled instruction profile.

### Stage 4 validation

Ran the Windows MSVC Debug matrix below. Built Sandbox, SandboxPluginBuild,
DurinAssetTool and SandboxGameReceipt. All 796 cases across 25 Editor
targets and 10 cases in the two Game targets passed without skips using
fresh `Build/PR4Cook`. See `Build/PR4-{Editor,Game}.log`. Verified all
16 distinct combinations in `Build/PR4Dispatch.csv`. The Windows host
cannot run Metal.

Numerical references now execute admitted programs through the production
interpreter. Coverage includes all arithmetic widths, dot accumulation,
cross handedness, signed zero, overflow, construction, splats, permutations,
both lerp weight forms, aliased operands and invalid shapes. The Vulkan
scene fixture exercises all executable opcodes across its numeric graphs,
including scalar and vector blends with independent expected RGB values.
CPU payloads matched exactly and RGBA16F pixels met the 0.002 tolerance.
The shared WPO and CPU-only opcode shader request tests passed. The chain
retained 32 instructions, one output slot, 16 B scratch and a 32 B payload.

Shared-host diagnostic on the Stage 1 machine. Eight warm-ups then 100
samples per workload per process, verified indices 0–99. Median/p95 in µs
at indices 50/95. Repeated both pairs after noisy CPU measurements. Even
direct loads varied substantially. These samples do not establish an
isolated speedup. Raw CSVs and logs use `Build/PR4cpu`, `Build/PR4gpu`,
`Build/PR4repeatcpu` and `Build/PR4repeatgpu` with suffixes 1 and 2.

| Workload | First pair | Repeat pair |
| --- | --- | --- |
| Direct refresh | 8/14.2, 9.5/18.9 | 7.8/14.4, 15.2/36.7 |
| 32 adds | 12.1/17.2, 15.1/29.1 | 11.9/21.4, 19.1/41.4 |
| Batch | 12.2/18, 17.6/40.1 | 17.3/27.1, 14/29.2 |
| 32 instances total | 170.9/191.9, 179.3/241.5 | 173.8/295.6, 172.1/253.3 |
| Texture | 8.3/16.7, 6.3/13.1 | 7.9/14.1, 5.6/9.7 |
| Vulkan fixture CPU evaluation | 12.2/25.2, 11.6/26.3 | 8.5/16.6, 9.6/22.3 |
| 32 B upload | 3.3/3.8, 3.2/3.7 | 3.1/3.5, 3.2/3.7 |
| GPU pass | 8.288/10.08, 8.288/9.92 | 8.256/9.856, 8.256/9.92 |

### Stage 3 execution

Stage 3 implemented over `d4b9072cf` on 2026-12-27.

Snapshot construction supplies the interpreter with the output span and
a separate float4 scratch span. It writes directly into the zero-filled
payload after the header. The former 512-byte arena is now 32 local slots
with one exact-size spill above that threshold. Admission proves that each
scratch read is initialized, so neither path clears scratch. The snapshot
retains only output and layout. Empty and direct programs have no scratch
or validator allocations. Publishing a new snapshot still allocates storage.

Execution checks input availability, buffer capacities, dynamic identity,
type, finite conversion and arithmetic. Internal address checks are
development assertions. The scoped admission trace recorded zero walks
on dirty, clean, rejected and corrected direct evaluations, empty programs
and long chains. Validator storage is allocated only inside that walk.
This is a control-flow and trace result, not a general allocator sample.
At this stage arithmetic still used the reverse lookup. Compact preconverted inputs and
the storage comparison remain in Stage 5. No format or cache key changed.

### Stage 3 validation

All Windows matrix targets below passed under MSVC Debug with Vulkan.
Built Sandbox, SandboxPluginBuild, DurinAssetTool and SandboxGameReceipt.
Editor ran 795 cases across 25 targets. Game ran 10 across both targets
using fresh `Build/PR3Cook`. No failures or skips. All 16 combinations
of distribution, profiling, dispatch mode and sample were present in
`Build/PR3Dispatch.csv`. Logs in `Build/PR3-{Editor,Game}.log`.
Metal execution remains unverified on this Windows host.

Checked every component of packed scalars, contiguous and permuted
vectors and shared vertex/pixel projections. A 1,025-negation chain
exercised in-place reads, adjacent lanes and disjoint lifetimes at 2, 32,
33 and 4,096 scratch slots. Missing, mistyped and non-finite inputs and
finite operands overflowing during execution failed without publishing
a new range. Corrected values recovered. The 32-add qualification graph
still used one output slot, 16 B scratch and a 32 B payload.

Shared-host diagnostics on the Stage 1 machine. Each process used eight
warm-ups and 100 samples per workload with indices 0–99 verified.
Median/p95 in µs at indices 50/95. Repeated the CPU pair because batch
tails varied. The final texture run also had elevated update and translation
times. Keep that outlier in the record. No isolated speedup claim.

| Render refresh | First pair | Repeat pair |
| --- | --- | --- |
| Direct | 7.9/11.4, 7.3/10 | 7.1/10.3, 7/12.1 |
| 32 adds | 13.7/18.8, 13.7/21.8 | 12.3/17.3, 13/17.8 |
| Batch | 13.9/16.8, 14.7/25.5 | 13.5/21.7, 13.4/16.9 |
| 32 instances total | 203.9/223.3, 204.9/235.9 | 197.7/276.1, 198.9/217.1 |
| Texture | 5.3/11.8, 5.5/11.3 | 4.9/8.3, 13.8/25.9 |

Clean chain repeats measured 0.3/0.4 in both main runs. The 8×8 Vulkan
fixture with a 4×4 draw measured CPU evaluation 8.6/11.6 and 8.6/12.4,
32 B upload 3/3.3 in both and GPU pass 8.096/9.376 and 8/8.736.
Raw CSVs and logs use `Build/PR3cpu`, `Build/PR3repeatcpu` and
`Build/PR3gpu` with suffixes 1 and 2.

### Stage 2 admission

Stage 2 implemented over `0cf12dcc7` on 2026-12-27.

A private structural walk validates declarations and records once before
freezing. Cook checks the bounded envelope and remaining bytes before
allocating record arrays and requires the exact section end before admission.
Compiler and Cook share device limits. Shader completion can check tighter
limits from the layout alone. Map and owner checks stay independent.
The scoped Editor trace counts semantic walks across compiler workers.
Cold compilation observed one, resident reattachment and inspection added
none, and repeated collection binding observed zero.

Scratch reads must fit one live physical owner. A partial overwrite retires
the entire old range. Reading a temporary before reuse and touching every
reserved slot are allocator choices. Dropped both restrictions while
keeping output protection, initialized reads, gather-before-write semantics
and canonical unused fields. The MIR allocator owns logical last use.
The existing 64 KiB envelope limits instruction count to 3,640 even with
no other records. Deriving the cap retires the unreachable 4,096 limit.
No emitted bytes, generated code, GPU keys or schema versions changed.
No legacy reader or compatibility path was added.

Splitting the nullable walker removed the runtime ownership tables and
shape checks together with the duplicate structural walks. Stage 2 kept
physical address guards and interpreter-owned scratch for Stage 3.

### Stage 2 validation

Ran the Windows matrix below with MSVC Debug and Vulkan. All 25 Editor
targets passed (793 cases, zero skips) including compiler, runtime, Cook,
lifecycle and qualification. Built `Sandbox`, `SandboxPluginBuild` and
`DurinAssetTool`. `Build/PR2-Editor.log` records the tests and numeric
graph measurements. Direct, chain and texture reported 32/32/16 payload
bytes, 0/16/0 scratch bytes and 145064/146137/147370 retained map bytes,
matching Stage 1. No timing claim. `Build/PR2Dispatch.csv` contains all
16 distinct scene, profile, mode and sample combinations.

Resealed Cook payloads with an invalid destination failed after one walk.
Bad counts, stale schema, truncation and trailing section data failed before
the walk. Negative cases returned no map or bindings and left no resident
entry. Record tests covered every truncated prefix, independent count caps,
exactly 64 KiB and one byte over. Alias tests covered partial retirement,
unused scratch, repeated reads and in-place writes. A tighter uniform
buffer limit rejected a translated program before shader publication.

Game built `SandboxGameReceipt`. All 10 tests in the two Game targets
passed without skips using the fresh `Build/PR2Cook` corpus, including
high/low replay, dynamic changes and missing/corrupt shader stages.
See `Build/PR2-Game.log`. After removing a redundant Editor-only node
count check already enforced by MIR admission, all 155 compiler tests
passed again in `Build/PR2-Compiler.log`. No failures in the matrix.
Metal execution remains unverified on this Windows host.

### Stage 1 ownership

Stage 1 implemented over `bab8367c1` on 2026-12-27.

Lowering and bounded Cook decode own private builder storage. Lowering
derives the layout and decode checks the stored one. Admission moves the
records into a privately constructed const set. Imported mutable records
are copied at the builder boundary. Snapshots keep the program alive without
retaining a map. Missing programs fail and empty programs evaluate. Map copies
share the program but must rebuild shader content before registration.
Collection schemas now live with compilation output. Shader completion
cannot overwrite a populated program slot. No wire, Slang, layout or key
change. This stage retained the original structural and execution checks.

### Stage 1 baseline

Windows MSVC Debug Editor, RTX 3090, Vulkan 1.4.351, driver `0x9a100000`.
Before production edits, two processes per workload, eight warm-ups then
samples 0–99 verified in each series. Median/p95 in µs at indices 50/95.
Shared-host diagnostic only. Tails varied across processes, especially
GPU fixture CPU evaluation and warm requests. Repeat on a quiet host
before drawing performance conclusions.

| Workload | Game update | Render refresh | Clean repeat | Translation |
| --- | --- | --- | --- | --- |
| Direct | 176.2/213.1, 186.4/312.4 | 9.1/16.1, 10.4/29 | .2/.3, .2/.6 | 1658/1946, 1770/2204 |
| 32 adds | 196.5/344.4, 202.9/324.2 | 23/39.4, 24.5/38.4 | .3/.4, .3/.5 | 1919/2217, 1980/2391 |
| Batch | 236.7/353.2, 255.8/360.3 | 23/36.9, 25.7/44.8 | .3/.4, .3/.5 | 1887/2121, 1939/2250 |
| 32 instances total | 4427/5161, 4385/4846 | 368.2/683.6, 371.7/398.8 | 2.1/3.3, 2.1/2.3 | 2017/2410, 1975/2267 |
| Texture | 210.6/235.8, 210.1/266.9 | 4.5/5.5, 4.5/7.5 | .3/.3, .3/.3 | 2252/2408, 2266/2554 |

Direct, chain and texture had 1/1/0/1, 2/2/32/1 and 1/0/0/0
inputs/loads/instructions/slots. Payloads 32/32/16 B, scratch 0/16/0 B,
reported map bytes 144984/146057/147290 in run one (+64 each in run two),
estimated proxy bytes 368/464/376. Batch and instances use the chain.
Vulkan 8×8 input and 4×4 draw with readback outside timestamps gave
12.1/17.3 and 15.7/30.5 CPU evaluation, 3.1/3.4 and 3.1/3.8 upload
(32 B), 8/8.768 and 8.096/9.088 GPU pass. Separate warm requests took
444/548 and 451/805 for large, 478/582 and 494/986 for nested.
Raw logs and CSVs use `Build/PR1beforecpu`, `Build/PR1beforegpu` and
`Build/PR1warm` with suffixes 1 and 2. Existing series do not isolate
empty or spill timings, conversion, binding, allocations, copies or
admission counts. Add these when instrumenting the corresponding paths.
Do not infer costs from aggregate samples.

Fresh `Build/PR1stageDDC` and `Build/PR1stage{1,2}.log` recorded six
initial backend jobs and two pixel jobs (GeometryFragmentMain and
FragmentMain). VertexMain, SplineVertexMain, HitProxyFragmentMain and
ShadowFragmentMain hit memory. Fresh-process DDC served all eight misses.
Replay hit memory six times in both runs. Resident reuse and dynamic
edits submitted no new jobs.

### Stage 1 validation

Ran all Windows selections in the matrix below on the Stage 1 changes.
Editor built `Sandbox`, `SandboxPluginBuild` and `DurinAssetTool`. Across
25 targets, 790 tests passed with no skips after rerunning all 154
`MaterialCompilerTests`. The initial run passed 789 and failed the shader
diagnostic fixture which had manually marked a missing translation as
successful. It now uses real translation and checks both errors. Only
compiler tests changed after that run. Earlier compile errors in the
inline map constructor and migrated test accessors were fixed before
qualification. Logs in `Build/PR1-{Editor,Compiler}.log`.

`Build/PR1Dispatch.csv` contains all 16 unique combinations of two scene
distributions, profiling on/off, native/split dispatch and samples 0/1.
The rebased `WrappedDispatchAcrossViews` uses this matrix after its check
iteration. The previous plan's 432-row series used an older fixture.
Game built `SandboxGameReceipt` and passed all 10 tests in
`MaterialGamePreparationTests` and `MaterialCookGameDrawTests` against
fresh `Build/PR1Cook` with no skips. See `Build/PR1-Game.log`.
The current host cannot execute the migrated Metal caller.

## Goal

Make the Engine compiler and cooked loader responsible for executable
structure. Give the renderer one immutable program and one numerical
execution path. Work during a dirty update should depend on the values
to load, operations to execute and resources to bind. A clean read should
do none of that work.

The local reference is UE 5.8.2 CL 56702186 under
`Engine/Source/Runtime/Engine`. Compare the last-use remap and
`FixupAndCompress` in `Public/Materials/MaterialIRPreshader.cpp`, parameter
loads in `Private/Materials/MaterialUniformExpressions.cpp`, direct dispatch
and local bounds assertions in `Private/Shader/Preshader2.cpp`, and temporary
storage and deferred updates in `Private/Materials/MaterialRenderProxy.cpp`.
Durin keeps its pre-resolved inputs, independent texture refresh, finite
arithmetic policy, retained CPU snapshots and strict cooked-data admission.

## Architecture and decisions

```text
Editor MIR lowering ──┐
                      ├─> mutable candidate ─> validate and freeze ─> immutable uniform program
Bounded Cook decode ──┘                                                      │
                                                   admitted ShaderMap <─────┘
                                                          │
typed changes ─> resolved proxy inputs ─> numerical execution ─> immutable numeric snapshot
texture changes ────────────────────────────────────────────> resource bindings
                                          snapshot + bindings ─> published RHI range
```

A uniform program here means the numeric and texture declarations,
Preshader, output coverage and physical layout that must agree. It can
remain the finalized form of `FUniformExpressionSet`. Consume the builder
by move. Keep one copy of the records. Compiler-only MIR, allocation plans
and validator state die before runtime. Renderer and RHI never depend on MIR
or own validation rules.

| Boundary | Required checks and ownership |
| --- | --- |
| Decode before allocation | CookReader checks checksum, target, revisions, section lengths, overflow, record counts, total bytes, bounded reads and exact end. Preserve existing failure diagnostics and hard limits. |
| Candidate admission | Engine proves input uniqueness, shapes, addressing, initialization, output coverage, layout identity and resource limits for each newly created program. Reject before registration or execution. |
| Map and owner admission | Check target, requested entries, stage code and reflection, configuration, resource compatibility, collection layouts and current owner declarations. Recheck facts that can change independently of the program. |
| Input publication | Resolve inheritance and quality, reject stale identities or wrong types, convert numeric values within range, bind textures separately and commit batches atomically. |
| Execution and publication | Require correct buffer capacities and complete matching inputs. Detect dynamic arithmetic failure. Only successful results can be published. Keep queued draws alive through replacement and teardown. |

Do not add a mutable `bValidated`, program digest, second cache, legacy
reader, general checked/unchecked interpreter switch or permanent fallback
to the old path. Keep the fixed record representation unless a measured
problem justifies a separate format change. Defer variable-length bytecode,
in-place opcode families, JIT, incremental evaluation, asynchronous scheduling,
new numeric types and changes to scene depth policy.

## Delivery rules

- Land stages in order. Each commit must leave executable Editor and Game
  paths. Temporary sequencing below keeps the current checks until the
  type boundary and validator are in place. Remove superseded APIs and
  migrate callers together. No compatibility overloads for fixtures.
- Search Engine, Engine plugins, Sandbox and their tests for every changed
  shared symbol. Follow [build](../../../Agents/BuildAndRun.md) and
  [testing](../../../Agents/Testing.md) workflows. Use the final matrix to select
  affected rows at each stage. Preserve evidence for unchanged inputs.
- Update Current Status and checklists with tested revision, affected inputs,
  exact selections, counts, failures, skips, measurements and pending gates.
  Update the owning documents as each rule lands. Use this plan's path and
  exact stage heading for the implementation commit trailers.
- Baseline versions are compiler 35, generator 44, adapter 28, pass 42,
  binding schema 9, render layout 7 and cooked map schema 16. Review each
  producer boundary when changing semantics or records. Runtime-only
  refactoring need not invalidate unchanged products. Bump affected keys
  for changed outputs, reject obsolete formats and recook. Preserve authored
  assets. Keep CPU-only state out of GPU job keys.

## Implementation Stages

### Stage 1: Establish immutable program ownership and close execution bypasses

**Outcome** — Every callable evaluator receives a program produced by
successful admission. Structural checks still run during execution at this
stage so the ownership migration can be tested independently.

- [x] Before editing production code, capture the baseline described below.
  Trace `MaterialPreshaderCompiler.cpp`, `MaterialCompiledLayout.cpp`,
  `MaterialShaderCompilation.cpp`, `MaterialCompilationOutput.cpp`,
  `MaterialCookedProgram.cpp`, `MaterialShaderMap.h` and all evaluation callers.
- [x] Give the compiler and decoder an Engine-owned mutable builder.
  Consume it through a fallible finalizer that validates the candidate
  and moves storage into a read-only result. Ensure no retained builder
  reference or mutable container view can edit the executable afterward.
  Represent absent, empty-valid and failed programs distinctly.
- [x] Carry the admitted program through translation, shader job completion,
  map finalization and Cook replay. Protect the program slot from replacement
  after map publication. Account for default/error materials, CPU evaluation
  before GPU completion, copied candidates and resident map reuse.

**Retire or adjust**

- [x] Remove public execution of arbitrary mutable sets, mutation through
  copied finalized maps and implicit admission by `shared_ptr<const T>` or
  presence of `ShaderContent`. A candidate cannot enter a proxy or map cache.
- [x] Change `MakeComputedFixture`, `MakeRenderFixture`, `CompileDirectUniforms`
  and `EvaluateTestUniforms` to build admitted unit fixtures where necessary.
  Use actual translation for end-to-end tests. Update Vulkan and Metal
  callers of the raw set evaluator. Rebuild both candidates in
  `InputOrderAndLoadDestinationsAreIndependent` instead of editing a live set.
  Move negative tests to the candidate boundary before closing the old API.

**Acceptance**

- [x] Compile-time API checks or equivalent caller audits show no way to
  execute an unadmitted candidate. Failed finalization exposes no partially
  usable map. A failed copy cannot inherit publishable content. An admitted
  empty program works. Releasing the builder leaves retained results valid.
- [x] Compiler, runtime, lifecycle and Cook round-trip tests pass. Exercise
  different valid input orders and allocations, stale bindings, queued
  replacement, clean reuse and evaluation without a ready GPU stage.

### Stage 2: Centralize structural validation at program admission

**Outcome** — One structural validator serves lowering and decoded
candidates. It never reads instance values or performs numerical execution.

- [x] Replace `RunPreshader(nullptr, {})` with explicit structural validation.
  Separate inexpensive envelope checks needed before allocation from the
  semantic walk. Share record limits and operand descriptions with emission.
- [x] Validate declarations, unique complete loads, input projections,
  constant lanes and padding, allowed opcodes, arity, shapes, unused operands,
  swizzles and result widths. Check offset arithmetic before narrowing,
  scratch bounds, initialized reads within a single owner, output protection,
  exact occupied prefixes, resource slots, dimensions and device limits.
- [x] Model reads before writes so legal last-use reuse and contiguous views
  survive. Keep exact liveness and alias proofs in the allocator. A physical
  read mask cannot prove the last use of a logical value. Audit unread
  scratch and canonical padding rules individually. Drop rules that only
  constrain allocator choices without protecting semantics or the format.
- [x] Route compilation and Cook through the same finalizer. A previously
  admitted immutable program may be reused. Recheck a tighter device limit
  without rewalking instructions. Retain independent map, stage and owner
  checks. Until Stage 3, the old executor can still check its own accesses.

**Retire or adjust**

- [x] Remove repeated full program walks in `Finalize`, shader completion,
  `ValidateMaterialShaderMap` and resident installation for the same admitted
  object. Do not trust a serialized assertion of validity.
- [x] In `RejectsInvalidPreshaderRecordsAndBounds`, assert rejection by
  finalization and absence of a result. Delete the second expectation that
  the interpreter safely runs a known-invalid object. Adapt
  `RejectsMalformedLayoutsAtTheBoundary`, copied-map corruption tests and
  `CookedPreshaderRejectsEveryTruncatedPrefix`. Retain exact and one-over
  cases for every independent cap and the combined byte cap.

**Acceptance**

- [x] Demonstrate one semantic admission per new program and zero additional
  admissions for cache hits, inspection of the same admitted object or
  repeated owner binding. Use scoped test observation or a profiler.
- [x] Exercise corrupt counts before allocation, trailing/truncated data,
  structurally corrupt records with a valid envelope and checksum, stale
  schema, invalid bindings and missing stages. None reaches registration,
  publication or execution. Valid aliased reads, fan-out and in-place
  last-use writes pass. Compare accepted results across Editor and Game.

### Stage 3: Reduce runtime evaluation to loads and numerical execution

**Outcome** — The interpreter consumes admitted records without rebuilding
lane ownership, liveness or types.

- [x] Finish the typed execution entry in `MaterialPreshader.cpp` by passing
  temporary storage explicitly alongside required inputs and outputs.
  Keep direct loads, constants and arithmetic in one path. Gather
  operands before overwriting reused locations. Preserve zero padding.
- [x] Check caller-owned capacities and dynamic input completeness at the
  boundary. Keep cheap development assertions close to physical accesses.
  Preserve finite conversion and arithmetic failure in all builds. Abort
  before publishing partial results and retry on corrected input.

**Retire or adjust**

- [x] Verify that the Stage 2 split left no ownership tables, coverage scans
  or opcode legality checks in execution. Remove the remaining local arena
  from the interpreter when scratch is supplied by the caller. Exercise
  direct reads and empty programs without temporary allocations.
- [x] Replace tests observing internal masks and allocation order with
  numerical references. Retain `CacheTracksProgramAndRecoversAfterArithmeticFailure`,
  `NonFiniteUniformFailsEvaluationUntilCorrected`, rejected input writes,
  fallback, recovery, deferred coalescing and clean-read assertions.

**Acceptance**

- [x] Trace zero structural walks and zero validator allocations on dirty
  or clean execution. Direct loads require no scratch or instructions.
  Verify full results for four packed scalars, mixed lanes, permutations,
  shared VS/PS values, a long chain, disjoint lifetimes and large scratch.
- [x] Missing input, wrong dynamic type, non-finite input and finite operands
  causing overflow fail at the applicable boundary. No new range or stale
  preview is exposed. Corrected values recover. The measured 32-add chain
  still uses one output slot and 16 numeric scratch bytes.

### Stage 4: Dispatch executable opcodes directly to shared numeric kernels

**Outcome** — Each instruction selects its numerical implementation
directly. Folding and execution share arithmetic semantics.

- [x] Keep MIR eligibility, operand shape analysis and lowering in the
  compiler. Share operation definitions with admission. Dispatch directly
  from `EPreshaderOpcode` to the relevant numeric kernel. Use the admitted
  widths and scalar broadcast information. Keep make and swizzle explicit.
- [x] Preserve the supported subset, component order, dot accumulation,
  cross handedness, lerp arithmetic, signed zero where defined and rejection
  of non-finite results. Keep literal-only and GPU-only operations separate.

**Retire or adjust**

- [x] Remove the runtime reverse scan of `UniformOperations`, translation
  back to `EOperator`, repeated `Describe`/shape inference and second generic
  dispatch. Remove redundant stored fields only when derivable without
  reconstructing types at runtime. Avoid duplicating fold and VM formulas.
- [x] Keep `UniformOperationsMatchIndependentLaneReferences` and
  `LiteralOnlyRulesDoNotEnableUnsafeUniformOperations` independent of the
  implementation. Replace assertions about switch structure, enum order,
  generated arithmetic text and unrelated instruction sequences.

**Acceptance**

- [x] Cover every supported opcode and legal width including scalar and
  vector weights, splats, permutations and aliased operands. Invalid
  combinations fail admission. Compare against independent CPU references
  and Vulkan pixels. Retain the documented RGBA16F tolerance of 0.002.
- [x] No reverse lookup, MIR graph access or shape inference in a runtime
  trace. The same graph produces equivalent outputs and GPU requests.
  Check `CpuOpcodesDoNotAffectShaderRequests` and the shared WPO case.

### Stage 5: Publish compact inputs and simplify execution storage

**Outcome** — Resolve identity and convert parameters when they change.
The executor reads dense numeric data and owns no retained temporary state.

- [x] Use the admitted declarations to bind an input set to its program.
  Resolve names, inheritance, typed indices and quality at publication.
  Convert a changed numeric value once to the required float lanes. Keep
  missing distinct from zero. Preserve type and identity checks on queued
  deltas, full replacement and rebind. A stale delta cannot edit a different
  input after map, parent or quality changes.
- [x] Keep editable values in their authoring owners. Replace the proxy's
  generic numeric records with compact inputs. Keep texture references,
  samplers and fallbacks on their resource path. Commit batches atomically,
  skip unchanged values and preserve the queue and texture fences.
- [x] Start with writes directly into the retained output snapshot and
  bounded evaluation-local scratch. Compare against one contiguous temporary
  address space plus copying the final output. Measure allocation, bytes
  copied, small cases and spill cases. Keep only one implementation. Prefer
  direct snapshot writes unless the contiguous approach gives a repeatable
  end-to-end advantage. Never retain the scratch tail.

**Retire or adjust**

- [x] Remove per-load name/identity matching, variant unpacking and repeated
  float conversion from the executor. Do not keep both generic and compact
  numeric stores in a proxy. Preserve boundary validation for untrusted
  writes and runtime detection of computed overflow.
- [x] Move stale-input expectations to binding and publication tests.
  Update `RejectsOutOfRangeAndMistypedParameterWrites`,
  `RecompiledParentResolvesDynamicOverrideByIdentity`, dormant overrides,
  pinned quality, copy/interpolation and mixed batch cases. Assert resolved
  values and unchanged siblings without pinning physical input positions.

**Acceptance**

- [x] Prove unchanged inputs are not repacked per instruction or per draw.
  Numeric batches expose only final values. Resource-only updates reuse
  numeric bytes. Correct input clears restore inherited values. A pinned
  Low-only edit leaves High unchanged. Both recover after owner replacement.
- [x] Measure retained bytes, peak temporary bytes and allocation behavior.
  No scratch allocation for direct loads, no per-instruction allocations,
  bounded spill for maximum programs and no scratch in retained snapshots.
  Recheck header, padding, alignment and exact/one-over capacity.

### Stage 6: Make cache ownership and publication explicit

**Outcome** — Program identity, binding readiness and RHI publication
have separate, observable meanings with a single lifetime owner.

- [x] Let the immutable numeric snapshot retain its exact program through
  one owning reference. Obtain layout from that program. Preserve map
  association for draw selection and publication. Specify reuse under
  owner changes explicitly. Equal layout, stage bytecode or a matching
  ShaderBuild key never authorizes sharing values across distinct maps.
- [x] Use the presence of the required immutable resource binding set to
  express readiness, including the no-texture case. Preserve independent
  invalidation on texture reload. Preserve the last published layout for
  RHI compatibility when the CPU snapshot has been discarded.
- [x] Keep deferred requests coalesced. Depth eligibility is a legitimate
  synchronous consumer. Distinguish demand from duplicate execution. Keep
  queued draws, retained ranges, RHI release, cancellation, scene history
  and fallback behavior intact.

**Retire or adjust**

- [x] Remove layout subobject address comparisons and resource vector
  length as proxies for cache state. Avoid duplicate map owners, unrelated
  flags or a per-draw structural hash. Keep GPU publication distinct from
  CPU success. Remove stale-result reuse after failed replacement.
- [x] Replace internal pointer/array-size expectations with program identity,
  resource lifetime and execution-count assertions. Retain add/multiply
  map alternation, independent instances, texture replacement and sampler
  refresh, `TextureFenceCoversEitherOwnerOrder`, mapless deferred demand,
  shutdown and already-queued draw tests.

**Acceptance**

- [x] For the same inputs, alternating add/multiply/add maps with identical
  GPU requests returns 0.75, 0.125, 0.75. A new program cannot inherit
  the old snapshot. Different instances of one map remain isolated.
- [x] After first demand, clean draws cause zero evaluation and upload.
  Multiple edits before a single deferred demand yield one evaluation and
  publication. Texture-only changes cause zero numeric executions. Test
  synchronous depth checks separately, including overflow and recovery.
  Failed updates hide the new range while earlier sealed draws remain safe.
- [x] Verify nonlinear post-process blending (0.5 × 0.5 = 0.25), texture
  fallback, quality switches, compatible buffer reuse, incompatible layout
  replacement and final owner release on Vulkan.

### Stage 7: Qualify Editor and Game and retire transitional contracts

**Outcome** — One admitted program and one evaluator serve both presets.
The final report distinguishes correctness, structural work and measured
costs.

- [x] Audit production, plugins, Sandbox and tests for mutable execution
  entry points, old null-input validation, runtime owner masks, reverse
  dispatch, retained scratch, layout-address identity and alternate paths.
  Trace one numeric edit, one texture edit and one failed Cook load.
  Reconcile all versions and remove temporary probes and comparison paths.
- [x] Update [runtime ownership](../../../Runtime/Rendering/Materials/MaterialSystem.md),
  [shader stages](../../../Runtime/Rendering/Materials/MaterialShaderStages.md),
  [expression building](../../../Runtime/Rendering/Materials/MaterialExpressionBuilding.md)
  and [editor diagnostics](../../../Editor/Architecture/Materials/MaterialEditorLifecycle.md)
  for changed contracts. Keep numerical rules in one runtime owner.
  Distinguish program inputs, opcodes, output storage, numeric scratch,
  admission-only work and retained bytes.

**Retire or adjust**

- [x] Delete temporary builders exposed solely to tests, duplicate direct
  interpreters, fallback formats, synthetic equivalents of production
  compilation and checks of obsolete source spelling. Keep scoped
  qualification controls, independent arithmetic references and malformed
  candidate/archive coverage.

**Acceptance**

- [x] Complete the matrix and comparison below on final relevant inputs.
  Verify zero runtime admissions, no extra dynamic shader jobs, stable
  clean reads and reference-correct pixels. Explain regressions and resolve
  unexplained repeatable increases before closing. Document unavailable
  platforms separately. Leave required unavailable gates open.
- [x] Validate changed documents and all plans including archives. Record
  evidence in Current Status, check only passed items and set completion
  metadata. Leave physical archival to the normal archive cycle.

## Qualification matrix

Use registered targets in the applicable preset. Combine compatible
selections and reuse passing evidence only when relevant inputs and
environment still match. Add any newly affected shared API consumers.
The required end-to-end lane is Windows MSVC Debug with Vulkan. Migrate
Metal callers with shared APIs and record macOS results when available.

| Concern | Required evidence |
| --- | --- |
| Admission, ownership and math | `MaterialCompilerTests`, `MaterialRuntimeTests`, `MaterialFunctionTests`. Compiler and Cook rejection, bounds, independent opcode results, aliasing, static branches and packed GPU projections. |
| Lifecycle and publication | `MaterialCompileLifecycleTests`, `MaterialCompileShutdownTests`, `MaterialSceneVulkanTests`, `MaterialEditorInteractionTests`, `MaterialGraphEditingTests`, `MaterialEditingPersistenceTests`. Owner and quality replacement, diagnostics, queueing, cancellation, atomic updates and recovery. |
| Shader reuse | `MaterialShaderReloadTests`, `RenderShaderBuilderTests`, `RenderShaderCacheTests`, `RenderShaderContractTests`. Reuse and invalidation by entry, independent of CPU program identity. |
| Draw consumers | `MaterialRenderingVulkanTests`, `MaterialSceneTexturesVulkanTests`, `MaterialCollectionRenderQualificationTests`, `DirectionalShadowBaselineVulkanTests`, `PostProcessVulkanTests`, `StaticMeshRenderPreparationVulkanTests`, `WaterSurfaceRenderingVulkanTests`, `SceneImportVulkanTests`. Read back packed data, depth, mask, WPO, textures, collections and composition. |
| Packages and Cook | `MaterialPackageTests`, `StaticMeshMaterialTests`, `MaterialCookTests`. Follow [Cook replay](../../../Runtime/Rendering/Materials/MaterialSystem.md#cook-and-compatibility) with a fresh corpus. Run `MaterialGamePreparationTests` and `MaterialCookGameDrawTests` under Win64-Debug-DurinGame. Verify high/low edits, inherited overrides, missing/corrupt stages and no MIR or shader compiler dependency. |
| Uncovered binaries | Build `Sandbox`, `SandboxPluginBuild` and `DurinAssetTool` in Win64-Debug-DurinEditor and `SandboxGameReceipt` in Win64-Debug-DurinGame. Confirm the current native registry and required plugins. |
| Cost | `MaterialQualificationTests`, scoped CPU and GPU runs below and the opt-in dispatch replay with `DURIN_WRAPPED_DISPATCH_CSV`. Confirm the full case set ran. Investigate skips and initialization failures. |

## Measurement and evidence

- Use the [previous qualification](MaterialPreshader.md#stage-7-cost-comparison)
  as a historical reference, then capture a fresh pre-change baseline and
  final run on the same host, preset, driver, workload and cache state.
  Previous Debug medians were 9.8 µs direct, 20.5–20.6 µs for 32 adds,
  358.5–361.3 µs for 32 instances and 0.2 µs for one clean repeat.
  These are context, not timing thresholds.
- Run `FMaterialQualificationTests.NumericUniformRefresh` with distinct
  `DURIN_MATERIAL_REFRESH_CSV` files. Cover empty, direct, shared chain,
  batched edits, 32 instances, textures and clean repeats. Add a large
  scratch case. Separate game-thread conversion, render-thread execution,
  resource binding, range upload and GPU pass. Record demand, execution,
  admission and upload counts outside timed regions. Report input, load,
  instruction and output counts, allocation data when available, bytes
  copied, retained map/proxy bytes and peak scratch. Keep
  `WarmInputTiming` separate from dynamic updates.
- For `MaterialSceneTexturesVulkanTests` use `DURIN_MATERIAL_NUMERIC_TIMING=1`
  with the same 8×8 input and 4×4 draw. Keep readback outside timestamps.
  Run two independent processes per steady-state workload, eight warm-ups
  then 100 samples each. Verify indices 0–99. Report median and p95 at
  sorted indices 50 and 95. Follow [quiet-lane guidance](../../../Development/Build/NativeTestQualification.md#performance-qualification-and-concurrent-agents).
  Repeat noisy pairs. Label shared-host timings diagnostic and avoid
  attributing speedups to unmeasured work.
- Run `FMaterialShaderStageTests.PixelEditsHitWarmVertexCacheAndRequiredSetsAdmitAtomically`
  twice with `DURIN_MATERIAL_STAGE_DDC` set to one initially absent absolute
  directory. Record first-use backend jobs, resident hits, warm memory and
  fresh-process DDC by entry. Dynamic edits must submit no shader jobs.
- Store raw CSVs, traces and logs under ignored `Build/` or CI artifacts.
  Record paths, hardware, revision, selections, sample counts, variance,
  accepted tradeoffs and remaining risks in Current Status. Preserve
  correctness gates independently of timing.
