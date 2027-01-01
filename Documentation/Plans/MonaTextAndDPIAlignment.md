# Mona Text and DPI Alignment Plan

Summary: Separate text measurement and shaping from pixel production, bound resource reuse and align icon placement across Mona surfaces with UE 5.8 Slate.

Last reviewed: 2026-12-30

Status: Active
Completed:

## Current Status

Stages 0 through 2 passed. Stage 3 is in progress. Stages 3.0 through 3.4 passed on Windows. Stage 3.5 profiles rasterization, composition, batching and uploads. The [earlier Details comparison](Archive/2026-12/UEDetailsArchitectureAlignment.md#stage-4-repeat-measurements) measured standalone roots. The repeated backend setup and loss of reuse explain why those timings cannot serve as the editor baseline.

This plan owns shared text and image behavior. Coordinate consumer changes with [editor refinement](MonaEditorUIRefinement.md), [menus](MonaMenuSlateAlignment.md) and [docking](MonaDockingArchitecture.md). Keep Details virtualization, fresh callbacks and row release. No button pool, replacement font engine or editor dependencies in runtime modules.

### Stage 0 baseline

Windows x64 Debug on 77c52ef908 with disposable counters. Raw samples and instrumented source copies are in Build/MonaText0 (raw.txt, Test.log, Editor.log, submit.txt and probe-*). The test ran standalone first, then created FSlateApplication in the same process. Three repetitions per test fixture and width, 500 rows, height 500, scale 1, three end/middle/start cycles, type x and clear. The editor ran the same repeated-caption fixture twice per width inside Sandbox at tick 8 on a separate root. Its style and visible counts differed. The test kept 12 rows mounted on jumps and the editor kept 7–13. No desktop automation.

Median times in ms. First layout and first two jumps are separate from jumps 3–9 (revisits). Update includes layout and paint publication. Per row divides total revisit update time by row generations, including transient rows. Revisit update p95 was 177.34 / 174.64 ms standalone, 7.38 / 7.20 initialized and 19.87 / 19.69 in Sandbox (585 / 215, nearest rank). The last two columns measure update after filtering and clearing.

| Host and width | First update | First visits | Revisit tick | Revisit update | Revisit batch | Update per row | Filter | Clear |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| Standalone 585 | 322.53 | 273.06 | 0.043 | 169.86 | 0.293 | 14.20 | 44.23 | 297.75 |
| Standalone 215 | 306.94 | 273.61 | 0.043 | 168.39 | 0.271 | 14.03 | 42.94 | 295.45 |
| Initialized 585 | 10.55 | 9.45 | 0.045 | 6.48 | 0.346 | 0.55 | 3.52 | 11.08 |
| Initialized 215 | 9.68 | 8.81 | 0.042 | 5.78 | 0.314 | 0.49 | 2.98 | 9.36 |
| Sandbox 585 | 49.79 | 9.81 | 0.063 | 8.04 | 0.446 | 0.97 | 7.73 | 20.57 |
| Sandbox 215 | 19.96 | 9.02 | 0.062 | 6.80 | 0.298 | 0.86 | 4.29 | 19.75 |

Application creation in the test took 11.11 ms. Sandbox reported startup 2530.6 ms and first frame 3064.4 ms. Its 41 actual window DrawWindows calls took a median 0.060 ms on the calling thread. This is separate host submission evidence. The synthetic roots stopped at cached batching and did not measure GPU completion.

Across all 54 repeated-caption test jumps per mode, standalone produced 738 shapes, 738 backend constructions, 738 format misses and 738 whole-line draws. Initialized produced 738 shapes, 3690 glyph hits, zero backend constructions, misses or raster draws and 216 composed masks. Sandbox recorded 566 shapes, 3658 hits and 74 compositions over 36 jumps with no misses or raster draws. Initial paint did populate glyphs. Repeated setup and loss of reuse dominate the standalone comparison. These samples cannot isolate factory cost from whole-line rasterization.

At widths 585 / 215, initialized revisit update medians were 7.06 / 6.85 ms for blank captions (more rows), 6.55 / 5.81 for distinct captions, under 0.01 at both widths for collapsed custom content (zero generations) and 29.09 / 24.26 for 100 reflected blendables. Repeated and distinct captions were close. Defer a shared string cache until profiling justifies its memory and invalidation cost.

### Stage 0 geometry and decisions

- Test.log records 20 root configurations and 55 painted icon samples at both widths. At 100 / 125 / 150 / 175 / 200 percent the source widths were 16 / 20 / 24 / 32 / 32 pixels. Center picks returned the painted allocations. The magnifier stayed 16 by 16. The Details clear button and visible wide Favorites, Modified and Advanced icons painted at 16 by 28 inside 26 by 38 buttons. In a 60-unit shared search field the clear icon reached 16 by 50. Default Fill reproduces distortion even at 100 percent. Correct the icon slots in Stage 4 and retain the larger targets.
- With Qz9, the first DirectWrite line baseline stayed at 17.266 logical units. Caret offset from text origin stayed at 27.922. Details and shared fields respectively gave 1 by 22 and 1 by 44 caret rectangles with stable field bounds per width. Physical monitor transfer and rendered screenshots remain separate checks.
- Stage 1 will scope standalone reuse to overlapping roots on the owning UI thread, with lazy acquisition and release on last owner. Share the service with a live application on that thread. Respect existing COM apartments and balance acquisition. Keep render submissions independent of backend lifetime. No backend construction per label after warmup.
- Start with no global text retention. Keep the existing format capacity as a tuning baseline. The Stage 0 scrolling fixture used 4 MiB as a review threshold for live CPU caption coverage including its pinned packet. Reassess the threshold when the workload or resource format changes. Track scratch, run memory, GPU copies and external pins separately. Revisit with evidence before adding a new cache.
- Compare future changes against a same-host rerun. Investigate sustained increases over 20 percent in normalized revisit cost or p95 across three matched runs. Use this for review only. Keep same-provider reference pixels exact for equivalent sampling, logical hit and caret positions within 0.01 units and rounded exterior edges within one device pixel. No missing ink, stretched fixed icons or stale frames.

### Stage 0 contract review

Replaced fixed format, page, scratch, retry and raster-selection promises in Mona Widgets with coverage and lifetime rules. Merged the forced rollover and font-identity tests into cache pressure and reference comparisons. Folded the physical ink cases into the scale matrix. Mixed windows can use different pages. The Vulkan test still checks the rendered result without demanding a specific fallback scale. Kept the atlas-specific submitted-region test, differential publication checks, artwork identity tests and surface retirement tests because they exercise rendering correctness. No production changes.

After removing probes, Win64 Debug on 77c52ef908 plus these test edits passed MonaViewportTests (169), ViewportTests (279) and EditorGridVulkanTests (15), with no skips. FinalTests.log records the run. All six editor configuration files matched their original bytes after exit. macOS provider and physical mixed-monitor validation remain in later stages.

### Stage 1 ownership decision

UE 5.8 SlateCore/Private/Rendering/SlateRenderer.cpp binds measurement to thread-specific font caches. Slate/Private/Framework/Application/SlateApplication.cpp takes a renderer even for standalone startup. In Durin, Launch creates the desktop application before RHI initialization. Game layers and tooltip surfaces also use widget roots. A headless test can need layout and text without a renderer.

The application session owns font lifetime. This replaces the initial proposal to add a font owner to every root. Default roots already create a local headless session. Roots with an explicit host use its lifetime. Overlapping desktop and headless sessions on one UI thread share a lazy backend. Direct shaping requires a session and no longer creates platform factories when called without one. A submitted mask can outlive every session.

### Stage 1 measurements

Windows x64 Debug on e8f5b02dc4 plus the session changes. Repeated the Stage 0 matrix with the same temporary instrumentation, 768 records in Build/MonaText1/raw.txt. Test.log, Editor.log, submit.txt and probe-* preserve the run and instrumentation. Each standalone fixture constructed one backend during its first update. Across 54 repeated-caption jumps in each test mode there were 738 shapes, 3690 glyph hits, 216 compositions and zero backend setups, format misses or raster draws. The Stage 0 standalone path made 738 setups and whole-line draws. Sandbox saw 566 shapes, 3658 hits and 74 compositions over 36 jumps without new setups or draws.

Median update in ms, using the same visit groups and normalization as Stage 0. P95 uses nearest rank.

| Host and width | First update | First visits | Revisit update | Revisit p95 | Update per row | Filter | Clear |
|---|---:|---:|---:|---:|---:|---:|---:|
| Standalone 585 | 22.02 | 5.36 | 3.67 | 5.37 | 0.33 | 7.16 | 7.47 |
| Standalone 215 | 19.53 | 4.75 | 3.43 | 4.06 | 0.29 | 5.74 | 5.24 |
| Initialized 585 | 7.92 | 6.77 | 3.79 | 8.86 | 0.38 | 2.51 | 6.47 |
| Initialized 215 | 5.88 | 5.72 | 3.61 | 4.71 | 0.31 | 1.76 | 5.32 |
| Sandbox 585 | 35.54 | 6.59 | 5.81 | 13.88 | 0.64 | 4.69 | 12.87 |
| Sandbox 215 | 12.67 | 5.10 | 4.17 | 14.31 | 0.57 | 2.95 | 11.55 |

At 585 / 215, standalone revisits took 4.58 / 4.30 ms for blank captions, 3.85 / 3.40 for unique captions, below 0.01 for collapsed content and 27.18 / 19.71 for 100 blendables. Initialized controls took 5.10 / 4.88, 3.85 / 3.70, below 0.01 and 18.94 / 15.75 respectively. Initialized wide p95 rose from 7.38 to 8.86 ms while the median fell. Host timings varied across runs. The counts isolate the removal of repeated setup and whole-line rendering. They do not attribute every timing change to the patch. No global text cache was added.

Win64-Debug-DurinEditor on e8f5b02dc4 plus the Stage 1 changes passed the workspace build and MonaCoreBoundaryTests, MonaHeadlessTests, MonaViewportTests, ViewportTests, EditorGridVulkanTests, EditorShellTests, AssetEditorFamilyTests, MaterialEditorInteractionTests, SandboxGameplayTests, MonaTextInputTests, EditorShellDesktopTests. FinalTests.log records 738 passes and one skip for physical monitor transfer at different scales. Coverage includes overlapping sessions, desktop restart, COM balance and submitted text after host teardown. Removed temporary counters and verified all six editor settings files against their backups. CoreText ownership and the shared format policy were reviewed in source. Native macOS validation remains in Stage 5.

### Stage 2 measurement and paint

UE 5.8 Slate/Private/Framework/Text/SlateTextRun.cpp uses shaped text for range measurement, hit testing and draw elements. SlateCore/Private/Rendering/ElementBatcher.cpp looks up glyph data for drawing. At Stage 2 Mona resolved coverage during paint. Stage 3.2.1 moves that work to UI-thread batching. DirectWrite and Core Text draw the same layouts used for measurement. Windows uses a draw transform at 96 DPI. Changing target DPI instead produced different pixels from the atlas during fractional scaling and scrolling.

Temporary Win64 Debug counters on 864fc9a4d6 plus the Stage 2 changes counted shaping calls and requests that reached the rasterizer. The probe used a headless root at 90 by 40 logical units. Counts exclude setup and earlier tests. See Build/MonaText2/probe.log for the probe output from the initial run. The counters were removed before final verification.

| Operation | Shape | Raster |
|---|---:|---:|
| Measure 2,000 characters | 1 | 0 |
| First label pick | 1 | 0 |
| First paint after pick | 0 | 1 |
| Clean update | 0 | 0 |
| Change scale from 1 to 1.5 | 0 | 1 |
| Replace text and pick | 1 | 0 |
| Paint replacement | 0 | 1 |
| Pick narrow ellipsis label | 1 | 0 |
| Fit and paint ellipsis | 2 | 1 |

Win64-Debug-DurinEditor passed the workspace build and the same 11 test targets listed for Stage 1. Build/MonaText2/FinalTests.log records 739 passes and one skip requiring two physical displays at different scales. Coverage includes atlas and whole-line pixels, Unicode reflow, equal-width replacement, selection and copy, composition, and scrolled input geometry at 1, 1.5 and 2. Source review confirmed Core Text creates its bitmap only inside Rasterize. macOS execution remains in Stage 5. Stage 3 follows up on retention and reuse.

### Stage 3.0 contract cleanup

UE 5.8 SlateCore/Private/Rendering/ElementBatcher.cpp looks up the texture index for each shaped glyph. A widget style need not select a page or a raster path. The Engine, plugin and Sandbox audit found no production caller selecting the Windows comparison path. Removed that switch from the style and metric comparison. The Windows tests now draw a separate DirectWrite reference layout at the requested extent. The [coverage checks](../../Engine/Tests/Native/EngineTests/Private/MonaTextChecks.h) sample published ink without changing opacity or forcing a particular batch.

Recycled numeric rows are compared with freshly bound controls. The scrolling test records sampled live mask bytes and checks old ink and eventual release. Its sample includes all visible text, so the Stage 0 caption-only budget is not directly comparable. Preserve independent GPU readback, delayed submissions, Unicode boundaries, mixed display scales and teardown. The next steps cover logical extent limits, reuse, allocation and submission costs.

Win64-Debug-DurinEditor passed the workspace build on e20ed0b10e plus the Stage 3.0 changes. The 11 targets listed for Stage 1 and ContentBrowserWorkflowTests passed. Build/MonaText3/CleanupTests.log records 836 passes and one skip requiring two physical displays at different scales. Removed AtlasAppendsWithoutChangingPublishedGlyphs after retaining previous-frame checks under font pressure and scrolling. Native macOS execution remains in Stage 5.

### Stage 3.1 logical extents and visible coverage

UE 5.8 Slate/Private/Framework/Text/ShapedTextCache.cpp measures ranges from the shaped sequence. SlateCore/Private/Rendering/ElementBatcher.cpp can skip glyphs outside the local clip while retaining their advances. Mona measures the complete DirectWrite layout or Core Text lines. [Draw submission](../../Engine/Source/Runtime/Mona/Private/Rendering/MonaShapedText.cpp) rasterizes visible regions from the same layout. The 4096 by 1024 pixel budget applies to individual masks. Labels, fields, decorators, docking and graph painters use the same path. A cropped draw no longer represents the entire run.

The [headless tests](../../Engine/Tests/Native/EngineTests/Private/Viewport/MonaHeadlessTests.cpp) move between the ends of a 1,202-character field at 100%, 150% and 200% and check the final line of translated, clipped text. Windows compares horizontal and vertical regions with uninterrupted DirectWrite draws. One initial oversized comparison differed. A diagnostic rerun of all targets, five isolated repetitions and 40 iterations in one process did not reproduce it. Kept exact comparisons with extent and scale traces.

Win64-Debug-DurinEditor on e90c150764 plus the Stage 3.1 changes passed the workspace build and the same 12 test targets as Stage 3.0. Build/MonaText31/FinalTests.log records 837 passes and one skip requiring two physical displays at different scales. Core Text changes received source review only. Native macOS validation remains in Stage 5.

### Stage 3.2 shaped sequences and draw submission

UE 5.8 Slate/Private/Framework/Text/SlateTextRun.cpp submits a shaped sequence with MakeShapedText. SlateCore/Public/Fonts/FontCache.h puts hit and range queries on FShapedGlyphSequence. SlateCore/Public/Rendering/DrawElementTypes.h retains a sequence until batching. Mona keeps native layouts on the UI thread because published frames can outlive the font session.

[Mona::ShapeText](../../Engine/Source/Runtime/Mona/Public/Fonts/MonaTextMetrics.h) returns a shared read-only sequence. Editing, selection, wrapping and ellipses query its lazy cluster data. Stage 3.2 used a draw context and weak coverage index. Stage 3.2.1 supersedes both.

Win64-Debug-DurinEditor on 89b7c8559d plus Stage 3.2 passed the workspace build and the same 12 test targets as Stage 3.0. Build/MonaText32/FinalTests.log records 837 passes and one skip requiring two physical displays at different scales. The translated last-line test now submits the same sequence at 150% and 200% and reads both frames after the second draw. DirectWrite comparisons, Unicode editing and reflow, independent surfaces and old-frame checks passed. Core Text received source review only. Native macOS validation remains in Stage 5.

### Stage 3.2.1 draw elements and batching

UE 5.8 SlateCore/Public/Layout/Geometry.h supplies paint geometry. SlateCore/Public/Rendering/DrawElements.h owns the clip stack and SlateCore/Private/Rendering/DrawElementTypes.cpp records a shaped sequence. SlateCore/Private/Rendering/ElementBatcher.cpp looks up glyph resources. SlateCore/Public/Rendering/SlateDrawBuffer.h protects in-flight buffers through lock and unlock.

[MonaCore draw elements](../../Engine/Source/Runtime/MonaCore/Public/Rendering/MonaDrawElements.h) carry phase-local geometry, effects and a sequence. The publisher composes inherited transforms. The [batcher](../../Engine/Source/Runtime/Mona/Private/Rendering/MonaElementBatcher.cpp) resolves uncached text in the current UI session. A multi-region draw expands in layer order and is rebuilt on recompilation. A finished submission owns the resources needed by the renderer. Recompiling an arbitrary UI list after font shutdown is outside the contract.

Win64-Debug-DurinEditor on 66a88f62dd plus Stage 3.2.1 passed the workspace build and the same 12 test targets as Stage 3.0. Build/MonaText321/FinalTests.log records 837 passes and one skip requiring two physical displays at different scales. Checks include DirectWrite comparisons, transformed clip stacks, delayed GPU submissions, both ends of a long line after a missing viewport and submitted text after font shutdown. Native macOS validation remains in Stage 5.

### Stage 3.3 shaped text cache and range measurement

Local UE 5.8 Slate/Private/Framework/Text/ShapedTextCache.cpp measures ranges against the original run and tries a cached subsequence before extracting glyphs or shaping again. SlateCore/Private/Fonts/FontCache.cpp requires a complete visual glyph range for extraction. Mona's DirectWrite layouts and Core Text lines are opaque. [Wrapping](../../Engine/Source/Runtime/Mona/Private/Fonts/MonaTextMetrics.cpp) measures the original cluster advances, looks up independent lines by exact byte range and checks their actual bounds. [Truncation](../../Engine/Source/Runtime/Mona/Private/Widgets/MLabel.cpp) searches cumulative advances and shapes the joined result on a miss. No clipped parent glyphs or borrowed paragraph storage enter the cache.

The [cache](../../Engine/Source/Runtime/Mona/Private/Fonts/ShapedTextCache.h) lives with the UI font backend and its fallback resources. It uses exact UTF-8 text and SameMetrics. Logical measurements do not depend on surface scale. LRU eviction limits both entry count and estimated cost, charging per line, source byte and family byte. Oversized results bypass retention. The cost estimate cannot measure native heap allocations or references held by widgets. The combo box no longer stores a separate width across sessions.

Temporary counters on Win64 Debug repeated the Stage 1 custom-row fixture with 500 buttons, 585 and 215 by 500 at scale 1, three end-middle-start cycles per width and three repetitions. Each row below covers 54 jumps and 738 realized rows. Initial paint and the filter steps are excluded. Stage 1 recorded 738 native shapes per row of this table. Build/MonaText33/raw.txt records requests, hits and native shapes in columns 11 through 13. These counts measure reuse, not elapsed time.

| Session | Captions | Requests | Hits | Native shapes |
|---|---|---:|---:|---:|
| Standalone | Repeated | 738 | 738 | 0 |
| Application | Repeated | 738 | 738 | 0 |
| Standalone | Unique per row | 738 | 504 | 234 |
| Application | Unique per row | 738 | 699 | 39 |

Build/MonaText33/probe.log records native calls for wrapping at 64 / 120 / 64 units (6 / 3 / 0) and ellipsis at 80 / 144 / 80 units (3 / 1 / 0). After 2,048 unique strings the 64-unit wrap required six native shapes again. The final implementation also charges for additional hard lines. Removed probes before validation.

Win64-Debug-DurinEditor on 3ba8c34fe1 plus Stage 3.3 passed the workspace build and the same 12 test targets as Stage 3.0. Build/MonaText33/FinalTests.log records 837 passes and one skip requiring two physical displays at different scales. Coverage includes grapheme ranges, DirectWrite comparisons, width changes, option labels, hover, fallback families, styles, DPI and session teardown. Core Text received source review only. Native macOS validation remains in Stage 5.

### Stage 3.4 raster cache and atlas ownership

Local UE 5.8 SlateCore/Private/Fonts/FontCache.cpp looks up the resolved glyph, tries existing pages and allocates another when needed. SlateCore/Private/Rendering/ElementBatcher.cpp changes texture on a glyph boundary. Mona preserves this visual order with contiguous [page spans](../../Engine/Source/Runtime/MonaCore/Public/Rendering/MonaDrawElements.h). The [batcher](../../Engine/Source/Runtime/Mona/Private/Rendering/MonaElementBatcher.cpp) binds each span directly or composites all spans into one mask before filtering or tinting. Recompilation rebuilds draws with multiple ranges. It never reuses only the first range.

The UI font backend owns both caches. The [Windows glyph index](../../Engine/Source/Runtime/Mona/Private/Fonts/WindowsGlyphAtlas.h) shares append-only pages across font sizes and retires least-recently-used pages with their face references. Unsupported runs discard all partial spans. DirectWrite fallback and Core Text use the [standalone mask cache](../../Engine/Source/Runtime/Mona/Private/Fonts/FontRasterCache.h) keyed by live sequence, scale, pixel offset and extent. The current limits are four 512-square R8 pages and 2 MiB of standalone pixels with a separate entry cap. These tuning values exclude metadata, scratch targets, transient composition, GPU storage and resources pinned by active submissions.

The [Vulkan readback](../../Engine/Tests/Native/EngineTests/Private/EditorGridVulkanTests.cpp) compares six changing 336-character tables with independent DirectWrite draws. It covers opacity, a missing viewport before text, skipped updates on a second surface and replay of the first submission after cache pressure. Build/MonaText34/probe.log recorded two or three masks per opaque table, including four batches on two pages and a shared page advancing from revision 186 to 225. The translucent draw used a composed mask. These observations are not test requirements. A temporary mixed-direction fallback probe checked reuse, separate coverage at 200%, eviction after 300 new runs and identical old and regenerated ink. See Build/MonaText34/fallback.log. Removed instrumentation before final validation.

Win64-Debug-DurinEditor on 26b8ae0ed7 plus Stage 3.4 passed the workspace build and the same 12 test targets as Stage 3.0. Build/MonaText34/FinalTests.log records 837 passes and one skip requiring two physical displays at different scales. Windows exercised DirectWrite and Vulkan. Core Text uses standalone masks and received source review only. Native macOS validation remains in Stage 5.

## Goal

Use one logical text result for desired size, wrapping, ellipsis, caret positions, selection and paint. Allow a size query without constructing a drawable mask. Reuse bounded font and glyph resources across remounts. Preserve legible text, correctly sized icons and matching hit geometry through changes in content, style, window and scale.

### Reference and findings

Compared the local UE 5.8.0 CL 53629095 under E:/Programs/Epic Games/UE_5.8/Engine/Source. UE paths below are relative to Runtime unless qualified. Use the ownership boundaries and observable behavior. Keep the existing DirectWrite and CoreText providers.

| UE evidence | Mona finding and decision |
|---|---|
| Slate/Private/Widgets/Input/SButton.cpp creates an STextBlock for a caption. Editor/PropertyEditor/Public/DetailWidgetRow.h can retain custom SWidget content. | [MButton](../../Engine/Source/Runtime/Mona/Private/Widgets/MControls.cpp) creates MLabel on demand. Remounts lose its local layout. Measure fresh buttons with a warm service before attributing cost to construction. |
| Slate/Private/Widgets/Text/STextBlock.cpp selects simple measurement or layout. SlateCore/Private/Fonts/FontMeasure.cpp caches eligible whole strings longer than five code units. | The five-character Probe misses that simple cache rule. [Label measurement](../../Engine/Source/Runtime/Mona/Private/Widgets/MLabel.cpp) requests a drawable layout. Ellipsis can shape multiple candidates. Combo width queries shape every option on a cache miss. Separate size queries from drawing. |
| Slate/Private/Framework/Text/SlateTextRun.cpp uses ShapedTextCache.cpp for range measurement and hit testing. SlateCore/Private/Fonts/SlateTextShaper.cpp handles directional shaping. | [MonaTextMetrics](../../Engine/Source/Runtime/Mona/Private/Fonts/MonaTextMetrics.cpp) combines visual positions with byte offsets. Reflow shapes paragraphs and then fragments. Preserve cluster boundaries, context and caret affinity when reusing runs. |
| SlateCore/Private/Fonts/FontCache.cpp and Rendering/ElementBatcher.cpp share glyph data. Some character lookup paths can populate the atlas early. | [Windows](../../Engine/Source/Runtime/Mona/Private/Fonts/MonaFontServices.cpp) can construct a scoped backend per Shape outside the application. [macOS](../../Engine/Source/Runtime/Mona/Private/Fonts/MacOSFontBackend.h) creates bitmap coverage during shaping. Both need an explicit measurement boundary. |
| SlateCore/Private/Widgets/SWindow.cpp and Slate/Private/Framework/Application/SlateApplication.cpp propagate scale to layout. SlateCore/Private/Widgets/Images/SImage.cpp separates desired size from allotted paint geometry. | [Window sync](../../Engine/Source/Runtime/Mona/Private/Application/MonaApplication.cpp) multiplies desktop scale by the client-to-pixel ratio. [MImage](../../Engine/Source/Runtime/Mona/Public/Styling/MonaBrush.h) paints its allocation. A centered fixed icon and a stretched image require different slots. |

### Ownership and invalidation

- MonaCore owns logical geometry, clipping, invalidation and draw elements. UI lists may retain read-only shaped sequences. Keep platform layouts and mutable font services out of render submissions. Mona owns service lifetime, platform adapters, shaping, widgets and pixel preparation. MonaRHIRenderer owns uploads and submitted GPU resources. EditorStyle supplies artwork and style roles. Hosts choose placement.
- Key logical measurements by text and relevant context, resolved font and fallback generation, size, weight, shaping options and line metrics. Include scale only where it affects these results. Wrap width, truncation policy and alignment belong to layout. Color, hover and tint affect paint. Treat raster policy separately from [SameMetrics](../../Engine/Source/Runtime/Mona/Public/Styling/MonaTextStyle.h).
- Track requested surface scale separately from effective raster density, including cropped runs. Raster identity includes the resolved glyph, physical size, rendering mode and relevant subpixel phase. Preserve logical advances and ink overhang. Keep DPI conversion separate from widget render transforms. Never reuse stale coverage across provider resets.
- Preserve immutable published regions, clipping, accessibility, input, IME placement and bounded live ownership. A queued frame may outlive its originating widget, window or cache entry. Avoid retaining user text indefinitely in global caches.

### Icon inventory

The Engine, plugin and Sandbox scan covered image widgets, editor icon calls, brush painting, style roles, icon-bearing slots and symbolic text. Recheck all consumers at cutover. Classify usage by visual intent, including paths that bypass MImage.

| Family | Review points |
|---|---|
| Buttons, search and fields | MIconButton centers the image vertically. MSearchBox centers the magnifier but its clear button supplies only padding. Inspect MButton content, combo and filter images, check states, numeric actions and color controls. Keep the button hit target independent of ink. |
| Trees, tables and docking | MTreeRow centers its mark. MIconTreeRow uses vertical centering. Verify MTreeExpander paint and hit bounds, header sort symbols, tab close and overflow, docking previews, drag feedback, row recycling and narrow columns. |
| Menus and toolbars | Inspect MStateImage, branch arrows, check marks, custom-painted menu icons, MultiBox, editor toolbars, command overflow, status bars, dialogs and application chrome. Include disabled, compact and hover states. |
| Details and Level | [Property reset](../../Engine/Source/Editor/DurinEd/Private/PropertyEditor/PropertyEditorFactory.cpp) centers both axes. Group arrows use vertical centering. [Filter toggles](../../Engine/Source/Editor/DurinEd/Private/PropertyEditor/MDetailsViewBase.cpp), [reference actions](../../Engine/Source/Editor/DurinEd/Private/PropertyEditor/MObjectReference.cpp) and Level lock/search supply padding with default Fill. Measure their inner bounds. Include favorite stars, collection menus, material slots, pickers, component tree, Outliner and viewport controls. |
| Other consumers | Check Content Browser grid, rows and sort indicators, MainFrame project, plugin, settings, console and export windows, editor diagnostics, graph and asset views, game overlays and Sandbox. Distinguish thumbnails, viewport images, stretched separators, nine-slice frames and decorative marks from fixed icons. Preserve punctuation and meaningful symbols in text. |

## Implementation Stages

Follow the [build](../Agents/BuildAndRun.md), [testing](../Agents/Testing.md) and [documentation](../Agents/Documentation.md) workflows. Search Engine and Sandbox source, plugins and tests for each changed interface. Store temporary probes, raw timings, inventories and captures under Build/. Record the tested revision, environment, exclusions and evidence in Current Status. Reuse valid results for unchanged inputs.

### Stage 0: Establish representative baselines and prune implementation constraints

No dependencies. Exit with reproducible baselines and a reviewed list of behavioral gates.

- [x] Repeat the 500 captioned custom rows at 585 and 215 by 500 logical units, scale 1, three end–middle–start cycles, filter and clear. Compare standalone roots with an initialized FSlateApplication and verify backend readiness. Separate process startup, first layout, first visits and repeat visits. Count realized rows, backend setups, format misses, shapes, raster calls, atlas hits, fallback and composed masks. Time tick, update, batching and submission separately. Include blank, repeated and unique captions, collapsed rows and reflected controls. Repeat runs and normalize by new rows. Establish a matched editor or optimized-build sample before setting regression thresholds.
- [x] Capture allocated icon bounds, paint bounds, selected artwork resolution, text baseline, caret and hit rectangles in Details and shared controls at 100%, 125%, 150%, 175% and 200%. Include tall rows and narrow panels. Use native test hosts and draw data first. Separate reproduced defects from code risks. Decide the supported standalone service lifetime, thread ownership, cache budgets and acceptable rendering tolerances from evidence.
- [x] Audit [Mona Widgets](../Runtime/Application/MonaWidgets.md#glyph-atlas), [viewport tests](../../Engine/Tests/Native/EngineTests/Private/Viewport/ViewportDisplaySourceTests.cpp), MonaSurfaceTests, MonaPublicationChecks, EditorStyleTests and EditorGridVulkanTests. Remove obsolete promises about exact cache sizes, 72 px partition, one texture per layout, retry order, scratch dimensions and a particular atlas path. Review FullAtlasRetriesTheEntireLayoutOnOneNewPage, LargeGlyphRolloverPreservesRegularPageAcrossDisplays and PhysicalInkBoundsSelectAtlasOrWholeLineAcrossDisplays first.
- [x] Delete duplicate implementation assertions or replace them with observable checks for complete ink, stable prior frames, bounded release and recovery. Preserve backend-specific reference comparisons where they catch sampling defects. Retain Unicode, editing, geometry, clip, shutdown and real rendering coverage. Record removed guarantees and run affected tests before changing behavior.

### Stage 1: Align font service ownership and lifetime

Depends on Stage 0. Exit when repeated measures within the chosen lifetime reuse initialized resources.

- [x] Make application startup, standalone roots, initialization failure, teardown and recreation explicit in Mona. Reuse platform factories and resolved formats within the supported thread and provider lifetime. Avoid a process-global fallback with hidden COM lifetime. Ensure macOS native objects and Windows thread resources retire safely.
- [x] Repeat the cold and warm matrix. Attribute the original difference before introducing another cache. Verify standalone measurement, multiple roots, restart after shutdown and submissions surviving teardown in MonaViewportTests and MonaHeadlessTests where supported.

### Stage 2: Separate shaping and measurement from rasterization

Depends on Stage 1. Exit when measurement-only requests produce no coverage on either provider.

- [x] Introduce one logical run representation with advances, baseline, ink bounds, cluster mapping and optional caret data. Keep platform-specific shaping state inside Mona. Migrate label, wrapped and ellipsized text, editable and numeric fields, combo sizing, menu, tab, docking, drag and direct text callers. Retire superseded combined APIs after migration.
- [x] Resolve drawable coverage only for paint demand at a safe provider boundary before publishing renderer inputs. Preserve fallback for missing fonts, complex scripts and unsupported atlas runs. Avoid independent shaping decisions for measurement and paint. Check long lines, wrapping, equal-width replacement, contextual scripts, RTL, combining marks, emoji, IME composition, selection and copy.
- [x] Count shape and raster requests for measure, pick, paint and repeated clean frames. Verify MonaViewportTests, MonaHeadlessTests, Windows MonaTextInputTests and affected editor controls. Confirm input positions agree with painted clusters after scroll and reflow.

### Stage 3: Bound reuse and align raster submission

Depends on Stage 2. Exit with measured reuse, bounded retention and correct old and new frames.

- [x] 3.0. Remove the public atlas switch and tests requiring a fixed glyph, quad or texture count, a particular fallback path or an exact reference count. Keep DirectWrite and GPU image comparisons and verify release.
- [x] 3.1. Separate logical extents from mask allocation limits. Check long-line scrolling, caret positions, clipping and visible ink beyond the current mask budget.
- [x] 3.2. Give the shaped sequence ownership of cluster and caret queries. Retire caller-owned stop arrays, sequence paint methods and strong coverage retention on the sequence. Submit shaped text through the draw context with scale and clip. Prepare portable draws on the UI thread and verify long lines, editing, reflow, independent surfaces and old frames.
- [x] 3.2.1. Remove FMonaDrawContext. Put clipping on the window element list, geometry and scale on paint geometry and explicit effects on static draw factories. Record shaped text and resolve visible regions during UI-thread batching. Retain submitted resources through consumption. Check transformed clips, stable layers, independent scales and old frames.
- [x] 3.3. Add shaped text caching, range measurement and safe subsequence reuse for wrapping and truncation. Preserve script context and reshape when a boundary requires it. Add cross-widget reuse only where the matched workload justifies it. Bound memory by retained data and entry cost. Check font fallback changes, option labels, style swaps, hover, width, scale, provider generation and eviction.
- [x] 3.4. Unify font raster caching and atlas ownership. Support glyphs spanning multiple pages per run and keep an accurate whole-line fallback. Verify eviction, revision tracking, old frames and independent surfaces.
- [ ] 3.5. Profile [glyph phase keys and rejection](../../Engine/Source/Runtime/Mona/Private/Fonts/WindowsGlyphAtlas.h), whole-line masks, [composition and direct emission](../../Engine/Source/Runtime/Mona/Private/Rendering/MonaElementBatcher.cpp) and [uploads](../../Engine/Source/Runtime/MonaRHIRenderer/Private/Rendering/MonaRHIRenderingPolicy.cpp). Verify transformed fractional origins, opacity, overlapping glyphs, page rollover, cached geometry, resource revisions and independent surfaces. Change phase precision or batching only with image evidence.
- [ ] 3.6. Repeat the matched Details scrolling workload from Stage 0. Stress repeated and unique strings, changing numeric values and mixed sizes. Record cache high-water marks and post-close retention. Exercise CPU and supported GPU paths with MonaViewportTests and relevant EditorGridVulkanTests cases. Verify no stale UVs, missing ink or corruption of outstanding submissions.

### Stage 4: Unify scale handling and icon placement

Depends on Stage 2 and the raster contract from Stage 3. Exit when visual scale and input geometry agree across the inventory.

- [ ] Trace native client units, desktop scale, surface pixels and render transforms through root invalidation, popup placement, hit testing, clipping and submission. Check independent axis rounding, effective density below or above raster limits, line metrics and overhang after device scaling. Verify same-size scale changes, mixed windows, monitor transfer and wide–narrow–wide resize.
- [ ] Audit every inventory family and record exceptions. Use existing centered slots or a shared Mona control for recurring fixed artwork. Define constrained behavior without stretching one axis. Keep general image Fill, explicit artwork sizes, style tint and native click targets. Verify scale forwarding for direct brush paint, icon variants, generated marks and artwork atlas promotion. Change symbolic labels only where they represent actions requiring stable icon geometry.
- [ ] Compare the Stage 0 bounds matrix with rendered samples. Check MonaViewportTests, ViewportTests, EditorShellTests, EditorShellDesktopTests and affected asset and browser consumers. Distinguish simulated scale, actual monitor transfer and image inspection. Back up and restore editor settings for native runs.

### Stage 5: Validate consumers and retire transitional paths

Depends on Stages 0–4. Exit with a final evidence-backed comparison and maintained ownership documentation.

- [ ] Repeat matched cold and warm samples and report medians, tails, memory and residual costs against Stage 0. Check Details selection, editing, scroll anchors, row release and collapsed factories. Include menus, popups, long diagnostics, searchable lists, mixed-script input and game surfaces. Explain material regressions against the agreed thresholds.
- [ ] Validate changed consumers in both projects. Require a workspace build if shared MonaCore draw data or foundational widget headers changed across modules. Cover Windows DirectWrite and macOS CoreText separately, including applicable native renderer checks. Record unavailable hosts or hardware as outstanding gates. Reuse passing coverage tied to final inputs.
- [ ] Remove temporary counters, redundant caches, obsolete adapters and stale test helpers. Update Mona Widgets and affected editor, input and rendering documentation. Record remaining UE differences and rationale, validate links and close only after the required evidence is available.
