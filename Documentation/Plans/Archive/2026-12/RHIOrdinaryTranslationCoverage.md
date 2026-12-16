# RHI Ordinary Translation Coverage Plan

Summary: Trace ordinary list eligibility in the P6 renderer fixture and retest safe worker translation against the same workload.

Last reviewed: 2026-12-15

Status: Archived
Completed: 2026-12-15

## Current Status

Stage 0 completed [P7](../../../Roadmaps/RHICommandRecordingAndTranslation.md).
All 19 affected Debug targets passed. The uninstrumented Release grouping
case passed with separate ordinary and child assertions. In the
[matched diagnostic](../../../Development/Build/RenderingPerformanceBaselineReceipt20261215P7.md),
2,160 of 2,160 ordinary lists executed on workers. Immediate dependencies
kept list replay sequential. No consistent timing improvement was observed.

The P6 fixture produced one finite list per shadow pass occurrence. The
cached graphics bind invalidated both lists. Requiring two adjacent primaries
then excluded both even after fixing the bind. A blocking task wait could
also run the requested translation on its caller.

## Goal

Identify the first rejection in the real render path and compare with local
UE 5.8. Preserve ordered submission, resource safety and pixel equivalence.
Separate ordinary worker dispatch from child work and observed overlap.

## UE 5.8 comparison and remaining contracts

Reference paths below are relative to the local UE 5.8 Engine/Source/Runtime.
These are source comparisons. No UE frame times were measured.

| Contract | UE 5.8 | Durin after P7 |
| --- | --- | --- |
| Eligibility | `RHI/Public/RHICommandList.h` 471–500 checks the platform and list flags, immediate status, lock fences and shader bundle support. | One eligible ordinary list suffices. Keep the backend veto until mutation and state ownership are explicit. |
| Cached PSO | `RHI/Public/RHICommandListCommandExecutes.inl` 208–214 and `RHI/Private/PipelineStateCache.cpp` 5202–5207 resolve at execution and account for use. | Keep the cached request through replay and retain the native PSO in the GPU lease. Durin has a mutex-protected lookup and different use accounting. A direct ready-only recording shortcut is unnecessary. |
| Dispatch and close | `RHI/Private/RHICommandList.cpp` 843–984 splits on budget, parallel status and parent/child boundaries. A serial list depends on prior translates. | The next FIFO range depends on the preceding primary close events. Immediate lists remain serial. Ordinary lists still use one context each in worker-limited waves. Children alone share the command budget. |
| Mutation and submission | The same UE function tracks `LastMutate`, parent/child events and conditional `LastClose`. `Translate_CloseChain` and `Submit_SubmitToGPU` start at 1275 and 1307. | Introduce explicit mutation fences and backend concurrency capabilities before relaxing the current serial boundaries. Ordinary and child finalization still use separate backend entry points. |
| Vulkan context lifecycle | `VulkanRHI/Private/VulkanCommands.cpp` 938 and `VulkanSubmission.cpp` 241, 297 and 553 acquire, finalize and submit contexts. | Durin reserves the primary queue point and prepares render pass, framebuffer and uniform state on the owner. General overlap requires per-chain resource state and an ordered transfer to submission. |
| Descriptor pools | `VulkanRHI/Private/VulkanPendingState.cpp` 146–184 grows typed allocation blocks from 32 to 64 to 128. | Use the same bounded growth for compatible private pools. Durin scales individual descriptor sets and retains each chain's pools in its payload. UE manages typed pool sets separately. |
| Producer | UE excludes immediate lists from parallel translation. | `RenderCore/Private/RDG/RDGExecution.cpp` emits aliases and barriers on the immediate list. To expose additional independent work, give suitable raster callbacks owned recording inputs and explicit resource dependencies at the producer. Keep immediate callbacks and queue events ordered. |

## Implementation Stages

### Stage 0: Recover ordinary translation coverage

- [x] Trace recorded work and compare the scheduling boundaries with UE.
- [x] Enable safe translation and cover its boundaries with tests.
- [x] Repeat the P6 renderer measurement and remove temporary counters.
