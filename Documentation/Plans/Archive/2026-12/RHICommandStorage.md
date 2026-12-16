# RHI Command Storage Plan

Summary: Compact intrusive RHI command records while preserving replay, destruction and backend storage lifetime.

Last reviewed: 2026-12-14

Status: Archived
Completed: 2026-12-14

## Current Status

[Recording and translation P0](../../../Roadmaps/RHICommandRecordingAndTranslation.md)
is complete. On 7913e889b with the new SmallCommandsReplayAcrossStorageBlocks
case and a temporary probe in DestroyCommands, Win64-Debug-DurinEditor reported
a 48-byte header, 65,532 used bytes across four 16 KiB blocks and 8,192 logical
bytes. The probe sums FBlock::Used including inter-record padding before release.
The same case and probe on ffc5c2ed6 plus the Stage 1 storage change reported
a 24-byte header, 32,768 used bytes across two blocks and 8,192 logical bytes.
Both focused runs passed. These figures describe this workload only.

After removing the probe, ffc5c2ed6 plus the final Stage 1 source and test
changes passed RHICommandListTests (186) and RHIThreadTests (13) on Windows
MSVC x64, Win64-Debug-DurinEditor. Only documentation changed afterward.
These targets cover the private allocator, replay, retained backend leases
and threaded queue accounting. No public interface, native GPU command or
backend contract changed. GPU integration and timing were not exercised.

## Goal

Keep the existing linear blocks and private allocation interface. Place each
payload immediately after a maximally aligned intrusive header containing only
the next link and execute and destroy callbacks. Accumulate logical payload
bytes at commit. Preserve the separate destruction walk and the
[replay ownership contract](../../../Runtime/Rendering/RHI/RHICommandExecution.md#ownership-through-replay).
Variable-length arrays, early retirement and scheduling belong to later plans.

## Implementation Stages

### Stage 0: Establish storage baseline

- [x] Measure used bytes and block count for 1,024 identical pointer-sized
  callable records before changing storage. Exercise block rollover and replay.

### Stage 1: Compact command records

- [x] After Stage 0, remove redundant payload addresses and per-node sizes.
  Verify lower used bytes on the same workload and unchanged logical accounting.
- [x] Cover alignment and exactly-once destruction on success, discard and
  replay failure. Verify retention through backend ownership and threaded replay
  with RHICommandListTests and RHIThreadTests under the repository
  [build](../../../Agents/BuildAndRun.md) and [test](../../../Agents/Testing.md) workflows.
