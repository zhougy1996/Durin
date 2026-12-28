# Rendering Performance Baseline

Summary: Define the reproducible RHI, RDG, and Renderer performance qualification selection, measurement ownership, authority, and comparison rules.

Last reviewed: 2026-12-28

## Selection

Find the configured qualification targets tagged `render-performance`.
Run each matching name separately, in sequence, with the same preset and
a quiet GPU. The final command illustrates one target. Record one report
per target. CTest locks do not coordinate separate DevTool processes.

```bash
./DevTool configure --preset MacOS-arm64-Release-DurinEditor -DDURIN_ENABLE_TRACY=OFF
./DevTool test list render-performance --preset MacOS-arm64-Release-DurinEditor
./DevTool test RDGQualificationTests --preset MacOS-arm64-Release-DurinEditor --test-jobs 1 --report
```

Use an ordinary Release Editor preset for performance comparison. Debug, Tracy,
validation, sanitizer, capture-tool, and concurrent-machine results remain useful
diagnostics but cannot establish or replace a release performance budget. The
repository's Release preset currently resolves `DURIN_ENABLE_TRACY=AUTO` to on,
so explicitly configure it off and verify `DURIN_WITH_TRACY=0` in the measured
target's compile definitions. Run correctness gates separately from timing
acceptance.

For functional regression coverage use `RenderContractTests`,
`VulkanRHIIntegrationTests`, `GBufferQualificationTests` and `DirectionalShadowBaselineVulkanTests`.
Run the following measurement targets separately from those checks.

Use the production scheduler default and record the actual worker count from
the startup log. Run targets separately on an idle host. A correctness run
with a smaller worker pool provides no timing baseline.

## Measurement Inventory

| Target | Workload and authority | Primary observations |
| --- | --- | --- |
| `RDGQualificationTests` | Backend-free synthetic and production-shaped graph compilation; diagnostic on every host | declaration/compile median and p95, dependency and transition counts, per-name culling decisions |
| `VulkanAsyncComputeQualificationTests` | Headless Vulkan RDG fork and join with identical raster and compute readers | Device frame span, reader windows, intersection and uncovered time, graph transitions and batches |
| `VulkanCreationQualificationTests` | Vulkan resource batches and checked binding submission | shader and resource creation time, instrumentation overhead, allocation pressure; binding producer and queue/replay CPU samples |
| `MaterialCreationQualificationTests` | Fixed production material frames | producer/render/GPU completion spans, synchronous operations, queue and native creation counts |
| `MaterialQualificationTests` | Backend-free material publication/resolve and compiler/editor workloads | parameter-scale proxy publication/resolve median/p95, cached resolve cost, compiler/layout costs |
| `StaticMeshRenderPreparationQualificationTests` | Disjoint and mixed static and dynamic views | visible primitives, command hits, misses and dynamic builds. The retired geometry preparation container has no timing or capacity metric |
| `MaterialCollectionRenderQualificationTests` | Stable parameter-collection world rendered at 192x108 | RenderView CPU samples and persistent command hits/misses |
| `GPUScenePerformanceVulkanTests` | 64 colored box instances and an optional wrapped dispatch benchmark | Mean batch wall time per rendered frame and optional dispatch CSV |
| `DirectionalShadowPerformanceVulkanTests` | Five boxes and a receiver under a directional light, 1920x1080 | Mean batch wall time per rendered frame through GPU completion, 30 warm-up and 120 measured frames |
| `MetalReassociationTests` | Native Metal paired shader comparison on macOS | GPU command-buffer median/p95, paired deltas, output differences and a split-origin visibility check |
| `HDRDisplayMappingQualificationTests` | 1920x1080 copy and FXAA routes | GPU median/p95 and incremental FXAA cost |
| `VolumetricCloudQualificationTests` | Spatial compute/fragment routes and temporal quality tiers | GPU median/p95, samples, route counters, history and retained target bytes, output parity |

