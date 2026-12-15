# Vulkan Translation Diagnostic Receipt — 2026-12-15

Summary: Keep the 256-command budget and defer pooling of Vulkan translation contexts. Ordinary list eligibility and work per chain matter more in these samples.

Last reviewed: 2026-12-15

## Setup and authority

Local diagnostic under the [rendering baseline](RenderingPerformanceBaseline.md).
Revision `390ad6c0d` with temporary counters and fixture loops. Windows,
Win64-Release-DurinEditor, MSVC 14.44.35207, Core i7-12700, RTX 3090,
driver 616.64, Vulkan 1.4.351, SDK 1.4.357.0. Threaded RHI, Tracy compiled
in, no capture requested. Validation was explicitly disabled in the binding
fixture. The scene used module configuration without separate confirmation
of the active layer list. The GPU was already 39% busy before sampling.
These observations cannot establish a timing threshold or a frame-rate gain.

Each policy had 30 warm-ups and 120 measured iterations per run, three runs.
Order rotated by iteration and run. Tables use pooled medians and nearest-rank
p95 in microseconds. Constructor and allocator times are arithmetic means
per call. Counters use steady-clock scopes and relaxed atomic accumulation.
Summed worker costs can overlap. Acquisition includes construction, which
includes command-pool leasing. Do not add nested scopes.

## Ordinary lists

`VulkanRHIIntegrationTests` ran
`FVulkanPublicRHIConformanceTests.DescriptorSetsReuseCommonStateAcrossMaterialAndCompatiblePipelineChanges`
with two scheduler workers. Two finite 8×8 passes alternated prepared red and
green bindings on a warm pipeline. The prefix restored stable attachment
access. CPU flush spans dispatch through RHI completion. Recording and the
subsequent GPU drain are outside it. Each run verified the final green pixel.

| Draws per list | Policy | Flush median / p95 | Run medians | Parallel lists | Iterations with overlapping replay |
| ---: | --- | ---: | --- | ---: | ---: |
| 1 | Serial | 50.7 / 92.9 | 52.0, 49.7, 50.6 | 0/720 | 0/360 |
| 1 | Auto | 81.3 / 124.2 | 84.6, 76.0, 82.6 | 720/720 | 354/360 |
| 256 | Serial | 330.9 / 590.8 | 332.7, 328.1, 333.7 | 0/720 | 0/360 |
| 256 | Auto | 286.0 / 453.5 | 289.8, 280.4, 288.1 | 720/720 | 360/360 |

| Draws per list | Policy | Context construction | Acquisition | Pools per iteration | Pool creation | Set allocation calls per iteration | Time per allocation call |
| ---: | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 1 | Serial | 7.38 | 7.55 | 0 | — | 0 | — |
| 1 | Auto | 7.19 | 10.44 | 2 | 1.72 | 6 | 0.93 |
| 256 | Serial | 8.00 | 8.21 | 0 | — | 0 | — |
| 256 | Auto | 7.68 | 11.24 | 2 | 2.07 | 8 | 0.91 |

All four groups made two native queue submissions per iteration. Parallel
acquisition starts after sealing the parent prefix. The serial path reuses
warm descriptor snapshots. Both policies construct two contexts. Even
eliminating the two independent constructors entirely would save about
14 µs of mean work in the tiny case, compared with a 31 µs median flush gap.
This is a scale comparison, not a measured pool speedup.

## Renderer coverage

`StaticMeshRenderPreparationVulkanTests` ran
`FMaterialCustomDataVulkanTests.StableInstancesMatchDynamicMaterialsAcrossPassesAndGPUGrouping`
with eight workers, parallel recording and a 192×192 lit view. Each iteration
checked the GBuffer and final pixels against serial recording. The pass probe
measures CPU translation of the 64-draw GBuffer. Counts and wall times cover
the whole observed render call including output capture and two child groups.

In the default policy, **0 of 720** ordinary finite lists met the recording
eligibility check. All **5,760 of 5,760** children entered native translation.
Each group of eight children used one context. No iteration had two concurrent
chain replay scopes. Native dispatch alone is a poor measure of overlap.
Serial versus default GBuffer median/p95 was 288.9/408.9 versus 254.5/323.7.
Whole-call medians were 5,690.7 and 5,654.0. Both made 11 queue submits per
iteration.

Default per-call means were 8.21 µs to construct a serial primary and 16.30 µs
to construct a secondary including command-buffer creation and begin. There
were two of each per iteration. The 18 new pools averaged 1.37 µs each.
The 269 descriptor-set allocation calls averaged 0.21 µs each across the
scene. Serial replay made 268 such calls and created no pools after warm-up.

## Separate budget sweep

The same scene ran four interleaved budgets. Host load changed substantially.
Compare within this sweep only. The overlap column counts iterations where
at least two translation bodies were in flight simultaneously.

| Budget | GBuffer median / p95 | Run medians | Overlap | Secondary contexts / iteration | Pools / iteration | Whole-call median |
| ---: | ---: | --- | ---: | ---: | ---: | ---: |
| 256 | 348.9 / 579.6 | 275.4, 348.8, 430.3 | 0/360 | 2 | 18 | 8460.7 |
| 128 | 343.7 / 490.3 | 260.2, 356.4, 393.4 | 360/360 | 4 | 20 | 8360.1 |
| 64 | 354.4 / 512.9 | 261.0, 370.0, 412.2 | 360/360 | 8 | 24 | 8633.8 |
| One list per chain | 407.4 / 630.9 | 309.9, 438.2, 488.1 | 360/360 | 16 | 32 | 8593.6 |

All budgets preserved 11 submits per iteration. Splitting every list was
slower in all three runs. A budget of 128 improved the pooled p95 but lost
the second run on median. There is insufficient evidence to change the
default. Profile a minimum work threshold for tiny primaries and classify
the scene's serial commands before considering any pool with GPU retirement
and reset requirements.

## Evidence

Local artifacts under `Build/P6/` use stems `binding`, `scene`, and `split`.
Each has a raw DevTool log, GoogleTest XML and extracted CSV. The folder
also contains `summary.csv`, extraction and aggregation scripts and the
temporary instrumentation. Apply either `measure.patch` or `split.patch`
to the base revision with `P6Diagnostic.h` in the RHI public include directory.
The latter patch uses the four-way sweep in the scene case. Run the named
target and case with `.\DevTool.bat test`, `--preset Win64-Release-DurinEditor`,
`--test-jobs 1` and `--report`. Use `DURIN_RHI_EXECUTION=threaded` and
`DURIN_PROFILE_GBUFFER_TRANSLATION=grouping` for the scene. The raw marker
is `P6DATA`. The scripts verify unique run, iteration and policy keys and
sample counts. The instrumented files were removed after collection.
