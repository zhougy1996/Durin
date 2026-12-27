# Native Test Qualification

Summary: Define GPU environment admission, quiet timing lanes, and Vulkan creation memory measurement policy for explicit native-test qualification.

Last reviewed: 2026-12-27

Use this document only for hardware, performance, scale, or memory qualification.
Routine selection follows [Agent Testing Workflow](../../Agents/Testing.md);
selection, execution, and reports follow [Native Test Execution](NativeTests.md).
The rendering measurement catalog, baseline matrix, and comparison protocol are
owned by [Rendering Performance Baseline](RenderingPerformanceBaseline.md).

## GPU Qualification Environments

On macOS, GPU qualification uses the native Metal device. The default Codex
sandbox restricts Metal services. Do not run a GPU test or Metal probe in
the sandbox merely to reproduce that restriction. For
optional coverage, report GPU execution as unavailable under the
[agent testing rules](../../Agents/Testing.md). When an
explicit user request or acceptance gate requires GPU execution, request the
normal sandbox-escalation approval and run the exact registered qualification
selection outside the sandbox. Record the unsandboxed device name and receipt;
never bypass authorization or weaken the test to turn sandbox initialization
failure into a pass.

### Native Vulkan Event and Aliasing Qualification

On Windows run `.\DevTool.bat test VulkanQueueQualificationTests --report`
for headless Vulkan qualification with authored shaders. The fixture
enables `VulkanRHI.Validation`. Native-event cases require
synchronization2 and native events and fail on unsupported devices rather than
counting full-barrier fallback as a pass. For scene output and aliasing,
run `SceneRenderQualificationTests` on the native device of each host.
`ShaderDrawQualificationTests` checks exact hit-proxy IDs and distances,
ImGui color and clipping, and Metal binary shader creation. Both targets
run inline and threaded without a second device.

To select an alternate ICD, supply a task-local `--environment-setup` script
that sources the host SDK setup first and then sets `VK_DRIVER_FILES` and
`VK_ICD_FILENAMES` to the same ICD manifest. Host setup can overwrite environment
variables supplied only before the launcher. Record the actual selected device,
API/driver versions, queue families/counts, and manifest/library hashes.
Software ICD execution validates Vulkan API behavior and exact output, not GPU
performance or unavailable independent queue topologies. The 2026-10-18 closeout
matrix is recorded in the [multi-queue plan](../../Plans/Archive/2026-10/RdgRhiMultiQueueExecution.md).

## Performance Qualification and Concurrent Agents

Run `./DevTool test WorldPartitionQualificationTests --report` for the CPU
LHGrid baseline. On Windows use `.\DevTool.bat`. Search the JUnit output for
`[LHGrid]`. The fixture places 16,384 single-actor groups across four floors.
The setup time includes `SpawnActor` with distinct names and bounds creation.
Placement and primary index construction exclude actor and cell creation.
Each query mode reports the first call separately from 128 moving-source
samples, including median and p95 latency, exact bounds
checks and hits. The percentage counts exact distance tests after box pruning.
Each mode, including the 160 m 3D query, must average fewer exact tests than
10% of the cells in this fixture. Results are checked
against a full scan outside the timed interval. Compare runs on the same host
and preset. The test has no latency threshold and excludes streaming I/O.

The `[StreamingPolicy]` table uses the same 3D cells and 160 m radius.
One, four or sixteen sources move for 128 frames after warm-up. Source
paths have centers 480 m apart (`far`) or 24 m apart (`near`). Activated and
preload requests alternate by source. Hits and pending jobs are frame averages.
Cells stay unloaded to measure a backlog of activation and preload requests.

Each timing pair is median/p95 in microseconds. Query includes recording hits.
Merge creates the demand map, reserves space for the tracked cells and replays
the hits. Build reconciles tracked cells, reserves pending work for the combined
targets, updates requests and releases the demand map. Sort orders pending work
by priority, distance and placement index. Schedule sums merge, build and sort
per frame before computing percentiles. It excludes query, validation and
level transitions. Each frame checks the winning state and nearest distance
against independent per-state minima and verifies order using tuple comparison.

Run `./DevTool test WorldPartitionLifecycleQualificationTests --report` with
an editor preset. On Windows use `.\DevTool.bat`. The `[PIE]` rows measure
`DuplicatePlayWorld` for 4,096 generated cells, then compare the old per-entry
GUID scan with full batch validation on those same placements. Both comparison
timings are outside the creation interval.