Do not add a target to this domain merely because it initializes Vulkan. It must
own a stable performance, scale, or memory workload and publish reproducible
observations. Correctness-only Vulkan integration remains outside this catalog.

### GPUScene measurements

On Windows, `GPUScenePerformanceVulkanTests` runs `MeasuresInstanceGrid` with
the production worker count. It renders a 256x256 grid using the default view
settings. After 30 warm-up frames, the test measures 120 submissions through
GPU completion. The interval excludes world updates and image readback.
Historical per-pass and forced-path measurements used different workloads.

For `MeasuresWrappedDispatch`, set `DURIN_WRAPPED_DISPATCH_CSV` to a writable
absolute file path. This optional benchmark requires GPU timestamps and large
storage buffers.

### Metal floating-point reassociation

Run the Release Editor preset above with Tracy off. Run this command three
times with separate report names, in a quiet GPU window.

```bash
DURIN_TEST_KEEP_WORK=1 DURIN_RHI_VALIDATION=off ./DevTool test MetalReassociationTests --preset MacOS-arm64-Release-DurinEditor --test-jobs 1 --report Build/MetalOrder-1.xml
```

The target compiles mounted shaders through ShaderBuild. The ordered variant
uses the emitted MSL. The default variant removes only the reassociation
pragma. Both retain precise remainder, resource slots and MSL 2.0. The test
submits native Metal commands directly, with one completed command buffer per
sample. Run separately with `MTL_DEBUG_LAYER=1` to check the bindings.

- PostProcess runs a fullscreen triangle at 1920×1080 with exposure 1, bloom
  disabled, HDR ramps and a checker pattern. Compare copy and FXAA separately.
- SkyLighting uses a mipmapped 128-square RGBA16F cube. Time the six faces
  and eight specular mips in one encoder with 128 samples, then the 128-square
  BRDF LUT with 1024 samples. The LUT is cached in the renderer.
- An untimed InstanceCulling probe places two bounds 16 m apart at a shared
  high origin of 1207959552 m. The ordered path must select only instance 0.
  Record the default path independently.

Each workload runs three rounds of 30 warm-up and 120 measured pairs. Alternate
which variant runs first. `pairs.csv` in each fixture directory stores GPU
end minus start in microseconds. Report nearest-rank median/p95 per variant
and the median of 100 × (ordered / default − 1) across pairs. Inspect both
order strata. `output.csv` compares all RGBA16F channels from the first warm-up
pair. Changed channel counts and maximum absolute errors are diagnostics.
Compilation, CPU encoding, readback and file writes are outside GPU timing.
These isolated workloads establish neither complete frame cost nor cooked
library performance.

### RDG async compute

Run `./DevTool test VulkanAsyncComputeQualificationTests --preset Win64-Release-DurinEditor --test-jobs 1 --report`
on Windows using the host launcher. Use a quiet GPU and disable Tracy. The
fixture selects threaded replay, disables portable and Vulkan validation and
prints the synchronization and queue configuration. Check the log for skips.
A missing queue topology or device timeline leaves that comparison open.

A graphics clear produces one RGBA8 texture. Compute then raster read it into
separate outputs. Each pixel runs the same 1024 dependent integer steps. Check
both outputs byte for byte and against CPU probes outside timing. Capture one
plan before sampling. The four variants use the same declarations except for
async policy and the explicit edge in Ordered.

| Variant | Placement | Question |
| --- | --- | --- |
| Serial | Async disabled, one physical queue | What does the default policy cost? |
| Ordered | Same family, separate queues, compute precedes raster by dependency | What does the fork and join cost with overlap suppressed? |
| Shared | Same family, separate queues, independent readers | Does removing the dependency shorten the frame? |
| Dedicated | Separate families, exclusive resource ownership | What does the ownership transfer path cost? |

