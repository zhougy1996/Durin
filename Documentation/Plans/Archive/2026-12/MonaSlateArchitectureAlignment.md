# Mona Slate Architecture Alignment Plan

Summary: Records the Mona runtime alignment through Stage 11, Windows verification and remaining platform coverage gaps.

Last reviewed: 2026-12-29

Status: Archived
Completed: 2026-12-29

## Current Status

Closed on 2026-12-29 at the user's request. The final scope covers the runtime work through Stage 11 and its verified Windows behavior at `9f6fb38ad1`. Further Slate parity alone does not justify expanding the runtime. Accessibility was deferred. The editor polling review is independent of this plan. Neither is a scheduled stage.

Win64 Release DurinEditor passed the production build, sixteen ordinary targets and the hidden-window input test. Sandbox mounted the Level surface at 125% and exited after 180 ticks. Closing the plan changes its scope only. The unverified desktop and macOS scenarios below remain coverage gaps. No cross-platform or performance qualification is claimed.

Source audit complete at Durin `686236d42`. The audit compared local UE 5.8.0, CL 53629095 (`Engine/Build/Build.version`), with Engine and Sandbox. UE paths below are relative to `Engine/Source/Runtime` under the inspected installation at `E:/Programs/Epic Games/UE_5.8`. The findings establish code paths and ownership. They do not measure performance or certify desktop behavior.