A source covers the first 128 cells. The test preloads, activates, unloads,
reloads and retires real PIE level instances. It compares reload with the
default four loading slots and with unlimited loading. Activation is capped at
eight starts per tick in both cases. Each row reports streaming update count,
peak simultaneous loads, maximum update time and cumulative update time.
Preload includes the first spatial index build. Timings exclude World ticks,
state checks and disk I/O. Compare peak time and steps together, since a
lower peak can require more updates.

`TextureCompressionQualificationTests` is an explicit CPU qualification target:
run `./DevTool test TextureCompressionQualificationTests`.
It compares serial and bounded parallel compression of deterministic 1024x1024
inputs for BC1, BC5 and BC7, with one warm-up and three measured samples per
mode in alternating order. It reports median compression time without timing
assertions. Results describe the selected build profile and host; they do not
measure end-to-end file import. This target is excluded from ordinary
domain and `all` runs. Routine texture tests only check output and lifecycle behavior.

Material feature targets retain correctness coverage without repeated latency
sampling. Run `./DevTool test MaterialQualificationTests --report`
explicitly (on Windows, use `.\DevTool.bat` as the launcher) for
maximum-graph layout median/p95, graph-load timing, cold/warm shader compilation,
and instance-variant payload sizes. These CPU qualification cases are excluded
from ordinary domain and `all` runs.

Ordinary correctness builds and tests may run while other agents are active,
subject to the repository's single-writer and no-overlapping-build rules. GPU
timing qualification is different: results are authoritative only from an
exclusive quiet GPU lane with no competing agent test, editor, browser workload,
capture tool, or other GPU application. A machine reboot is not required when
the qualification supplies its documented warm-up.

The `durin-gpu` resource lock serializes physical GPU owners within one CTest
scheduler. `durin-rhi-lifecycle` separately serializes real backend startup,
shutdown, and module replacement while allowing CPU-only tests to overlap.
Neither lock coordinates independent DevTool/CTest invocations, separate
worktrees, agents, or external applications. When any of those may be competing,
run correctness coverage normally but label timing output diagnostic only: do
not rebaseline a threshold, accept a performance gate, or claim a regression
from it. Rerun the exact qualification selection in a quiet window; prefer
consecutive passes and report the warm-up/sample count and median/p95.
Statistical stability checks can reject bursty contention, but stable sustained
contention is indistinguishable from a code regression without exclusive
execution.

## Vulkan Creation Qualification Memory

On Windows, `VulkanCreationQualificationTests` and
`MaterialCreationQualificationTests` retain the active Khronos validation DLL
until test-process exit. Before the first `RHIInit`, the fixture creates and
destroys a minimal Vulkan instance on the test main thread and acquires one reference to the validation
DLL selected by the Vulkan loader. The bootstrap is outside measured rounds.
The fixtures enable `VulkanRHI.Validation` in Debug and disable it in Release.
The bootstrap runs only when engine policy requests diagnostics. An unavailable validation
layer leaves ordinary RHI capability negotiation in control. Initializing the
DLL on a short-lived RHI owner thread and retaining it afterward is insufficient
and caused crashes in the tested layer. It does not use an SDK path override
or request a layer when validation is disabled. Every RHI instance, device and resource still follows
its ordinary teardown. Host receipts record
`validation_layer_lifetime=main_thread_bootstrap_process_if_available`.

This is a test-host lifetime policy: repeated validation DLL unload/reload can
retain allocator arenas and dominate process private-memory measurements.
The verified SDK 1.4.357.0 Windows reproduction grew even with only
`LoadLibrary`/`FreeLibrary` and no Vulkan calls. Keeping the DLL loaded allows
its allocator to reuse memory while preserving validation checks. The evidence
does not require an engine-runtime ownership change or establish that all
remaining process memory is an engine leak. Detailed historical measurements
remain in the [creation qualification investigation](../../Investigations/RHICreationQualificationAttribution.md).

Use the same layer-lifetime policy, validation settings, SDK/layer, GPU driver,
cache seeds and instrumentation for both sides of a memory comparison. Old
DLL-unload measurements are attribution evidence, not a directly comparable
acceptance baseline. Retaining the layer does not waive memory budgets or
replace the documented warm-up and quiet-lane requirements. A test whose
purpose is DLL unloading must use a separate process or dedicated
characterization fixture; do not add its churn to creation qualification.
Do not disable validation or set `MIMALLOC_DESTROY_ON_EXIT` as a general fix.
The temporary absolute-path diagnostic override and standalone probe were
removed after attribution; the ordinary test command applies the policy.