Measure an 8×8 control and 1024×1024 and 2048×2048 workloads. Each variant and size runs
three times with 30 warm-up and 120 measured frames per run. Reuse pipelines,
textures and timestamp slots. Drain once per frame after submission. Preserve
the full CTest log before the next invocation. Each `[AsyncRDG.Raw]` tuple
contains frame end, raster begin/end and compute begin/end in nanoseconds
relative to the frame start. `[AsyncRDG]` reports nearest-rank median and p95, the gap between disjoint windows and the number of frames with positive intersection.

Following UE 5.8 RHI GPUProfiler's timestamp stream union, intersect the two
top-of-pipe to bottom-of-pipe windows on one calibrated device clock. Subtract
their union from the GPU span between markers around graph execution. This
remainder includes producer, transitions, submission gaps and the epilogue.
The small control measures aggregate scheduling and synchronization cost.
Neither metric isolates a barrier instruction. Compare intersection with both
serial controls because pipeline stages and waits can overlap even when shader
work is ordered. A positive intersection alone cannot establish concurrent
shader execution. Evaluate frame time separately. These frames exclude swapchain
presentation and scene rendering. Keep production policy decisions open until
a representative renderer workload also passes the quiet-lane protocol.

### Vulkan submission measurements

For a submission policy comparison, run the same non-shipping executable
twice under the same conditions. Set `DURIN_VULKAN_MINIMAL_SUBMITS=off` for
the reference and `on` for grouping. Verify `[AsyncRDG.Policy]` and preserve
each full log and JUnit file before the next run. The historical `payloads`
field in `[AsyncRDG.Counts]` counts native submit infos. Sum the inspected
command buffer counts separately to check that grouping preserved work.
The reference may contain numerically covered waits. Grouping checks that
none remain in this single-call-per-leg fixture.

To isolate transition recording, keep `DURIN_VULKAN_MINIMAL_SUBMITS=on`
and vary `DURIN_VULKAN_BATCH_TRANSITIONS=off` and `on` in separate
non-shipping processes. Check `batch_transitions` in the policy log.
The default groups acquire prefixes and release suffixes inside explicit
GPU submissions. Command buffer counts may change here. Compare the end
query points with the logical batch signals and check the raster reader's
actual wait before interpreting submission counts.

The same async compute qualification attaches a device-local observer for
the headless graphics and compute queues. In the inspection frame,
`[AsyncRDG.Submit]` lists each accepted submit info with its native call
number, queue, timeline value, command buffer count, opposite queue wait
value and hexadecimal destination stage mask. `[AsyncRDG.Signal]` maps
RDG batch IDs to queue values. `[AsyncRDG.Readers]` locates each reader's
end timestamp in a payload. The fixture checks actual wait placement
against the dependency plan and the final graphics join. Check the call
containing the reader end as well. The compute reader launches in the
second call. Independent raster work can launch in the first graphics
call. Raster work that waits for compute launches in the return call.
Compare individual submit infos even when calls are shared.

Each `[AsyncRDG.Schedule]` tuple gives the number of ready physical queue
groups, their original payload count and total host scheduling time in
nanoseconds. Counts include the end-of-frame retirement markers, one
per physical queue. Each ready group makes one native call. Each interval starts at request dispatch or the end of the
previous group and ends before native preparation. It includes routing
and queue-head dependency checks. The between-call interval can include
scheduling of the next queue group.

For submission-thread measurements run the threaded timeline fixture
with `DURIN_VULKAN_SUBMISSION_THREAD=on` and `off`. Keep both batching
switches fixed. Check `worker` in the policy log and `submission_thread`
in JUnit. Each `[AsyncRDG.Dispatch]` tuple gives native calls executed
on the device worker, nanoseconds from group collection to first native
entry (launch), and RHI nanoseconds joining the worker (acceptance).
Launch includes submit-info preparation. With worker-side planning it
excludes inbox residence and scheduling. Older launch measurements
included the thread handoff. Acceptance includes scheduling and driver
work that overlaps the join. Do not add it to submit time.

