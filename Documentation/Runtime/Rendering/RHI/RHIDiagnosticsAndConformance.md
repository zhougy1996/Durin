# RHI Diagnostics and Conformance

Summary: Define optional Metal and Vulkan diagnostics, native naming and command regions,
backend-neutral GPU timing and memory queries, public-RHI conformance,
and diagnostic shutdown ownership.

Modules: RHI, VulkanRHI, MetalRHI, RenderCore, ApplicationCore

Last reviewed: 2026-12-29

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
off, RDG records no automatic region commands. Metal skips native strings
and group replay.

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

When the instance enables `VK_EXT_debug_utils`, Vulkan attempts to create a
messenger and loads device naming and label functions independently of that
attempt. The device owns naming and label dispatch. `FVulkanDynamicRHI`
owns the optional messenger and destroys it before its instance.

The callback is safe for arbitrary driver threads, never mutates backend state,
and returns `VK_FALSE`. It maps Vulkan severity to the engine log, bounds text
to 4,096 bytes, and uses a thread-local recursion guard.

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
to 255 UTF-8 bytes at a code-point boundary. Vulkan skips unavailable debug utils calls.

Automatically synthesized buffer and texture views are keyed by their parent
resource, backend allocation identity, and complete portable view description.
Diagnostic names therefore cannot split that cache or turn repeated parameter
binding into native view creation. Mutable wrappers such as swapchain back
buffers must change backend allocation identity when their backing set is
recreated. Explicit view factories remain uncached for callers that request
distinct logical view objects.

## GPU Breadcrumbs

`FRHICommandListBase::BeginBreadcrumb(Name, Query)` opens a named GPU event.
The optional query measures that same event. `EndBreadcrumb()` closes the
innermost event on the recording list. Both label commands borrow the same
immutable `FRHIBreadcrumbNode`. Its address distinguishes simultaneous events
with identical names. Backends track nesting in replay order because a child
list can execute inside a scope opened on another list.

`FRHIEventNameView` borrows the name until recording. Literals and named
constants passed through `FRHIEventNameView::Static` keep their static storage.
The recording segment copies runtime strings and string views.

For a dynamic label, pass the final text directly to the recording call,
as in `Commands.BeginBreadcrumb(std::format("Scene.View{}", Index))`.
The input must remain valid until the call returns. Backends can reuse the
recorded name across command buffer switches without formatting it again.

The validation context preserves node identity on both edges.
When the caller supplies a query, separate timing commands sample the GPU
immediately after opening the label and immediately before closing it.
Backends can skip debug labels without skipping the samples. Discarding
recorded work releases uncommitted reservations.

Use `FRHIBreadcrumbScope` for lexical scopes. Only its destructor can close
the event. It verifies that
the current node is the one it opened, even when nested names match. It skips
untimed markers when command diagnostics are disabled. An explicit query still records. RDG uses
the scope around immediate, owned and upload pass work after pipeline
selection. Each list owns its nesting. Empty names become `Unnamed` and
unmatched ends are ignored. Regular and render-pass child lists close open
untimed markers at finish. An open timed event prevents sealing, dispatch
and insertion of another list even inside an untimed child.

Untimed events can cross render passes, immediate dispatch and submissions on
the same physical queue. Vulkan writes point labels for render-pass names
and nested labels for internal transfers. Native names are limited to 255
UTF-8 bytes at code-point boundaries. At command buffer switches, Vulkan
closes and reopens labels from the active nodes without restarting queries.
All events must close before a physical queue change.

Metal keeps the optional encoder label and timing sample together in each
stack entry. Each render, compute, transfer or timestamp encoder pushes the
active groups in order and pops them before ending. The first encoder labels
its command buffer. The operation label includes the innermost group or
render pass when available. Timed entries retain the samples required by
each command buffer they span even with labels disabled.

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
serializes interrupt-side resolution with recording and slot
reuse. A result may already be ready by the time submission returns.
The Vulkan timing manager owns query slots and reads completed timestamps. It does not
maintain a separate completion timeline or pending-query owner list. Slot reuse requires
completion and a released query generation. Growth does not wait for the GPU;
native allocation failure or host OOM terminates through the common RHI boundary.

Each interval begins and ends on the same physical queue. The backend can
publish a duration directly or submit both timestamps with the queue identity,
counter width, tick period and shared-clock availability. RHI uses modular
subtraction at the recording queue's width for individual durations, rounds
to the nearest nanosecond and saturates on overflow. Native query pools stay
in the backend. Consumers see durations and relative intervals only.

`FRHIGPUProfiler::ResolveTimeline` reads completed queries from one capture
before the caller reuses them. It never submits or waits for GPU work.
On `Ready`, each `FRHIGPUInterval` identifies its physical queue and gives
nanosecond offsets from the first query's start. The profiler uses the
narrowest participating counter width and rejects endpoints outside the
first half of that period. Compare intervals from the same capture to
measure overlap, gap and union duration. Duration-only results yield
`Unsupported` for timeline comparisons.

For comparisons across submissions Vulkan enables `VK_KHR_calibrated_timestamps`
when available, with `VK_EXT_calibrated_timestamps` as fallback.
Without either extension, Vulkan publishes ordinary durations only. See the
[Vulkan timestamp query rules](https://docs.vulkan.org/spec/latest/chapters/queries.html#queries-timestamps)
and the [RDG measurement protocol](../../../Development/Build/RenderingPerformanceBaseline.md#rdg-async-compute).

Metal grows shared buffers of 256 interval pairs. Each query retains its
page until destruction. Completed results remain readable after backend
shutdown. Markers use the start of a nonempty blit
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

## Device Capabilities and Memory Budgets

`RHIGetCapabilities` exposes the device capabilities established at startup.
`RHIGetMemoryStatistics` reports current usage and budget in bytes per heap
without waiting for GPU completion. Vulkan queries [VMA heap budgets](VulkanMemoryAndGPUCompletion.md#heap-budgets) on demand.

On Metal, heap zero reports `currentAllocatedSize` and
`recommendedMaxWorkingSetSize` directly from the device, even when command
diagnostics are disabled. The recommended working set is advisory. Neither
value measures physical residency. In [heap qualification modes](RHIResourceViewsAndTransfers.md#experimental-transient-aliasing)
the private heap pool charges retained automatic and placement pages against
its own budget until it releases them.

GPU sync points expose submission and completion state.
Metal resolves readbacks and timing, then releases dependencies before publishing
completion on the direct queue timeline. Blocking reads hold their staging lease
until the native wait returns and need no completion handler.

## Conformance Boundary

Public functional results never depend on a Vulkan handle or test-only native
callback. The GPU-serialized `VulkanRHIIntegrationTests` target owns paired
inline/threaded resource, copy/readback, timing, named draw/pixel, failure,
memory budget, stress, and WSI scenarios under the `durin-gpu` resource lock.
Backend-neutral validation and executor rejection/failure remain in focused
headless RHI targets.

The supported Win64 topology qualifies main and detached viewports for
create, public clear/present, unavailable output, resize, transactional
candidate recovery, teardown, and shutdown. The backbuffer publishes the actual
selected swapchain format rather than the preferred request. Out-of-date and
suboptimal native results enter the same recreate path; the current test seam
does not synthesize those driver results and records that limitation honestly.

Conformance requires identical functional bytes/pixels and ordering in inline
and threaded modes. Optional diagnostic activation and measured timing values
may differ. Stress observations must remain within declared cache,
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
- `Engine/Source/Runtime/RHI/Public/GPUProfiler.h`
- `Engine/Source/Runtime/RHI/Private/GPUProfiler.cpp`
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
