# Mona Surface Rendering Performance Plan

Summary: Reduce Debug UI submission cost by separating widget bounds from inherited clipping, then batching ordered instances against shared font and artwork pages.

Last reviewed: 2026-12-26

Status: Archived
Completed: 2026-12-26

## Current Status

On 2026-12-26 the owner accepted the [Stage 4 evidence](#stage-4-evidence) and waived the remaining Stage 5 acceptance work because this machine could not provide stable comparison conditions. The same 118 items took 11 draws and 8 parameter sets, down from 90 and 88. Atlas, submission, residency and game HUD checks passed. The [surface contract](../../../Runtime/Application/MonaWidgets.md#native-surfaces) applies to the renderer handed to [M2 Stage 7](MonaEditorWorkspace.md#stage-7-measure-and-adopt-the-workspace). Integrated Release adoption remains a separate decision. See the [supplementary Debug measurements](#stage-5-evidence) for the tested revision.

## Goal

Reduce CPU work per visible surface while preserving the [accepted appearance](MonaEditorVisualFoundation.md#stage-7-accept-the-visual-baseline), input behavior, live viewport and game overlay. Keep normal validation, FPS updates and real presents enabled. Preserve paint order. Avoid a global texture sort, whole-window bitmap cache, bindless requirement or Vulkan-specific widget code.

## Diagnostic evidence

The 2026-12-26 Win64 Debug comparison at `d2cf907d3` used Sandbox GrayboxStage15, RTX 3090, threaded Vulkan, 200% scaling, one foreground surface, no selection, no tools, uncapped and VSync off. Match **scene pixels** (2911 × 1731), recording client dimensions separately. After 180 focused warm-up frames, take 600 contiguous focused frames. FPS uses the mean raw interval. Times below are milliseconds.

| Idle metric | Mona | ImGui |
| --- | ---: | ---: |
| FPS without probes | 179.1 | 214.0 |
| Frame median / p95 | 5.471 / 6.201 | 4.539 / 5.958 |
| UI build median | 0.613 | 1.091 |
| Render recording mean | 0.311 | 0.131 |
| Actual UI draws | 112 | 13 |
| Sampled shader parameter sets with probes | 113 | 6 |
| UI pass RHI CPU mean in last 200-frame probe block | 1.771 | 0.266 |
| Draw binding validation within that pass | 0.489 | 0.047 |

Local raw files live under `Build/M25/idle/` in `singleFinal/review.csv`, `imgFinal3683x1858/review.csv`, `singleCountB/probe.txt` and `imgCount3683x1858/probe.txt`. The probe build added temporary timing scopes. Thread waits overlap execution. Neither waits nor nested scopes are additive GPU costs.

Mona reused 99.5% of paint snapshots. In the sampled frame 24 boundaries changed only scissor and 87 changed both scissor and texture. Even perfect clip sharing alone would leave at least 88 contiguous draws with that texture sequence and single-image shader. Texture sharing alone cannot join any of these boundaries under exact scissor equality. Recheck on current sources because Vulkan command and descriptor code changed by `a257540a1`. These samples establish the diagnosis only.

## Architecture and local Slate comparison

Reference checkout `D:/Programs/UE_5.8/Engine/Source/Runtime`, UE 5.8.2 CL 56702186. Paths below are relative to that root.

### Geometry, clipping and hit testing

- In `SlateCore/Private/Widgets/SWidget.cpp`, widgets default to `Inherit`. `CalculateCullingAndClippingRules` selects bounds clipping, including overflow-driven `OnDemand`. Paint records the incoming clip in `PersistentState.InitialClipState` and registers the widget before pushing a requested zone. `SlateCore/Private/Input/HittestGrid.cpp` checks available culling bounds, clip masks and transformed widget geometry. Sharing ancestor masks does not make siblings clickable across their common viewport.
- `SlateCore/Private/Layout/Clipping.cpp` interns equivalent states. `SlateRHIRenderer/Private/SlateRHIRenderingPolicy.cpp` applies scissor or stencil. Mona needs axis-aligned rectangles only. Defer stencil, transforms and parent-escaping policies.
- Today [MakeChild](../../../../Engine/Source/Runtime/MonaCore/Public/Widgets/MWidget.h) intersects every child with its parent clip. [WidgetRoot](../../../../Engine/Source/Runtime/MonaCore/Private/Widgets/MonaWidgetRoot.cpp) uses the result for painting, grid cells and direct hit lookup. It also drives arrangement validity, focus, popups and virtualization. Widening this field in place would expand input regions and alter row realization.
- **MonaCore** owns one logical policy. Store full bounds and inherited clip separately. Derive visible self bounds as their intersection for ordinary point hits, navigation and anchors. Derive the outgoing paint and descendant clip once from policy. Inherit by default after auditing controls. Explicit bounds clips protect viewports, overflow, scroll content and text editing. Local paint-only masks may narrow a specific element. Keep the surface as a hard boundary. Maintain separate popup and drag roots. Never derive hit geometry from rounded GPU scissors.

### Paint order and batching

- `SlateCore/Private/Rendering/ElementBatcher.cpp` builds batches and stably sorts layer indices before compatible same-layer merges. `SlateCore/Public/Rendering/SlateRenderBatch.h` compares clipping, resources, shader, flags and instance state. Mona's flat list lacks that layer independence guarantee. Preserve adjacent order even for opaque-looking elements.
- Before Stage 3, [PrepareSurfacePacket](../../../../Engine/Source/Runtime/Mona/Private/Rendering/MonaElementBatcher.cpp) resolved viewport demand, snapped text, expanded instances and split on clip, texture, receipt, text mask and artwork identity before GPU resource resolution. [DrawSurface](../../../../Engine/Source/Runtime/Mona/Private/Rendering/MonaRHIRenderingPolicy.cpp) then resolved images and text, uploaded instances and set parameters for every draw.
- **Mona** owns a common packet builder for [desktop](../../../../Engine/Source/Runtime/Mona/Private/Application/MonaApplication.cpp) and [game](../../../../Engine/Source/Runtime/Engine/Private/Client/GameSurface.cpp). Lower logical clips to clamped integer edges once per surface scale. Resolve immutable page references and UVs before final batch decisions. Keep resource references alive through recording. Render-side upload maps these identities to GPU textures without changing grouping. Preserve demand, submission, generation, failure and consumption for each live viewport. Treat external images and receipts as ordering barriers.

### Resource pages and submission

- `SlateRHIRenderer/Private/SlateRHIResourceManager.cpp` filters by tiling, color space and size, packs eligible brushes with dilated borders and supplies UV proxies. `SlateCore/Private/Fonts/FontCache.cpp` manages font pages separately. Adopt the eligibility and page ownership model. Preserve Durin's existing formats and sampling.
- [WindowsGlyphAtlas](../../../../Engine/Source/Runtime/Mona/Private/Fonts/WindowsGlyphAtlas.h) already supplies R8 pages with revisioned row updates. Keep direct glyph instances and the composed coverage fallback for fractional or translucent runs. [Surface image storage](../../../../Engine/Source/Runtime/Mona/Public/Rendering/MonaRenderBatch.h) uploads [bounded immutable artwork pages](../../../../Engine/Source/Runtime/Mona/Private/Rendering/MonaArtworkAtlas.cpp) and standalone RGBA images. Keep large, repeating, dynamic and unsupported images standalone. Map existing subrect UVs into padded interiors. Retain source identity for invalidation and page generation for lifetime.
- [MonaSurface.slang](../../../../Engine/Shaders/Slang/MonaSurface.slang) currently samples one image for plain, text and artwork instances. Use a fixed pair of mask and color bindings with per-instance source selection. Solid and analytic shapes require neither slot. Provide valid defaults for unused slots. A contiguous batch can acquire either missing page until a required slot conflicts. Compare the completed binding pair when recording. This is a Durin design choice to handle alternating text and art.
- Editor style supplies assets only. MonaCore holds no GPU state. Mona owns resource resolution and pass-local binding state. Keep shader layouts synchronized across game and editor. RHI and Vulkan retain all validation. Consider generic vertex stream metadata reuse separately only if remaining costs warrant it.

## Implementation Stages

### Stage 0: Establish rendering ownership and evidence

- [x] Trace both surface consumers, compare local Slate clipping, hit testing, merging and resource management, and record the diagnostic evidence and limits.
- [x] Select shared logical clipping first, ordered batching second and bounded resource pages with explicit binding compatibility. Keep Debug as the measurement preset.

### Stage 1: Establish a repeatable Debug baseline

- [x] Before behavior changes, extend the existing review path with opt-in counters for incoming clips, effective scissors, adjacent boundary combinations, page identities, receipt barriers, draws, actual parameter sets, uploaded bytes and retained page bytes. Count overlapping causes explicitly. Distinguish logical batches from skipped draws.
- [x] Correlate by frame and surface through prepare, record, RHI execution and present. Isolate RHI CPU scopes from GPU and frame waits. Aggregate outside the draw loop. Verify disabled probes leave normal execution unchanged. Save replay inputs or deterministic fixtures for clip-only, texture-only, combined and receipt splits.
- [x] Capture the current baseline with the protocol below. Compare counter totals to recorded commands on one known frame. Resolve any missing samples, changed dominant cost or unavailable historical geometry before scoring later stages.

#### Stage 1 evidence

On 2026-12-26 the owner accepted the data for diagnosis and requested optimization without another timing round. Use the structural baseline now. Defer qualified timing comparisons to a quiet lane before scoring gains. No latency threshold was accepted. The [review contract](../../../Runtime/Application/MonaWidgets.md#surface-review-counters) describes the two CSV modes.

- Tested `bce6561e2` with the Stage 1 source diff in Win64 Debug. `MonaViewportTests` and `EditorGridVulkanTests` passed, including the deterministic split fixture. Launch, LevelEditor, Sandbox, MonaImGui and VulkanRHI built. All 13 review tool tests passed. A follow-up build of ViewportTests exposed an aggregate receipt initializer missed by the type-name search. Migrated the fixture to the named receipts field and verified the full target. No rendering behavior or validation setting changed.
- Raw cases under `Build/MonaPerformance/bce6561e2/` use `mona1` to `mona3` and `img1-3683x1858` to `img3-3683x1858`. Insert `Pass` before the run number for probes. Each case has active settings, log and CSV. Use the diagnostic setup with the default single-window dock, maximized Mona (3840 × 2019), forced ImGui (3709 × 1929), 1000 ticks and frames 180–779. Both scene extents were 2911 × 1731. Restore original settings after each run.
- The six pass captures passed draw and present checks. Median of three per-run mean UI replay times was 1.803 vs 0.288 ms. In `monaPass1` frame 499, 118 items produced 112 clip and scissor runs, 24 clip-only and 87 combined boundaries, two overlapping receipt changes and one receipt batch. One mask and 16 artwork identities were visible. All 112 batches drew, matching 112 recorded commands and 113 parameter sets. Present serial was 500. ImGui had 13 draws and six parameter sets.
- Ordinary captures preserved the original CSV schema. Reject `mona2` for changed paint content. ImGui frame medians varied from 4.665 to 5.595 ms, beyond 5%. Background GPU activity was observed outside the editor. Treat all times as diagnostic. Recollect matched quiet pairs for performance acceptance.

### Stage 2: Separate inherited clipping from local bounds

- [x] After Stage 1, change MonaCore arrangement, paint traversal and both hit paths together. Migrate uses of geometry clip, arranged clip, child construction and per-control paint intersections across workspace projects. Retain visible self bounds for existing callers that need them. Keep invalidation and reveal projections consistent.
- [x] Audit scroll boxes, virtual rows, table headers, splitters, text overflow, viewport, dock panes, popups and drag feedback. Make mandatory clips explicit before enabling inheritance. Do not discard an inheriting subtree solely because the parent's own hit rectangle is empty. Keep independent pruning for bounded virtual content.
- [x] Prove sibling misses, ancestor rejection, bounded overflow, capture outside bounds, keyboard reveal, recycled rows, popup layering and hover after resize. Compare grid and linear paths at fractional DPI. Verify identical pixels for migrated controls and fewer scissor transitions on the idle fixture. Stop on any new bleed or invisible hit.

#### Stage 2 evidence

On 2026-12-26 the [widget layout contract](../../../Runtime/Application/MonaWidgets.md#layout-and-publication) adopted Slate-style inherited zones, explicit bounds and demand-based clipping. The widget root resolves policy during arrangement so picking before paint sees the same geometry. Existing visible-self consumers keep `Geometry.Clip`. The outgoing zone feeds paint and descendants. Use strict overflow for constrained controls instead of Slate's one-unit tolerance. Keep the painted extent of editable fields and viewports bounded. No per-quad clip relaxation or new shader path is required.

- Win64 Debug full build passed for the shared geometry and widget ABI. MonaCoreBoundaryTests, MonaViewportTests, ViewportTests and EditorGridVulkanTests passed. Tests cover offscreen parents, inherited and bounded children, both hit paths, fractional grid edges, capture, scroll, reveal, recycled rows, popups and docking. The expanded Vulkan test also passed independently. It compares actual RGBA readbacks for a stack with solid rows, a button and a checkbox against explicit row masks at 100%, 125%, 150% and 200%. This is fixture parity, not a whole-desktop image comparison.
- Tested `2ea68f6f8` plus the Stage 2 source and migrated receipt fixture. `0f619b0c7` isolates that fixture and its note. No runtime changes followed the probe. Raw capture `Build/MonaPerformance/2ea68f6f8/monaPass1/review.csv` matched the Stage 1 scene and client sizes, with 118 paint items and 600 verified presentations. Clip and scissor runs dropped from 112 to 11. Draws fell from 112 to 90, with 91 parameter sets. Per frame, two boundaries changed only scissor, 79 only texture and eight both. The renderer still issued 90 scissor commands. Stage 3 owns redundant state elimination.
- Reject `mona1` because the foreground interval was interrupted. The owner requested structural optimization using diagnostic data. No FPS or time improvement is claimed.

### Stage 3: Compile ordered surface batches

- [x] After Stage 2, separate instance emission, resource references and contiguous batch formation. Canonicalize equivalent pixel scissors and reject empty clips. Start with existing single-image resources. Preserve original local shape coordinates, glyph coverage and UVs.
- [x] Make one compatibility rule own contiguous instance ranges, pass state, scissor, sampled resources and receipt barriers. Skip redundant scissor and parameter commands within the pass. Invalidate state across pass changes, preserve end-of-pass cleanup and handle skipped resources.
- [x] Test translucent overlaps, nested clips, repeated resources, differing receipts for one texture, failed producers and game overlay load. Verify exact instance order, contiguous ranges, output consumption and fewer redundant commands. Record remaining split causes before atlas work.

#### Stage 3 evidence

On 2026-12-26 the shared [surface renderer](../../../Runtime/Application/MonaWidgets.md#native-surfaces) passed the ordered draw and state checks. The comparison used local Slate 5.8.2 CL 56702186. `DrawSlateRenderBatch` tracks `LastClippingOp` in `SlateRHIRenderingPolicy.cpp`. Mona tracks the last submitted integer scissor and image within the pass. The packet table shares resources across disjoint draws without combining their receipts.

- Tested `c3bd284f0` with the Stage 3 source diff in Win64 Debug. MonaViewportTests, EditorGridVulkanTests, EditorShellTests, ViewportTests and SandboxGameplayTests passed together. Launch, LevelEditor, Sandbox and MonaImGui built. Fixtures cover equivalent rounded clips, empty clips, ordered instance ranges, recurring glyph and art identities, upload retry and different receipts on one texture. Vulkan readback verified four submitted draws out of six logical batches, independent consumption of generations 7 and 9, correct translucent overlap and untouched loaded scene pixels after skipped producers.
- Final `Build/MonaPerformance/c3bd284f0/monaPass2` and `monaPass3` each passed the idle review for 600 frames after 180 warm-up frames. Same settings as Stage 1, 2911 × 1731 scene, 3840 × 2019 client and 118 paint items. Both matched 90 recorded draws and 90 submitted draws, no skipped batches, 11 scissor commands (previously 90) and 88 shader parameter sets (previously 91). No live surface buffers remained after shutdown. The ordinary `mona2` capture passed the structural checks. Exclude the earlier `monaPass1` prototype with 119 items.
- Time remains diagnostic. Mean RHI replay varied from 1.507 to 2.006 ms and median preparation from 0.217 to 0.257 ms. No timing gain established. Both final captures had two clip-only, 79 texture-only and eight combined boundaries. One mask and 16 artwork identities remain. Stage 4 should target the 87 texture changes while keeping the two receipt transitions independent.

### Stage 4: Share artwork pages and combine compatible sources

**Budget selected before implementation, 2026-12-26.** Stage 3 `monaPass3` frame 499 measured 16 artwork identities and 65,536 bytes. The packaged icon tests verify 16, 20, 24 and 32 pixel sides. Use 192 × 192 RGBA8 pages with 34 × 34 cells (32 plus one dilated pixel per edge). Five cells per axis accommodate the 16-icon working set and nine more at maximum density. Permit two immutable pages per surface so a new group can join a live page without rewriting it. Cap active page pixels at 288 KiB each for CPU and GPU, 576 KiB combined. Report standalone images, source art, metadata and in-flight generations separately. Pack at least two distinct immutable images per new page. Larger, repeating, invalid UV, singleton and overflow sources retain standalone sampling. Keep external textures separate.

- [x] After Stage 3, derive page dimensions, inclusion limits and per-surface byte cap from measured artwork sizes and residency. Record chosen values before implementation. Pack immutable pages with edge dilation and linear-clamp UV tests. Use standalone fallback on overflow. Bound page churn across style, DPI and window changes. Retire old generations only after in-flight use.
- [x] Integrate fixed mask and color slots into the same batch rule, shader and parameter layout. Test plain/text/icon alternation, conflicting pages, absent slots, translucent text, oversized images and UV subregions. Preserve per-surface glyph upload revisions and safe defaults on resource failures.
- [x] Verify no repeat static page uploads after warm-up, no stale pixels or unbounded residency on repeated open/close and theme changes. Compare draws, parameter sets and RHI CPU against Stage 3. If the extra slot costs more than it saves, retain measured wins and document the revised decision before proceeding.

#### Stage 4 evidence

On 2026-12-26, Win64 Debug at `05173592a` plus the Stage 4 diff passed. Local UE 5.8.2 `SlateRHIResourceManager` and `TextureAtlas.cpp` informed eligibility, interior UVs and border dilation. Mona keeps R8 glyph updates separate and combines compatible slots in original order. See the [surface contract](../../../Runtime/Application/MonaWidgets.md#native-surfaces).

- MonaViewportTests, EditorGridVulkanTests, EditorShellTests, ViewportTests and SandboxGameplayTests passed together. The first two passed again with additional fixtures. Vulkan readback matched standalone linear sampling within one byte and checked missing slots, solid color and translucent coverage. Three surface lifetimes each cycled 16, 20, 24, 32 and 16 pixel replacement sets. Each 51-image set occupied two pages plus one standalone texture, with no duplicate upload on repeat and no surviving retired page after release.
- Built Launch, LevelEditor, Sandbox, MonaImGui and DurinAssetTool. Under `Build/MonaPerformance/05173592a/`, `monaPass1` through `monaPass3` and ordinary `mona1` passed idle review (180 warm-up and 600 measured frames each). Same Stage 3 geometry and 118 items. All three diagnostic captures matched 11 submitted and recorded draws (90 before), 8 parameter sets (88 before), 11 scissor sets and zero skips. One 144 KiB artwork page replaced 16 textures totaling 64 KiB. Peak measured texture upload was 11,264 bytes, below a single immutable page upload. Shutdown reported zero live surface buffers.
- Mean UI RHI replay was 0.287, 0.286 and 0.313 ms versus Stage 3's 1.507–2.006 ms. Median preparation was 0.188–0.211 ms. Retain the pair for the command savings. These are diagnostic runs without a qualified quiet lane. Defer timing and FPS conclusions to Stage 5.
- Debug Game built with `SandboxGameReceipt` and `SandboxPluginBuild`. Refresh both because a stale plugin inventory blocked the first launch despite a current receipt. Cook published 11 packages in `Cook`. With `DURIN_MONA_GAME=1`, `gamePass4` passed HUD review at 1280 × 720 with five items, one draw and zero live surface buffers at shutdown. Exclude the direct run and `gamePass3` which changed size.

### Stage 5: Verify Debug performance and rendering parity

The owner waived the matched Debug comparison and full rendering and input parity sweep. The original criteria below remain unscored. The owner requested a current-version check only. The supplementary measurements cover selected configurations and do not change the waiver or qualify Release performance.

#### Stage 5 evidence

Win64 Debug at `400a47e75` used Sandbox GrayboxStage15, RTX 3090, threaded Vulkan, normal validation, uncapped frames and VSync off. Raw CSV, settings and logs are under `Build/MonaPerformance/400a47e75/<case>/`. Each idle case used one focused client at 200%, no selection and the same 2911 × 1731 scene. The Mona client was 3840 × 2019 and forced ImGui was 3709 × 1929. Take frames 180–779 after 180 warm-up frames and report the median of three run statistics. Times are milliseconds.

| Current idle measurement | Mona | ImGui |
| --- | ---: | ---: |
| Frame median / p95 | 4.376 / 5.498 | 4.618 / 5.789 |
| FPS from mean interval | 222.5 | 210.9 |
| Game thread UI build median | 0.710 | 1.395 |
| Frame sync median | 3.071 | 2.650 |
| Render thread recording mean with probes | 0.121 | 0.159 |
| RHI thread UI replay mean with probes | 0.286 | 0.287 |
| Recorded draws / parameter sets | 11 / 8 | 13 / 6 |

- Ordinary pairs were `monaD` through `monaF` and `imgD` through `imgF`. Control medians spanned 4.566–4.654. Reject `mona1` for changed paint content and ordinary A–C for control drift above 5%. Background video decoding was observed during the initial series. Treat times as diagnostic without confirmed GPU exclusivity. Sync overlaps work and cannot be charged to UI replay.
- Probe pairs were `monaPassA` through `monaPassC` and `imgPassA` through `imgPassC`. All six passed presentation and command checks. Mona retained 118 items with no skips and 0.190 median preparation. Stages 1 → 2 → 3 → final used 112 → 90 → 90 → 11 draws and 113 → 91 → 88 → 8 parameter sets, reductions of 90.2% and 92.9%. One 144 KiB artwork page adds 80 KiB per copy, within the 288 KiB cap. Estimated residency rose from 722,200 to 886,040 bytes. Shutdown reported zero live surface buffers.
- In `scroll2` through `scroll4`, select Graybox_Floor in the docked 3200 × 1900 client and alternate 125 wheel steps 40 ms apart over Outliner. The first selected frames (376, 391, 373) took 58.196–62.370. Median UI build was 57.072, including 49.616 in root update and packet preparation. Recording took 0.270–0.326. After 180 frames from selection, the next 600 focused frames had median / p95 intervals of 5.325 / 6.706 and preparation of 0.295 / 1.590. These intervals do not measure input latency. Split root update from packet preparation if the first-use spike persists in Release. The evidence does not justify generic RHI changes.
- `compact3` at 640 × 360 logical verified scroll limits, floor selection, Window popup dismissal, Details and viewport tabs. In `drag`, X changed from 0 to 1.100 and Escape restored 0 before live rollback to ImGui. `split2` and `split3` showed three columns. Across launches and within `split3`, all changed pixels were inside the live FPS digits. `max2` covered the maximized layout. `float2` paired a 200% primary with 150% Outliner and viewport windows and a 1440 × 786 scene. Discard earlier incomplete or DPI-virtualized captures.
- DevTool passed MonaViewportTests, EditorGridVulkanTests, EditorShellTests, ViewportTests and SandboxGameplayTests together. These cover camera preview, viewport remount, clipping, icon sampling and text. The 100% and 125% checks used fixtures only. Rechecked the [Stage 4](#stage-4-evidence) game HUD CSV with the review tool for the same renderer implementation. The 1280 × 720 overlay used one draw for five items. No new cooked game run or Release adoption score.

## Debug measurement and exit criteria

Use the [build](../../../Agents/BuildAndRun.md) and [test](../../../Agents/Testing.md) workflows. Start with MonaViewportTests and EditorGridVulkanTests coverage in `Viewport/MonaRetainedTests.cpp`, `Viewport/ViewportDisplaySourceTests.cpp` and `EditorGridVulkanTests.cpp`. Include affected project consumers for shared geometry changes and both game and editor shader paths for layout changes.

1. Use the diagnostic settings above with normal validation. Capture three alternating Mona/forced-ImGui pairs before and after changes. Pin machine, scene, focus, DPI, client and dock geometry per host, viewport pixels and selection. Save revision, settings, logs and raw data under `Build/MonaPerformance/<revision>/<case>/`. Reject interrupted samples. Separate first use, idle and scripted interactions.
2. Score median across runs of per-run frame median and p95 in ordinary builds. Compare equivalent instrumented runs separately for mean UI RHI CPU, preparation, recording, command counts and residency. Use ImGui to detect machine drift. Repeat noisy pairs if the control median changes by over 5%. Never attribute a whole frame wait to a single pass.
3. Proposed engineering targets against the Stage 1 Mona idle baseline are at least 50% fewer actual UI draws and parameter sets, 30% lower UI RHI CPU and a smaller median frame gap to ImGui. Require idle and steady interaction frame p95 within 5% of baseline or faster. Track first selection separately. Check page memory against the Stage 4 cap and report any added bytes. These are project targets to verify, not measured gains.
4. Require passing rendering, input, resource lifetime and viewport checks regardless of timing. If the baseline no longer reproduces the gap, document the changed cause and revise targets before optimization. Do not use disabled validation, hidden surfaces or a stopped viewport to meet a target.