Each `[AsyncRDG.Inbox]` tuple records started requests, peak FIFO
depth at request start (including the active request), groups prepared by the worker and total
nanoseconds from admission to request start. This includes waiting behind
earlier requests in the FIFO.
Use `inbox`, `schedule` and `launch` to distinguish these host intervals.
The worker counts are zero in direct mode. The schedule metric only
records productive queue visits, excluding visits that remain blocked.
The one-frame drained fixture exposes little replay to overlap.

Each `[AsyncRDG.Host]` tuple matches one `[AsyncRDG.Raw]` tuple by policy,
size, round and frame index. The first four fields count calls, submit infos,
timeline waits and waits numerically covered by a prior wait on the same
queue with the same stage mask. This last count assumes exactly one possible
opposite queue in the fixture. The remaining eight fields are nanoseconds.

| Field | Host measurement |
| --- | --- |
| submit | Sum of successful queue submit calls |
| first | First graphics submit |
| compute_submit | Subsequent compute submits |
| return | Subsequent graphics submits |
| between | Sum of gaps from call return to next call entry, including observer overhead |
| idle | Wall time for all physical queue waits at frame drain, including publication and native waits |
| publication | RHI thread blocking for completion publication |
| native_wait | Direct fence or timeline wait on the RHI thread |

Read `[AsyncRDG.Counts]` for the per-frame counts, checked for consistency
within a round. The probe rejects overflow and GPU waits that begin
before the last request is handed off. With inline submission, the last
driver return marks that handoff. The worker can submit another queue
while the owner waits for an earlier point. Historical idle values timed
the native device idle call alone. Counts carry no performance thresholds.
The host steady clock and GPU timestamps have independent origins. Do not
subtract one from the other or add the drain to the GPU frame duration.

### Cross-batch submission

