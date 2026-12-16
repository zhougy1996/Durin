# RHI Translation Tuning Plan

Summary: Measure actual translation coverage and the cost of acquiring Vulkan contexts and allocating descriptor pools before considering reuse.

Last reviewed: 2026-12-15

Status: Archived
Completed: 2026-12-15

## Current Status

Stage 0 completed [P6](../../../Roadmaps/RHICommandRecordingAndTranslation.md)
after [independent primary translation](VulkanIndependentTranslation.md).

The [diagnostic receipt](../../../Development/Build/RenderingPerformanceBaselineReceipt20261215.md)
records 3,600 measured iterations. Defer context pooling and keep the current
budget. The renderer fixture had no eligible ordinary primaries. Explicitly
splitting all children increased acquisition work and lost on translation
median in every run. Both original Release test cases passed after removing
instrumentation. No runtime code or test changes remain.

## Goal

Compare matched serial and automatic policies under the
[rendering baseline](../../../Development/Build/RenderingPerformanceBaseline.md).
Separate context construction, acquisition, descriptor pool creation and set
allocation. Report ordinary and child list coverage separately. Require a
repeatable material benefit and unchanged submission counts before adding
pooling or changing the production budget.

## Implementation Stages

### Stage 0: Measure translation coverage and decide on pooling

- [x] Sample a renderer workload and a controlled binding workload in Release.
- [x] Record evidence, limitations and a disposition for context reuse.
- [x] Remove temporary profiling code and validate the lasting changes.
