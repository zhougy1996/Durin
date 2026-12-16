# RHI Dispatch Prerequisites Plan

Summary: Gate ordered RHI dispatch on publication of required graphics and compute pipelines.

Last reviewed: 2026-12-14

Status: Archived
Completed: 2026-12-14

## Current Status

Stage 0 completed [recording and translation P2](../../../Roadmaps/RHICommandRecordingAndTranslation.md).
On Windows MSVC x64, Win64-Debug-DurinEditor, 49b350350 plus the final P2
source and tests passed RHICommandListTests (190), RHIPipelineCreationTests
(25) and RHIThreadTests (13). The affected selection passed all ten targets,
including RenderContractTests and VulkanRHIIntegrationTests. Subsequent
edits were documentation only. No native Metal or frame timing run was made.

The [execution contract](../../../Runtime/Rendering/RHI/RHICommandExecution.md#submission-and-completion)
records the dispatch boundaries. Finite lists join prerequisites before primary
context acquisition to keep that context under one replay owner. This can
defer earlier commands within the same finite list. Each distinct pending
immediate dependency can add a storage segment. Profile cold workloads before
selecting a finer translation policy.

## Goal

Use a lazy completion event shared by consumers of one pending compilation.
Publish ready, failed and canceled outcomes before signaling outside the
compilation lock. Keep optional precache independent. Required acquisition
and direct cached binds must both register dependencies. Validate the outcome
in stream order even when acquisition has no subsequent bind.

Use the ordered recording dispatch queue for prerequisite scheduling. Keep
immediate prefixes runnable inside open passes and GPU submissions. Resolve
late recording dependencies before consuming task results and preserve
independent child translation. Keep inline execution synchronous and avoid
worker waits, additional GPU submissions and changes to fence semantics.

## Implementation Stages

### Stage 0: Dispatch required pipeline dependencies

- [x] Replace the replay wait with publication events and ordered dispatch
  gates. Cover ready prefixes, independent RHI tasks, late lists, direct
  binds, children, failure, cancellation, priority and FIFO completion.
- [x] Validate RHICommandListTests, RHIPipelineCreationTests and RHIThreadTests
  with the [build](../../../Agents/BuildAndRun.md) and [test](../../../Agents/Testing.md)
  workflows. Update the runtime scheduling contracts and roadmap on success.
