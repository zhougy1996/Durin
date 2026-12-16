# RHI Translation Eligibility Plan

Summary: Resolve ordinary list and render-pass child translation from recorded work, scope and backend capabilities at ordered dispatch.

Last reviewed: 2026-12-16

Status: Archived
Completed: 2026-12-16

## Current Status

Stage 0 passed on the P12 implementation (`2ed756747`). All 199 tests in
`RHICommandListTests` passed on Win64 Debug, including the new backend
matrix. Stage 1 replaced the four recording flags and unified binding
checks and child publication. The same 199 tests passed. Stage 2 centralized
the policy at ordered dispatch and carried its result into job grouping.

Win64 Debug validation passed all ten routine targets from
`test affected --base 2ed756747`, including RHICommandListTests,
RHIThreadTests, RenderContractTests and VulkanRHIIntegrationTests.
All 33 StaticMeshRenderPreparationVulkanTests passed separately.
The backend matrix uses fake contexts to vary capabilities independently.
This work makes no performance or cross-platform claim.

## Goal

Replace overlapping recording flags and scattered capability decisions
with a single classification of recorded work and a dispatch decision.
Keep existing eligibility, queue ordering and P12 per-list destruction.
Leave native submission ownership to P14.

## Reference and decisions

Local UE 5.8 uses `FRHICommandListBase::AllowParallelTranslate` in
`Runtime/RHI/Public/RHICommandList.h` (471–499). Immediate and lock-fenced
lists are serial. In `Private/RHICommandList.cpp` (842–913) dispatch
groups by eligibility and child role, then chooses dependencies and
translation jobs. Durin also requires a supported workload, captured
submission scope and separate backend capabilities for primaries and
parallel passes. Preserve those distinctions.

| Recorded input | Dispatch contract |
| --- | --- |
| Empty or pipeline-only, immediate, split parent, serial command, mutation, unsupported binding | Serial. Later commands cannot undo a rejection. |
| Buffer copies only | Independent primary only outside explicit submission and diagnostic scopes. |
| One graphics pass | Independent primary with supported bindings and internal attachments, unrestricted or inside a graphics submission. Preserve existing pipeline-switch and graphics command boundaries. |
| Complete pass with at least two eligible children | Decide for the entire group using parallel render-pass support. Parent scopes do not impose primary restrictions on children. |
| Already open pass, singleton, rejected child or unsupported backend | Serial child replay on the saved parent encoder. |

Capture backend binding compatibility while parameters are available.
Keep restricted child rejection at record time. A pending restricted
group is eligible by construction. Ordinary pending groups require their
published result. Never read a live child recorder. Worker count, backend
presence and forced serial policy constrain both paths. Translation consumes
the dispatch result and keeps context ownership separate from eligibility.

## Implementation Stages

### Stage 0: Pin translation choices

- [x] Exercise primary-only, child-only, combined and disabled backends,
  supported copy and graphics work, mixed streams, external targets,
  mutation, incompatible bindings and scope capture in RHICommandListTests.
- [x] Verify existing delayed publication, serial fallback, ordering and
  per-list retirement before changing the implementation.

Exit with observable context selection and replay behavior on the P12 code.

### Stage 1: Classify recorded work once

- [x] Replace independent graphics, primary, copy and render-pass history
  flags in `RHICommandList.cpp` with one monotonic work classification.
  Consolidate prepared and direct binding checks.
- [x] Feed the same child recording result into ready and late aggregation.
  Preserve restricted recording checks and rerun the focused suite.

Exit when recording supplies facts without choosing dispatch policy.

### Stage 2: Resolve dispatch and validate integration

- [x] Resolve per-root and per-group decisions in one private policy.
  Keep backend checks at dispatch and carry the result through grouping.
  Preserve mutation fences, child gates, pipeline constraints and budgets.
- [x] Follow the [build](../../../Agents/BuildAndRun.md) and
  [test](../../../Agents/Testing.md) workflows. Inspect affected coverage from
  P12 and verify RHI, thread, renderer and Vulkan context and submission
  behavior. Record evidence and remaining limitations.
- [x] Update [command execution](../../../Runtime/Rendering/RHI/RHICommandExecution.md)
  and the roadmap. Validate documentation and lifecycle state.

Exit with equivalent decisions and no translation-time capability query.
