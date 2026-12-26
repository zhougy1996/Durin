# RHI Public API Stability

Summary: Define the source and semantic stability boundary of public RHI headers without promising a C++ binary ABI or unsupported GPU features.

Modules: RHI, RenderCore, ShaderFormat, VulkanRHI, MetalRHI

Last reviewed: 2026-12-26

## Directory Contract

Header placement communicates the audience and compatibility expectation:

| Directory | Status | Contract |
| --- | --- | --- |
| `RHI/Public/` | Stable | Runtime and renderer consumers may depend on the documented source and semantic contract. Breaking changes require an explicit migration of every workspace consumer, owning contract updates, and affected validation in the same change. |
| `RHI/Public/Experimental/` | Experimental | Selected production or diagnostic code may exercise the API, but signatures and semantics may change while the owning active plan remains open. Callers include the header through its `Experimental/` path so that the dependency is visible. |
| `RHI/Public/Backend/` | Backend-only | RHI implementations and focused conformance fixtures may use the API. Renderer and feature code must not depend on it. It may change together with every backend consumer and is not a renderer-facing compatibility contract. |
| `RHI/Private/` | Private | Only the RHI implementation may depend on it. No cross-module source compatibility is promised. |

The root `Public` directory is the stable default. A declaration does not need a
stability macro or repeated status comment when its directory already expresses
that status. A mixed stable header may refer to an experimental type only when
the affected operation is identified below and callers must include the
experimental header transitively or directly. New experimental families should
prefer a complete header boundary rather than adding unrelated unstable members
to a stable type.

Detailed parameter-validation errors and validators live in
`Backend/RHIValidation.h`. Required-success native creation failures terminate through
`Backend/RHICreation.h`. Internal PSO dispatch prerequisites and typed native accessors
live in `Backend/RHIPipelineStateCacheBackend.h`; ordinary callers use typed cache
identities and read-only state observations. Recording and execution report validation diagnostics inside
RHI. Ordinary consumers use resource descriptions and commands, or the boolean
`IsTextureViewDescValid` query when selecting attachment views. Conformance
fixtures may inspect the backend-only error codes and context.

