# RHI Diagnostics and Conformance

Summary: Define optional Metal and Vulkan diagnostics, native naming and command regions,
backend-neutral GPU timing and aggregate statistics, public-RHI conformance,
and diagnostic shutdown ownership.

Modules: RHI, VulkanRHI, MetalRHI, RenderCore, ApplicationCore

Last reviewed: 2026-12-27

## Portable RHI validation

`ENABLE_RHI_VALIDATION` defaults to enabled in Debug and Release and
disabled in Shipping. Use one value across all modules because it changes
public type layouts. When compiled in, the first `RHIValidation::IsEnabled()`
call caches the process setting. Only the exact value
`DURIN_RHI_VALIDATION=off` disables the decorators. Set it before startup
and compare modes in separate processes.

The [context decorator](RHICommandExecution.md#validation-and-native-submission)
checks execution state before forwarding commands. Resource access
failures can surface later in [ordered replay](RHICommandExecution.md#queue-dependency-validation).
`RHI_VALIDATION_CHECKF` reports a terminal assertion with the
`RHI validation:` prefix independently of `DO_CHECK`. Inspect the operation,
pass, binding or copy region and captured range where available. Exercise
terminal failures in isolated processes.

The Vulkan setting below controls native diagnostics independently.
Neither switch relaxes command admission, required creation, thread
affinity, native safety or GPU retirement requirements.

## Diagnostic Configuration and Lifetime

Set `DURIN_RHI_DIAGNOSTICS=on` before process startup to record automatic
RDG pass regions and enable Metal command diagnostics in Debug and Release.
RHI caches the exact value on first use. Other values and Shipping leave
these diagnostics off. The switch is independent of portable validation,
GPU timing sampling and Vulkan native facility negotiation. With diagnostics
off, RDG records no automatic region commands. Metal skips native strings,
group replay, diagnostic clock reads and diagnostic counter locks.

For a source editor launch, set `VulkanRHI.Validation` in the project's
`Configs/DurinEditor.yaml` or in `Saved/Configs/DurinEditor.yaml` beside the
runtime executable. Game uses `DurinGame.yaml`. Restart the application to
apply the setting.

```yaml
VulkanRHI:
  Validation: on
```

`on` requests diagnostics in Debug and Release. `off` and an absent setting
disable them. Invalid values are logged once and resolve to `off`.
Shipping always disables these Vulkan diagnostics. The Khronos validation layer and
`VK_EXT_debug_utils` are independent optional facilities requested by this setting.
Their absence or debug-messenger creation failure never prevents an otherwise
supported backend from starting.

`FRHIDiagnosticAvailability` distinguishes requested, supported, and active
state for debug utils, validation, and the messenger. Vulkan publishes this
state only after successful instance negotiation. One optional messenger is
owned by `FVulkanDynamicRHI`; its callback state remains valid until the
messenger is destroyed, and the messenger is destroyed before its instance.

The callback is safe for arbitrary driver threads, never mutates backend state,
and returns `VK_FALSE`. It maps Vulkan severity to the engine log, counts every
set message-type bit, bounds text to 4,096 UTF-8 bytes, and uses a thread-local
recursion guard. Message content remains in the ordinary log; only saturating
counters are retained by the diagnostic snapshot.

Routine Vulkan startup emits one Info-level summary naming the selected GPU and
its Vulkan API version. Device and queue configuration, swapchain creation,
descriptor-pool allocation, unavailable optional requirements, and informational
or verbose driver/validation messages use Trace. These details remain available
in the default non-Shipping file log without filling the default console. Warning
and error diagnostics and recovery notifications retain their existing levels.

## Native Names and Recorded Regions

Debug names and regions are diagnostic metadata. They never participate in
resource, view, descriptor, render-pass, framebuffer, pipeline, or cache
identity. Public descriptor names propagate to their native resource family;
internal objects use deterministic `Durin.<role>[.<stable-index>]` names without
addresses, frame numbers, CPU serials, or completion tokens. Native names are bounded
to 255 UTF-8 bytes at a code-point boundary. Unavailable debug utils is a
counted no-op.

Automatically synthesized buffer and texture views are keyed by their parent
resource, backend allocation identity, and complete portable view description.
Diagnostic names therefore cannot split that cache or turn repeated parameter
binding into native view creation. Mutable wrappers such as swapchain back
buffers must change backend allocation identity when their backing set is
recreated. Explicit view factories remain uncached for callers that request
distinct logical view objects.

`FRHICommandListBase::BeginDiagnosticRegion` and `EndDiagnosticRegion` record
owned names and replay identically inline or on the RHI thread. Names and nesting
depth do not gate admission. Empty names use `Unnamed`; Vulkan bounds native names
to 255 UTF-8 bytes at a code-point boundary. An unmatched end increments the
saturating invalid-region observation and records no command, including in Shipping.
Finishing a regular or render-pass subcommand list with open regions records one
invalid-region observation and appends the matching ends before sealing. Thus a
child cannot close or leak regions into its parent. Immediate-list regions may
remain open across dispatch, regular-list insertion, and GPU submissions on the
same physical queue; names remain owned by the backend logical stack after replay.

Regions may cross render-pass boundaries. Vulkan emits render-pass names as point
markers, independently of public region nesting. Internal transfer labels remain
nested pairs. RDG records the retained pass name around immediate, owned
and upload work. Pass markers follow pipeline selection and remain local
to the recording list.

Metal keeps logical names on the command context. The first encoder labels
its command buffer. Each render, compute, transfer or timestamp encoder
gets an operation label with the innermost region or render pass name when
available. It pushes the full stack in order and pops it before ending.
Region changes within an open render encoder update both stacks. A new
encoder reopens the remaining logical names. Native begin/end counts and
depth describe the encoder stack, including reopen operations.

Vulkan closes native region labels before sealing a command buffer and reopens
the owned logical names in nesting order when the next command buffer begins.
Native begin/end statistics count those close/reopen operations; point markers
have separate insertion accounting. Missing debug utils remains a counted no-op.
Open regions still forbid changing physical queues. GPU timing intervals retain
their existing pairing, dispatch, submission, and physical-queue restrictions;
relaxing label metadata does not relax query lifetime or synchronization.

## GPU Timing

The immutable capability snapshot publishes `bSupportsGPUTimestamps` and
`GPUTimestampNanosecondsPerTick` for the selected immediate graphics queue.
Vulkan support requires nonzero queue `timestampValidBits` and a finite positive
timestamp period. Metal probes stage-boundary counter sampling and allocates
a shared timestamp sample buffer before publishing support. Unsupported backends publish `false` and `0.0`.

Renderer diagnostic sampling uses `ShouldSampleRHIGPUTiming()` in addition to
an active timing consumer. `SetRHIGPUTimingSamplingEnabled` controls sampling
at runtime; it defaults off in Shipping and on in Debug/Release. Hardware
capabilities remain independent. Disabling sampling prevents new diagnostic
queries, but does not cancel existing intervals or disable explicit RHI query
creation for runtime algorithms and backend conformance. Recording reservation
and backend commit always execute, including when assertions are compiled out.

`RHICreateGPUTimingQuery` returns one counted interval on supported devices.
Callers check timestamp capabilities first; live-slot pressure grows storage
instead of returning null, and native allocation failure terminates. Recorded begin/end commands retain it through
replay. Different queries may nest on one command list and must close in strict
last-in-first-out order; crossed or unclosed intervals are invalid command
admission. One query cannot overlap, cross command lists, or be reused while
recording or pending. `RHIGetGPUTimingResult` is a const, nonblocking read with
`Unsupported`, `Pending`, `Ready`, or `Invalid` state; it never submits, flushes,
waits, resets a query, or changes ordering.

After replay records an interval end, the Vulkan command context retains the
query until context finalization transfers ownership to its submission payload.
The physical queue retains that payload through completion
and resolves its queries before releasing it. Dropping the caller's reference
between CPU replay and native submission is valid. Discarding an unsubmitted
payload invalidates its intervals and permits recording them again; failed
submissions retain their query owners in quarantine until device shutdown.

Vulkan lazily grows pages of 64 intervals (128 timestamp slots per page) when
all current slots are live. There is no fixed 1,280-interval admission ceiling. Each pair is reset and written in
its recording command buffer, retained by the exact submission payload, and
read without a wait flag after the payload timeline value or fallback fence
completes, before publishing the
payload's logical sync points as successfully complete. Threaded Vulkan
serializes interrupt-side resolution with recording, statistics and slot
reuse. A result may already be ready by the time submission returns.
The timing manager owns query slots, conversion and statistics; it does not
maintain a separate completion timeline or pending-query owner list. Slot reuse requires
completion and a released query generation. Growth does not wait for the GPU;
native allocation failure or host OOM terminates through the common RHI boundary.
Capacity statistics describe currently allocated storage.

Each interval captures its recording queue's timestamp width and requires its
end on the same physical queue. Timestamp subtraction masks both samples to
that width and uses
modular unsigned subtraction. Conversion multiplies once in extended precision,
rounds to the nearest nanosecond, and saturates on overflow. Native ticks,
query-pool handles, and queue properties remain backend-private.

For comparisons across submissions Vulkan enables `VK_KHR_calibrated_timestamps`
when available, with `VK_EXT_calibrated_timestamps` as fallback. Only a ready
query on such a device exposes a backend-private device interval. The timing
manager snapshots the raw endpoints, queue identity, valid width and period
under its resolution lock. Consumers compare intervals from one logical device
using the narrowest participating width and a bounded capture window. Without
either extension, ordinary duration queries remain available. See the
[Vulkan timestamp query rules](https://docs.vulkan.org/spec/latest/chapters/queries.html#queries-timestamps)
and the [RDG measurement protocol](../../../Development/Build/RenderingPerformanceBaseline.md#rdg-async-compute).

Metal grows shared buffers of 256 interval pairs. All pages belong to one
device generation. Replay checks this identity even for slots beyond the
first page. Diagnostics track live slots, replayed intervals, query polls,
reused slots and invalid completions. Queries retain their
slots through backend shutdown. Markers use the start of a nonempty blit
encoder outside a render pass. On the admitted Apple GPU path, resolved
counter timestamps are host nanoseconds. The published period is 1 ns.
Do not apply the CPU Mach timebase to these values.

A blit can finish while earlier graphics work is still running. For each
recording, take the earliest start and latest end across the marker pair
and the native GPU times of fully enclosed command buffers, including
standalone markers. Convert command buffer seconds to nanoseconds once.
Keep marker boundaries for a buffer containing work outside the interval.
The span includes gaps and counts overlapping work once.

Each participating Metal command buffer retains the query once, even
when it contains both markers. The open scope reserves the end contribution
so early completions cannot publish. Closing the scope transfers that
reference to the final buffer. The query aggregates the span and failure
state and publishes only after every contribution arrives.
Cancellation or native failure invalidates the interval. The query keeps
no command buffer alive and inserts no GPU wait. Pending queries cannot be
reused. Timing results do not replace completion markers for renderer
update admission or resource retirement.

## Aggregate Snapshot and Reset

`RHIGetDiagnosticSnapshot` returns one backend-neutral value from the RHI owner
thread. It composes each existing authority once and never waits for GPU work:

| Section | Authority and stable meaning |
| --- | --- |
| Availability | requested/supported/active diagnostic configuration |
| Executor | existing command executor counters, serials, backlog, and queue peaks |
| Graphics cache | existing capacities, occupancy, hits/misses, native creation, eviction/failure, descriptor and persistence observations |
| Memory | existing allocation classes, heap budgets, transfer/wait pressure, arena gauges, and native retirement |
| Completion | submitted/completed tokens, pending submissions, successful and failed native buffers, total and maximum completion latency |
| Messages | saturating severity/type, truncation, and recursion-drop counters |
| Naming/regions | naming/label attempts, failures/skips, invalid regions, active depth, and high-water |
| Timing | fixed capacity, allocated pages, live/pending/ready intervals, high-water, failure/reuse/poll/result/overflow counters |

On Metal, heap zero reports `currentAllocatedSize` and
`recommendedMaxWorkingSetSize` in bytes. The latter is advisory. These
values do not measure physical residency. In [heap qualification modes](RHIResourceViewsAndTransfers.md#experimental-transient-aliasing)
the device-local arena reports the current capacity of all retained
automatic and placement pages. Live usage combines automatic heap used
sizes and native placement interval sizes counted once per chain. Free
gaps and unoccupied page tails contribute only to capacity. The high-water mark samples successful
allocations. Allocation classes separately count shared dynamic versions,
upload staging and newly allocated readback buffers. Transfer counters cover staging
uploads and CPU readbacks. GPU waits time explicit completion and readback
waits, including timeouts. Pipeline creation and reuse come from the
existing graphics and compute caches.

Metal completion tokens refer to the direct queue timeline. Pending,
completed and failed command buffer counts also include standalone uploads,
readbacks and presentation. Latency measures host time from commit through
completion handling and payload release, including queue delay. GPU duration
comes from the independent timestamp query. The completion callback reports
readbacks and timing before releasing dependencies and publishing retirement.
No snapshot adds an idle wait.

Counts are `uint64`, sizes are bytes, and durations are integer nanoseconds.
`FormatRHIDiagnosticSnapshot` is deterministic text for explicit logs/captures;
the value structs remain the machine-readable contract and no per-frame log is
emitted by default.

`RHIResetDiagnosticStatistics` delegates to reset-capable authorities on the
same owner thread. It preserves diagnostic availability, executor lifetime
statistics, cache capacity/occupancy, heap budgets, live allocations and arena
bytes, completion tokens and pending work, active region depth, timing pages,
and live/pending/ready queries. Interval counters clear; high-water values
restart from their corresponding live gauge. Repeated snapshots do not change
rendering, submission, counters, or query state.

## Conformance Boundary

Public functional results never depend on a Vulkan handle or test-only native
callback. The GPU-serialized `VulkanRHIIntegrationTests` target owns paired
inline/threaded resource, copy/readback, timing, named draw/pixel, failure,
snapshot, stress, and WSI scenarios under the `durin-gpu` resource lock.
Backend-neutral validation and executor rejection/failure remain in focused
headless RHI targets.

The supported Win64 topology qualifies main and ImGui detached viewports for
create, public clear/present, unavailable output, resize, transactional
candidate recovery, teardown, and shutdown. The backbuffer publishes the actual
selected swapchain format rather than the preferred request. Out-of-date and
suboptimal native results enter the same recreate path; the current test seam
does not synthesize those driver results and records that limitation honestly.

Conformance requires identical functional bytes/pixels and ordering in inline
and threaded modes. Optional diagnostic activation and measured timing values
may differ. Stress observations must remain within declared executor, cache,
arena, query, and viewport ownership bounds.

## Shutdown

Shutdown first closes RHI admission and drains CPU replay. Vulkan then waits all
published completion tokens, releases pending timing intervals, destroys
viewport-owned presentation resources, query pools, command/descriptor/transfer
pools, and deferred native objects, stops and destroys the messenger, and only
then destroys the instance. No callback, query, command label, or native object
may outlive its owner. Diagnostic-on and diagnostic-off startup/shutdown use the
same ordering.

## Related Documentation

- [RHI capabilities and Vulkan startup](RHICapabilitiesAndVulkanStartup.md)
- [RHI command execution](RHICommandExecution.md)
- [RHI resource views and transfers](RHIResourceViewsAndTransfers.md)
- [Graphics state and bindings](GraphicsStateAndBindings.md)
- [Vulkan memory and GPU completion](VulkanMemoryAndGPUCompletion.md)
- [Viewport rendering](../Pipeline/ViewportRendering.md)
- [RHI and Vulkan backend evolution](../../../Roadmaps/Archive/2026-08/RHIAndVulkanEvolution.md)
- [Native tests](../../../Development/Build/NativeTests.md)

## Related Code

- `Engine/Source/Runtime/RHI/Public/DynamicRHI.h`
- `Engine/Source/Runtime/RHI/Public/RHICommandList.h`
- `Engine/Source/Runtime/RHI/Public/RHIResources.h`
- `Engine/Source/Runtime/RHI/Private/DynamicRHI.cpp`
- `Engine/Source/Runtime/RHI/Private/RHICommandList.cpp`
- `Engine/Source/Runtime/RenderCore/Private/RDG/RDGExecution.cpp`
- `Engine/Source/Runtime/MetalRHI/Private/MacOS/MetalDiagnostics.cpp`
- `Engine/Source/Runtime/MetalRHI/Private/MacOS/MetalGPUTiming.h`
- `Engine/Source/Runtime/MetalRHI/Private/MacOS/MetalSubmission.cpp`
- `Engine/Source/Runtime/VulkanRHI/Private/VulkanDiagnostics.h`
- `Engine/Source/Runtime/VulkanRHI/Private/VulkanDiagnostics.cpp`
- `Engine/Source/Runtime/VulkanRHI/Private/VulkanGPUTiming.h`
- `Engine/Source/Runtime/VulkanRHI/Private/VulkanGPUTiming.cpp`
- `Engine/Source/Runtime/VulkanRHI/Private/VulkanDynamicRHI.cpp`
- `Engine/Tests/Native/VulkanRHITests/Private/VulkanStartupTests.cpp`
- `Engine/Tests/Native/VulkanRHITests/Private/VulkanDiagnosticsTests.cpp`
- `Engine/Tests/Native/VulkanRHITests/Private/VulkanPublicRHIConformanceTests.cpp`