The [migration roadmap](../../../Roadmaps/MonaRetainedEditorUI.md#m6-dependency-audit) records retirement of immediate editor implementations. Keep its outstanding host and performance checks, [UX replay](../../MonaEditorUXPolish.md#current-status) and [UI refinement](../../MonaEditorUIRefinement.md#current-status) independent.

## Goal

A control declares its children, values and interactions. The runtime schedules work, routes input and publishes consistent geometry and draw data. Editor modules supply model identity, commands, transactions and domain policy. A new panel type should be implementable without changing `MWidget`, and a headless control test should need neither a native application nor a GPU.

Adopt Slate's separation of responsibilities. Keep Durin's shared ownership, typed styles, immutable submissions, stable item IDs and explicit viewport demand. Support breaking changes with in-tree migrations. Do not copy UE's reflection dependencies, macro surface or private cache layout. See the [runtime documentation](../../../Runtime/Application/MonaWidgets.md) for current behavior.

## Source audit

**P0** unblocks changes to the common foundations. **P1** closes functional gaps and retires duplicated policy. **P2** extends the platform after those dependencies settle. “Missing” means no equivalent general facility was found in the inspected modules. A local workaround or a platform's default behavior may already cover one case.

### Widget model and frame execution

| Priority | UE reference | Durin evidence and decision |
| --- | --- | --- |
| P0 · construction | `SlateCore/Public/Widgets/DeclarativeSyntaxSupport.h`, `SWidget.h`, `SCompoundWidget.h` | [Argument macros](../../../../Engine/Source/Runtime/MonaCore/Public/Widgets/MonaDeclarativeSyntax.h) cover arguments, attributes and events. [MWidget.cpp](../../../../Engine/Source/Runtime/MonaCore/Private/Widgets/MWidget.cpp) had an empty base `Construct()` at audit time. Stage 2 now provides a shared construction boundary for typed arguments, named content, slots, events and creation sites. |
| P0 · children | `SlateCore/Public/Layout/Children.h`, `SlotBase.h`, `Layout/WidgetSlotWithAttributeSupport.h` | [MWidget.h](../../../../Engine/Source/Runtime/MonaCore/Public/Widgets/MWidget.h) stored a closed `FPlacementData` variant on the child at audit time. Stage 2 moved placement and bindings into panel-owned typed slots and separated table declarations. Attachment, cycle prevention and interaction retirement remain generic. |
| P0 · attributes | `SlateCore/Public/Types/SlateAttributeDescriptor.h`, `SlateAttributeMetaData.h` | [TAttribute and TMonaAttribute](../../../../Engine/Source/Runtime/MonaCore/Public/Widgets/MonaAttribute.h) supported literals and sampled weak getters at audit time. Stage 3 added inherited member descriptors, visibility prerequisites, notification revisions and a common binding lifetime for slots and widget members. Arbitrary getters still require sampling. |
| P0 · scheduling | `SWidget::RegisterActiveTimer`, `SlateCore/Public/Application/SlateApplicationBase.h`, `Slate/Private/Framework/Application/SlateApplication.cpp` around `UpdateAnyActiveTimersArePending` | [TickWidgets and Update](../../../../Engine/Source/Runtime/MonaCore/Private/Widgets/MonaUpdateDriver.cpp) distinguished frame ticks, coalesced requests, attribute evaluation and volatile paint at audit time. Stage 4 added cancellable deadlines, wake reasons and a controllable clock. UI idleness cannot suspend game frames or viewport production. |
| P0 · layout and invalidation | `SlateCore/Private/FastUpdate/SlateInvalidationRoot.cpp`, `SlateInvalidationWidgetList.h`, `Slate/Public/Widgets/SInvalidationPanel.h` | [Invalidation](../../../../Engine/Source/Runtime/MonaCore/Private/Widgets/MonaInvalidationRoot.cpp) has proxies, dirty leaves, volatile membership and partial paint. Child order, visibility and scale can force full rebuilds. `ArrangeTree` rebuilds the hit grid. Separate invalidation processing from publication, localize work where correctness permits and retain a full reference path. |
| P1 · geometry | `SlateCore/Public/Layout/Geometry.h`, `Visibility.h`, `Input/HittestGrid.h` | `FMonaGeometry` has axis-aligned bounds, separate clips and pixel scale. Collapse, enabled state and `IsSelfHitTestVisible` cover only part of Slate visibility. Add hidden-with-space, subtree and self hit policies, accumulated layout/render transforms and inverse hit conversion. |
| P0 · observability | `SlateCore/Public/Debugging/SlateDebugging.h`, `Trace/SlateTrace.h`, `Slate/Public/Framework/Application/IWidgetReflector.h` | [Widget inspection and tracing](../../../../Engine/Source/Runtime/MonaCore/Public/Widgets/MonaWidgetRoot.h) expose picking, source location, paths and invalidation causes. Keep migration counters out of the rendering path. |

### Interaction and application services

| Priority | UE reference | Durin evidence and decision |
| --- | --- | --- |
| P0 · ownership | `SlateCore/Public/Layout/WidgetPath.h`, `Input/Reply.h`, `FSlateApplication::ProcessReply` | [Root](../../../../Engine/Source/Runtime/MonaCore/Public/Widgets/MonaWidgetRoot.h) coordinates focus, capture, drag, menu stack, tooltip targets, layout and publication. [Event router](../../../../Engine/Source/Runtime/MonaCore/Private/Widgets/MonaEventRouter.h) supports bubbling and transitions. Extract reusable path routing, preview and addressed reply processing. A callback can detach or redirect its own target. |
| P1 · users and devices | `Slate/Public/Framework/Application/SlateUser.h`, `IInputProcessor.h`, `NavigationConfig.h` | [Application](../../../../Engine/Source/Runtime/Mona/Public/Application/MonaApplication.h) has one desktop `FMonaUser` and primary pointer. `FMonaInput` has source and action but lacks user and pointer IDs. Introduce explicit identity, processor registration, navigation policy and cross-window ownership. Preserve gameplay key releases during capture changes. |
| P1 · windows and menus | `SlateCore/Public/Widgets/SWindow.h`, `Slate/Public/Framework/Application/MenuStack.h`, `Framework/Docking/TabManager.h` | [Application implementation](../../../../Engine/Source/Runtime/Mona/Private/Application/MonaApplication.cpp) manages native focus, popups, modals, drag transfer and frame preparation. Logical menus live inside the root. [Tab manager](../../../../Engine/Source/Runtime/Mona/Public/Docking/TabManager.h) already supports floating, restoring and redocking. Separate logical dismissal and focus policy from native presentation. Reuse docking. |
| P1 · text input | `Slate/Public/Framework/Text/TextLayout.h`, `Widgets/Text/SlateEditableTextLayout.h`, `SlateCore/Public/Fonts/FontCache.h` | [Text layout](../../../../Engine/Source/Runtime/Mona/Private/Fonts/MonaTextMetrics.cpp) shares visual cluster edges with editable drafts. The [platform input context](../../../../Engine/Source/Runtime/ApplicationCore/Public/Application/TextInputMethod.h) exposes composition, selection and bounds. |
| P2 · accessibility | `SlateCore/Public/Widgets/Accessibility/SlateAccessibleMessageHandler.h` and `Slate/Public/Widgets/Accessibility` | [MImage](../../../../Engine/Source/Runtime/Mona/Public/Styling/MonaBrush.h) has accessible icon text. A platform-facing semantic tree with roles, state, actions and change notifications is missing.

### Controls and rendering

| Priority | UE reference | Durin evidence and decision |
| --- | --- | --- |
| P1 · views | `Slate/Private/Widgets/Views/STableViewBase.cpp`, `Slate/Public/Widgets/Views/SListView.h`, `STreeView.h`, `STileView.h` | [List](../../../../Engine/Source/Runtime/MonaCore/Private/Widgets/MListView.cpp) and [tree](../../../../Engine/Source/Runtime/MonaCore/Private/Widgets/MTreeView.cpp) already handle virtualization, selection, keyed snapshots and measured rows. [Browser grid](../../../../Engine/Source/Editor/ContentBrowser/Private/Panels/RetainedBrowserGrid.cpp) owns tile-specific layout. Factor shared refresh, anchoring and realization into the view layer. |
| P1 · composition | `Slate/Public/Widgets/Layout/SWidgetSwitcher.h`, `Framework/MultiBox/MultiBoxBuilder.h`, `SlateCore/Public/Styling/SlateStyleRegistry.h` | [Controls](../../../../Engine/Source/Runtime/Mona/Public/Widgets/MControls.h), [multi-box](../../../../Engine/Source/Runtime/Mona/Public/Widgets/MMultiBoxWidget.h) and [style roles](../../../../Engine/Source/Runtime/Mona/Public/Styling/MonaStyle.h) provide reusable pieces. Add active-child composition and command-driven extensibility. Keep type-checked theme inheritance. |
| P0 · dependency direction | `SlateCore/SlateCore.Build.cs`, `Slate/Slate.Build.cs`, `SlateCore/Public/Rendering/SlateRenderer.h`, `SlateRHIRenderer/Private/SlateRHIRenderer.cpp` | [MonaCore](../../../../Engine/Source/Runtime/MonaCore/MonaCore.dmodule) and [Mona](../../../../Engine/Source/Runtime/Mona/Mona.dmodule) publicly depend on RHI. [ViewportDisplaySource](../../../../Engine/Source/Runtime/MonaCore/Public/Rendering/ViewportDisplaySource.h) exposes texture and viewport references. [MonaGlobals](../../../../Engine/Source/Runtime/Mona/Private/Misc/MonaGlobals.cpp) constructs the concrete renderer. Isolate those types and inject the backend. |
| P1 · publication | `SlateCore/Public/Rendering/DrawElements.h`, `ElementBatcher.h`, `SlateRenderer.h` | [Logical elements](../../../../Engine/Source/Runtime/MonaCore/Public/Rendering/MonaDrawElements.h), [batcher](../../../../Engine/Source/Runtime/Mona/Private/Rendering/MonaElementBatcher.cpp) and [surface submission](../../../../Engine/Source/Runtime/MonaRHIRenderer/Private/Rendering/MonaSurfaceRenderer.cpp) already cache CPU geometry and queue render work. Decouple cache handles from widget storage. Preserve resource rebinding on clean frames and in-flight lifetime. |

## Target ownership and sequence

The original audit proposed the following ownership boundaries.

- **MonaCore** owns widget identity, typed construction, children, attributes, geometry, invalidation, routed event values, paths and logical draw data. Provide small host interfaces and a headless driver. Keep generic algorithms independent of global application state.
- **Mona** depends on MonaCore and ApplicationCore. It owns application and user policy, scheduling across windows, standard controls, views, menus, docking, style and text services. Keep a testable logical surface coordinator. Native windows adapt it. Move reusable view widgets out of the base widget header so basic controls need no table implementation.
- **MonaRHIRenderer** owns the RHI backend. It consumes neutral render contracts and depends on RHI and RenderCore. Host bootstrap selects the renderer. Engine producers expose opaque display resources through an adapter. Neither widget module imports Engine, editor modules or the concrete backend. Keep the null path available.
- **ApplicationCore** owns platform input methods, accessibility bridges and native event delivery. **Engine, Launch and Sandbox** own game integration and frame cadence. **Editor modules** own data, domain actions and undo. No Actor, property model or graphics API types belong in generic controls.

## Implementation Stages

### Stage 0: Establish behavioral and diagnostic baselines

Depends on the audit. Outcome is a reproducible way to distinguish a behavioral regression from a change in work distribution.

- [x] Inventory shared API consumers under Engine and Sandbox source and test roots. Map public headers, module edges and direct construction sites. Record native host and game entry points.
- [x] Capture a fixed sequence for idle Level, a 10,000-item Outliner, Details edits, Content Browser resize, Material graph drag, popup transfer and a live game viewport. Record dataset, hardware, preset, DPI, warmup and repetitions. Keep raw samples under ignored Build output.
- [x] Compare incremental and forced rebuilds for geometry, clips, focus, selection, visible text, draw order and viewport receipts. Separate UI update, layout, paint, batching, uploads and presentation. Record median, tail latency and retained memory. Establish regression budgets from measured variance before optimization.
- [x] Gate on reproducible fixtures and documented gaps. Check the previously observed `EditorHostToolTests` save-cancellation failure separately if using that suite as a baseline. No performance claim follows from the audit.

### Stage 1: Separate root responsibilities and expose widget diagnostics

Depends on 0. Outcome is an inspectable surface with one authoritative tree and one owner for each state transition.

- [x] Extract the update driver, arrangement and hit data, event routing and paint publication behind the existing surface facade. Keep weak paths and a common attachment lifetime. Preserve deferred edits, cancellation and reentrant redirects during extraction.
- [x] Give widgets diagnostic type, creation location, optional name and a lifetime identity. Add a development inspector for picking, ancestor clips, focus and capture, invalidation cause and bound attributes. Trace the source of a wakeup or full fallback. Do not retain retired widgets.
- [x] Gate on independent roots, self-removal during dispatch, stale callbacks, close during drag and an inspector trace that explains a real Outliner update. Disabling instrumentation must preserve output. Use `MonaCoreBoundaryTests` and `MonaViewportTests`.

### Stage 2: Unify construction and make panels own slots

Depends on 1. Outcome is a reusable panel and control authoring model.

- [x] Introduce typed arguments, required constructor data, default and named content, event binding and an assign-to form. Invoke control initialization once after shared ownership exists. Reject ambiguous attachment before publishing partial children.
- [x] Give leaf, compound and panel widgets distinct child access. Move padding, alignment and placement into typed panel slots with stable binding lifetime. Remove the placement variant and table declarations from the base header. Keep the same slot APIs for runtime edits and construction.
- [x] Migrate box, overlay, grid, splitter and a custom editor panel. Finish callers in Engine and Sandbox before removing obsolete factories or empty lifecycle hooks.
- [x] Gate on a new panel with its own slot type requiring no base-widget edit, safe slot removal during callbacks, retained focus on reorder and correct paint, navigation and hit order. Check shared-header consumers and the core and viewport suites.

### Stage 3: Make attributes dependency-aware

Depends on 2. Outcome is predictable state propagation for members and slots.

- [x] Describe attribute identity, comparison, prerequisites, visibility effects, invalidation reason and change callback. Resolve dependencies per type, diagnose cycles, and retire bindings on replacement or slot removal. Keep lightweight literals and existing weak-owner semantics.
- [x] Evaluate visibility before dependent content. Support externally signaled values alongside sampled getters. Coalesce signals and prevent callbacks from evaluating detached descendants. Keep draft editing separate from committed model values.
- [x] Migrate enabled state, visibility, padding, image brushes and labels. Use an Outliner row to test a shared visibility source and a toolbar to test slot bindings. Avoid two independent model reads when one snapshot suffices.
- [x] Gate on same-value literal unbinding, expired owners, collapsed ancestors becoming visible, slot movement, reentrant replacement and one coherent result across dependent controls. Verify no stale rows after filtering and undo.

### Stage 4: Add active timers and wake-aware scheduling

Depends on 1 and 3. Outcome is a host that can tell when UI work is due.

- [x] Define weak cancellable timer handles, monotonic deadlines, one-shot and continuing callbacks, zero-period semantics, detach and remount rules, modal operation and a controllable clock. Prevent recursive firing during layout or nested dispatch.
- [x] Distinguish discrete requests, due timers, continuous tick, sampled attributes and volatile paint. Aggregate deadlines across windows. Input, asynchronous completion, DPI change and viewport demand must wake the relevant surface. Keep model polling active where no notification exists.
- [x] Migrate caret blink, submenu delay and tooltip delay first. Then migrate a temporary interaction such as drag scrolling. Do not sleep the engine loop. Keep ongoing preview rendering and game input independent of UI paint reuse.
- [x] Gate on deterministic deadline, cancellation, focus loss and hidden-window tests plus an idle desktop trace showing wake causes. Verify menus and caret timing in modal and ordinary windows, and clean-frame viewport demand in Sandbox.

### Stage 5: Align layout, visibility and incremental invalidation

Depends on 2–4. Outcome is a unified geometry model for layout, painting, input and accessibility.

- [x] Add visible, hidden, collapsed, self-hit-invisible and subtree-hit-invisible semantics. Define focus and capture loss for transitions. Preserve disabled occlusion and independent child interactivity where required.
- [x] Introduce accumulated layout and render transforms, pivot and coordinate conversion. Carry transforms for existing primitives through the backend. Handle noninvertible transforms safely. Match transformed painting, hit testing, clipping, popup placement and caret rectangles at fractional DPI.
- [x] Propagate desired-size changes to affected ancestors, repair changed subtrees and hit entries, and preserve clean unrelated surfaces. Provide explicit slow-path recovery. Pilot nested invalidation on a measured hot subtree only if the baseline justifies the extra boundary.
- [x] Gate on randomized mutation sequences against full recomputation, overlapping transformed siblings, scrolling during removal, hidden-space allocation and mixed-DPI picks. Verify work scales with the affected region in the selected large-view case without fixing a traversal algorithm.

### Stage 6: Centralize user state, paths and reply processing

Depends on 1. Integrate transformed hit paths after 5. Outcome is consistent event ownership across surfaces.

- [x] Separate keyboard, pointer, navigation and text payloads. Carry user, device and pointer identity. Default desktop input to one user. Track focus per user and capture per pointer with an application-level arbiter and a headless equivalent.
- [x] Add ordered preprocessors, preview routing, target and bubble policies, explicit reply targets and one validated reply processor. Extract navigation configuration from physical key mapping. Preserve command context priority and editable text shortcuts.
- [x] Migrate cross-root drag, popup routing and game capture. Revalidate targets after callbacks, release on host loss and prevent replay of a stale focus or capture request.
- [x] Gate on two synthetic pointers, independent users, modal suppression, a focus redirect during dispatch, drag cancellation between windows and key-up delivery after game capture changes. Include `InputActionTests` and `ViewportTests`.

### Stage 7: Consolidate window, menu and docking policy

Depends on 4–6. Outcome is one interaction policy across native and inline presentation.

- [x] Move menu chain, dismissal, tooltip ownership and focus return into application services usable by the headless driver. Keep positioning, window lifetime and presentation adapters separate. Use the same logical owner path for native and inline popups.
- [x] Integrate modal boundaries, parent destruction, floating tabs and redocking. Preserve layout persistence and close vetoes. Avoid duplicate ownership of a tab's live content.
- [x] Gate on keyboard and pointer menu traversal, outside clicks, owner destruction, delayed submenus, DPI transitions, popups outside client bounds, redocking and closing the last independent window.
- [x] Record Windows native floating, restore, redocking and editor shutdown.
**Coverage gap.** Native mixed-DPI window moves and macOS window, popup and docking replay remain unverified.

### Stage 8: Share view generation and declarative composition

Depends on 3, 5 and 6. Outcome is one reusable view model for list, tree and tile presentation.

- [x] Keep source, selection and item identity separate from row lifetime. Share refresh, scroll anchoring, measured extents, navigation and release across views. Add a tile view with adaptive columns, keyboard movement, selection and reveal. Keep asset filtering and thumbnail policy in Content Browser.
- [x] Migrate [browser grid](../../../../Engine/Source/Editor/ContentBrowser/Private/Panels/RetainedBrowserGrid.cpp) and Outliner as pilots. Provide a switcher for mutually exclusive pages and use it in rendering diagnostics. Keep inactive page state without hidden focus or timers.
- [x] Build menus, toolbars and overflow entries from shared command descriptors with named extension points and scoped removal. Preserve style role inheritance, explicit overrides and per-window themes. Use one editor toolbar and its overflow as the first consumer.
- [x] Gate on bounded work for large lists, stable edit drafts across sorting, undo with filtered selection, resize across column counts, cancelled drags, stale command rejection and independent windows. Verify both visible behavior and the Stage 0 workload.

### Stage 9: Isolate the renderer and viewport resource boundary

Depends on 0. Preserve the Stage 5 geometry contract when separating resources. Outcome is a GPU-independent widget stack and an injectable renderer.

- [x] Trace `IViewportDisplaySource`, presentation receipts, static textures, shader preparation, resource bindings and native viewport handles through Engine, Launch, editor previews and Sandbox. Split logical size and generation tracking from resolving and retaining a backend texture.
- [x] Define a neutral resource handle, generation and submission lifetime. Move RHI references, swapchain operations, upload policy and render commands into the backend or producer adapter. Move concrete renderer selection to the composition point in the host. Keep a null renderer.
- [x] Remove RHI and RenderCore edges from the widget modules once all consumers migrate. Update module descriptors, bootstrap, independent test fixtures and dependency checks together. Verify there is no dependency cycle or backend requirement for headless use.
- [x] Gate on the module graph and a minimal control host with no graphics initialization. Validate resize, late producer replacement, missing textures, failed initialization, in-flight retirement and shutdown. A full production build is warranted here because module loading, link edges and both projects change. Run the affected native targets separately.

### Stage 10: Align draw elements, batching and retained presentation

Depends on 5 and 9. Outcome is a common draw path across window, overlay and direct viewport consumers.

- [x] Introduce typed draw operations for boxes, text, lines and custom geometry with explicit layering, transforms, clipping and effects. Use graph wires or dependency edges as the first non-rectangular consumer. Keep CPU recording independent of backend resource selection.
- [x] Separate logical element lifetime, batch compilation and submission binding. Keep clean-frame viewport requests, viewport texture renewal, atlas changes, ordered blending and outstanding submissions correct when producers disappear.
- [x] Gate on full versus incremental output for changed clips, transformed content, glyph and artwork rollover, skipped publications and overlapping live viewports. Run CPU references first. Validate changed GPU behavior on the relevant Vulkan paths including `EditorGridVulkanTests`. Record actual renderer and driver.
**Coverage gap.** The corresponding macOS GPU path was not tested.

### Stage 11: Unify text layout and implement native composition

Depends on 4–6. Integrate with 10 for rendering. Outcome is a shared layout and editing model with correct international input.

- [x] Share shaping, run metrics, cluster boundaries, line wrapping, selection and hit conversion across labels, editable text and numeric drafts. Exercise bidirectional runs, fallback fonts and multiline layout. Preserve exact numeric values and commit semantics.
- [x] Add a platform text-input context for selection ranges, preedit replacement, caret bounds, commit and cancellation. Map platform offsets to Durin text positions explicitly. Supply Windows and macOS adapters through ApplicationCore, including candidate placement and focus transfer.
**Coverage gap.** Synthetic composition and native HWND lifecycle checks passed. Real desktop candidate selection, clipboard transfer, movement between displays and macOS replay remain unverified. See [Stage 11 evidence](#stage-11-evidence).


### Stage 0 evidence

The inventory at `3df8b52d0` matched includes against MonaCore and Mona public paths and searched construction and factory calls in both workspace projects. `Build/MonaAlignment/consumer.csv` records file, line, kind and symbol. Include consumers / lexical construction candidates were Engine Source 229 / 864, Engine Tests 37 / 537, Sandbox Source 1 / 10 and Sandbox Tests 1 / 2. Repeat a symbol search before changing an API. Mona depends on MonaCore. Engine, Launch, DurinEd, EditorStyle, LevelEditor, MainFrame, ContentBrowser, StaticMeshEditor, TextureEditor and Sandbox declare both. MaterialEditor declares Mona. Follow Launch's `ApplicationRunner`, `MonaGlobals`, application surface preparation/submission and `SandboxGameLayer` for native and game hosts.

Stage 0 used opt-in CSV capture. After Stage 10 the [publication checks](../../../../Engine/Tests/Native/EngineTests/Private/MonaPublicationChecks.h) run directly in MonaViewportTests, ViewportTests, ContentBrowserWorkflowTests and MaterialEditorInteractionTests. They compare incremental and forced geometry, clips, popup state, focus and capture. The following measurements are historical.

Median / p95 / provisional p95 investigation threshold in µs and peak incremental compiled bytes from `Build/MonaAlignment/first.csv` follow. Use the median of the three run medians and of their nearest-rank p95s. Investigate above the largest run p95 plus its observed run range. Keep comparisons within case and mode. The measurements exclude other retained state.

| Incremental workload at 1× unless specified | Median | p95 | Screen | Bytes |
| --- | ---: | ---: | ---: | ---: |
| Last of 10,000 actors, toggle hidden | 142 | 250 | 328 | 20592 |
| Details camera exposure, alternating arrow edits | 17853 | 41173 | 53058 | 27084 |
| Browser 2048 files, alternate 800 and 1100 width | 2191 | 3835 | 7863 | 94168 |
| Material two-node drag, 12 positions | 10168 | 12104 | 13171 | 2044 |
| File/Edit transfer at 1.5× | 48161 | 102669 | 175467 | 1532 |

All eleven variants include 64-file and warm browser runs, function drag and popup at 1× and 2×. Concurrent compilation makes these diagnostic screens only. Repeat without contention before enforcing a performance budget or claiming a speedup.

The original Windows captures used Release Sandbox on Windows 10.0.26300, i5-13400F, GTX 1060 6 GB driver 32.0.15.8266, Vulkan, one 2560×1351 Level surface at 125%. They compared incremental updates with forced rebuilds for idle and PIE over 600 frames after 180 warmups. The temporary capture hooks and launch overrides were retired after Stage 10. These background runs establish correctness only.

In each of the four captures (level, level-full, play, play-full), all 600 sampled native rows had a receipt batch and distinct presentation serials. Uploaded bytes totaled 0, 79320, 59172 and 19088 respectively. These counters do not prove identical pixels.

### Stage 1 evidence

The [surface guide](../../../Runtime/Application/MonaWidgets.md#inspecting-a-surface) describes the split and how to inspect a live row. Like Slate's weak paths, widget IDs and invalidation events, observations identify their source without owning it. The inspector is a programmatic development API. Stage 2 forwards the creation site from typed construction. Direct allocation can still report the base initialization site.

[Retained tests](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/MonaRetainedTests.cpp) cover remounting during tick with a pending update, inspector ownership and clips, trace isolation, retirement, self-removal and cancellation on shutdown. [Outliner](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/MonaWorldOutlinerTests.cpp) checks the direct actor setter through the disabled label's paint invalidation to the ancestor that owns the binding. The same suite exercises filtered visibility, undo and row reuse. The headless gate does not certify platform input or desktop appearance.

Release `build all` passed. The five Stage 0 suites plus `EditorShellTests`, `InputActionTests` and `SandboxGameplayTests` passed with both fixture variables enabled. All 2640 paired observations in `verified.csv` matched the Stage 0 element counts. Counts are diagnostic only. The publication comparisons and interaction assertions are the correctness checks. Native window captures belong to Stage 0. No new foreground session was required for this refactor.

### Stage 2 evidence

The [widget guide](../../../Runtime/Application/MonaWidgets.md#construction-and-slots) describes typed construction, assignment and panel authoring. Shared ownership precedes control initialization. The required argument goes to the C++ constructor. Buttons, combo boxes, search, filter and editor tools now use the same entry point across Engine and Sandbox. Plain widgets can still use direct allocation.

[Containers](../../../../Engine/Source/Runtime/MonaCore/Private/Widgets/MonaChildren.cpp) validate complete batches and retain ordered slots. Box, overlay, grid, [splitter](../../../../Engine/Source/Runtime/Mona/Private/Widgets/MSplitter.cpp) and the editor [pass diagram](../../../../Engine/Source/Editor/LevelEditor/Private/Panels/MRenderingDiagnostics.cpp) own placement. Bound slots use the current widget attribute driver. Dependency scheduling remains in Stage 3.

[Retained tests](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/MonaRetainedTests.cpp) cover a custom panel, focus, navigation, paint and hit order after reordering, stale handles after reattachment, numeric desired size and removal during a getter. [Control tests](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/ViewportDisplaySourceTests.cpp) reject ambiguous default and named content without adopting siblings and exercise event delivery.

Release `build all` and the separate `EditorGridVulkanTests` build passed. The eight Stage 1 suites plus `EditorPropertyTests` passed with both fixtures enabled. All 2640 paired observations in `slots2.csv` matched Stage 0 element counts. No desktop or GPU test ran in this stage.

The full `EditorHostToolTests` run reproduced the known `FLevelMapLifecycleTests.SaveAllCancellationBelongsToOneEditorTask` failure. The [second save](../../../../Engine/Tests/Native/EngineTests/Private/Editor/LevelAssetEditorTests.cpp) left the package dirty even in isolation. All remaining host cases passed together, including the migrated modal workspace test. The cancellation assertion is unchanged.

### Stage 3 evidence

[Registered attributes](../../../Runtime/Application/MonaWidgets.md#registered-attributes) use a descriptor on the declaring widget type. The [resolver](../../../../Engine/Source/Runtime/MonaCore/Private/Widgets/MonaAttribute.cpp) compiles prerequisite order with the visibility chain first. Member pointers identify fields without requiring offsets on polymorphic classes. `Assign` handles literals and bound sources through the same comparison and change path. A local text commit keeps the model binding. The invalidation root merges work on the affected proxies while the inspector records the triggering member.

[Core tests](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/MonaRetainedTests.cpp) cover reversed assignment order, visibility prerequisites, invalid dependencies, owner expiry, same-value replacement, reentrant remounting and slot retirement. [Toolbar tests](../../../../Engine/Tests/Native/EngineTests/Private/EditorStyleTests.cpp) exercise a signaled caption gap transformed into slot padding. [Outliner tests](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/MonaWorldOutlinerTests.cpp) check both the eye and label after a direct model change. A row reads actor visibility once and distributes the result. Notification coalesces reads on the application thread. Host wake scheduling remains in Stage 4.

Release `build all` passed. The nine complete Stage 2 suites passed with both fixtures enabled. All 2640 paired observations in `attributes.csv` matched the Stage 0 element counts. The interaction and publication assertions remain the correctness gates. No desktop or GPU session was required. The separate Stage 2 host save-cancellation issue was outside this selection.

### Stage 4 evidence

[Active timers and wake scheduling](../../../Runtime/Application/MonaWidgets.md#active-timers-and-wake-scheduling) describes timer lifetime, clock injection and update eligibility. The [application](../../../../Engine/Source/Runtime/Mona/Private/Application/MonaApplication.cpp) combines deadlines across visible, unblocked surfaces. Positive deadlines may shorten an existing platform wait. A timer can run on an event-only iteration without starting an engine frame. The host still submits cached viewport content. Sampled model getters remain live.

[Root tests](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/MonaRetainedTests.cpp) cover late delivery, cancellation during a callback, nested update protection, remounting, hidden windows and merged deadlines. [Surface tests](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/ViewportDisplaySourceTests.cpp) cover caret and submenu timing with injected time, tooltip motion, modal focus transfer and menus, ordered submission after showing hidden windows and receipt renewal across clean frames. [Shutdown](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/SceneViewportResourceTests.cpp) drains submitted work from a shown window. Modal window tests use the in-process platform and renderer doubles.

Release `build all` and the nine Stage 3 suites plus `LaunchArgumentTests` passed. Both fixture variables were enabled. The 2640 paired observations in `timers2.csv` matched the Stage 0 element counts. The separate save-cancellation issue was outside this selection.

Windows Release DurinEditor with Sandbox, Vulkan on GTX 1060 6GB, one Level surface at 2560×1351 and 125%. Captures used the Stage 4 worktree based on `067895a07` with the former pass counters and 820 ticks each. Local `editor.pie.play` and `editor.pie.status` both reported playing in the PIE run. Only `wake-idle.csv` and `wake-game.csv` under `Build/MonaAlignment` were used. In the final 600 native rows per capture, all had receipt batches and distinct presentation serials. 595 idle and 569 PIE rows reused UI paint. Neither run skipped draws or retained live surface buffers at shutdown. The common mask 140 combines continuous tick, sampled bindings and viewport demand. UI paint reuse does not imply the editor is asleep. Background operation was allowed and frame rate was outside acceptance.

### Stage 5 evidence

The UE 5.8 references were SlateCore `Layout/Visibility.h`, `Layout/Geometry.h` and `FastUpdate/WidgetProxy.cpp`. Mona now separates layout participation, painting and pointer access. Hidden and collapsed branches suspend widget ticks and timers. Hidden branches still measure. The accumulated transform maps controls, caret draws, popup anchors and picking into the same surface. Quad corners and fractional coordinates preserve UVs and shape coverage through oblique clipping. This geometry-only extension precedes Stage 9. Texture ownership, native windows and viewport receipts keep their existing interfaces.

Dirty desired sizes propagate up to a stable ancestor. Unchanged proxy ranges support local arrangement and ordered hit-grid repair. Changed membership or open menus use whole arrangement. Structural edits and stale measurement proxies have a full rebuild path. Snapshot publication still walks the ordered list. No nested root was added. Stage 4 showed substantial idle reuse, and the 128-row probe bounded work on a single-row change without another invalidation boundary.

Windows Release DurinEditor based on `11c7df918`. Production `all` and the application-hosted `EditorGridVulkanTests` target compiled. The hosted suite was not executed. The ten Stage 4 native targets passed. The layout probe compared picks and draw data across 120 seeded mutations against forced rebuilds. Tests also cover transformed overlap at 125%, 150% and 200%, singular transforms, scroll plus removal, popup placement, caret bounds, hidden allocation and ownership changes. All 2,640 element counts in `Build/MonaAlignment/layout3.csv` matched Stage 0. Counts alone do not establish pixel equivalence.

Sandbox ran with Vulkan on a GTX 1060 6GB, a 2560×1351 Level surface at 125%, review passes enabled and an 820-tick exit request. The final 600 native rows of `Build/MonaAlignment/layout-idle.csv` had 600 distinct presentation serials, receipt batches on every row, 570 reused paints and no skipped draws. Shutdown reported zero live surface buffers. Background operation was allowed. Frame rate and GPU pixel comparison were outside this check.

### Stage 6 evidence

UE 5.8 references included `SlateUser.h`, `WidgetPath.h`, `Reply.h` and the application event router and reply processor in `SlateApplication.cpp`. The desktop adapter defaults to identity zero. Native surfaces and headless groups share an `FMonaInputManager` for ownership arbitration, preprocessors and one active drag per domain. Each root retains weak, mount-checked focus paths per user and capture, hover and click state per user/device/pointer. Strong paths pin the current geometry for a route. Key, text, pointer and navigation payloads enter a common widget callback format.

Preprocessors and root-to-leaf preview precede target and ancestor handling. The reply processor validates host, mount and ownership changes before granting focus or capture. Drag detection transfers a gesture out of capture. Popup requests remember the anchor mount. Game key releases follow their original receiver after capture handoff. Modal or host loss cancels outstanding presses.

Windows Release DurinEditor based on `37d6a475f`. Production `all` and the ten Stage 4 native targets passed, including `InputActionTests` and `ViewportTests`. The headless cases cover two users, three independent pointers across roots, ordered interception, explicit targets, navigation without a key, a focus redirect, remounting and host cancellation during a reply, and drag cancellation between transfer and first destination sample. Native-adapter fixtures cover modal suppression and delivery of a held gameplay key release after pause. The 2,640 element counts in `Build/MonaAlignment/input6final.csv` matched Stage 0. Synthetic identities do not qualify physical multitouch hardware.

Sandbox ran on Windows with Vulkan on a GTX 1060 6GB at 125%, one 2560×1351 Level surface and an 820-tick exit request. Local `editor.pie.play` and `editor.pie.status` both reported playing. The 641 native rows from frame 180 in `Build/MonaAlignment/input-game.csv` had distinct presentations, receipt batches and no skipped draws. Shutdown reported zero live surface buffers. The run did not inject physical input or qualify frame rate.

### Stage 7 evidence

UE 5.8 keeps the application interface in `SlateCore/Application/SlateApplicationBase.h`. The desktop application owns the menu stack and modal windows. The implementation also follows the owner path and branch dismissal in `MenuStack.cpp`, tooltip state in `SlateUser.h` and tab relocation and close handling in `TabManager.h`.

MonaCore supplies `FMonaApplicationBase` for shared input, focus and drag operations. `FMonaApplication` and `FMonaHeadlessApplication` each supply one menu stack. An isolated root creates a headless application only when no host is supplied. Menus are mounted on one root and retire deepest first. A native close identifies a push across all roots. The desktop user owns the tooltip target. Modal focus return requires the original mount. The desktop adapter creates platform children and retains the modal hierarchy. Dock transfers reject duplicate bodies and foreign ownership before releasing any slot.

Windows Release DurinEditor based on `ea41628ca9`. Production `all` and the ten Stage 4 targets plus `EditorOperationTests` passed. There were 1,073 passing cases and three skips. This desktop lacked displays with different scale factors and privileges for file and directory symlink tests. All 2,640 element counts in `Build/MonaAlignment/windows7final.csv` matched Stage 0.

`EditorShellTests` exercised native parent and floating windows with the null renderer, including veto, layout save, restore and deferred redocking. Headless and adapter tests covered keyboard and pointer traversal, submenu delay, branch replacement, outside presses across hosts, owner loss, tooltip transfer, fractional scale, outside-client popup input, modal focus and the last independent close. These do not qualify physical mixed-DPI movement or macOS.

Sandbox ran on Windows with Vulkan on a GTX 1060 6GB at 125%, one 2560×1351 Level surface and an 820-tick exit request. The 641 native rows from frame 180 in `Build/MonaAlignment/windows-idle.csv` recorded no skipped draws. Shutdown reported zero live surface buffers. No physical input was injected.

### Stage 8 evidence

UE 5.8 references included `SListView.h` (generation passes and release), `STreeView.h` (linearized items), `STileView.h` (items per line and reveal), `SWidgetSwitcher.h` and `MultiBoxBuilder.h`. Mona keeps the existing immutable ID snapshots and detached-row reuse. Lists and trees can retain measured heights by ID. Tiles have uniform line height and adaptive columns. The three views share selection, generation, release and item anchors. Explicit reveals take precedence over resize anchoring.

Content Browser now generates a card per record and shares display order with the details list. The editor owns thumbnail demand and filtering. Outliner and the other production list, tree and table call sites use named arguments. Rendering diagnostics retain three pages with one mounted subtree. Workspace toolbar buttons, Play menu and overflow share command descriptors. Scoped extension removal revokes existing copies.

Windows Release DurinEditor on `667f8924d8` plus Stage 8 changes. Production `all` and the eleven Stage 7 targets plus `EditorHostToolTests` and `PythonScriptPanelTests` passed. The 1,176 passing cases include a 100,003-item tile source, selection across column changes, draft preservation, filtered undo, cancelled drags, page deactivation, clipped toolbar commands, scoped removal and independent hosts. Two symlink privilege checks and one mixed-DPI desktop case skipped.

All 2,640 element counts in `Build/MonaAlignment/views8final.csv` matched Stage 0. Incremental and forced publication comparisons passed. All 444 browser selection counts matched. Differences in visible lines, columns and item counts were confined to the clear and navigate transitions before asynchronous work settled. The restored and destination samples agreed. Sandbox ran on Vulkan (GTX 1060 6GB, 125%, one 2560×1351 Level surface) for an 820-tick exit request. All 641 native samples from frame 180 in `views8-idle.csv` had no skipped draws. Shutdown reported zero live surface buffers.

Timing remains diagnostic. Incremental material drag p95 exceeded the Stage 0 investigation threshold of 13.17 ms on both runs (15.95 and 16.49 ms). The final update p95 was 16.45 ms with action, layout and batch each below 0.03 ms. The cause remains open. These runs do not establish a performance improvement.

### Stage 9 evidence

UE 5.8 references were SlateCore `Rendering/SlateRenderer.h`, `Rendering/RenderingCommon.h`, `Rendering/SlateResourceHandle.h` and SlateRHIRenderer’s module, renderer and rendering policy. Launch now installs [MonaRHIRenderer](../../../../Engine/Source/Runtime/MonaRHIRenderer) with one shader preparation policy. The backend owns viewport mappings, ordered resize and retirement, resource resolution, uploads and render commands. The application asks the renderer to flush modal submissions. Mona and MonaCore have no RHI or RenderCore edge.

[Display sources](../../../../Engine/Source/Runtime/MonaCore/Public/Rendering/ViewportDisplaySource.h) prepare physical size and supply an opaque resource lease and optional receipt together. Engine adapts direct window targets and offscreen scene textures. Static previews in the browser, material graph and texture editor replace their source on rebind. Sandbox uses the Launch path. Retained batches reacquire resources without repainting. Render commands observe produced generations in order. Receipts identify a successful present without owning the swapchain.

Windows Release DurinEditor on `6ca00efefc` plus Stage 9 changes. Production `all` passed. The thirteen Stage 8 targets and [MonaHeadlessTests](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/MonaHeadlessTests.cpp) passed with 1,177 cases successful. Two symlink privilege checks and one mixed-DPI desktop case skipped. MSVC `dumpbin /DEPENDENTS` confirmed the headless executable imports only Core, MonaCore and Mona among Durin modules. Their dependency closure adds only ApplicationCore. The renderer imports RHI and RenderCore. Engine and Launch import the renderer.

All 2,640 element counts in `Build/MonaAlignment/renderer9.csv` matched Stage 0. All 444 browser records matched Stage 8 for phase, items, selection, rows, columns, scroll and height. Sandbox ran on Vulkan 1.4.312 (GTX 1060 6GB, 125%, one 2560×1351 Level surface) with an 820-tick exit request. The 641 native samples starting at frame 180 in `renderer9-idle.csv` had no skipped draws. Shutdown reported zero live surface buffers. `EditorGridVulkanTests` compiled. Application-hosted GPU execution and macOS checks remain for Stage 10. Timing was diagnostic only.

### Stage 10 evidence

UE 5.8 references were SlateCore `Rendering/DrawElementTypes.h`, `Rendering/DrawElements.h`, `Layout/Clipping.h` and `Private/Rendering/ElementBatcher.cpp`. [Draw context](../../../../Engine/Source/Runtime/MonaCore/Public/Rendering/MonaDrawContext.h) records typed payloads, per-element transforms, layer IDs, tint effects and nested clip state. [Material graph](../../../../Engine/Source/Editor/MaterialEditor/Private/Graph/MMaterialGraph.cpp) records a sampled cubic wire for each connection and places the live preview above the nodes.

[Batch compilation](../../../../Engine/Source/Runtime/Mona/Private/Rendering/MonaElementBatcher.cpp) sorts indices stably within each paint phase. Parent, child, popup and feedback phases keep their relative order. Original element offsets still identify cached geometry and late-bound viewport sources. Compatible adjacent ranges merge after ordering. The existing instanced stream carries clipped quads and triangles to both clear and load passes. Custom geometry currently uses indexed positions and a uniform tint. Lines use bounded miter joins. Per-vertex texture coordinates, colors and analytic stroke antialiasing are outside this implementation.

Windows Release DurinEditor on `8cebf2911c` plus Stage 10 changes. Production `all` passed. The fourteen Stage 9 targets passed with 1,180 successful cases. Two symlink privilege checks and one mixed-DPI desktop case skipped. [Headless tests](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/MonaHeadlessTests.cpp) cover stable order across reused widget phases, late producer loss, transformed clips, empty intersections, effects and skipped publications. Incremental and full reference publications compare line points, thickness, indices, clip chains, transforms and effects.

All 1,320 incremental and full element count pairs in `Build/MonaAlignment/draw10final.csv` matched. Compared with Stage 0, the 240 material drag samples lost two elements each and the 240 function drag samples lost four each. Each wire now emits one line element in place of three boxes. All other counts matched. All 444 browser records matched Stage 9 for phase, items, selection, rows, columns, scroll and height. Sandbox ran with one 2560×1351 Level surface at 125% for an 820-tick exit request. The 641 samples starting at frame 180 in `draw10-idle.csv` had no skipped draws. Shutdown reported zero live surface buffers. Timing was diagnostic only.

[Windows Vulkan readback](../../../../Engine/Tests/Native/EngineTests/Private/EditorGridVulkanTests.cpp) passed all 14 cases including the new overlapped triangle, oblique clip and translucent line. The device was an NVIDIA GeForce GTX 1060 6GB, Vulkan 1.4.312, driver 32.0.15.8266. The Windows host cannot execute the macOS GPU gate. The Vulkan suite is registered only for Windows.

### Stage 11 evidence

The UE 5.8 references were Slate `FTextLayout` and `FSlateEditableTextLayout::FTextInputMethodContext`, ApplicationCore `ITextInputMethodContext`, `WindowsTextInputMethodSystem.cpp` and `CocoaTextView.cpp`. [Mona line metrics](../../../../Engine/Source/Runtime/Mona/Private/Fonts/MonaTextMetrics.cpp) retain UTF-8 byte positions, soft line boundaries and visual affinity. The [editable field](../../../../Engine/Source/Runtime/Mona/Private/Widgets/MEditableText.cpp) keeps the preedit separate from the published draft and records one local undo on acceptance. Numeric editing still parses and commits through the numeric field.

[Windows IMM](../../../../Engine/Source/Runtime/ApplicationCore/Private/Window/WindowsTextInput.cpp) and [AppKit](../../../../Engine/Source/Runtime/ApplicationCore/Private/MacOS/MacOSTextInput.mm) exchange UTF-16 ranges with the focused field through ApplicationCore. The Windows adapter uses the IMM path. Full TSF text-store integration and multiline editing are outside this change.

Win64 Release DurinEditor on `db263fcff1` plus Stage 11 changes passed `all`, sixteen ordinary targets and [MonaTextInputTests](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/MonaTextInputTests.cpp). [Headless cases](../../../../Engine/Tests/Native/EngineTests/Private/Viewport/MonaHeadlessTests.cpp) cover mixed-direction caret affinity, emoji, combining marks, hard and soft wrapping, replacement, cancellation, undo, shortcut isolation and one field commit. Content Browser and Details exercise focused search with synthetic composition. Sandbox ran for 180 ticks at 125% on a GTX 1060 6GB with Vulkan 1.4.312 and exited normally.

The installed IME declined a background `ImmSetCompositionStringW` replay. A hidden HWND can verify start, position query, scale change, end and focus loss. It cannot certify candidate selection. On a foreground desktop, compose Chinese in Content Browser and Details, cancel with Escape, accept once, undo, verify system clipboard operations and move the window between displays while composing. Repeat on macOS, including build verification. Keep the desktop gate open until these checks pass.

## Validation and handoff

Follow [build selection](../../../Agents/BuildAndRun.md) and [test selection](../../../Agents/Testing.md). For each stage identify the API owner and search Engine and Sandbox source and tests before removal. Validate consumers that actually use the changed path. Reuse passing evidence for unchanged inputs. A foundational header or graph change with unbounded exposure needs a production-wide build. Assess test breadth independently.

- **Core** uses `MonaCoreBoundaryTests` for ownership, headless behavior, layout, interaction and mutation during traversal. Compare an optimized result against a full reference where available.
- **Controls and host** use `MonaViewportTests` for widget, text, surface and input behavior. Use `ViewportTests` for editor integration and `InputActionTests` for gameplay transitions. Include `MaterialEditorInteractionTests` for canvas changes and select the affected browser, Details and shell suites from the current registry.
- **Native and performance** record OS, display scale, window arrangement, renderer, build configuration, workload and tested revision. Use comparable optimized builds for timings. Keep raw captures outside the plan. Track pending desktop, GPU and application-hosted gates explicitly under the repository workflows.
- **Regression policy** asserts user-visible state, ownership, cancellation, ordering where observable, safe teardown and bounded resource use. Treat exact traversal order, cache identities, row pool size, layout pass count and batch partition as diagnostic observations. If an optimization diverges, isolate the smallest failing sequence against the reference before continuing.