The stable readback family now includes `RHIGPUReadback.h`; buffer and texture
facades share publication/storage lifetime. Buffer consumers use reusable,
optionally stack-owned EnqueueCopy/IsReady/Lock/Unlock objects documented in
[resource views and transfers](RHIResourceViewsAndTransfers.md#asynchronous-gpu-buffer-readback).
The backend context polling hook is RHIPollReadbacks; existing public texture
polling and texture request types retain source compatibility. Backend callbacks
receive internal shared storage, never a reusable facade. Public clients enqueue
through the facade; completion/failure publication and command-list buffer-readback
plumbing are backend-only. Complete/Fail are removed from public facades; CPU
fixtures publish through simulated backend contexts. Consuming TakeData is a
protected implementation detail, not a base/buffer client API. Buffer reads borrow
through Lock/Unlock; texture clients retain TakePixels.

## Resource Header Dependencies

`RHI.h` collects the public resource interfaces. Include `RHIFwd.h` for
incomplete types and `RHIResources.h` for concrete resource definitions.
`RHITextureReference.h` defines the counted texture indirection.

`RHIShaderBindingLayout.h` defines reflected bindings and pipeline layout
values. RHI owns `ShaderCore.h` so ShaderFormat, RenderCore and native backends
can share `FShaderCode` without depending on a higher-level module.
`FRHIShaderCreateDesc` retains the immutable owner by pointer. Code that reads
the owner includes `ShaderCore.h` directly.

`RHIPipelineLayout.h` owns reflection merging and the immutable effective
bindings of each published shader. Parameter metadata can override the
descriptor type at a reflected set and slot. Common and element fields
contribute to that single effective layout during shader construction.
The original compiler reflection remains unchanged. Graphics pipeline preparation
asks the fragment binding layout for a descriptor paired with the vertex
binding layout. Concurrent requests for the same live pair share a result.
The fragment holds a weak reference to the vertex binding data and retains
successful descriptors. A failed merge publishes no layout. Shader reload
changes the owning stages without mutating older results.

These descriptors contain CPU values only. Device handles stay within
the existing backend and pipeline cache lifetimes. Releasing device resources
does not require reconstructing shader binding data.

## Frozen Meaning

Stable freezes caller-visible behavior, not implementation layout. The stable
contract covers:

- ownership, reference retention, and destruction prerequisites;
- command recording, admission, ordering, replay, and CPU/GPU completion meaning;
- resource-description, view-range, transition, copy, and binding validation;
- pipeline identity and complete-or-failure publication;
- capability-field meaning and documented fallback behavior;
- error categories, observable failure state, and thread requirements; and
- backend-neutral values consumed by Renderer and RenderCore.

Stable does not freeze a C++ binary ABI. Private data layout, vtable layout,
inline implementation, cache organization, capacity constants, Vulkan native
types, and diagnostic formatting may change without compatibility adapters.
Durin projects build from one workspace revision and do not load independently
versioned RHI client binaries.

`FShaderTargetIdentity` carries backend/code-format discriminants and an opaque
settings-profile digest. ShaderFormat owns language/remap options and their
supported immutable profiles; common RHI does not interpret those settings.
`FShaderCode` is the common compiled-stage representation: immutable shared code
bytes, entry points, target metadata, and canonical reflection declarations.
There is no separate artifact or duplicated per-stage pipeline layout.
RenderCore publishes a shared immutable code owner in ShaderMap;
`MakeShaderCreateDesc` reuses it through `FRHIShaderCreateDesc::CodeOwner`.
Code, reflection and metadata survive the source compiler output's lifetime.
Native admission validates the owner against all generic creation arguments
before publication. Common shader descriptions and pipeline keys carry the
complete `ShaderIdentity`; they contain no Metal mapping fields or accessors.
Metal requires a code owner and stores its
decoded map only in `FMetalShader`. Vulkan also supports raw SPIR-V creation
descriptors through its existing backend admission path. Backend, platform, and
code-format discriminants remain public for target selection and compatibility;
they do not expose target metadata schemas or native slot policy.

Raw creation validates the target/code format, bounded code shape, code hash,
stage, entry point, and execution metadata. A nonzero shader identity requires
an attached code owner. Owned code additionally validates resource types,
per-stage visibility, unique logical addresses, array bounds, and aligned,
bounded, non-overlapping push ranges, even if the caller recomputes the hash.
An explicitly supplied descriptor identity must match the code owner.
Owned creation compares the descriptor's fields, code hash and byte view with
the owner before validating that code once. Raw creation still validates its
inputs independently. Format, digest and stage checks share ShaderFormat helpers;
archive readers retain bounded parsing and their own precise error classification.

Pipeline-key description fields retain shared immutable RHI-owned CPU data.
The validating key builders canonicalize and intern layouts, vertex input, and
blend descriptions; consumers retain the shared references instead of copying
or mutating description arrays. Content equality and hashing remain the owning
[graphics contract](GraphicsStateAndBindings.md#graphics-pipeline-contract).

Runtime acquisition exposes typed pipeline states.
`GetAndOrCreate*PipelineState` requires a valid identity and attaches a
pending dispatch prerequisite. Optional rendering paths can poll
`TryGetOrCreate*PipelineState` and skip unavailable work. Required runtime
failure is fatal before dependent commands execute.

`Precache*PipelineState` returns a cache-local request ID, a read-only outcome
observation and an optional `AsyncCompileEvent` task for dependencies. Invalid admission returns an empty result.
A request cannot be bound. The default `Uncached` mode requires no release.
For `Cached` requests, release once by typed request ID when
`RequiresRelease()` is true. Copying a result does not acquire another reference.
See [pipeline cache and binding](../Pipeline/RendererResourceRecovery.md#pipeline-cache-and-binding)
for status, ownership and frame cleanup. The Backend seam owns
compilation storage and publication events.

Dropping a reference never cancels compilation. Cache shutdown closes acquisition,
settles queued work, and joins backend lookups, active compilation and drain capture retirement.
PSO owners release their references before backend teardown. Only CPU metadata
may outlive the device. Work that finishes after closure publishes cancellation
and discards late native results. [Command dispatch](RHICommandExecution.md#submission-and-completion)
orders dependent work behind publication.

An enum value, resource flag, shader frequency, or feature level is vocabulary,
not proof that a backend implements the feature. Runtime support requires a
published capability or exact support query and a complete public creation and
execution path. Reserved ray-tracing, multi-GPU, sparse-resource, and later
feature vocabulary therefore makes no support promise.

## Current Stable Families

The stable surface comprises the root public headers and their documented
contracts, including:

- resources, descriptions, counted views, pixel formats, and resource references;
- graphics and synchronous-compute pipeline descriptions and creation results;
- command-list recording, executor admission, RHI-thread dispatch, and fences;
- exact buffer and texture transitions, copies, uploads, and readbacks;
- single-command indirect draw, indexed draw, and dispatch argument records,
  validation, recording, replay, and conservative capability fields;
- reflected shader parameters, descriptor arrays, and push constants;
- viewport presentation, initialization, capabilities, diagnostics, and
  typed pipeline-cache identities, descriptor-based binding helpers, and explicit
  pipeline-creation requests for preparation and backend qualification; and
- queue-qualified GPU completion, transition-based execution and ownership, and the
  related `FDynamicRHI`, command-context, RDG allocation, and submission
  recording operations.

The owning semantic documents remain authoritative. This document classifies
their API surface and does not duplicate their detailed rules.

Shader creation carries the backend target, code format, binary entry point,
code hash, and an optional immutable code owner with opaque platform metadata.
Metal accepts canonical MSL slot assignments and matching native function types;
Vulkan rejects Metal binding metadata. MSL source syntax is validated by the native
compiler; include spelling, directive position and a minimum source-text length
are not admission requirements. Empty code, hash/target/format mismatches, invalid
binding metadata and incompatible native function stages remain rejected.
Pipeline creation retains complete-or-
failure publication when a required shader or binding contract is incompatible.

Presentation initialization and viewport creation share `FRHIPresentationTarget`,
which retains an immutable platform-neutral target. Backend-specific native
extensions live in platform headers and are consumed only by the matching
backend and native fixtures. Common RHI consumers forward the target without
interpreting its platform payload. Retaining target metadata does not extend the
native window's lifetime.

The unified buffer migration removes the former logical Storage creation and
update APIs. Structured and byte-address data now use native buffer factories,
views, and ordered uploads. Existing bindings do not preserve old ordinary
buffer contents; callers needing immutable alternatives retain separate buffers.
The [resource-view contract](RHIResourceViewsAndTransfers.md#uniform-and-storage-buffers)
owns this behavior; [the selected migration plan](../../../Plans/Archive/2026-10/UnifiedRhiBuffers.md)
records implementation and acceptance evidence.

## Validation boundary

Portable callers record through the published device and command lists
in every [validation mode](RHIDiagnosticsAndConformance.md#portable-rhi-validation).
They may rely on command ordering, resource ownership, publication and
completion semantics. Device pointer identity, decorator presence and
diagnostic text are implementation details.

Platform extensions use `CastDynamicRHI` or `GetDynamicRHI` to reach
`GetNativeRHI()`. Translation uses `FRecordingContext::Get()` for execution.
Native helpers re-enter the outer context for portable commands.
The links, backing-generation hooks and pipeline metadata on shared
interfaces serve backend implementations. Renderer code must not bypass
the decorator or inspect its state.

Backend callers of `FlushValidation(true)` migrate to `FlushValidationForSubmit()`.
Use `FlushValidation()` for a prefix that can still receive a producer.
In queue replay, `CheckSubmission()` checks stalled dependencies and permits
outstanding releases. At idle, `Drain()` also requires matching acquires.

`Backend/RHIValidationTracker.h` owns the operation representation and
queue replay. Their lifetimes and storage are internal. The public
transition contract does not expose a validation fence or provide a way
to signal one from a completion point.

## Stable synchronization boundary

`RHITransition.h` owns `FRHITransitionDesc` and `FRHITransition`.
Buffer barriers use `FRHITransitionInfo{Buffer, Before, After}` for the
whole buffer. Only texture barriers accept a discard flag.
Keep offsets and sizes on the actual view or copy.
The single-descriptor and span overloads of `Transition` and
`TransitionInternal` share [recording and publication rules](RHIResourceTransitions.md#recording-and-replay).
`FDynamicRHI::RHICreateTransition`, `BeginTransition` and `EndTransition`
are stable for the [qualified pipeline combinations](RHIResourceTransitions.md#split-transition-contract).
The same object orders execution and carries any resource handoff.
A device can implement a local resource split with a full barrier at End.
Native event support and performance remain backend choices.

`RHICompletion.h` keeps physical queue selection, exact completion
observation and retirement. A completion point cannot declare a new GPU
dependency. Callers must declare each edge at its producer and consumer.
The [migration record](../../../Plans/Archive/2026-12/RHITransitionArchitecture.md#current-status)
covers direct recording, RDG joins, lifetime, cancellation, failure,
backend qualification and remaining platform gates.

## Current Experimental Families

Transient aliasing now has an explicit value boundary in
`Experimental/RHITransientAliasing.h`. Its creation selectors, DynamicRHI query
and aliased factories, and recorded aliasing barrier remain experimental; the
mixed stable headers include this boundary transitively. RDG uses
`EPoolEvent` and the conditional `ValidatePoolEvent` command to describe
ordinary pool lifetimes to validation. These experimental events issue
no GPU commands and provide no synchronization. The owning
[resource contract](RHIResourceViewsAndTransfers.md#experimental-transient-aliasing)
defines capability fallback, ordering and backing retention. Default production
adoption and performance qualification remain open.

## Change and Promotion Rules

A stable breaking change requires a selected plan or other explicitly reviewed
scope. The implementation change must search and migrate every consumer in the
projects declared by `Durin.dworkspace`, update the owning Runtime documents,
and validate the owning module plus affected project targets. Shared Engine API
migrations complete an `all` build before handoff.

Additive changes are still semantic changes when they alter overload selection,
default behavior, ownership, synchronization, or failure policy. Capability
additions must default conservatively and cannot silently make reserved
vocabulary executable.

Experimental changes do not require a compatibility adapter, but they still
move every workspace consumer atomically and update the owning active plan.
Promotion moves the header from `Experimental/` to the stable root, removes the
experimental qualification from all include sites and documents, and records
the validation evidence that closed the stated gates.

Deprecated stable APIs use a compiler-visible deprecation annotation with a
named replacement and removal milestone. Documentation-only deprecation is
insufficient. Removal follows the same workspace-wide migration rule as any
other stable breaking change.

## Related Documentation

- [RHI command execution](RHICommandExecution.md)
- [RHI resource transitions](RHIResourceTransitions.md)
- [RHI resource views and transfers](RHIResourceViewsAndTransfers.md)
- [Graphics state and bindings](GraphicsStateAndBindings.md)
- [Synchronous compute pipelines](SynchronousComputePipelines.md)
- [RHI capabilities and Vulkan startup](RHICapabilitiesAndVulkanStartup.md)
- [RHI diagnostics and conformance](RHIDiagnosticsAndConformance.md)
- [Render Graph](../Pipeline/RenderGraph.md)
- [RDG and RHI multi-queue execution plan](../../../Plans/Archive/2026-10/RdgRhiMultiQueueExecution.md)
