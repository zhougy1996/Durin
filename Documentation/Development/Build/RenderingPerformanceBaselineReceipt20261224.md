# RHI Validation on Vulkan — 2026-12-24

Summary: Output and storage checks passed. Stage 8C closed with a waiver for CPU timing.

Last reviewed: 2026-12-24

## Scope

The [Stage 8C comparison](../../Plans/RHIValidationArchitecture.md#baseline-case-matrix-and-budgets)
uses one source revision, `a755c30e9d522ba36ea7ddbb76d242d8c3d8f0b0`,
with temporary probes. All runs used `Win64-Release-DurinEditor`, MSVC
14.44.35207, `/O2 /Ob2 /DNDEBUG`, Tracy off and `DURIN_RHI_QUALIFICATION=1`.
The GTX 1060 6GB ran driver 582.66, Vulkan 1.4.312, SDK 1.3.296.0.
Graphics and compute shared queue (0,0) with timeline support. Vulkan
layer settings stayed at their defaults.

| Mode | ENABLE_RHI_VALIDATION | DURIN_RHI_VALIDATION | Purpose |
| --- | --- | --- | --- |
| A | 0 | off | Compiled-out reference |
| B | 1 | off | Runtime switch cost relative to A |
| C | 1 | on | Enabled cost relative to B |

B and C used separate processes with matching SHA-256 hashes for the test,
Renderer, RHI and VulkanRHI binaries. Each invocation of
`MaterialCollectionRenderQualificationTests` used the same prepared 192×108
view with two masked sections, serial mesh draw recording and inline RHI.
Each of three runs warmed up for 30 frames then measured 120 frames.
The fixture waited for GPU idle before the loop and after each submission
to limit work to one frame in flight. Driver caches were left intact.

## CPU observations

Recording covers the whole `RenderViewFamily_RenderThread` call, including
renderer work. Submission covers `SubmitEndFrame` including inline replay
and native submission. Neither interval includes the subsequent explicit
GPU wait or readback. Each column reports the median of three run values
at rank 60 or 114 of 120 sorted samples, in microseconds.

| Mode | Record median | Record p95 | Submit median | Submit p95 |
| --- | ---: | ---: | ---: | ---: |
| A | 229.7 | 307.7 | 194.6 | 297.8 |
| B | 221.6 | 285.3 | 223.5 | 293.8 |
| C | 218.4 | 284.5 | 268.6 | 329.7 |
| B/A | −3.53% | −7.28% | +14.85% | −1.34% |
| C/B | −1.44% | −0.28% | +20.18% | +12.22% |
| B2 (repeat first) | 213.6 | 274.4 | 179.9 | 253.9 |
| A2 (repeat second) | 219.8 | 308.1 | 185.8 | 280.3 |
| B2/A2 | −2.82% | −10.94% | −3.18% | −9.42% |

The first B/A submission median exceeded the 5% budget. A's three
submission medians were 236.4, 194.6 and 186.4 µs. C spent 6.8 µs
at median and 7.7 µs at p95 inside validation `FQueueReplay::Advance`
across a frame, including drain attempts. This measures only part of
the enabled cost.

The reverse-order repeat met all four thresholds, but the same B binary
shifted from 223.5 to 179.9 µs between invocations. Each A/B pair required
a rebuild between modes. Preflight samples saw 1.7–10.6% CPU and 0–1%
GPU utilization across timing runs. They cannot establish exclusive use
throughout the experiment. Keep both comparisons as
`authority=diagnostic-host-build`. The data establish neither a repeatable
regression nor a timing pass.

On 2026-12-24 the project owner judged the observed differences too small
to justify further sampling and waived formal CPU qualification for Stage 8C.
The [baseline rules](RenderingPerformanceBaseline.md#authority-and-comparison)
remain unchanged for future comparisons.

## Output and lifetime checks

Every frame issued two successful draws. All end-of-run RGBA readbacks
matched byte for byte (17 colors, SHA-256
`a2ac5ba6bd0c2b0fd9c5d92b0be24fedd8e007d665118ef3fad0d0713d1af8da`).
A compiled out validation and exposed the native device directly.
B also exposed the native device directly and created no validation
context decorator, replay queue or operation storage.

Separate B and C processes set `DURIN_RHI_MEASURE_STORAGE=1`. C constructed
one context decorator and one replay object. Each measured frame submitted
56 operations (`sizeof(FOperation) = 144` bytes) and made 58 allocations.
Operation and transition-entry vectors peaked at 25,488 bytes of requested
capacity including overlapping allocations during growth. This excludes
heap overhead and resource backing. Queued identity slots peaked at 55
at replay boundaries, counting repeated uses. All 360 measured drains
left zero pending operations, zero queued identities and a constant
9,072 bytes of vector capacity. B recorded zero for all these counters.

## Local evidence

`Build/Validation8C-Samples.zip` contains the temporary probes, build flags,
binary hashes, analysis script and samples. For each of `A`, `B`, `C`,
`Bmemory`, `Cmemory`, `B2` and `A2`, the prefix `Build/Validation8C<mode>`
identifies the raw directory (`frames.csv`, `samples.csv` and three RGBA
files), test log (`.cases.log`) and report (`.xml`). The probes were removed
after sampling. The archive is local and excluded from version control.
