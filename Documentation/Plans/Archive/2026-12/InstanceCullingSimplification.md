# Instance Culling Simplification Plan

Summary: Align mesh pass ownership, submission data and deferred culling with UE 5.8 while preserving Durin's renderer contracts.

Last reviewed: 2026-12-26

Status: Archived
Completed: 2026-12-26

## Current Status

Stages 0-8 completed on 2026-12-26. Stage 0 uses `d01890fea`.
Stages 1-7 share one change because the context layout, command storage,
setup, consumers and test access must migrate together. The 17 Editor
targets, counts, wrapped replay and cooked Game path passed on this
implementation (`3750c1c7d`). Stage 8 records the final evidence.
Only documentation changed after testing. No timing threshold was
accepted. A controlled comparison is needed before attributing timing
changes to this refactor.

## Goal

Use the installed UE 5.8.0 CL 53629095 as the source reference. Keep
the [existing behavior](InstanceCullingArchitectureRefactor.md#final-verification)
and [GPUScene contract](../../../Runtime/Rendering/Scene/GPUScene.md#instance-culling-contexts).
Keep public Engine APIs, shader ABI, picking identities and GPUScene row
ownership stable. Explain every material deviation in the stage that owns it.
Do not add unused stereo, HZB, Nanite or mobile paths.

## Implementation Stages

### Stage 0: Audit the UE reference and capture the baseline

- [x] Trace production and fixture callers in Engine and Sandbox. Capture
  the pre-change workload and identify validation boundaries.

The reference is under UE Renderer. Private `MeshDrawCommands.h:106`
embeds the context and `MeshDrawCommands.cpp:1422,1492-1508` moves it
and chains setup. `SceneRendering.cpp:5078-5102` selects view IDs and
flags. `InstanceCullingManager.cpp:49,99` registers views and starts
deferred work. Public `InstanceCullingContext.h:264-275,329` describes
per-command submission. Private `InstanceCullingContext.cpp:728-732,
1574-1594,1768-1781` batches or waits, writes metadata and consumes it.

Durin currently allocates one context per scheduled pass and a separate
generated owner per GPU pass. Visible commands store offset and stream.
Generated work also allocates a parallel uint32 index per pre-compaction
command. The manager stores an array of view pointers. Two telemetry
fields count the same arguments. Fixture-only inspection leaks into the
production interface.

Win64 Release Editor, Tracy off, OBS and NV_GR2608 layers disabled.
Only documentation changed since `7ccc4b4de`. Reuse its
`Build/InstanceCulling56/final.csv` (62 rows, SHA-256
`e598d042e1607d68a2db67f8a6a35b67bda246197d372de69d94a3cf17339e21`)
and `dispatch.csv` (432 samples). The same material counts case with
`DURIN_GPUSCENE_FAMILY_SAMPLE_FILE` produced
`Build/InstanceCullingSimplification/familyBefore.csv` after 30 warmups
and 120 measured frames. Shared hardware timings are diagnostic only.

### Stage 1: Separate context and mesh command dependencies

- [x] Make the mesh pass depend on the context. Remove the context header's
  dependency on the pass definition and verify the include boundary.

`InstanceCullingContext.h` depends on forward declarations for the
visible command list and instance inputs. `MeshPassProcessor.h` includes
the context. Setup receives commands, source span and direct storage
explicitly, removing the reverse friendship.

### Stage 2: Embed the context in the mesh pass

- [x] Move the context by value once. Preserve direct-only operation,
  rejection before ownership transfer, delayed setup and abandonment.

Like UE the pass takes a movable context by value. `SetupGraph`
marks scheduling even after upload consumes the submission. A foreign
graph or wrong pass fails before moving. Durin keeps ordering and
instance work as two continuations because the latter requires the
family upload after all dynamic writers. The pass already holds task
state and needs no additional task context wrapper.

### Stage 3: Simplify manager admission and view registration

- [x] Separate admission outcomes from storage. Keep view selection in
  Renderer and avoid needless view work. Verify empty and multi-view totals.

UE registers primary views once and reuses their IDs for multiple
passes and stereo. Durin selects only one GPU primary per receiver
or cascade. The old CPU ID was used once and never uploaded. Admission
now snapshots the view directly in RDG after resource checks. Merged
packing still assigns batch-local indices shared by compute groups.
Use a shared registry if several passes need the same snapshot.
The short-lived result carries the context by value and records policy
and fallback separately from optional observation. A direct context
alone cannot distinguish unsupported hardware from unavailable kernels.

### Stage 4: Unify final mesh draw command information

- [x] Give each final draw a single submission description. Check size,
  compaction and direct, generated direct and indirect addressing.

UE keeps an auxiliary array and packs the indirect byte offset or
instance count. Durin reuses two existing words on the visible command
to carry mode and element offset. The instance count already exists.
A third mode distinguishes generated direct IDs from CPU fallback.
Element indices preserve the shader ABI and become byte offsets during
submission. Compile-time checks enforce 8-byte info and 48-byte visible
commands. No additional mapping array is needed.

### Stage 5: Unify setup and submission decisions

- [x] Make setup and recording consume the same description. Preserve
  per-source uniforms, invalid-range rejection and failed dispatch behavior.

Setup copies the descriptor during compaction. Recording rejects
missing dispatch, invalid argument indices and mismatched transport.
Mixed runs exercise both argument offsets, the unculled tail and budget
fallback. Direct draws keep per-source picking uniforms.

### Stage 6: Audit deferred batching and resource lifetimes

- [x] Compare the UE deferred path with RDG declaration deadlines. Verify
  independent phases, split and merged ranges and cancellation.

UE queues a destination with the deferred context or joins immediately.
Durin seals receiver and shadow participants separately. RDG needs the
buffer identity and copy usage when the consumer declares parameters.
Device limits can split a batch and change that identity. Only packing
and subranges wait for Resources. The pass drains ordering and instance
work, the graph owns upload and feedback records, and pending queries
retain no pass. Keeping these lifetimes distinct permits early teardown.

### Stage 7: Narrow diagnostics and remove duplicate counters

- [x] Move fixture inspection behind test access and consolidate duplicate
  telemetry. Migrate all affected consumers and document lasting contracts.

Only the test helper exposes load balancers, forced budgets and
synthetic generated setup. Tests inspect final descriptors and graph
results. `GPUCullingCommands` replaces two identical counts. The shader
and CPU comments now agree on the visibility-tested count.

### Stage 8: Qualify the final implementation

- [x] Compare all 62 rows and inspect allocation changes and CPU/GPU samples.
  Exercise the previous 17 Editor targets, wrapped replay and cooked Sandbox
  Game path. Check document status and record any remaining limitations.
  Use the [build](../../../Agents/BuildAndRun.md) and [test](../../../Agents/Testing.md)
  workflows. Retain raw evidence under `Build/`.

Win64 Release results in `Build/InstanceCullingSimplification/` used
the Stage 0 settings. `editor.xml` passed the 17 targets listed in the
[previous qualification](InstanceCullingArchitectureRefactor.md#final-verification)
with zero failed, disabled or skipped targets. The GPUScene contract
fixtures compile into RendererSceneContractTests. GPUSceneVulkanTests
covers backend integration. `counts.xml` passed and `counts.csv` matches
the Stage 0 file byte for byte. After rebuilding SandboxGameReceipt and
refreshing Editor cook prerequisites, the same two roots produced 16
fresh packages in `Cook/`. The Release Game replay passed (`game.xml`).

The embedded context removes one heap allocation per scheduled pass.
Generated passes retain their GPU work owner but drop its index vector
and four bytes per pre-compaction entry. Direct paths skip the 144-byte
view snapshot. These are storage changes inferred from the layout.
The embedded value replaces a pointer and uses additional inline space.
All 432 rows of `dispatch.csv` match the previous replay by workload,
mode, profiling state and sample for generated bytes, dispatch count,
upload count and bytes, and staging allocation count and bytes.

Shared-machine diagnostics in microseconds, median / nearest-rank p95.
Each family run used 30 warmups and 120 samples. Each eye retained one
source batch and one indirect draw throughout.

| Family CSV | Submit | Init views |
| --- | ---: | ---: |
| familyBefore | 479.2 / 843.6 | 47.85 / 91.9 |
| familyAfter | 539.4 / 827.0 | 58.4 / 113.9 |
| familyB | 509.45 / 814.8 | 51.4 / 88.2 |
| familyC | 482.5 / 772.9 | 47.85 / 107.3 |
| familyD | 493.35 / 686.1 | 50.7 / 81.0 |

For wrapped mode with profiling off (36 samples each), Generic CPU
moved from 1711.2 / 2814.9 to 733.2 / 826.5 and GPU from
2027.55 / 2328.8 to 1973.36 / 2183.49. UnCulled CPU moved from
2032.95 / 2989.3 to 800.35 / 1124.3 and GPU from 3063.06 / 3495.46
to 2972.51 / 3293.63. This synthetic replay skips ordinary grouping.
All four family submit medians exceeded the single baseline while
p95 decreased. Variability and shared hardware prevent a causal claim.
Repeat alternating revisions on a quiet machine for performance decisions.