The [RDG async qualification target](#rdg-async-compute) also runs
`FVulkanSubmissionQualification.CrossBatchProgress`. This native fixture
forces threaded submission on two same-family queues and disables both
validation layers. Keep tracing off for timing. It uses timeline signals
without command buffers to isolate host scheduling. Each burst has N
independent compute calls, a compute producer and one graphics call with N
submit infos. Only the graphics head waits on the producer. The same N + 1
requests carry the same 2N + 1 payloads in two arrival patterns.

- Ready places all graphics payloads after the producer in the final request.
- Forward adds one graphics payload to each independent compute request.
  The blocked graphics FIFO grows to N entries and wakes once. The first independent
  call precedes stall reporting. The other N - 1 independent calls and
  the producer return before the graphics head wakes.

Use N of 1, 4 and 15 to compare increasing burst sizes. Each of
three rounds alternates which pattern runs first in each pair. Each pattern
gets 30 warm-ups and 120 measured bursts. The RHI thread constructs the
batches before the clock starts. It waits for device idle after timing each
burst. No sleeps or artificial producer gates participate.

Each `[Submission.Raw]` tuple contains these fields in order. Times use
steady-clock nanoseconds. `[Submission]` reports nearest-rank median and
p95 per round. Several intervals overlap across threads.

| Field | Meaning |
| --- | --- |
| drain | First request handoff through return from the acceptance drain |
| parked | First blocked sweep through successful wait recheck |
| schedule | Sum of scheduling intervals for ready queue groups |
| submit | Sum of successful driver calls |
| acceptance | Time spent joining the worker at drain |
| inbox peak | Maximum FIFO depth sampled at request start |
| parked peak | Maximum graphics suffix depth, including its head |
| other calls | Compute driver returns while graphics was parked |
| early calls | Driver returns strictly before final request admission |
| inbox | Sum of admission-to-request-start intervals across requests |

The current tuple omits the former full-inbox, backpressure and
block-handoff fields. Queue residence sums overlapping intervals
across requests and can exceed wall-clock latency.

Early calls establish progress before producer admission. Other calls can
include work performed while the producer waits in the inbox. Neither
metric measures GPU completion. See [queue tracing](Profiling.md#rendertracing)
to investigate a stalled FIFO separately.

### Readback acceptance and replay

`FVulkanSubmissionQualification.ReadbackReplayOverlap` runs in the
[async qualification target](#rdg-async-compute) with threaded RHI and
Vulkan submission enabled and both validation modes disabled. Each
sample queues one asynchronous 8×8 RGBA8 texture readback followed by
1, 8 or 32 updates of that texture and corresponding transitions. Both
arms require two worker requests and two native calls. The join control
explicitly drains after the readback. The deferred arm allows replay
to continue. The `join` and `defer` cases use a single executor submission.
The `cross_join` and `cross_defer` cases close the readback with
`SubmitFence(None)`, queue a prerecorded graphics list and wait for
`SubmitFence(SubmitToGPU)`. The timed interval includes both submissions
and the wait for ordered CPU retirement. The fixture alternates arm
order, warms up 30 pairs and measures 120 pairs in each of three rounds
per size. After the timed CPU fence the fixture drains the submission
worker before reading its probe. GPU idle, polling and byte verification
follow.

Each `[Replay.Raw]` tuple contains five steady-clock intervals in
nanoseconds. `[Submission]` reports nearest-rank median and p95 by
arm, upload count and round.

| Field | Interval |
| --- | --- |
| fence | Calling SubmitFence through return from its CPU wait |
| replay | RHI markers around the updates and transitions |
| overlap | Intersection of replay with the first native driver call |
| acceptance | RHI time spent in blocking acceptance joins |
| driver | Sum of both native calls |

The acceptance counter here and in `[AsyncRDG.Dispatch]` measures only
blocking joins on the RHI thread. The readback sample includes the
post-fence drain in this counter. The CPU fence interval excludes it.
Older measurements that required driver acceptance at CPU close use a
different fence definition.

Overlap excludes inbox residence, native preparation and GPU execution.
The control requires zero intersection. Scheduling can also produce zero
in an individual deferred sample. These measurements include host thread
scheduling variability. Do not add overlapping intervals or extrapolate
CPU fence savings to GPU frame time.

### Binding Update and Submission Workload

`FMaterialQualificationTests.ProxyPublicationAndResolveBaseline` measures 32
proxies with 8, 32 and 128 scalar parameters. Each of three runs has 30 warm-ups
and 120 samples. Each sample changes one value, publishes and resolves every
proxy, then measures unchanged cached resolution separately. Assertions and
publication copies remain inside the measured interval on both revisions. This
isolates proxy work, not GameThread instance mutation or GPU execution. The
fixture writes `MaterialProxyBaseline/samples.csv` and prints per-run median/p95.

Run `./DevTool test MaterialCollectionRenderQualificationTests --report`
for the three-run, 30-warm-up/120-sample Collection workload. It measures `RenderView` CPU work for
two masked sections at 192x108 with a fixed world snapshot and Unlit view.
Each sample must draw both sections. Frame boundaries and the draw check
fall outside the measured interval. The CSV records CPU duration and
persistent command hits and misses per sample.
`MaterialRenderingVulkanTests` retains the world-snapshot correctness
checks without repeated sampling or an environment-variable benchmark mode.
Retain work with `DURIN_TEST_KEEP_WORK=1` and record the exact revision, command,
build/Tracy settings and log/XML alongside each CSV. Debug or nonexclusive runs
are diagnostic; these fixtures impose no device-independent timing threshold.

The compatible-instance [GBuffer culling path](../../Runtime/Rendering/Pipeline/GBuffer.md#compatible-instance-culling)
remains explicitly opt-in. Eligible ISM draws use per-instance visibility at
any group size. Standalone meshes use ordered GPU IDs with direct draws when enabled.
The 2026-10-18 plan closeout waived complex timing
qualification and makes no speedup, crossover, independent-queue overlap or
memory-performance claim. Enabling an automatic policy or expanding into
multi-draw, bindless grouping, GPU Scene or Hi-Z still requires a separate
measured justification under this protocol. Native correctness receipts do not
replace those measurements.

### Vulkan creation and binding

`VulkanCreationQualificationTests` shares one threaded headless device
across the suite. The binding workload uses layouts derived from its compiled
shaders. The former synthetic PSO rounds added unused bindings to vary cache
keys and have been retired. Resource batches
reuse the device and release each batch before the next round. Queue peaks
and cache metadata reflect the shared lifetime. Compare measurements only
with the same selection and order of cases. Earlier per-device rounds used
different cache and memory baselines.

`FVulkanCreationQualificationTests.BindingUpdateAndSubmission` uses the checked
`DeferredBufferVersions.slang` input for graphics and compute, each with direct
and indirect commands. Each sample records 1024 draws or dispatches in a complete
RHI frame, so descriptor caches follow normal frame retirement. Scenarios
reuse unchanged bindings, replace one uniform binding while retaining storage,
or reset the same pipeline and restore its bindings. Pipeline reset measures
the existing reset boundary; it does not measure a change to a different PSO.
The fixture checks all output pixels, including alternating uniform values.

The compute loop orders consecutive writes to the same image with a
[UAV barrier](../../Runtime/Rendering/RHI/RHIResourceTransitions.md#uav-write-decay),
including across frames. The barrier is outside the per-command producer
timers and contributes to combined and replay time. Compare compute timings
only with runs using the same barriers and pixel addressing. Each dispatch
selects its output pixel through an aligned offset in a prebuilt uniform
buffer. The producer submission interval includes this binding update.
Collect a new baseline when comparing results from earlier fixtures.

For each scenario, six runs provide three reference A/A pairs, with 30 warm-up
and 120 measured samples per run. `BindingTiming/samples.csv` records producer
parameter-update time, producer command-recording time, queue/replay completion
time, and combined CPU time in nanoseconds. The combined interval includes
render-pass/pipeline setup and RHI-thread replay; GPU idle waits and readback
are outside it. Producer columns do not isolate backend parameter-update or
native encoding time from replay. `device.txt` also records the cold combined
graphics/compute pipeline creation duration and total device cache metadata;
these are observations, not isolated prepared-operation storage measurements.

Set `DURIN_TEST_KEEP_WORK=1` when collecting a receipt; successful tests otherwise
remove their work directories and raw samples. Preserve the printed work path
alongside the log and XML. Report medians/p95 and A/A noise from the raw rows;
the fixture also publishes per-run numeric timing properties and stable
`BindingTiming` console lines. It does not infer a quiet lane, assert device-independent timing
budgets, or supply Metal/mapping-counter coverage. Sparse bindings, descriptor
arrays, dynamic offsets, and distinct-pipeline reuse retain separate correctness
coverage in `VulkanRHIIntegrationTests`.

## Baseline Matrix

The default baseline is Vulkan, Release Editor, dedicated RHI thread, validation
off, no capture tool, production async-compute policy off, and backend queue
policy disabled. Record deviations rather than silently comparing them:

| Dimension | Required baseline | Optional comparison |
| --- | --- | --- |
| CPU execution | threaded RHI | inline replay to isolate queue/replay cost |
| GPU queues | graphics queue only | explicitly opted-in same-family or dedicated compute |
| transitions | production default | forced full versus split lowering on event-capable hardware |
| shader/PSO state | warm unless the workload names cold creation | cold creation/cache-miss run |
| diagnostics | Vulkan validation off | validation-on correctness observation |
| build | Release Editor, Tracy off | Debug/Tracy diagnostic only |

Target-owned fixtures define their frozen resolution, content, warm-up, sample
count, and correctness checks. New frame-oriented measurements use at least 30
warm-up frames, 120 measured frames, median and nearest-rank p95, and three
consecutive runs. Creation workloads may use a smaller explicitly documented
round count when exercising many independent cache keys.

## Authority and Comparison

A result is authoritative only when all of the following are recorded:

- exact Git revision, preset/configuration, compiler, and runtime options;
- GPU/device name, driver, Vulkan API/SDK and validation state when applicable;
- workload identity, resolution, warm-up, samples, runs, and cache state;
- raw test log and XML report path;
- an exclusive quiet timing lane as defined by
  [Native Test Qualification](NativeTestQualification.md#performance-qualification-and-concurrent-agents).

Results from another adapter, Debug/Tracy builds, or a busy
machine are observations. They may find a large regression or validate the
measurement pipeline, but they must not freeze a threshold or accept a timing
gate. Existing named RTX 3090 gates stay adapter-qualified; never transplant
their thresholds to another device.

Compare the candidate and reference revision with identical instrumentation,
fixture data, cache preparation, environment, and alternating run order when
both revisions can be measured in one quiet window. Preserve raw samples.
Median protects the central result; p95 detects intermittent stalls. A stable
sustained external load is not distinguishable from a regression without the
exclusive lane.

## Result Recording

Test-specific console prefixes remain part of their owning fixtures. Machine-
readable values also belong in GoogleTest properties. Qualification targets run
through CTest, whose JUnit aggregate does not retain inner GoogleTest properties;
the stable prefixed console lines and a normalized checked-in receipt therefore
remain required. Use lowercase property names with an explicit unit suffix such
as `_ns`, `_us`, `_bytes`, or `_count`; include warm-up/sample/run counts and an
`authority` value. Do not encode device-dependent thresholds into a generic
target name.

Plans may cite a result receipt and summarize the decision, but this document
owns the lasting selection and comparison protocol. Plans do not duplicate the
target inventory or quietly redefine authority.

## Related Documentation

- [Native Test Qualification](NativeTestQualification.md)
- [Native Test Execution](NativeTests.md)
- [Native Test Authoring](NativeTestAuthoring.md)
- [CPU Profiling](Profiling.md)
- [RHI Diagnostics and Conformance](../../Runtime/Rendering/RHI/RHIDiagnosticsAndConformance.md)
- [Render Graph](../../Runtime/Rendering/Pipeline/RenderGraph.md)
- [2026-09-29 Apple M4 diagnostic receipt](RenderingPerformanceBaselineReceipt20260929.md)
- [2026-12-02 render graph compile diagnostic receipt](RenderingPerformanceBaselineReceipt20261202.md)
- [2026-12-15 Vulkan translation diagnostic receipt](RenderingPerformanceBaselineReceipt20261215.md)
- [2026-12-15 ordinary translation follow-up](RenderingPerformanceBaselineReceipt20261215P7.md)
- [2026-12-15 independent raster replay](RenderingPerformanceBaselineReceipt20261215P8.md)
- [2026-12-24 RHI validation costs on Vulkan](RenderingPerformanceBaselineReceipt20261224.md)
- [2026-12-24 RDG async compute on Vulkan](RenderingPerformanceBaselineReceipt20261224Async.md)
- [2026-12-24 Vulkan cross-queue submits and waits](RenderingPerformanceBaselineReceipt20261224Submit.md)
- [2026-12-24 Vulkan payload grouping](RenderingPerformanceBaselineReceipt20261224Payload.md)
- [2026-12-24 Vulkan transition batching](RenderingPerformanceBaselineReceipt20261224Transitions.md)
- [2026-12-25 Vulkan queue scheduling](RenderingPerformanceBaselineReceipt20261225Coordinator.md)
- [2026-12-25 Vulkan submission thread](RenderingPerformanceBaselineReceipt20261225SubmissionThread.md)
- [2026-12-25 Vulkan multi-batch submission](RenderingPerformanceBaselineReceipt20261225MultiBatch.md)
- [2026-12-25 Vulkan cross-batch queue progress](RenderingPerformanceBaselineReceipt20261225QueueProgress.md)
- [2026-12-25 Vulkan submission inbox handoff](RenderingPerformanceBaselineReceipt20261225Inbox.md)
- [2026-12-25 Vulkan readback acceptance and replay](RenderingPerformanceBaselineReceipt20261225Acceptance.md)
- [2026-12-25 RHI cross-submission acceptance](RenderingPerformanceBaselineReceipt20261225CrossSubmission.md)
