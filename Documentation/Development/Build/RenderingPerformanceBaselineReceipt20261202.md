# Render Graph Compile Baseline Diagnostic Receipt — 2026-12-02

Summary: Preserve the first production-shaped RDG compile baseline, its structural plan counts, and the observed load sensitivity without freezing a budget.

Last reviewed: 2026-12-02

## Environment and Outcome

- Runtime source revision: `a6961e277` plus the Stage 0/1 render graph changes this
  receipt accompanies (metadata coverage validation, declaration-error boundary,
  production-shaped qualification workload).
- Host: Windows, 18 build jobs. Preset `Win64-Debug-DurinEditor`; configuration
  Debug; `DURIN_WITH_TRACY=1`; threaded RHI.
- Commands:
  `.\DevTool.bat test RDGQualificationTests --mode qualification`, and direct
  execution of `RDGQualificationTests.exe --gtest_filter=...` to retain stdout,
  which CTest discards for a passing test.
- Outcome: both workloads and the 187 `RenderContractTests` RDG cases passed.
- Authority: **local diagnostic**. The host was not a quiet lane, the build is
  Debug with Tracy enabled, and no GPU work is involved because the workload is
  backend-free graph compilation. No threshold is frozen from these values.

## Normalized Observations

Microseconds, three runs of 30 warm-ups and 120 measured compiles each, median and
nearest-rank p95.

| Workload | Run | Median | p95 | Plan shape |
| --- | ---: | ---: | ---: | --- |
| Synthetic 128-pass hazard chain | 1 | 1,711 | 2,038 | 128 passes, one buffer |
| Synthetic 128-pass hazard chain | 2 | 1,672 | 1,998 | same |
| Synthetic 128-pass hazard chain | 3 | 1,684 | 1,947 | same |
| Production frame shape | 1 | 255 | 334 | 10 declared, 9 scheduled, 1 culled, 10 dependencies, 20 texture transitions, 3 buffer transitions |
| Production frame shape | 2 | 249 | 353 | same |
| Production frame shape | 3 | 247 | 325 | same |

The production fixture declares shadow and base-pass raster boundaries, chained
ambient-occlusion compute passes, a sampled depth read, a cross-pass typed value,
one declared-but-unread branch that culling must remove, and a terminal
extraction. Its structural counts are asserted, so a compiler or plan rewrite
that silently changes pass retention, edge count or transition count fails the
test rather than merely moving the timing.

### Load Sensitivity

The same synthetic workload measured 3,132–3,507 microseconds median when a CMake
build and other tests ran concurrently on the same host, against 1,672–1,711
microseconds on an otherwise idle host. That roughly 2x spread, without any source
change, is why these numbers are observations and not a gate: a Debug host under
concurrent load cannot distinguish a regression from contention.

### Transition Model Change

The first measurement preceded the per-use transition coalescing described in
[render graph execution](../../Runtime/Rendering/Pipeline/RenderGraphExecution.md#transition-and-execution-contract),
which replaced post-compilation barrier compaction and its handoff index
rewriting. Re-measuring the same fixture afterwards produced an identical plan
shape — 10 declared, 9 scheduled, 1 culled, 10 dependencies, 20 texture
transitions, 3 buffer transitions — with median 233–243 microseconds and p95
284–319 microseconds for the production shape, and 1,682–1,703 / 1,920–2,123 for
the synthetic chain. Shape equality is the meaningful result here; the timing
difference is inside the load spread documented above.

## Open Qualification Items

- Repeat both workloads on an exclusive quiet lane in a Release/Tracy-off preset
  before assigning any acceptance budget.
- Capture one real editor frame through `FRDGBuilder::Capture()` and record its
  `Statistics` alongside this receipt; the fixture approximates a deferred frame
  but does not reproduce its parameter count, texture extents or multi-view
  authoring.
- Re-run this receipt after any change to the range or barrier model, because the
  production fixture's transition counts are the intended shape oracle for that
  work.
