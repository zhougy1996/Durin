# RDG and RHI Test Complexity

**Status:** Open

**Last reviewed:** 2026-12-21

## Scope And Verdict

The CPU targets mix tests that can use a default mock with tests that own
device startup or need a render queue without device resources. Two smaller
opportunities remain in RDG backing checks and compute pipeline input setup.
Commit `2046b971d` addressed the replay waits, RDG guards and Vulkan alias
allocator duplication. The inventory below describes the original survey at
`245d7fad5`.

Static inventory under `Engine/Tests/Native` counted physical lines and lines
starting with `TEST(`, `TEST_F(` or `TEST_P(` after trimming whitespace.
Parameterized instances are counted once per definition. Support code in
the selected translation units contributes to the line counts.

| Source glob | Lines | Test definitions |
| --- | ---: | ---: |
| RenderCoreTests/Private/RDG*.cpp | 8,785 | 223 |
| RHITests/Private/*.cpp | 8,714 | 266 |
| VulkanRHITests/Private/*.cpp | 9,303 | 133 |

Repeated four-line sequences after trimming whitespace and skipping blank
lines and standalone braces identified candidates for manual comparison.
Only selected cases received semantic review. The survey did not measure execution time. See [test granularity](NativeTestSelectionAndGranularity.md)
for historical device costs.

## Verified Findings

### P2 — A process-wide mock changes unrelated fixture startup

On Win64 Debug DurinEditor at `9f9a79bb9`, a temporary GoogleTest environment
assigned a default-constructed `FSplitBarrierTestRHI` in RenderContractTests
and `FIndirectTestRHI` in RHICommandListTests to `GDynamicRHI` from setup
through teardown. The experiment retained all local overrides and skipped
device initialization. Both full targets failed with these defaults.

- [Render thread startup](../../Engine/Source/Runtime/RenderCore/Private/RenderingThread.cpp)
  256–269 skips default texture creation only for a null backend. The RDG
  mock returns no texture, triggering the `Black` assertion. Three fixtures
  started this thread for 44 cases in the experiment. After consolidating
  shutdown, fence and task checks, [resource lifecycle](../../Engine/Tests/Native/RenderCoreTests/Private/RenderResourceLifecycleTests.cpp)
  supplies 26 `FRenderResourceLifecycleTests` and 9 `FIsolatedRenderTaskTests`.
  Three [texture reference cases](../../Engine/Tests/Native/RenderCoreTests/Private/TextureReferenceTests.cpp)
  use [FScopedRenderingThread](../../Engine/Tests/NativeTestSupport/Public/NativeRenderingThreadEnvironment.h)
  and control the fallback texture. This is one shared setup dependency.
- Excluding those fixtures left 260 passes and one failure. With split
  barriers enabled, [RDG execution](../../Engine/Source/Runtime/RenderCore/Private/RDG/RDGExecution.cpp)
  delivered three texture batches where the epilogue case expected two.
  Checking both layer transitions before publication and the published
  texture identity allowed all 261 cases to pass, including all 220 RDG
  cases. Keep the publication check. Compile-only coverage cannot catch a
  missing transition during replay.
- [ExitCompletesSubmittedDrawBeforeDeviceShutdown](../../Engine/Tests/Native/RHITests/Private/RHIPipelineCacheTests.cpp)
  owns a threaded test backend. [RHI startup](../../Engine/Source/Runtime/RHI/Private/RHIGlobals.cpp)
  rejects the preinstalled pointer. Excluding just this case let the target
  pass. Preserve its check that a pending draw replays exactly once and its
  fence completes before shutdown.

**Open question.** A default backend scoped to the two RDG suites is feasible.
It still leaves special queue topologies, recorder synchronization and
transfer probes. The experiment did not establish that one fixed device
could replace these overrides. It also changes buffer view creation from
direct construction to a backend call. Compare that coverage and the amount
of fixture code saved before adopting a shared environment. Keep device
lifecycle tests isolated from an already active backend.

### P3 — Two RDG backing tests repeat the logical workload

[RDGTests.cpp](../../Engine/Tests/Native/RenderCoreTests/Private/RDGTests.cpp)
7528–7596 builds the same logical render target and writable buffer twice.
Only the supplied backing flags and expected outcomes need to vary for each
resource kind. Consider two small graph construction functions if they
shorten the pair. Keep the backing lifetimes, death assertions for missing
flags and successful compilation checks for supersets visible at the call
sites. Verify both resource kinds on both paths.

### P3 — Compute input construction repeats across lifetime tests

[RHIPipelineCreationTests.cpp](../../Engine/Tests/Native/RHITests/Private/RHIPipelineCreationTests.cpp)
contains 16 occurrences of the same compute shader construction expression.
For ordinary valid requests, a local value holding the shader and initializer
could replace the repeated assignment at 52–54 and similar sites. Compare
the resulting code size before adopting it. A factory returning a borrowing
initializer alone could lose the shader too early.

Keep invalid descriptions at 349–362 and explicit ownership changes at
417–465 separate. Verify rejection before backend creation, pending request
sharing and input survival after the caller clears its references. A fixture
that retains an extra shader reference could hide the last regression.
