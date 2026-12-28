# Mona Slate Invalidation Plan

Summary: Align Mona's invalidation, drawing and batching responsibilities and type names with UE Slate while preserving editor and game presentation.

Last reviewed: 2026-12-27

Status: Archived
Completed: 2026-12-27

## Current Status

Stages 0 through 6 passed. [Stage 6 evidence](#stage-6-evidence) covers differential rendering, input, presentation, cache residency and three alternating pairs per idle case. [M4 panel migration](MonaSharedToolsAndAssetEditors.md#stage-1-move-console-and-activity-history) has cleared the [rendering prerequisite](../../../Roadmaps/MonaRetainedEditorUI.md#milestones). Keep its workflow checks, the Windows default, ImGui rollback, feature freeze and M2 and M3 qualification decisions. The [runtime contract](../../../Runtime/Application/MonaWidgets.md#native-surfaces) documents both diagnostic switches.

## Goal

A clean window reuses its draw elements and compiled geometry while a live viewport continues presenting. Changing one label repaints only the affected widgets and recompiles only the affected geometry. Layout, hit testing, clipping, draw order and resource consumption must agree with a full rebuild.

[FMonaWidgetRoot::Update](../../../../Engine/Source/Runtime/MonaCore/Private/Widgets/MonaWidgetRoot.cpp) can return the same immutable paint list. [Native windows](../../../../Engine/Source/Runtime/Mona/Private/Application/MonaApplication.cpp) and the [game overlay](../../../../Engine/Source/Runtime/Engine/Private/Client/GameSurface.cpp) now share the compiled instances of a clean publication while rebinding live viewports. The [previous measurements](MonaSurfaceRenderingPerformance.md#stage-5-evidence) predate the Details refresh changes. Measure the current revision before assigning savings to caching. Track panel work, CPU geometry compilation, submission and GPU work separately.

## UE reference and ownership

Use local UE 5.8.2 CL 56702186. Paths below start at `Engine/Source/Runtime/`. Compare both paths with invalidation enabled and disabled. Window-level participation depends on `SWindow::Advanced_IsInvalidationRoot` and `Slate.EnableGlobalInvalidation`.

| UE source and behavior to trace | Durin owner and boundary |
| --- | --- |
| `SlateCore/Private/FastUpdate/SlateInvalidationRoot.cpp`, `SlateInvalidationWidgetList.h` and `Public/FastUpdate/WidgetProxy.h` govern dirty work, traversal order and layer repair. | MonaCore owns tree membership, layout, ordered invalidation, widget paint and hit testing. Keep input, capture, focus and queued edits on the existing root facade. |
| `SlateCore/Public/Rendering/DrawElements.h` separates widget lists, cached rendering data and the window list. | MonaCore publishes immutable logical elements. Mona owns surface-specific instance geometry, pixel clips, atlas references and batch caches. A logical snapshot must remain usable without a window or GPU. |
| `SlateCore/Private/Rendering/ElementBatcher.cpp` processes changed lists in `AddCachedElements` and merges compatible batches for the frame. | Mona compiles ordered instance ranges and resolves frame resources. Preserve [existing batching rules](../../../Runtime/Application/MonaWidgets.md#native-surfaces) and instanced quads. Never sort across intervening draws by texture. |
| `SlateRHIRenderer/Private/SlateRHIRenderingPolicy.cpp` builds buffers and records draws. | Mona's rendering policy consumes immutable submissions. The host owns presentation. Keep GPU buffer persistence, render-to-texture caching, generic RHI changes and editor property polling outside this plan. |

## Type migration

Use `M` for Slate's `S` widgets and `FMona` for `FSlate` types. Keep already equivalent names. For Slate types without a Slate prefix use the existing Mona namespace or Mona qualifier to avoid collisions. Migrate each name with its responsibility, including declarations, filenames, tests, diagnostics and live documentation. Preserve serialized identifiers, shader layouts, review columns and public compatibility obligations. Do not leave two permanent names for one type.

| Stage | Original Durin symbol or responsibility | Target Durin name | UE reference |
| --- | --- | --- | --- |
| 1 | `FMonaBox` carrying paint commands | `FMonaDrawElement` | `FSlateDrawElement` |
| 1 | `FMonaPaintList` root publication and paint output | `FMonaWindowElementList` for ordered window output. Separate widget storage in Stage 4. | `FSlateWindowElementList` |
| 1 | `PrepareSurfacePacket` migrated to [MonaElementBatcher.cpp](../../../../Engine/Source/Runtime/Mona/Private/Rendering/MonaElementBatcher.cpp) | `FMonaElementBatcher::AddElements` for compilation and ordered assembly | `FSlateElementBatcher::AddElements` |
| 1 | `FSurfaceBatch` and the batch arrays in [FSurfacePacket](../../../../Engine/Source/Runtime/Mona/Public/Rendering/MonaSurfaceSubmission.h) | `FMonaRenderBatch` and `FMonaBatchData` | `FSlateRenderBatch` and `FSlateBatchData` |
| 1 | Frame-owned part of `FSurfacePacket`, including receipts and diagnostics | `FMonaSurfaceSubmission` | Durin's single-surface handoff. Slate's `FSlateDrawBuffer` spans windows. |
| 1 | `FSurfaceQuad`, `FSurfaceScissor`, `FSurfaceResource` | `FMonaQuadInstance`, `FMonaScissorRect`, `FMonaBatchResource` | Durin instance format, pixel scissor and binding slots. Keep their actual semantics. |
| 1 | [DrawSurface](../../../../Engine/Source/Runtime/Mona/Private/Rendering/MonaRHIRenderingPolicy.cpp) and shared draw policy | `FMonaRHIRenderingPolicy` | `FSlateRHIRenderingPolicy` |
| 2 | Reusable instance data and batch ranges | `FMonaCachedFastPathRenderingData` | `FSlateCachedFastPathRenderingData` |
| 3 | Invalidation work inside [FMonaWidgetRoot](../../../../Engine/Source/Runtime/MonaCore/Public/Widgets/MonaWidgetRoot.h) | Extract `FMonaInvalidationRoot`, `FMonaInvalidationContext` and `FMonaInvalidationResult` | `FSlateInvalidationRoot`, `FSlateInvalidationContext`, `FSlateInvalidationResult` |
| 3 | Traversal and update state beside `FEntry` | `FMonaInvalidationWidgetList`, `FMonaInvalidationWidgetIndex`, `FMonaWidgetProxy` | `FSlateInvalidationWidgetList`, `FSlateInvalidationWidgetIndex`, `FWidgetProxy` |
| 3 | [EMonaDirty](../../../../Engine/Source/Runtime/MonaCore/Public/Widgets/MWidget.h) and scheduled work | `EMonaInvalidateWidgetReason` and `EMonaWidgetUpdateFlags` | `EInvalidateWidgetReason` and `EWidgetUpdateFlags` |
| 4 | Per-widget logical elements, root cache and revocable lookup | `FMonaCachedElementList`, `FMonaCachedElementData`, `FMonaCachedElementsHandle` | `FSlateCachedElementList`, `FSlateCachedElementData`, `FSlateCachedElementsHandle` |
| All | `MWidget`, `MWindow`, `FMonaApplication`, `FMonaRenderer`, `FMonaRHIRenderer` | Retain | `SWidget`, `SWindow`, `FSlateApplication`, `FSlateRenderer`, `FSlateRHIRenderer` |

Keep `IViewportDisplaySource`, `FViewportOutputReceipt`, atlas ownership and native surface lifetimes explicit. An invalidation index is never a selection key, widget path or viewport generation. Avoid renaming unrelated controls and domain types.

## Implementation Stages

### Stage 0: Trace ownership and establish a baseline

- [x] Trace one editor window and one game overlay from mutation to present. Record UE counterparts, owning modules and callers across Engine, Sandbox, plugins and tests. Confirm the migration table against the current tree and identify public compatibility requirements.
- [x] Capture the workloads below. Count full and partial updates, widgets visited and painted, geometry compiled, reused ranges, batches, actual draws, uploaded bytes and retained CPU and GPU bytes. Separate initial selection, idle and interaction. Set timing and memory budgets from the data before enabling reuse.
- [x] Establish a forced full rebuild for differential tests. Replay the same frozen inputs on both paths with independent mock producers so comparison cannot consume a live receipt twice. Exit with reproducible baselines and a passing reference fixture.

### Stage 0 evidence

Win64 Debug at 6dd007f88 plus the instrumentation in this stage. UE 5.8.2 SWindow.cpp:1116 and 2136 require both the window flag and global invalidation. SlateInvalidationRoot.cpp:391–425 clears fast data on the slow path and otherwise updates proxies. ElementBatcher.cpp:303–347 and 518–553 process new cached lists before merge. SlateRHIRenderingPolicy.cpp:586 builds the final buffers. A cached element list does not eliminate recording.

- Native path from Details mutation through MonaCore invalidation, measure, arrange and ordered paint, FMonaApplication preparation, scene production, SubmitSurfaces and EndDrawingViewportWithReceipts. Resize, minimize and close can discard a prepared frame. FSceneViewport replaces its receipt on generation change. Read production after scene execution.
- Game path from Sandbox layer changes through FGameLayerHost::Paint and FGameSurface::Prepare to FOverlayRenderer, scene Load and window presentation. Retire cancels queued overlays. Keep MonaCore independent of RHI recording. Mona owns compilation and the rendering policy. Hosts own presentation.
- Workspace search found consumers in MonaCore, Mona, Engine, Launch, EditorStyle, LevelEditor, ContentBrowser, Sandbox and their native tests. No direct plugin users. Rebuild source consumers together. Preserve the shader layout, serialized settings, CSV columns and backend rollback. No legacy type aliases required.

Raw data under `Build/MonaInvalidation/6dd007f88/<case>/review.csv`. Run Debug Sandbox through DevTool with DURIN_MONA_REVIEW and DURIN_MONA_REVIEW_PASSES=1, GrayboxStage15, uncapped, VSync off. Each case retains settings, docking and screenshots where applicable. Use the 600 surface rows ending ten rows before exit, after at least 180 warm-up frames. Instrumented diagnostics only. No exclusive timing lane or incremental path exists for paired qualification yet. Milliseconds below include atlas and producer binding in batch time. CPU columns are vector capacity bytes for the retained logical list and transient submission. GPU payload is resident minus texture_bytes, excluding drivers and scene resources. The CPU mask and artwork payload is texture_bytes. Shared pages may appear on multiple surfaces.

| Case | Full paints / max painted | Instances / draws | Batch median / p95 ms | Element / batch bytes | Texture / GPU bytes | Upload bytes |
| --- | --- | --- | --- | --- | --- | --- |
| emptyPass | 7 / 181 | 522 / 11 | 0.177 / 0.233 | 14464 / 40528 | 409600 / 472240 | 31320 |
| actorPass | 6 / 311 | 785 / 27 | 0.266 / 0.334 | 23680 / 66580 | 819200 / 914960 | 47100 |
| componentPass | 6 / 316 | 829 / 26 | 0.277 / 0.369 | 23296 / 65692 | 827392 / 926872 | 49740 |
| maxPass | 6 / 189 | 557 / 11 | 0.176 / 0.237 | 15104 / 42428 | 409600 / 476440 | 33420 |
| compactPass | 5 / 93 | 186 / 5 | 0.094 / 0.137 | 7040 / 19760 | 409600 / 431920 | 11160 |
| gameFresh | 0 / 0 | 50 / 1 | 0.122 / 0.171 | 768 / 4700 | 262144 / 270336 | 3000 |

No partial paints or reused ranges. All six windows of samples were focused with nonzero presentation serials. Graybox_Floor selection at actorPass frame 343 took 46.325 ms in prepare including 0.274 in batching. Selecting StaticMeshComponent at componentPass frame 524 took 44.004 including 0.243. Keep first-use root work separate. floatPass exercised three surfaces at 200% and 150% (2, 6 and 3 draws). imgPass used the immediate route. gameFresh used DURIN_MONA_GAME=1, a fresh 11-package Debug Cook and 1280 × 720. Exclude gamePass with obsolete shaders and browserPass with no drawer. browserResizePass opened Game/Materials/Metal, resolved thumbnails and scrolled the 1254 × 929 drawer to the last row. Exclude its timings due to 92% CPU at launch. Camera preview is covered by ViewportTests rather than desktop timing.

Initial Stage 2 budgets for these fixtures: zero compiled instances on warmed hits, under 0.15 ms median and 0.23 ms p95 for clean Details frame assembly, no additional draws or persistent GPU allocations. Allow one retained compiled generation per surface up to 96 KiB for the measured Details workload (about 1.5 times observed batch capacity), plus generations held by outstanding submissions. Require zero live buffers at shutdown. Recheck budgets with alternating runs before claiming savings.

Debug editor all, SandboxGameReceipt and plugin builds passed. MonaCoreBoundaryTests and MonaViewportTests passed, including FrozenViewportMatchesIndependentFullRebuild with independent producers at 100%, 125%, 150% and 200%.

### Stage 1: Separate draw elements, compiled batches and frame submission

- [x] Apply the Stage 1 naming map and migrate both hosts together. Separate logical paint, geometry compilation, frame binding and RHI recording while retaining full rebuild behavior.
- [x] Resolve live viewport textures, readiness, generation and receipt for every submission. Preserve the game overlay load operation and the native background. Queued render work owns every referenced generation and cannot call a widget.
- [x] Exit with unchanged ordered elements, scissor bounds, resource slots, skip decisions and deterministic pixels. Test two generations sharing one texture, missing producers, close before submit and old submissions completing after replacement.

### Stage 1 evidence

- Migrated both hosts and all in-tree consumers. A workspace scan of Engine and Sandbox found no old Stage 1 type or function names. Like UE SlateRenderBatch.h, batches use value fields. A receipt index can vary independently of the texture slot. [Frame bindings](../../../../Engine/Source/Runtime/Mona/Private/Rendering/MonaElementBatcher.cpp) renew display demand. [RHI recording](../../../../Engine/Source/Runtime/Mona/Private/Rendering/MonaRHIRenderingPolicy.cpp) checks readiness and generation after scene work. Immutable submissions permit late completion without widget access.
- Win64 Debug editor all, SandboxGameReceipt, SandboxPluginBuild and EnginePluginBuild passed. DevTool passed MonaCoreBoundaryTests, MonaViewportTests, EditorGridVulkanTests, ViewportTests, EditorShellTests, SandboxGameplayTests, ContentBrowserWorkflowTests, ContentBrowserDataTests and EngineViewportHeaderTests. ViewportTests passed again with the two-source camera pane at 150%. Replacing its preview generation kept the same logical list, scene receipt and preview texture. Hiding the preview removed its demand.
- Tests cover independent forced rebuild, same texture with separate receipts, producer replacement and expiry, close between prepare and submit, queued work surviving shutdown, ordering, fractional scissors and resource identity. Vulkan readback covered mixed slots, failed and pending producers, native clear, overlay Load, rounded boxes, clipping and glyphs. Deterministic pixel acceptance uses these fixtures.
- Under `Build/MonaInvalidation/0f56fcdb7/`, Debug with Stage 1 changes, actorPass, componentPass and gameFresh each had 600 contiguous focused frames, increasing presentation serials, zero skipped draws and zero live surface buffers at shutdown. Instance and upload medians matched Stage 0. Component stayed at 26 draws and the fresh Debug Cook HUD at one. Both Actor selections started at 186 elements and 24 draws. The Stage 0 Outliner scrolled after selection while Stage 1 stayed at the top. Exclude the Actor idle draw delta and live desktop pixels from parity or performance claims. Stage 2 should lock the Outliner offset as well as scene and selection.

### Stage 2: Reuse compiled geometry on clean surfaces

- [x] Cache immutable geometry and batch ranges per surface. Start with whole-list reuse and use the same compiler for widget lists in Stage 4. Include logical and pixel extents, scale, clip, style and relevant page identities or revisions in validity checks.
- [x] Distinguish an atlas content upload from UV relocation. Refresh mask rows and live resource slots on cache hits. Re-evaluate compatibility when bindings change. Retire old generations only after the last submission releases them.
- [x] Exit when a warmed static fixture compiles no new geometry, a live viewport advances every frame and resize, DPI changes, font replacement, eviction and reopen match forced rebuild. Report uploads and draws independently.

### Stage 2 evidence

UE 5.8.2 DrawElements.h:28 retains vertices, indices and cached clips per list. ElementBatcher.cpp:518 compiles changed lists before collecting batches. SlateRHIRenderingPolicy.cpp:586 still uploads frame data. Mona uses [one generation per surface](../../../Runtime/Application/MonaWidgets.md#native-surfaces) at this stage. The common compiler supports both uncached and retained lists. The compiled ranges contain no live texture or receipt. Recheck external compatibility and reassemble in order even when a producer disappears. UE SViewport.cpp:167 emits a viewport element or a black fallback for an unavailable offscreen resource. Durin preserves its existing skip decisions and needs positive presentation confirmation for [startup](../../../../Engine/Source/Editor/DurinEd/Private/Editor/EditorEngine.cpp) and [workspace switching](../../../../Engine/Source/Editor/MainFrame/Private/MainFrameModule.cpp).

Win64 Debug at d8a085374 plus Stage 2. Editor all, SandboxGameReceipt, SandboxPluginBuild, EnginePluginBuild and the same nine native targets as Stage 1 passed. MonaViewportTests and SandboxGameplayTests passed again with additional font, independent producer and HUD cases. All 13 MonaReview tests passed. Vulkan readback compared warm, full and explicitly clipped controls at 100%, 125%, 150% and 200%. A delayed glyph surface refreshed mask rows on an instance hit. Tests cover live camera generation changes, shared textures, disappeared producers, resize, DPI, font changes, atlas eviction, outstanding submissions and reopen. Game checks used native fixtures and a host build.

Diagnostics under `Build/MonaInvalidation/d8a085374/<case>/review.csv`. Same executable, `DURIN_MONA_FORCE_REBATCH=1` for full geometry compilation and unset for reuse. Both paths kept normal root invalidation. GrayboxStage15, client 3200 × 1900, scene 2425 × 1612, 200%, uncapped, VSync off, Outliner at top. Use MonaReview idle-mona starting at frame row count minus 610. Require 180 warm-up and 600 consecutive focused frames with constant selection and layout. Values below are medians of run medians / p95s in milliseconds. Details is only the refresh call inside panel. Assembly includes lookup, compilation on misses, binding and ordered merge across the window. It is part of prepare.

| Case | Details | Panel | Assembly | Prepare | Record |
| --- | --- | --- | --- | --- | --- |
| Actor full | 0.291 / 0.583 | 0.588 / 1.029 | 0.317 / 0.405 | 0.323 / 0.434 | 0.176 / 0.247 |
| Actor cached | 0.327 / 0.620 | 0.690 / 1.085 | 0.042 / 0.067 | 0.050 / 0.085 | 0.191 / 0.282 |
| Component full | 0.207 / 0.448 | 0.474 / 0.758 | 0.301 / 0.406 | 0.306 / 0.419 | 0.182 / 0.262 |
| Component cached | 0.222 / 0.437 | 0.504 / 0.796 | 0.036 / 0.056 | 0.043 / 0.072 | 0.191 / 0.290 |

- Use actorfull1–3 and actorhit1–3, componentfull2–4 and componenthit1–3. Three adjacent Actor pairs and two adjacent Component pairs survived. Report Component groups independently. The only empty reference pair was emptyfull1 and emptyhit1 (cached Details 0.007 ms). Exclude actorPass, actorPass2, componentfull1, componenthit4 and emptyhit2 for lost focus, selection or layout changes. No run in emptyfull2. Concurrent CPU load and video playback make timings diagnostic. Preserve the three-pair qualification gate for Stage 6. No panel, GPU or FPS improvement claim.
- Separate instrumented actorPass3 and componentPass showed 593 and 595 clean frames respectively, all with zero compiled instances. Each reused 142 and 140 ranges respectively. Compiled storage peaked at 65,120 and 61,180 bytes. Clean assembly median / p95 across timing runs was 0.042 / 0.063 and 0.036 / 0.054, within the initial budget. Median uploads remained 47,100 and 49,740 bytes, with 24 and 26 recorded draws. All serials advanced, no draws skipped and shutdown reported zero live surface buffers. The remaining refresh cost belongs to the editor. A changing FPS label still republishes the full window.

### Stage 3: Introduce an ordered invalidation root

- [x] Separate invalidation reasons from work flags. Map Paint, Layout, Arrange and MeasureLeaf explicitly, preserving the existing leaf measurement optimization. Handle child order, visibility, clipping, style, scale and volatility. Coalesce repeated requests and defer mutations during traversal.
- [x] Maintain parent and subtree ranges in stable traversal order. Revoke stale handles on removal, recycling or reparenting. Compare incremental measurement, arrangement, focus paths and hit grids to full traversal before enabling partial paint.
- [x] Exit with insert, reorder, collapse, popup, dock transfer and virtualized row reuse tests. Any unsupported transition must take a counted full rebuild without losing queued updates.

### Stage 3 evidence

- The [ordered invalidation root](../../../Runtime/Application/MonaWidgets.md#layout-and-publication) follows the parent and subtree ordering in UE 5.8 WidgetProxy.h:183–185 and uses conservative rebuilds for structural changes as in SlateInvalidationRoot.cpp:274–293. Style metrics keep their existing change-aware callbacks. Volatility is a one-shot paint request here. Recurring work belongs to Stage 5. Engine and Sandbox source and tests have no remaining `EMonaDirty` consumers.
- [Headless cases](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/MonaRetainedTests.cpp) compare the retained path to forced traversal for desired size, bounds, clips, focus, bubble paths and picking. They cover interleaved leaf requests, size escalation, insert, reorder, collapse, scale, row reuse and requests raised during measurement and paint. Existing suites exercised popup placement and lifetime, cross-DPI dock transfer with rollback, virtual navigation, style changes and Vulkan readback.
- Win64 Debug with process-local MSVC `/bigobj`, `b2b9e8256` plus Stage 3. All 11 targets passed in `Build/mona-stage3-final.log` — MonaCoreBoundaryTests, MonaViewportTests, EditorGridVulkanTests, ViewportTests, EditorShellTests, SandboxGameplayTests, ContentBrowserWorkflowTests, EditorHostToolTests, EditorPropertyTests, InputActionTests and EngineViewportHeaderTests. The subsequent material guard in `6ec52d8d4` preserves the editor implementation and fixes game compilation. Editor all and game SandboxGameReceipt, SandboxPluginBuild and EnginePluginBuild passed with that fix. See `Build/mona-stage3-editor-final.log` and `Build/mona-stage3-game-retry.log`. Desktop and timing qualification remain open.

### Stage 4: Repaint and recompile affected widgets

- [x] Publish per-widget element lists and reuse clean lists in paint order. Preserve parent paint before and after descendants, overlays, drag feedback and popup order. Repair downstream layer ranges when a subtree changes its output length.
- [x] Recompile changed ranges and recheck batch boundaries across clean neighbors. Keep [interaction clips](../../../Runtime/Application/MonaWidgets.md#layout-and-publication) distinct from paint clips. Test fractional DPI, overlapping translucent siblings and paint overflow.
- [x] Exit when a paint-only leaf change leaves unrelated siblings unpainted and uncompiled. Expand a middle Details group and compare geometry, hit targets, pixels and batch order with the full path.

### Stage 4 evidence

- [Widget paint lists](../../../Runtime/Application/MonaWidgets.md#native-surfaces) use separate before-child and after-child slots. The root packs each list into the immutable snapshot so retained lists do not duplicate element storage. The batcher matches handles across empty phases and skipped submissions before merging adjacent ranges. No old paint range symbols remain in Engine or Sandbox source or tests.
- [Sparse phase coverage](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/ViewportDisplaySourceTests.cpp) at 125% verified parent decorations, overlapping translucent siblings, overflow outside the hit area and a one-to-three-to-one batch transition. Inserting a draw compiled one instance and reused three ranges. Removing it compiled none and reused three.
- [Vulkan readback](../../../../Engine/Tests/Native/EngineTests/Private/EditorGridVulkanTests.cpp) used a retained Details view with three custom groups at 400 × 480 logical units and 125% scale. Expanding the middle group used the structural fallback and moved the last row. A subsequent color edit painted one widget and compiled one instance. Both states matched forced rebuilds for row geometry, hit targets, batch order, scissor and resource slots, and RGBA pixels.
- Win64 Debug at `f8bb8fd79` plus Stage 4, process-local MSVC `/bigobj`. Editor all and game SandboxGameReceipt, SandboxPluginBuild and EnginePluginBuild passed. All 11 Stage 3 native targets passed with 879 cases passed and seven opt-in browser, Details and Outliner diagnostics skipped. See `Build/mona-stage4-tests.log`, `Build/mona-stage4-editor.log` and `Build/mona-stage4-game.log`. These are correctness results. The Stage 6 timing and desktop matrix remains open.

### Stage 5: Isolate volatile work

- [x] Schedule volatile paint independently of layout. Exercise live FPS, caret blink, numeric drag, scrolling and drag decorators. Propagate layout only when desired size or arrangement changes. A changing scene texture alone must not repaint a static viewport frame.
- [x] Validate transitions into and out of volatility, hidden tabs, recycling, focus loss and capture cancellation. Exit when unrelated static branches remain cached and every scheduled visual change appears in the correct frame.

### Stage 5 evidence

- [Volatile paint](../../../Runtime/Application/MonaWidgets.md#layout-and-publication) follows the visible update list in UE 5.8 SlateInvalidationRoot.cpp:1262 and 1335–1339. A draft requests recurring samples. FPS, range bars and drag feedback remain driven by changes. Scroll-only arrangement in MScrollBox preserves unrelated paint. Structural changes during virtual row realization keep the Stage 3 fallback.
- [Root tests](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/MonaRetainedTests.cpp) cover subscription changes, static descendants, collapse, detach, row recycling, decorator motion and cancellation. [Dock tests](../../../../Engine/Tests/Native/EngineTests/Private/DockProfileTests.cpp) cover hidden tabs and failed publication. [Control tests](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/ViewportDisplaySourceTests.cpp) verify caret phase, input restart, focus loss, numeric range changes and capture loss. A fractional scroll changed the visible row count, compiled three rows and reused the static sibling. [Viewport tests](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/SceneViewportResourceTests.cpp) retained the snapshot and compiled zero instances for a new camera generation. The FPS change painted one widget.
- Win64 Debug at `a1ce3bfaa` plus Stage 5, process-local MSVC `/bigobj`. Editor all and game SandboxGameReceipt, SandboxPluginBuild and EnginePluginBuild passed. The 11 Stage 3 targets passed with 885 cases passed and seven opt-in browser, Details and Outliner diagnostics skipped. See `Build/mona-stage5-final.log`, `Build/mona-stage5-editor.log` and `Build/mona-stage5-game.log`. These results do not qualify desktop timing or release M4.

### Stage 6: Verify parity and release the M4 dependency

- [x] Run the differential matrix and repeat qualified measurements. Record the tested revision, settings, raw paths, timing distributions, invalidation counts, retained bytes, fallback reasons and any unresolved costs. Compare both paths under warm, cold and repeated lifetime conditions.
- [x] Check all renamed symbols across the workspace. Update [Mona runtime contracts](../../../Runtime/Application/MonaWidgets.md), the roadmap and M4 handoff. Keep the full rebuild available for diagnosis and rollback. Exit after correctness, memory and agreed performance checks pass or the owner explicitly records a scoped deferral.

### Stage 6 evidence

Win64 Debug, `7c80c471d` plus this stage, process-local MSVC `/bigobj`, RTX 3090. Both host binaries, both plugin inventories and SandboxGameReceipt passed. Fresh Debug Cook published 11 packages after the prior manifest was rejected. All 11 Stage 3 targets passed (885 cases, seven opt-in diagnostics skipped). See `Build/mona-stage6-{tests,editor,game,cook}.log`. No migrated names remain in Engine or Sandbox code, including plugins and tests.

- [Details Vulkan readback](../../../../Engine/Tests/Native/EngineTests/Private/EditorGridVulkanTests.cpp) froze time and compared expansion, a warm hit and a one-widget color change to full layout and stateless compilation at 100%, 125%, 150% and 200%. Pixels, batches, clips, resource slots and picking matched. The independent viewport fixture checked separate producers. Camera preview generation changes, focus, capture, detach, reopen and in-flight retirement passed in native tests. Root fixtures counted one fallback for changed leaf size and five across structural, visibility and scale mutations. A forced traversal is separate from these fallbacks.
- Local raw data under `Build/MonaInvalidation/7c80c471d/<case>/`. Keep `review.csv`, host logs and captured settings together. Physical displays were 3840 × 2160 at 200% and 2560 × 1440 at 150%. Use [full host rebuild](../../../Runtime/Application/MonaWidgets.md#native-surfaces) versus both switches unset. Both paths retain the same upload policy.
- Timings used Sandbox GrayboxStage15 at 3200 × 1900, scene 2425 × 1548, 200%, VSync off, uncapped, Outliner at top. After video decode and competing builds stopped, run `{actor,component,empty}QTime{Full1,Inc1,Inc2,Full2,Full3,Inc3}` in that order per selection. Preflight checked for competing builds and sampled GPU load. Compare matching workspace, docking, selection images and CPU logs. Exclude earlier probes and unfocused `empty*Time` pilots. [MonaReview](../../../../Tools/MonaReview/compare_invalidation.py) checks 180 foreground warm-up and 600 contiguous measured frames ending ten before exit. Milliseconds are medians of three run medians / p95s. Details refresh is inside panel. Assembly is inside prepare. Keep recording and live frame intervals separate.

| Case | Details | Panel | Assembly | Prepare | Record | Interval | Draws |
| --- | --- | --- | --- | --- | --- | --- | --- |
| Actor full | 0.098 / 0.142 | 0.369 / 0.544 | 0.288 / 0.384 | 1.453 / 1.814 | 0.136 / 0.210 | 5.514 / 6.808 | 26 |
| Actor incremental | 0.091 / 0.124 | 0.349 / 0.508 | 0.032 / 0.048 | 0.045 / 0.071 | 0.114 / 0.184 | 5.247 / 6.123 | 26 |
| Component full | 0.090 / 0.127 | 0.364 / 0.528 | 0.299 / 0.398 | 1.429 / 1.720 | 0.151 / 0.221 | 5.507 / 6.778 | 25 |
| Component incremental | 0.086 / 0.126 | 0.342 / 0.523 | 0.033 / 0.052 | 0.046 / 0.080 | 0.129 / 0.195 | 5.252 / 6.339 | 25 |
| Empty full | 0.008 / 0.012 | 0.224 / 0.340 | 0.213 / 0.286 | 2.036 / 2.869 | 0.104 / 0.156 | 5.195 / 6.696 | 12 |
| Empty incremental | 0.008 / 0.012 | 0.241 / 0.362 | 0.027 / 0.043 | 0.039 / 0.067 | 0.078 / 0.121 | 4.695 / 5.745 | 12 |

The Details assembly budget of 0.15 / 0.23 ms passed even including live FPS changes. Selection regions matched across all six captures per case. CPU load varied, including isolated half-second samples up to 37% in the final intervals. No competing build or video playback was observed during those intervals. These are host CPU measurements. Empty panel median rose by 0.018 ms. Panel refresh, GPU execution and overall FPS have no separate savings claim.

Separate pass captures used `{actor,component}FullProbe` and `{actor,component}IncProbe2`. Both started with 194 widgets painted, 535 compiled instances and 441,700 bytes uploaded. The final 600 main-window frames gave the following totals. Compiled storage shows warm / peak bytes including transitions. GPU payload subtracts the CPU texture copy from resident bytes.

| Selection | Full painted / compiled | Incremental full / partial | Visited / painted / compiled | Compiled storage | GPU bytes on both paths | Recorded draws per frame |
| --- | --- | --- | --- | --- | --- | --- |
| Graybox_Floor | 196200 / 474000 | 0 / 5 | 1635 / 5 / 30 | 68792 / 70172 | 461096 | 26 |
| StaticMeshComponent | 195000 / 492000 | 0 / 6 | 1950 / 6 / 36 | 69912 / 91812 | 876592 | 25 |

- All 595 and 594 clean frames compiled zero instances. Both paths had zero median upload bytes and no skipped draws. Peak compiled storage stayed below 96 KiB per Details surface. FPS changes still visit the ordered proxies. Editing a leaf can still require layout if desired size changes.
- Other pass pairs used `{empty,compact,max,float}Full` and `Inc` suffixes, `browserFixedFull/Inc`, `gameFullFresh/gameIncFresh` and the `imgRollback` control. Empty, compact 640 × 360 logical and maximized Level recorded 12, 6 and 12 draws respectively. Three floating-workspace surfaces recorded 3, 3 and 6. Game HUD at 1280 × 720 recorded one draw with zero warm incremental compilations. ImGui used the immediate route. All accepted surfaces advanced presentation serials continuously and reported no live surface buffers after shutdown across repeated launches.
- Content Browser at 1254 × 930 resolved Game/Materials/Metal thumbnails and scrolled to the last row on both paths, ending at 49 draws. Exclude `browserFull/Inc` from steady comparisons. Each resize discarded two old-size frames before the next successful serial, consistent with the Stage 0 host lifecycle. The fixed-size reruns had no gaps across 1,051 main-window frames each. Desktop images establish workload identity. Frozen readbacks establish pixel parity.

## Validation and evidence

Follow [build](../../../Agents/BuildAndRun.md) and [testing](../../../Agents/Testing.md) guidance. Use MonaCoreBoundaryTests and MonaViewportTests for ownership, layout and input, EditorGridVulkanTests for readback, ViewportTests and EditorShellTests for host interactions, and SandboxGameplayTests for game consumers. Discover additional browser and plugin targets from the registry. Build the affected editor and game hosts. Use full builds when a shared header or ABI change prevents bounded coverage.

Compare an empty Level selection, Graybox_Floor Actor and StaticMeshComponent at 3200 × 1900, the maximized Level viewport, compact 640 × 360 logical layout, a floating window, Content Browser scroll and thumbnail updates, camera preview, ImGui rollback and the game HUD. Test 100%, fractional and 200% scale with fixtures and record available physical displays separately. Freeze scene and clock for pixel comparisons, then verify live FPS and present serials separately.

Keep raw evidence under `Build/MonaInvalidation/<revision>/<case>/`. For timing use three alternating full and incremental pairs with 180 foreground warm-up and 600 contiguous measured frames per idle case. Compare medians of per-run medians and p95s. Keep instrumented runs separate. Reject focus, scene, geometry or workload changes. Label competing CPU or GPU work diagnostic. Report cache savings separately from panel updates and actual draw counts. Require bounded cache residency, no stale input targets or missing presents and no retained surface owners after shutdown.
